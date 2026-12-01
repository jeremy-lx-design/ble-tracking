/*
 * bletrack node: scans BLE, reports over MQTT, managed over BLE / MQTT.
 * This file wires the jcl-* libraries together; see app.h for the glue.
 */
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "app.h"
#include "bletrack_proto.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "jcl_ble.h"
#include "jcl_board.h"
#include "jcl_esp_base.h"
#include "jcl_mqtt_session.h"
#include "jcl_netguard.h"
#include "jcl_ota.h"
#include "jcl_rm67162.h"
#include "jcl_rpc.h"
#include "jcl_scanner.h"
#include "jcl_settings.h"
#include "jcl_settings_osc.h"
#include "jcl_ssd1306.h"
#include "jcl_status_led.h"
#include "jcl_ui.h"
#include "jcl_wifi.h"
#include "node_config.h"
#include "report.h"
#include "stats.h"
#include "jcl_no_heap.h"

static const char *TAG = "main";

#define STATUS_EVERY_MS 30000
#define LOG_EVERY_MS    10000
#define REPORT_STACK    3072 /* bytes; ~2.0 KB measured peak */

volatile node_stats_t g_stats;

static char           s_report_buf[REPORT_PART_MAX];
static StackType_t    s_report_stack[REPORT_STACK];
static StaticTask_t   s_report_task;

/* ---- small callbacks ------------------------------------------------ */

static const char    *cfg_name(void) { return node_config()->name; }
static const char    *cfg_id(void) { return node_id(); }
static bool           cfg_adopted(void) { return node_flag(NODE_F_ADOPTED); }
static const char    *cfg_system_id(void) { return node_config()->system_id; }
static const uint8_t *cfg_key(void) { return node_config()->key; }
static int8_t         cfg_rssi_min(void) { return node_config()->scan_rssi_min; }
static void           cfg_factory_reset(void) { node_config_factory_reset(); }

static bool           cfg_adopt(const char *system_id, const uint8_t key[JCL_RPC_KEY_LEN], bool *reboot) {
    static node_config_t c; /* RPC task only */
    c = *node_config();
    snprintf(c.system_id, sizeof(c.system_id), "%s", system_id);
    memcpy(c.key, key, NODE_KEY_LEN);
    c.flags |= NODE_F_ADOPTED;
    if (node_config_save(&c) != ESP_OK) {
        return false;
    }
    jcl_status_set(JCL_ST_ADOPTED);
    jcl_ble_apply();
    /* MQTT topics contain the system id; they're built at boot. */
    *reboot = c.mqtt_uri[0] != '\0';
    return true;
}

static void rpc_info(jw_t *w) {
    jw_kint(w, "proto", BLETRACK_PROTO_VERSION);
    jw_kstr(w, "fw", esp_app_get_description()->version);
    jw_kstr(w, "chip", CONFIG_IDF_TARGET);
    jw_kstr(w, "board", jcl_board_id());
    jw_kstr(w, "id", node_id());
    jw_kstr(w, "name", node_config()->name);
}

void app_status_from_config(void) {
    const node_config_t *c = node_config();
    jcl_status_put(JCL_ST_ADOPTED, c->flags & NODE_F_ADOPTED);
    jcl_status_put(BT_ST_BEACON_ONLY, c->role == BLETRACK_ROLE_BEACON);
    jcl_status_put(BT_ST_SCANNING, c->role == BLETRACK_ROLE_SCANNER);
}

