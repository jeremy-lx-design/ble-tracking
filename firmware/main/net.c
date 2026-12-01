#include "net.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ble.h"
#include "bletrack_proto.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "node_config.h"
#include "reporter.h"

static const char *TAG = "net";

#define BACKOFF_MIN_MS 1000
#define BACKOFF_MAX_MS 60000

static esp_netif_t *s_netif;
static esp_timer_handle_t s_reconnect_timer;
static SemaphoreHandle_t s_lock;
static volatile bool s_connected;
static volatile bool s_hold;     /* suppress auto-reconnect (scan / reconfig) */
static uint32_t s_backoff_ms = BACKOFF_MIN_MS;
static bool s_sntp_started;

static bool have_ssid(void)
{
    return node_config()->wifi_ssid[0] != '\0';
}

void net_update_beacon(void)
{
    ble_set_beacon_flags((s_connected ? BLETRACK_FLAG_WIFI : 0) |
                         (reporter_connected() ? BLETRACK_FLAG_MQTT : 0));
}

static void set_hostname(void)
{
    char host[NODE_NAME_MAX];
    const char *n = node_config()->name;
    size_t j = 0;
    for (size_t i = 0; n[i] && j < sizeof(host) - 1; i++) {
        char c = n[i];
        host[j++] = (isalnum((unsigned char)c) || c == '-') ? c : '-';
    }
    host[j] = '\0';
    esp_netif_set_hostname(s_netif, host);
}

static void connect_now(void)
{
    if (!have_ssid() || s_hold) {
        return;
    }
    const node_config_t *c = node_config();
    wifi_config_t wc = { 0 };
    strncpy((char *)wc.sta.ssid, c->wifi_ssid, sizeof(wc.sta.ssid));
    strncpy((char *)wc.sta.password, c->wifi_pass, sizeof(wc.sta.password));
    wc.sta.threshold.authmode = c->wifi_pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    set_hostname();
    ESP_LOGI(TAG, "connecting to \"%s\"", c->wifi_ssid);
    esp_wifi_connect();
}

static void reconnect_cb(void *arg)
{
    connect_now();
}

static void start_sntp(void)
{
    const char *server = node_config()->ntp_server;
    if (s_sntp_started) {
        esp_netif_sntp_deinit();
        s_sntp_started = false;
    }
    if (!server[0]) {
        return;
    }
    esp_sntp_config_t sc = ESP_NETIF_SNTP_DEFAULT_CONFIG(server);
    if (esp_netif_sntp_init(&sc) == ESP_OK) {
        s_sntp_started = true;
    }
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        connect_now();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = data;
        bool was = s_connected;
        s_connected = false;
        if (was) {
            ESP_LOGW(TAG, "disconnected, reason %d", d->reason);
        }
        net_update_beacon();
        if (!s_hold && have_ssid()) {
            esp_timer_stop(s_reconnect_timer);
            esp_timer_start_once(s_reconnect_timer, (uint64_t)s_backoff_ms * 1000);
            s_backoff_ms = s_backoff_ms * 2 > BACKOFF_MAX_MS ? BACKOFF_MAX_MS : s_backoff_ms * 2;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "got ip " IPSTR, IP2STR(&e->ip_info.ip));
        s_connected = true;
        s_backoff_ms = BACKOFF_MIN_MS;
        net_update_beacon();
    }
}

void net_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_netif = esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM)); /* we persist creds ourselves */
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));

    esp_timer_create_args_t ta = { .callback = reconnect_cb, .name = "wifi_reconnect" };
    ESP_ERROR_CHECK(esp_timer_create(&ta, &s_reconnect_timer));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    /* Required for Wi-Fi / BLE coexistence. */
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_MIN_MODEM));

    start_sntp();
}

void net_apply_config(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_hold = true;
    esp_timer_stop(s_reconnect_timer);
    esp_wifi_disconnect();
    s_hold = false;
    s_backoff_ms = BACKOFF_MIN_MS;
    start_sntp();
    connect_now();
    xSemaphoreGive(s_lock);
}

bool net_connected(void)
{
    return s_connected;
}

int8_t net_rssi(void)
{
    wifi_ap_record_t ap;
    if (s_connected && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        return ap.rssi;
    }
    return 0;
}

void net_ip(char *buf, int cap)
{
    esp_netif_ip_info_t ip;
    if (s_connected && esp_netif_get_ip_info(s_netif, &ip) == ESP_OK) {
        snprintf(buf, cap, IPSTR, IP2STR(&ip.ip));
    } else {
        buf[0] = '\0';
    }
}

int net_scan(net_ap_t *out, int max)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);

    /* A scan can't run while the station is trying to connect. */
    bool interrupted = false;
    if (!s_connected && have_ssid()) {
        s_hold = true;
        esp_timer_stop(s_reconnect_timer);
        esp_wifi_disconnect();
        interrupted = true;
    }

    wifi_scan_config_t sc = { .show_hidden = false };
    int n = 0;
    esp_err_t err = esp_wifi_scan_start(&sc, true);
    if (err == ESP_OK) {
        uint16_t count = 0;
        esp_wifi_scan_get_ap_num(&count);
        wifi_ap_record_t *recs = calloc(count ? count : 1, sizeof(*recs));
        if (recs) {
            esp_wifi_scan_get_ap_records(&count, recs);
            for (int i = 0; i < count && n < max; i++) {
                if (!recs[i].ssid[0]) {
                    continue;
                }
                /* De-duplicate SSIDs (mesh / multi-AP), keep strongest. */
                bool dup = false;
                for (int j = 0; j < n; j++) {
                    if (strcmp(out[j].ssid, (char *)recs[i].ssid) == 0) {
                        dup = true;
                        break;
                    }
                }
                if (dup) {
                    continue;
                }
                strncpy(out[n].ssid, (char *)recs[i].ssid, sizeof(out[n].ssid) - 1);
                out[n].ssid[sizeof(out[n].ssid) - 1] = '\0';
                out[n].rssi = recs[i].rssi;
                out[n].channel = recs[i].primary;
                out[n].auth = recs[i].authmode;
                n++;
            }
            free(recs);
        } else {
            esp_wifi_clear_ap_list();
        }
    } else {
        ESP_LOGW(TAG, "scan failed: %s", esp_err_to_name(err));
        n = -1;
    }

    if (interrupted) {
        s_hold = false;
        connect_now();
    }
    xSemaphoreGive(s_lock);
    return n;
}
