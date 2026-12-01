#include "jcl_ota.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include "esp_partition.h"
#include "jcl_rpc.h"
#include "sdkconfig.h"
#include "jcl_no_heap.h"

static const char *TAG = "ota";

#ifndef CONFIG_JCL_BOARD_ID
#define CONFIG_JCL_BOARD_ID JCL_OTA_IMAGE_BOARD_LEGACY
#endif

/* Embedded right after esp_app_desc_t: lets OTA refuse images for another board. */
const __attribute__((used, section(".rodata_custom_desc"))) jcl_ota_image_board_t g_jcl_image_board = {
    .magic = JCL_OTA_IMAGE_BOARD_MAGIC,
    .board = CONFIG_JCL_BOARD_ID,
};

static const jcl_ota_transport_t *s_t;

#define OTA_STACK    4096
#define REQ_TIMEOUT  pdMS_TO_TICKS(5000)
#define REQ_RETRIES  6

typedef enum { ST_IDLE, ST_DOWNLOADING, ST_VERIFYING, ST_REBOOTING, ST_FAILED } st_t;

static volatile st_t        s_state = ST_IDLE;
static size_t               s_size;
static uint8_t              s_sha[32];

/* Receive buffer, filled by the MQTT task, consumed by the OTA task. */
static uint8_t              s_rx[4 + JCL_OTA_CHUNK];
static size_t               s_rx_len;
static volatile bool        s_rx_ready;

static TaskHandle_t         s_task;
static StaticTask_t         s_task_buf;
static StackType_t          s_stack[OTA_STACK];
static esp_timer_handle_t   s_confirm_timer;
static mbedtls_sha256_context s_ctx;

const char *jcl_ota_state(void)
{
    static const char *names[] = { "idle", "downloading", "verifying", "rebooting", "failed" };
    return names[s_state];
}

static void fail(esp_ota_handle_t h, const char *why)
{
    ESP_LOGE(TAG, "update failed: %s", why);
    if (h) esp_ota_abort(h);
    s_state = ST_FAILED;
    s_t->progress(jcl_ota_state(), -1, why);
}

static void run_update(void)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    esp_ota_handle_t h = 0;
    if (!part) {
        fail(0, "no OTA partition (flash once over USB with the OTA partition table)");
        return;
    }
    ESP_LOGI(TAG, "updating %s, %u bytes", part->label, (unsigned)s_size);
    s_t->progress("erasing", 0, part->label);
    if (esp_ota_begin(part, s_size, &h) != ESP_OK) {
        fail(0, "esp_ota_begin failed");
        return;
    }
    mbedtls_sha256_init(&s_ctx);
    mbedtls_sha256_starts(&s_ctx, 0);

    size_t off = 0;
    int last_pct = -1;
    while (off < s_size) {
        size_t want = s_size - off < JCL_OTA_CHUNK ? s_size - off : JCL_OTA_CHUNK;
        bool got = false;
        for (int attempt = 0; attempt < REQ_RETRIES && !got; attempt++) {
            s_rx_ready = false;
            s_t->request(off, want);
            if (ulTaskNotifyTake(pdTRUE, REQ_TIMEOUT) == 0 || !s_rx_ready) {
                continue;
            }
            uint32_t at = s_rx[0] | s_rx[1] << 8 | s_rx[2] << 16 | (uint32_t)s_rx[3] << 24;
            size_t n = s_rx_len - 4;
            if (at != off || n == 0 || n > want) {
                continue; /* stale or wrong chunk: ask again */
            }
            if (esp_ota_write(h, s_rx + 4, n) != ESP_OK) {
                mbedtls_sha256_free(&s_ctx);
                fail(h, "flash write failed");
                return;
            }
            mbedtls_sha256_update(&s_ctx, s_rx + 4, n);
            off += n;
            got = true;
        }
        if (!got) {
            mbedtls_sha256_free(&s_ctx);
            fail(h, "updater stopped answering");
            return;
        }
        int pct = (int)(off * 100 / s_size);
        if (pct / 5 != last_pct / 5) {
            last_pct = pct;
            s_t->progress(jcl_ota_state(), pct, NULL);
        }
    }

    s_state = ST_VERIFYING;
    uint8_t sha[32];
    mbedtls_sha256_finish(&s_ctx, sha);
    mbedtls_sha256_free(&s_ctx);
    if (memcmp(sha, s_sha, 32) != 0) {
        fail(h, "SHA-256 mismatch");
        return;
    }
    if (esp_ota_end(h) != ESP_OK) {
        s_state = ST_FAILED;
        s_t->progress("failed", -1, "image validation failed");
        return;
    }
    /* Refuse firmware built for another board (other pins, other peripherals). */
    jcl_ota_image_board_t ib = { 0 };
    esp_partition_read(part, JCL_OTA_IMAGE_BOARD_OFFSET, &ib, sizeof(ib));
    ib.board[sizeof(ib.board) - 1] = 0;
    const char *img_board = ib.magic == JCL_OTA_IMAGE_BOARD_MAGIC ? ib.board : JCL_OTA_IMAGE_BOARD_LEGACY;
    if (strcmp(img_board, jcl_ota_board()) != 0) {
        static char why[96]; /* OTA task only */
        snprintf(why, sizeof(why), "image is for board %s, this is %s", img_board, jcl_ota_board());
        s_state = ST_FAILED;
        s_t->progress("failed", -1, why);
        return;
    }
    if (esp_ota_set_boot_partition(part) != ESP_OK) {
        s_state = ST_FAILED;
        s_t->progress("failed", -1, "can't select the new image");
        return;
    }
    s_state = ST_REBOOTING;
    s_t->progress(jcl_ota_state(), 100, part->label);
    ESP_LOGI(TAG, "update complete, rebooting into %s", part->label);
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
}

