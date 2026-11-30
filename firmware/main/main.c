#include <stdlib.h>
#include <sys/time.h>

#include "ble.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "node_config.h"
#include "report.h"
#include "scanner.h"

static const char *TAG = "main";

/* Epoch ms once SNTP has set the clock, uptime ms before that. */
static int64_t now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    if (tv.tv_sec > 1700000000) {
        return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
    }
    return esp_timer_get_time() / 1000;
}

static void report_task(void *arg)
{
    scanner_entry_t *entries = heap_caps_malloc(sizeof(scanner_entry_t) * SCANNER_MAX_DEVICES,
                                                MALLOC_CAP_DEFAULT);
    size_t json_cap = report_max_size(SCANNER_MAX_DEVICES);
    char *json = heap_caps_malloc(json_cap, MALLOC_CAP_DEFAULT);
    if (!entries || !json) {
        ESP_LOGE(TAG, "out of memory for report buffers");
        abort();
    }

    TickType_t last = xTaskGetTickCount();
    for (;;) {
        uint32_t period = node_config()->report_period_ms;
        vTaskDelayUntil(&last, pdMS_TO_TICKS(period));

        scanner_stats_t st;
        int n = scanner_flush(entries, SCANNER_MAX_DEVICES, &st);
        int len = report_build_json(json, json_cap, now_ms(), period, entries, n);

        /* No transport yet: summarize on the console. */
        ESP_LOGI(TAG, "window: %d devices, %lu adv (%lu dropped), %u tracked, %d B json, heap %lu",
                 n, (unsigned long)st.adv_total, (unsigned long)st.adv_dropped, st.tracked,
                 len, (unsigned long)esp_get_free_heap_size());
        ESP_LOGD(TAG, "%s", json);
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK(node_config_init());
    ESP_LOGI(TAG, "bletrack node %s (%s)", node_id(), node_config()->name);

    scanner_init();
    ble_start();

    xTaskCreate(report_task, "report", 4096, NULL, 5, NULL);
}
