#include "node_config.h"

#include <stdio.h>
#include <string.h>

#include "bletrack_proto.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "config";

#define NVS_NS  "bletrack"
#define NVS_KEY "cfg"

static node_config_t s_cfg;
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

    c->scan_interval_ms = 100;
    c->scan_window_ms = 100;
    c->scan_active = false;
    c->scan_rssi_min = -100;
    c->report_period_ms = 1000;

    c->beacon_interval_ms = 200;
    c->beacon_tx_dbm = 0;
    c->beacon_tx_1m_dbm = -59;
}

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

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        ESP_LOGI(TAG, "no stored config, using defaults");
        return ESP_OK;
    }

    node_config_t stored;
    size_t len = sizeof(stored);
    err = nvs_get_blob(h, NVS_KEY, &stored, &len);
    nvs_close(h);

    if (err == ESP_OK && len == sizeof(stored) && stored.version == NODE_CONFIG_VERSION) {
        s_cfg = stored;
        ESP_LOGI(TAG, "loaded config, name=%s adopted=%d", s_cfg.name, s_cfg.adopted);
    } else {
        /* TODO: migrate older versions instead of dropping them. */
        ESP_LOGW(TAG, "stored config missing or incompatible, using defaults");
    }
    return ESP_OK;
}

const node_config_t *node_config(void)
{
    return &s_cfg;
}

esp_err_t node_config_save(const node_config_t *cfg)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_blob(h, NVS_KEY, cfg, sizeof(*cfg));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err == ESP_OK) {
        s_cfg = *cfg;
        s_cfg.version = NODE_CONFIG_VERSION;
    }
    return err;
}

esp_err_t node_config_factory_reset(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        nvs_erase_all(h);
        err = nvs_commit(h);
        nvs_close(h);
    }
    set_defaults(&s_cfg);
    return err;
}

const char *node_id(void)
{
    return s_node_id;
}
