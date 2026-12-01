#include "node_config.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "bletrack_proto.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "jcl_no_heap.h"

static const char *TAG = "config";

#define NVS_NS  "bletrack"
#define NVS_KEY "cfg"

static node_config_t s_cfg;
static SemaphoreHandle_t s_lock;
static StaticSemaphore_t s_lock_buf;
static nvs_handle_t s_nvs; /* opened once: nvs_open allocates */
static char s_node_id[13];

static void set_defaults(node_config_t *c)
{
    memset(c, 0, sizeof(*c));
    c->version = NODE_CONFIG_VERSION;
    snprintf(c->name, sizeof(c->name), "bletrack-%s", s_node_id + 8);
    c->role = BLETRACK_ROLE_SCANNER;
    c->led_enabled = true;
    strcpy(c->mqtt_prefix, BLETRACK_MQTT_DEFAULT_PREFIX);
    strcpy(c->ntp_server, "pool.ntp.org");
    c->wifi_tx_dbm = CONFIG_BLETRACK_WIFI_TX_DBM;

    c->scan_interval_ms = 100;
    c->scan_window_ms = 100;
    c->scan_active = false;
    c->scan_rssi_min = -100;
    c->report_period_ms = 1000;

    c->beacon_interval_ms = 100;  /* more node-to-node samples (calibration) */
    c->beacon_tx_dbm = 20;      /* max on S3 and C6; range matters more than power here */
    c->beacon_tx_1m_dbm = -39;  /* typical at +20 dBm; refined by calibration */

    c->display_brightness = 60;
    c->display_timeout_s = 60;  /* AMOLED: don't burn in the status screen */
    c->display_flip = false;
    c->osc_port = 0;
}

/* Last field of each older layout: blobs are migrated by copying that prefix. */
#define V4_END (offsetof(node_config_t, beacon_tx_1m_dbm) + sizeof(int8_t))

esp_err_t node_config_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_BT));
    snprintf(s_node_id, sizeof(s_node_id), "%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    set_defaults(&s_cfg);

    ESP_ERROR_CHECK(nvs_open(NVS_NS, NVS_READWRITE, &s_nvs));

    static union { /* static: keeps ~600 B off the main stack */
        node_config_t cfg;
        uint8_t raw[sizeof(node_config_t) + 64];
    } stored;
    size_t len = sizeof(stored);
    err = nvs_get_blob(s_nvs, NVS_KEY, &stored, &len);

    if (err == ESP_OK && len == sizeof(node_config_t) && stored.cfg.version == NODE_CONFIG_VERSION) {
        s_cfg = stored.cfg;
        ESP_LOGI(TAG, "loaded config, name=%s adopted=%d", s_cfg.name, s_cfg.adopted);
    } else if (err == ESP_OK && stored.cfg.version == 4 && len >= V4_END) {
        memcpy(&s_cfg, &stored, V4_END); /* new fields keep their defaults */
        s_cfg.version = NODE_CONFIG_VERSION;
        nvs_set_blob(s_nvs, NVS_KEY, &s_cfg, sizeof(s_cfg));
        nvs_commit(s_nvs);
        ESP_LOGI(TAG, "migrated config v4 -> v%d, name=%s", NODE_CONFIG_VERSION, s_cfg.name);
    } else {
        ESP_LOGW(TAG, "stored config missing or incompatible, using defaults");
    }
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
    return ESP_OK;
}

const node_config_t *node_config(void)
{
    return &s_cfg;
}

esp_err_t node_config_save(const node_config_t *cfg)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    static node_config_t c; /* under s_lock */
    c = *cfg;
    c.version = NODE_CONFIG_VERSION;
    esp_err_t err = nvs_set_blob(s_nvs, NVS_KEY, &c, sizeof(c));
    if (err == ESP_OK) {
        err = nvs_commit(s_nvs);
    }
    if (err == ESP_OK) {
        s_cfg = c;
    }
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t node_config_factory_reset(void)
{
    esp_err_t err = nvs_erase_all(s_nvs);
    if (err == ESP_OK) {
        err = nvs_commit(s_nvs);
    }
    set_defaults(&s_cfg);
    return err;
}

#define NVS_KEY_NETGOOD "netgood"

void node_config_net_get(node_net_t *n)
{
    memset(n, 0, sizeof(*n));
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(n->ssid, s_cfg.wifi_ssid, sizeof(n->ssid));
    memcpy(n->pass, s_cfg.wifi_pass, sizeof(n->pass));
    memcpy(n->mqtt_uri, s_cfg.mqtt_uri, sizeof(n->mqtt_uri));
    memcpy(n->mqtt_user, s_cfg.mqtt_user, sizeof(n->mqtt_user));
    memcpy(n->mqtt_pass, s_cfg.mqtt_pass, sizeof(n->mqtt_pass));
    memcpy(n->mqtt_prefix, s_cfg.mqtt_prefix, sizeof(n->mqtt_prefix));
    memcpy(n->ntp, s_cfg.ntp_server, sizeof(n->ntp));
    xSemaphoreGive(s_lock);
}

bool node_config_net_good(node_net_t *out)
{
    size_t len = sizeof(*out);
    return nvs_get_blob(s_nvs, NVS_KEY_NETGOOD, out, &len) == ESP_OK && len == sizeof(*out);
}

void node_config_net_set_good(const node_net_t *n)
{
    nvs_set_blob(s_nvs, NVS_KEY_NETGOOD, n, sizeof(*n));
    nvs_commit(s_nvs);
}

esp_err_t node_config_net_restore(const node_net_t *n)
{
    static node_config_t c; /* esp_timer task only */
    c = s_cfg;
    memcpy(c.wifi_ssid, n->ssid, sizeof(c.wifi_ssid));
    memcpy(c.wifi_pass, n->pass, sizeof(c.wifi_pass));
    memcpy(c.mqtt_uri, n->mqtt_uri, sizeof(c.mqtt_uri));
    memcpy(c.mqtt_user, n->mqtt_user, sizeof(c.mqtt_user));
    memcpy(c.mqtt_pass, n->mqtt_pass, sizeof(c.mqtt_pass));
    memcpy(c.mqtt_prefix, n->mqtt_prefix, sizeof(c.mqtt_prefix));
    memcpy(c.ntp_server, n->ntp, sizeof(c.ntp_server));
    return node_config_save(&c);
}

const char *node_id(void)
{
    return s_node_id;
}
