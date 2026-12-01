#include <stdlib.h>
#include <sys/time.h>

#include "ble.h"
#include "config_svc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "net.h"
#include "node_config.h"
#include "report.h"
#include "reporter.h"
#include "scanner.h"
#include "stats.h"
#include "ui.h"

static const char *TAG = "main";

#define STATUS_EVERY_MS 30000

volatile node_stats_t g_stats;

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
    uint32_t since_status = 0;
    uint32_t since_log = 0;
    for (;;) {
        uint32_t period = node_config()->report_period_ms;
        vTaskDelayUntil(&last, pdMS_TO_TICKS(period));

        scanner_stats_t st;
        int n = scanner_flush(entries, SCANNER_MAX_DEVICES, &st);
        g_stats.adv_per_s = st.adv_total * 1000 / period;
        g_stats.devices = n;
        g_stats.tracked = st.tracked;

        if (reporter_connected()) {
            int len = report_build_json(json, json_cap, now_ms(), period, entries, n);
            if (len > 0 && reporter_publish_report(json, len)) {
                g_stats.reports_sent++;
            } else {
                g_stats.reports_failed++;
            }
        }

        since_status += period;
        if (since_status >= STATUS_EVERY_MS) {
            since_status = 0;
            reporter_publish_status();
        }

        since_log += period;
        if (since_log >= 10000) {
            since_log = 0;
            ESP_LOGI(TAG, "%lu adv/s, %u devices, %u tracked, wifi=%d mqtt=%d sent=%lu heap=%lu",
                     (unsigned long)g_stats.adv_per_s, g_stats.devices, g_stats.tracked,
                     net_connected(), reporter_connected(), (unsigned long)g_stats.reports_sent,
                     (unsigned long)esp_get_free_heap_size());
        }
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK(node_config_init());
    ESP_LOGI(TAG, "bletrack node %s (%s)", node_id(), node_config()->name);

    scanner_init();
    net_init();
    ble_start();
    config_svc_start();
    reporter_init();
    ui_start();

    xTaskCreate(report_task, "report", 4096, NULL, 5, NULL);
}
