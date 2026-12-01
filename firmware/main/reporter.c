#include "reporter.h"

#include <stdio.h>
#include <string.h>

#include "config_svc.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "jcl_json.h"
#include "mqtt_client.h"
#include "net.h"
#include "node_config.h"
#include "ota.h"
#include "board.h"
#include "settings.h"
#include "stats.h"
#include "jcl_no_heap.h"

static const char *TAG = "mqtt";

#define STATUS_MAX 512
#define TOPIC_MAX  128

static esp_mqtt_client_handle_t s_client;
static volatile bool            s_connected;
static char                     s_topic_status[TOPIC_MAX];
static char                     s_topic_report[TOPIC_MAX];
static char                     s_topic_cmd[TOPIC_MAX];      /* in:  signed RPC requests */
static char                     s_topic_rsp[TOPIC_MAX];      /* out: RPC responses */
static char                     s_topic_ota[TOPIC_MAX];      /* out: update progress */
static char                     s_topic_ota_req[TOPIC_MAX];  /* out: chunk requests */
static char                     s_topic_ota_data[TOPIC_MAX]; /* in:  chunks */
static char                     s_topic_settings[TOPIC_MAX]; /* out: retained settings */
static volatile bool            s_settings_dirty = true;
static char                     s_settings_buf[1280];        /* report task only */

/* Status is built from two tasks (MQTT connect event, report task). */
static SemaphoreHandle_t        s_status_lock;
static StaticSemaphore_t        s_status_lock_buf;
static char                     s_status[STATUS_MAX];

/* Incoming command assembly (MQTT task only). */
static char                     s_cmd[BLETRACK_RPC_MAX_REQ + 1];
static enum { IN_NONE, IN_CMD, IN_OTA } s_in;

/* OTA progress / chunk requests (OTA task only). */
static char                     s_ota_buf[192];
static char                     s_req_buf[64];

static const char *LWT = "{\"online\":false}";

/* Builds into s_status; caller holds s_status_lock. Returns length or -1. */
static int build_status(void)
{
    const node_config_t *c = node_config();
    char ip[16];
    net_ip(ip, sizeof(ip));
    const esp_partition_t *run = esp_ota_get_running_partition();

    jw_t w;
    jw_init(&w, s_status, sizeof(s_status));
    jw_obj(&w);
    jw_kbool(&w, "online", true);
    jw_kstr(&w, "name", c->name);
    jw_kstr(&w, "fw", esp_app_get_description()->version);
    jw_kstr(&w, "chip", CONFIG_IDF_TARGET);
    jw_kstr(&w, "board", board_id());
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

static bool topic_is(const esp_mqtt_event_handle_t ev, const char *t)
{
    size_t n = strlen(t);
    return ev->topic_len == (int)n && memcmp(ev->topic, t, n) == 0;
}

static void on_data(esp_mqtt_event_handle_t ev)
{
    /* Large messages arrive in fragments; only the first carries the topic. */
    if (ev->current_data_offset == 0) {
        s_in = topic_is(ev, s_topic_cmd) ? IN_CMD : topic_is(ev, s_topic_ota_data) ? IN_OTA : IN_NONE;
    }
    size_t off = (size_t)ev->current_data_offset, len = (size_t)ev->data_len, total = (size_t)ev->total_data_len;
    if (s_in == IN_OTA) {
        ota_on_data(ev->data, len, off, total);
    } else if (s_in == IN_CMD) {
        if (total > sizeof(s_cmd) - 1 || off + len > total) {
            return;
        }
        memcpy(s_cmd + off, ev->data, len);
        if (off + len == total && !config_svc_submit_mqtt(s_cmd, total)) {
            ESP_LOGW(TAG, "command dropped (busy)");
        }
    }
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_mqtt_event_handle_t ev = data;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "connected");
        s_connected = true;
        esp_mqtt_client_subscribe(ev->client, s_topic_cmd, 0);
        esp_mqtt_client_subscribe(ev->client, s_topic_ota_data, 0);
        net_update_beacon();
        publish_status(ev->client);
        s_settings_dirty = true;
        ota_on_healthy(); /* a freshly updated image has proven itself */
        break;
    case MQTT_EVENT_DISCONNECTED:
        if (s_connected) {
            ESP_LOGW(TAG, "disconnected");
        }
        s_connected = false;
        net_update_beacon();
        break;
    case MQTT_EVENT_DATA:
        on_data(ev);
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

static void on_settings(const uint32_t *changed, set_src_t src, void *ctx)
{
    s_settings_dirty = true;
}

void reporter_tick(void)
{
    if (!s_client || !s_connected || !s_settings_dirty) {
        return;
    }
    s_settings_dirty = false;
    jw_t w;
    jw_init(&w, s_settings_buf, sizeof(s_settings_buf));
    jw_obj(&w);
    settings_to_json(&w);
    jw_obj_end(&w);
    if (!w.err) {
        esp_mqtt_client_publish(s_client, s_topic_settings, s_settings_buf, (int)w.len, 0, 1);
    }
}

void reporter_init(void)
{
    settings_subscribe(on_settings, NULL);
    s_status_lock = xSemaphoreCreateMutexStatic(&s_status_lock_buf);

    const node_config_t *c = node_config();
    if (!c->mqtt_uri[0]) {
        ESP_LOGI(TAG, "no broker configured");
        return;
    }
    const char *sys = c->system_id[0] ? c->system_id : "unadopted";
#define TOPIC(buf, leaf) snprintf(buf, sizeof(buf), "%s/%s/node/%s/" leaf, c->mqtt_prefix, sys, node_id())
    TOPIC(s_topic_status, "status");
    TOPIC(s_topic_report, "report");
    TOPIC(s_topic_cmd, "cmd");
    TOPIC(s_topic_rsp, "rsp");
    TOPIC(s_topic_ota, "ota");
    TOPIC(s_topic_ota_req, "ota/req");
    TOPIC(s_topic_ota_data, "ota/data");
    TOPIC(s_topic_settings, "settings");
#undef TOPIC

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
        .buffer.size = 4 + OTA_CHUNK + 256, /* inbound: commands and OTA chunks in one piece */
        .buffer.out_size = 1024,            /* larger publishes are streamed through it */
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

void reporter_publish_rsp(const char *json, size_t len)
{
    if (s_client && s_connected) {
        esp_mqtt_client_publish(s_client, s_topic_rsp, json, (int)len, 0, 0);
    }
}

void reporter_publish_ota(const char *state, int pct, const char *msg)
{
    if (!s_client || !s_connected) {
        return;
    }
    jw_t w;
    jw_init(&w, s_ota_buf, sizeof(s_ota_buf));
    jw_obj(&w);
    jw_kstr(&w, "state", state);
    if (pct >= 0) jw_kint(&w, "pct", pct);
    if (msg) jw_kstr(&w, "msg", msg);
    jw_obj_end(&w);
    if (!w.err) {
        esp_mqtt_client_publish(s_client, s_topic_ota, s_ota_buf, (int)w.len, 0, 0);
    }
}

void reporter_publish_ota_req(size_t off, size_t len)
{
    if (!s_client || !s_connected) {
        return;
    }
    jw_t w;
    jw_init(&w, s_req_buf, sizeof(s_req_buf));
    jw_obj(&w);
    jw_kint(&w, "off", (int64_t)off);
    jw_kint(&w, "len", (int64_t)len);
    jw_obj_end(&w);
    esp_mqtt_client_publish(s_client, s_topic_ota_req, s_req_buf, (int)w.len, 0, 0);
}
