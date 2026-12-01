#include "reporter.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mqtt_client.h"
#include "net.h"
#include "node_config.h"
#include "stats.h"

static const char *TAG = "mqtt";

static esp_mqtt_client_handle_t s_client;
static SemaphoreHandle_t s_lock;
static volatile bool s_connected;
static char s_topic_status[128];
static char s_topic_report[128];

static const char *LWT = "{\"online\":false}";

static void build_topics(void)
{
    const node_config_t *c = node_config();
    const char *sys = c->system_id[0] ? c->system_id : "unadopted";
    snprintf(s_topic_status, sizeof(s_topic_status), "%s/%s/node/%s/status",
             c->mqtt_prefix, sys, node_id());
    snprintf(s_topic_report, sizeof(s_topic_report), "%s/%s/node/%s/report",
             c->mqtt_prefix, sys, node_id());
}

static char *build_status(void);

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_mqtt_event_handle_t ev = data;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "connected");
        s_connected = true;
        net_update_beacon();
        {
            /* Runs in the MQTT task: must not take s_lock (apply_config holds
             * it while stopping this task). */
            char *st = build_status();
            if (st) {
                esp_mqtt_client_publish(ev->client, s_topic_status, st, 0, 1, 1);
                cJSON_free(st);
            }
        }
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

static void stop_client(void)
{
    if (s_client) {
        esp_mqtt_client_stop(s_client);
        esp_mqtt_client_destroy(s_client);
        s_client = NULL;
    }
    s_connected = false;
}

static void start_client(void)
{
    const node_config_t *c = node_config();
    if (!c->mqtt_uri[0]) {
        return;
    }
    build_topics();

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
        .buffer.size = 1024,
        .buffer.out_size = 4096,
    };
    s_client = esp_mqtt_client_init(&mc);
    if (!s_client) {
        ESP_LOGE(TAG, "client init failed (uri \"%s\")", c->mqtt_uri);
        return;
    }
    esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_mqtt_client_start(s_client);
}

void reporter_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    start_client();
    xSemaphoreGive(s_lock);
}

void reporter_apply_config(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    stop_client();
    net_update_beacon();
    start_client();
    xSemaphoreGive(s_lock);
}

bool reporter_connected(void)
{
    return s_connected;
}

bool reporter_publish_report(const char *json, size_t len)
{
    bool ok = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_client && s_connected) {
        ok = esp_mqtt_client_publish(s_client, s_topic_report, json, len, 0, 0) >= 0;
    }
    xSemaphoreGive(s_lock);
    return ok;
}

static char *build_status(void)
{
    const node_config_t *c = node_config();
    char ip[16];
    net_ip(ip, sizeof(ip));

    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "online", true);
    cJSON_AddStringToObject(o, "name", c->name);
    cJSON_AddStringToObject(o, "fw", esp_app_get_description()->version);
    cJSON_AddStringToObject(o, "chip", CONFIG_IDF_TARGET);
    cJSON_AddNumberToObject(o, "role", c->role);
    cJSON *pos = cJSON_AddArrayToObject(o, "pos");
    for (int i = 0; i < 3; i++) {
        cJSON_AddItemToArray(pos, cJSON_CreateNumber(c->pos[i]));
    }
    cJSON_AddNumberToObject(o, "tx1m", c->beacon_tx_1m_dbm);
    cJSON_AddStringToObject(o, "ip", ip);
    cJSON_AddNumberToObject(o, "rssi", net_rssi());
    cJSON_AddNumberToObject(o, "up", (double)(esp_timer_get_time() / 1000000));
    cJSON_AddNumberToObject(o, "heap", esp_get_free_heap_size());
    cJSON_AddNumberToObject(o, "adv", g_stats.adv_per_s);
    cJSON_AddNumberToObject(o, "dev", g_stats.tracked);
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}

void reporter_publish_status(void)
{
    char *s = build_status();
    if (!s) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_client && s_connected) {
        esp_mqtt_client_publish(s_client, s_topic_status, s, 0, 1, 1);
    }
    xSemaphoreGive(s_lock);
    cJSON_free(s);
}