static void ota_task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (s_state == ST_DOWNLOADING) {
            run_update();
        }
    }
}

static void confirm_timeout(void *arg)
{
    ESP_LOGE(TAG, "new firmware never became healthy: rolling back");
    esp_ota_mark_app_invalid_rollback_and_reboot();
}

void jcl_ota_init(const jcl_ota_transport_t *t)
{
    s_t = t;
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    esp_timer_create_args_t ta = { .callback = confirm_timeout, .name = "ota_confirm" };
    ESP_ERROR_CHECK(esp_timer_create(&ta, &s_confirm_timer));
    if (run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGW(TAG, "running new firmware from %s: confirming once MQTT is up (%d s)", run->label, JCL_OTA_CONFIRM_S);
        esp_timer_start_once(s_confirm_timer, (uint64_t)JCL_OTA_CONFIRM_S * 1000000);
    }
    s_task = xTaskCreateStatic(ota_task, "ota", OTA_STACK, NULL, 3, s_stack, &s_task_buf);
}

void jcl_ota_on_healthy(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_ota_mark_app_valid_cancel_rollback();
        esp_timer_stop(s_confirm_timer);
        ESP_LOGI(TAG, "new firmware confirmed");
    }
}

const char *jcl_ota_start(size_t size, const uint8_t sha256[32])
{
    if (s_state == ST_DOWNLOADING || s_state == ST_VERIFYING || s_state == ST_REBOOTING) {
        return "update already in progress";
    }
    if (!s_t->ready()) {
        return "MQTT not connected";
    }
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) {
        return "no OTA partition (flash once over USB with the OTA partition table)";
    }
    if (size > part->size) {
        return "image larger than the OTA partition";
    }
    s_size = size;
    memcpy(s_sha, sha256, 32);
    s_state = ST_DOWNLOADING;
    xTaskNotifyGive(s_task);
    return NULL;
}

void jcl_ota_on_data(const char *data, size_t len, size_t offset, size_t total)
{
    if (s_state != ST_DOWNLOADING || s_rx_ready || total > sizeof(s_rx) || offset + len > total) {
        return;
    }
    memcpy(s_rx + offset, data, len);
    if (offset + len == total) {
        s_rx_len = total;
        s_rx_ready = true;
        xTaskNotifyGive(s_task);
    }
}

const char *jcl_ota_board(void)
{
    return CONFIG_JCL_BOARD_ID;
}

static bool m_ota_start(jcl_rpc_ctx_t *ctx, const jr_t *r, int p, jw_t *w)
{
    char sha_hex[65];
    uint8_t sha[32];
    int32_t size = 0;
    bool bad = false;
    if (!jcl_rpc_get_int(r, p, "size", 1024, 8 * 1024 * 1024, &size, &bad) ||
        !jr_str(r, jr_find(r, p, "sha256"), sha_hex, sizeof(sha_hex)) || !jcl_rpc_from_hex(sha_hex, sha, 32)) {
        JCL_RPC_FAIL(ctx, JCL_RPC_ERR_PARAM, "size and sha256 required");
    }
    const char *why = jcl_ota_start((size_t)size, sha);
    if (why) {
        JCL_RPC_FAIL(ctx, JCL_RPC_ERR_STATE, why);
    }
    return true;
}

static const jcl_rpc_method_t k_methods[] = {
    { "ota.start", true, m_ota_start },
};

void jcl_ota_register_rpc(void)
{
    jcl_rpc_register(k_methods, 1);
}