static bool m_stats(jcl_rpc_ctx_t *ctx, const jr_t *r, int p, jw_t *w) {
    char ip[16];
    jcl_wifi_ip(ip, sizeof(ip));
    jw_kint(w, "st", jcl_status());
    jw_kint(w, "up", esp_timer_get_time() / 1000000);
    jw_kint(w, "heap", esp_get_free_heap_size());
    jw_kint(w, "heap_min", esp_get_minimum_free_heap_size());
    jw_kbool(w, "wifi", jcl_wifi_connected());
    jw_kint(w, "wifi_rssi", jcl_wifi_rssi());
    jw_kstr(w, "ip", ip);
    jw_kbool(w, "mqtt", jcl_mqtt_session_connected());
    jw_kint(w, "adv_per_s", g_stats.adv_per_s);
    jw_kint(w, "devices", g_stats.devices);
    jw_kint(w, "tracked", g_stats.tracked);
    jw_kint(w, "reports_sent", g_stats.reports_sent);
    jw_kint(w, "reports_failed", g_stats.reports_failed);
    /* least free stack ever, per task (bytes): sizes stacks from measurements */
    static const char *const tasks[] = {"rpc", "ui", "ota", "osc", "report", "mqtt_task", "nimble_host", "tiT", "wifi"};
    jw_key(w, "stack_free");
    jw_obj(w);
    for (size_t i = 0; i < sizeof(tasks) / sizeof(tasks[0]); i++) {
        TaskHandle_t h = xTaskGetHandle(tasks[i]);
        if (h) jw_kint(w, tasks[i], uxTaskGetStackHighWaterMark(h));
    }
    jw_obj_end(w);
    return true;
}

static const jcl_rpc_method_t k_methods[] = {
    {"stats", true, m_stats},
};

/* Retained status message. Returns length or -1. */
static int build_status(char *buf, size_t cap) {
    const node_config_t *c = node_config();
    char                 ip[16];
    jcl_wifi_ip(ip, sizeof(ip));
    const esp_partition_t *run = esp_ota_get_running_partition();

    jw_t                   w;
    jw_init(&w, buf, cap);
    jw_obj(&w);
    jw_kbool(&w, "online", true);
    jw_kint(&w, "st", jcl_status());
    jw_kstr(&w, "name", c->name);
    jw_kstr(&w, "fw", esp_app_get_description()->version);
    jw_kstr(&w, "chip", CONFIG_IDF_TARGET);
    jw_kstr(&w, "board", jcl_board_id());
    jw_kstr(&w, "slot", run ? run->label : "?");
    jw_kbool(&w, "ota", esp_ota_get_next_update_partition(NULL) != NULL);
    jw_kint(&w, "role", c->role);
    jw_key(&w, "pos");
    jw_arr(&w);
    for (int i = 0; i < 3; i++) {
        jw_fixed(&w, c->pos_mm[i], 3);
    }
    jw_arr_end(&w);
    jw_kint(&w, "tx1m", c->beacon_tx_1m_dbm);
    jw_kstr(&w, "ip", ip);
    jw_kint(&w, "rssi", jcl_wifi_rssi());
    jw_kint(&w, "up", esp_timer_get_time() / 1000000);
    jw_kint(&w, "heap", esp_get_free_heap_size());
    jw_kint(&w, "heap_min", esp_get_minimum_free_heap_size());
    jw_kint(&w, "adv", g_stats.adv_per_s);
    jw_kint(&w, "dev", g_stats.tracked);
    jw_obj_end(&w);
    return jw_failed(&w) ? -1 : (int)w.len;
}

static bool publish_report(const char *json, size_t len) {
    return jcl_mqtt_session_publish("report", json, len, false);
}

/* netguard: the network part of node_config_t */
static void                ng_get(void *b) { node_config_net_get(b); }
static bool                ng_load(void *b) { return node_config_net_good(b); }
static void                ng_save(const void *b) { node_config_net_set_good(b); }
static void                ng_restore(const void *b) { node_config_net_restore(b); }
static const char         *ng_describe(const void *b) { return ((const node_net_t *)b)->ssid; }

/* ---- configs (static: the libraries keep pointers) --------------------- */

static const jcl_rpc_cfg_t k_rpc = {
    .svc_uuid      = {BLETRACK_UUID128(BLETRACK_SVC)},
    .rx_uuid       = {BLETRACK_UUID128(BLETRACK_RX)},
    .tx_uuid       = {BLETRACK_UUID128(BLETRACK_TX)},
    .adopted       = cfg_adopted,
    .system_id     = cfg_system_id,
    .key           = cfg_key,
    .adopt         = cfg_adopt,
    .info          = rpc_info,
    .identify      = jcl_ui_identify,
    .factory_reset = cfg_factory_reset,
    .send_mqtt     = jcl_mqtt_session_send_rpc,
};

