#include <stdlib.h>
#include <sys/time.h>

#include "ble.h"
#include "board.h"
#include "config_svc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "net.h"
#include "netguard.h"
#include "node_config.h"
#include "osc.h"
#include "ota.h"
#include "report.h"
#include "reporter.h"
#include "scanner.h"
#include "settings.h"
#include "stats.h"
#include "ui.h"
#include "jcl_no_heap.h"

static const char *TAG = "main";

#define STATUS_EVERY_MS 30000
#define LOG_EVERY_MS    10000
#define REPORT_STACK    4096

volatile node_stats_t g_stats;

static char         s_report_buf[REPORT_PART_MAX];
static StackType_t  s_report_stack[REPORT_STACK];
static StaticTask_t s_report_task;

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

static void count_only(const scanner_entry_t *e, void *ctx)
{
}

static void report_task(void *arg)
{
    TickType_t last = xTaskGetTickCount();
    uint32_t since_status = 0;
    uint32_t since_log = 0;
    static report_t rep;

    for (;;) {
        uint32_t period = node_config()->report_period_ms;
        vTaskDelayUntil(&last, pdMS_TO_TICKS(period));

        scanner_stats_t st;
        int n;
        if (reporter_connected()) {
            report_begin(&rep, s_report_buf, sizeof(s_report_buf), reporter_publish_report,
                         now_ms(), period);
            n = scanner_flush(report_add, &rep, &st);
            int failed = report_end(&rep);
            g_stats.reports_sent += rep.part - failed;
            g_stats.reports_failed += failed;
        } else {
            n = scanner_flush(count_only, NULL, &st); /* keep windows aligned */
        }
        g_stats.adv_per_s = st.adv_total * 1000 / period;
        g_stats.devices = n;
        g_stats.tracked = st.tracked;

        reporter_tick(); /* settings snapshot after changes */
        if (net_connected() && (reporter_connected() || !node_config()->mqtt_uri[0])) {
            netguard_on_online(); /* this network config works: keep it as the fallback */
        }

        since_status += period;
        if (since_status >= STATUS_EVERY_MS) {
            since_status = 0;
            reporter_publish_status();
        }

        since_log += period;
        if (since_log >= LOG_EVERY_MS) {
            since_log = 0;
            ESP_LOGI(TAG, "%lu adv/s, %u devices, %u tracked, wifi=%d mqtt=%d sent=%lu "
                     "heap=%lu min=%lu",
                     (unsigned long)g_stats.adv_per_s, g_stats.devices, g_stats.tracked,
                     net_connected(), reporter_connected(), (unsigned long)g_stats.reports_sent,
                     (unsigned long)esp_get_free_heap_size(),
                     (unsigned long)esp_get_minimum_free_heap_size());
        }
    }
}

void app_main(void)
{
    /* Every allocation happens in here, once. Nothing allocates afterwards in
     * our code (see no_heap.h). */
    ESP_ERROR_CHECK(node_config_init());
    ESP_LOGI(TAG, "bletrack node %s (%s)", node_id(), node_config()->name);

    board_init();
    settings_init();
    ui_start(); /* early: the screen shows boot progress, and knows what the board has */
    netguard_start();
    ota_init();
    scanner_init();
    net_init();
    ble_start();
    config_svc_start();
    reporter_init();
    osc_start();

    xTaskCreateStatic(report_task, "report", REPORT_STACK, NULL, 5, s_report_stack,
                      &s_report_task);
    ESP_LOGI(TAG, "init done, heap=%lu", (unsigned long)esp_get_free_heap_size());
}
