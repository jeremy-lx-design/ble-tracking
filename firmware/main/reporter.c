#include "reporter.h"

#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "json.h"
#include "mqtt_client.h"
#include "net.h"
#include "node_config.h"
#include "stats.h"
#include "no_heap.h"

static const char *TAG = "mqtt";

#define STATUS_MAX 512

static esp_mqtt_client_handle_t s_client;
static volatile bool            s_connected;
static char                     s_topic_status[128];
static char                     s_topic_report[128];

/* Status is built from two tasks (MQTT connect event, report task). */
static SemaphoreHandle_t        s_status_lock;
static StaticSemaphore_t        s_status_lock_buf;
static char                     s_status[STATUS_MAX];

static const char *LWT = "{\"online\":false}";

/* Builds into s_status; caller holds s_status_lock. Returns length or -1. */
static int build_status(void)
{
    const node_config_t *c = node_config();
    char ip[16];
    net_ip(ip, sizeof(ip));

    jw_t w;
    jw_init(&w, s_status, sizeof(s_status));
    jw_obj(&w);
    jw_kbool(&w, "online", true);
    jw_kstr(&w, "name", c->name);
    jw_kstr(&w, "fw", esp_app_get_description()->version);
    jw_kstr(&w, "chip", CONFIG_IDF_TARGET);
    jw_kint(&w, "role", c->role);
    jw_key(&w, "pos");
    jw_arr(&w);
    for (int i = 0; i < 3; i++) {
        jw_fixed(&w, c->pos_mm[i], 3);
    }
    jw_arr_end(&w);
    jw_kint(&w, "tx1m", c->beacon_tx_1m_dbm);
    jw_kstr(&w, "ip", ip);
    jw_kint(&w, "rssi", net_rssi());
    jw_kint(&w, "up", esp_timer_get_time() / 1000000);
    jw_kint(&w, "heap", esp_get_free_heap_size());
    jw_kint(&w, "heap_min", esp_get_minimum_free_heap_size());
    jw_kint(&w, "adv", g_stats.adv_per_s);
    jw_kint(&w, "dev", g_stats.tracked);
    jw_obj_end(&w);
    return w.err ? -1 : (int)w.len;
}

static void publish_status(esp_mqtt_client_handle_t client)
{
    xSemaphoreTake(s_status_lock, portMAX_DELAY);
    int len = build_status();
    if (len > 0) {
        /* QoS 0: esp-mqtt only allocates (outbox) for QoS > 0. Retained, and
         * republished periodically, so a lost message is harmless. */
        esp_mqtt_client_publish(client, s_topic_status, s_status, len, 0, 1);
    }
    xSemaphoreGive(s_status_lock);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_mqtt_event_handle_t ev = data;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "connected");
        s_connected = true;
        net_update_beacon();
        publish_status(ev->client);
        break;
    case MQTT_EVENT_DISCONNECTED:
        if (s_connected) {
            ESP_LOGW(TAG, "disconnected");
        }
        s_connected = false;
        net_update_beacon();
        break;
    case MQTT_EVENT_ERROR:
        if (ev->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
            ESP_LOGW(TAG, "connection refused (%d)", ev->error_handle->connect_return_code);
        }
        break;
    default:
        break;
    }
}

void reporter_init(void)
{
    s_status_lock = xSemaphoreCreateMutexStatic(&s_status_lock_buf);

    const node_config_t *c = node_config();
    if (!c->mqtt_uri[0]) {
        ESP_LOGI(TAG, "no broker configured");
        return;
    }
    const char *sys = c->system_id[0] ? c->system_id : "unadopted";
    snprintf(s_topic_status, sizeof(s_topic_status), "%s/%s/node/%s/status",
             c->mqtt_prefix, sys, node_id());
    snprintf(s_topic_report, sizeof(s_topic_report), "%s/%s/node/%s/report",
             c->mqtt_prefix, sys, node_id());

    esp_mqtt_client_config_t mc = {
        .broker.address.uri = c->mqtt_uri,
        .credentials.username = c->mqtt_user[0] ? c->mqtt_user : NULL,
        .credentials.authentication.password = c->mqtt_pass[0] ? c->mqtt_pass : NULL,
        .credentials.client_id = node_id(),
        .session.last_will = {
            .topic = s_topic_status,
            .msg = LWT,
            .qos = 1,
            .retain = 1,
        },
        .session.keepalive = 15,
        .network.reconnect_timeout_ms = 5000,
        .buffer.size = 512,      /* inbound: we subscribe to nothing */
        .buffer.out_size = 1024, /* larger publishes are streamed through it */
    };
    /* One-time allocations inside esp-mqtt happen here, at boot. */
    s_client = esp_mqtt_client_init(&mc);
    if (!s_client) {
        ESP_LOGE(TAG, "client init failed (uri \"%s\")", c->mqtt_uri);
        return;
    }
    esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_mqtt_client_start(s_client);
}

bool reporter_connected(void)
{
    return s_connected;
}

bool reporter_publish_report(const char *json, size_t len)
{
    if (!s_client || !s_connected) {
        return false;
    }
    return esp_mqtt_client_publish(s_client, s_topic_report, json, (int)len, 0, 0) >= 0;
}

void reporter_publish_status(void)
{
    if (s_client && s_connected) {
        publish_status(s_client);
    }
}