static const jcl_netguard_cfg_t k_netguard = {
    .size      = sizeof(node_net_t),
    .get       = ng_get,
    .load_good = ng_load,
    .save_good = ng_save,
    .restore   = ng_restore,
    .describe  = ng_describe,
};

#if CONFIG_JCL_DISPLAY_RM67162
static const jcl_ui_display_t k_amoled = {
    .render     = jcl_rm67162_render,
    .power      = jcl_rm67162_power,
    .brightness = jcl_rm67162_brightness,
    .flip       = jcl_rm67162_flip,
    .hit        = jcl_rm67162_hit,
    .refresh_ms = 1000,
};
#endif

#if CONFIG_JCL_OLED_SSD1306
static const jcl_ui_display_t k_oled = {
    .render     = jcl_ssd1306_render,
    .power      = jcl_ssd1306_power,
    .flip       = jcl_ssd1306_flip,
    .refresh_ms = 500,
};
#endif

static jcl_ui_cfg_t s_ui = {
    .button_gpio    = -1,
    .n_pages        = STATUS_PAGES,
    .page           = status_page,
    .name           = cfg_name,
    .factory_reset  = cfg_factory_reset,
    .key_led        = "led",
    .key_brightness = "display.brightness",
    .key_timeout    = "display.timeout_s",
    .key_flip       = "display.flip",
};

static jcl_wifi_cfg_t         s_wifi;
static jcl_mqtt_session_cfg_t s_mqtt;
static jcl_settings_osc_cfg_t s_osc;

/* Status LED, screens, button and touch, whatever the board has. */
static void                   ui_init(void) {
    const node_config_t *c = node_config();
    (void)c; /* only used with a screen */
    if (jcl_status_led_init(CONFIG_JCL_LED_GPIO)) {
        s_ui.led = jcl_status_led_set;
    }
#if CONFIG_JCL_DISPLAY_RM67162
    jcl_rm67162_flip(c->flags & NODE_F_FLIP);
    const jcl_rm67162_cfg_t lcd = {.cs  = JCL_BOARD_LCD_CS,
                                   .clk = JCL_BOARD_LCD_CLK,
                                   .d0  = JCL_BOARD_LCD_D0,
                                   .d1  = JCL_BOARD_LCD_D1,
                                   .d2  = JCL_BOARD_LCD_D2,
                                   .d3  = JCL_BOARD_LCD_D3,
                                   .rst = JCL_BOARD_LCD_RST};
    if (jcl_rm67162_init(&lcd)) {
        jcl_rm67162_brightness(c->display_brightness);
        jcl_board_add_caps(JCL_BOARD_CAP_SCREEN | JCL_BOARD_CAP_AMOLED);
        s_ui.displays[s_ui.n_displays++] = &k_amoled;
        if (jcl_board_caps() & JCL_BOARD_CAP_TOUCH) {
            s_ui.touch_read = jcl_board_touch_read;
        }
    }
#endif
#if CONFIG_JCL_OLED_SSD1306
    if (jcl_ssd1306_init(jcl_board_i2c_bus(), CONFIG_JCL_OLED_ADDR)) {
        jcl_ssd1306_flip(c->flags & NODE_F_FLIP);
        jcl_board_add_caps(JCL_BOARD_CAP_SCREEN | JCL_BOARD_CAP_OLED);
        s_ui.displays[s_ui.n_displays++] = &k_oled;
    }
#endif
    if (jcl_board_caps() & JCL_BOARD_CAP_BUTTON) {
        s_ui.button_gpio = CONFIG_JCL_BUTTON_GPIO;
    }
    jcl_ui_start(&s_ui);
}

/* ---- report loop -------------------------------------------------------- */

/* Epoch ms once SNTP has set the clock, uptime ms before that. */
static int64_t now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    if (tv.tv_sec > 1700000000) {
        return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
    }
    return esp_timer_get_time() / 1000;
}

static void count_only(const jcl_scan_entry_t *e, void *ctx) {}

static void report_task(void *arg) {
    TickType_t      last         = xTaskGetTickCount();
    uint32_t        since_status = 0;
    uint32_t        since_log    = 0;
    static report_t rep;

    for (;;) {
        uint32_t period = node_config()->report_period_ms;
        vTaskDelayUntil(&last, pdMS_TO_TICKS(period));

        jcl_scan_stats_t st;
        int              n;
        if (jcl_mqtt_session_connected()) {
            report_begin(&rep, s_report_buf, sizeof(s_report_buf), publish_report, now_ms(), period);
            n          = jcl_scanner_flush(report_add, &rep, &st);
            int failed = report_end(&rep);
            g_stats.reports_sent += rep.part - failed;
            g_stats.reports_failed += failed;
        } else {
            n = jcl_scanner_flush(count_only, NULL, &st); /* keep windows aligned */
        }
        g_stats.adv_per_s = st.adv_total * 1000 / period;
        g_stats.devices   = n;
        g_stats.tracked   = st.tracked;

        jcl_mqtt_session_tick();      /* settings snapshot after changes */
        beacon_update_flags();        /* status low byte changed (link, OTA, ...) */
        if (jcl_wifi_connected() && (jcl_mqtt_session_connected() || !node_config()->mqtt_uri[0])) {
            jcl_netguard_on_online(); /* this network config works: keep it as the fallback */
        }

        since_status += period;
        if (since_status >= STATUS_EVERY_MS) {
            since_status = 0;
            jcl_mqtt_session_publish_status();
        }

        since_log += period;
        if (since_log >= LOG_EVERY_MS) {
            since_log = 0;
            ESP_LOGI(TAG,
                     "%lu adv/s, %u devices, %u tracked, wifi=%d mqtt=%d sent=%lu "
                     "heap=%lu min=%lu",
                     (unsigned long)g_stats.adv_per_s, g_stats.devices, g_stats.tracked, jcl_wifi_connected(),
                     jcl_mqtt_session_connected(), (unsigned long)g_stats.reports_sent,
                     (unsigned long)esp_get_free_heap_size(), (unsigned long)esp_get_minimum_free_heap_size());
        }
    }
}

void app_main(void) {
    /* Every allocation happens in here, once. Nothing allocates afterwards in
     * our code (see jcl_no_heap.h). */
    jcl_esp_base_init();
    ESP_ERROR_CHECK(node_config_init());
    const node_config_t *c = node_config();
    ESP_LOGI(TAG, "bletrack node %s (%s)", node_id(), c->name);
    app_status_from_config();

    jcl_board_init();
    app_settings_init();
    ui_init(); /* early: the screen shows boot progress, and knows what the board has */
    jcl_netguard_start(&k_netguard);
    jcl_rpc_init(&k_rpc);
    jcl_rpc_register(k_methods, sizeof(k_methods) / sizeof(k_methods[0]));
    jcl_ota_init(jcl_mqtt_session_ota_transport());
    jcl_ota_register_rpc();
    jcl_scanner_init(cfg_rssi_min);

    s_wifi = (jcl_wifi_cfg_t){.ssid      = c->wifi_ssid,
                              .pass      = c->wifi_pass,
                              .hostname  = c->name,
                              .tx_dbm    = c->wifi_tx_dbm,
                              .ntp       = c->ntp_server,
                              .on_change = beacon_update_flags};
    jcl_wifi_init(&s_wifi);
    jcl_wifi_register_rpc();
    jcl_ble_start(&g_ble_cfg);
    jcl_rpc_start();

    s_mqtt = (jcl_mqtt_session_cfg_t){.uri           = c->mqtt_uri,
                                      .user          = c->mqtt_user,
                                      .pass          = c->mqtt_pass,
                                      .prefix        = c->mqtt_prefix,
                                      .system        = c->system_id,
                                      .id            = node_id(),
                                      .build_status  = build_status,
                                      .on_connect    = beacon_update_flags,
                                      .on_disconnect = beacon_update_flags};
    jcl_mqtt_session_init(&s_mqtt);

    s_osc = (jcl_settings_osc_cfg_t){
        .port = c->osc_port, .prefix = "/bletrack", .name = cfg_name, .id = cfg_id, .identify = jcl_ui_identify};
    jcl_settings_osc_start(&s_osc);

    xTaskCreateStatic(report_task, "report", REPORT_STACK, NULL, 5, s_report_stack, &s_report_task);
    ESP_LOGI(TAG, "init done, heap=%lu", (unsigned long)esp_get_free_heap_size());
}
