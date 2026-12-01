#include "node_config.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "bletrack_proto.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "jcl_esp_base.h"
#include "sdkconfig.h"
#include "jcl_no_heap.h"

static const char *TAG = "config";

#define NVS_NS  "bletrack"
#define NVS_KEY "cfg"

static node_config_t     s_cfg;
static SemaphoreHandle_t s_lock;
static StaticSemaphore_t s_lock_buf;
static nvs_handle_t      s_nvs; /* opened once: nvs_open allocates */

static void              set_defaults(node_config_t *c) {
    memset(c, 0, sizeof(*c));
    c->version = NODE_CONFIG_VERSION;
    snprintf(c->name, sizeof(c->name), "bletrack-%s", jcl_device_id() + 8);
    c->role  = BLETRACK_ROLE_SCANNER;
    c->flags = NODE_F_LED;
    strcpy(c->mqtt_prefix, BLETRACK_MQTT_DEFAULT_PREFIX);
    strcpy(c->ntp_server, "pool.ntp.org");
    c->wifi_tx_dbm        = CONFIG_JCL_WIFI_TX_DBM;

    c->scan_interval_ms   = 100;
    c->scan_window_ms     = 100;
    c->scan_rssi_min      = -100;
    c->report_period_ms   = 1000;

    c->beacon_interval_ms = 100; /* more node-to-node samples (calibration) */
    c->beacon_tx_dbm      = 20;  /* max on S3 and C6; range matters more than power here */
    c->beacon_tx_1m_dbm   = -39; /* typical at +20 dBm; refined by calibration */

    c->display_brightness = 60;
    c->display_timeout_s  = 60; /* AMOLED: don't burn in the status screen */
    c->osc_port           = 0;
}

/* ---- older layouts ---------------------------------------------------- */

/* v5 (v4 is its prefix, up to beacon_tx_1m_dbm). */
typedef struct {
    uint32_t version;

    char     name[NODE_NAME_MAX];
    int32_t  pos_mm[3]; /* x/y/z in the floorplan frame, millimeters */
    uint8_t  role;      /* enum bletrack_role */
    bool     led_enabled;

    /* adoption */
    bool     adopted;
    char     system_id[NODE_SYSID_MAX];
    uint8_t  key[NODE_KEY_LEN];

    /* network */
    char     wifi_ssid[NODE_SSID_MAX];
    char     wifi_pass[NODE_PASS_MAX];
    int8_t   wifi_tx_dbm; /* max Wi-Fi TX power, 2..20 */
    char     mqtt_uri[NODE_URI_MAX];
    char     mqtt_user[NODE_CRED_MAX];
    char     mqtt_pass[NODE_CRED_MAX];
    char     mqtt_prefix[NODE_PREFIX_MAX];
    char     ntp_server[NODE_HOST_MAX];

    /* scanning */
    uint16_t scan_interval_ms;
    uint16_t scan_window_ms;
    bool     scan_active;
    int8_t   scan_rssi_min;
    uint16_t report_period_ms;

    /* beacon */
    uint16_t beacon_interval_ms;
    int8_t   beacon_tx_dbm;
    int8_t   beacon_tx_1m_dbm;

    /* v5: local UI and connectors */
    uint8_t  display_brightness; /* % */
    uint16_t display_timeout_s;  /* 0 = always on */
    bool     display_flip;       /* rotate 180 degrees */
    uint16_t osc_port;           /* 0 = OSC off */
    bool     net_custom;         /* own Wi-Fi / MQTT: the app doesn't sync the system's */
} node_config_v5_t;

#define V4_END (offsetof(node_config_v5_t, beacon_tx_1m_dbm) + sizeof(int8_t))

static inline uint8_t flag_if(bool on, uint8_t f) { return on ? f : 0; }

/* v5 layout filled from v6 defaults (fields a v4 blob doesn't have). */
static void           from_v6_defaults(node_config_v5_t *o, const node_config_t *d) {
    memset(o, 0, sizeof(*o));
    o->display_brightness = d->display_brightness;
    o->display_timeout_s  = d->display_timeout_s;
    o->display_flip       = d->flags & NODE_F_FLIP;
    o->osc_port           = d->osc_port;
    o->net_custom         = d->flags & NODE_F_NET_CUSTOM;
}

/* v5 -> v6: same fields, bools packed into flags, reordered. */
static void from_v5(node_config_t *c, const node_config_v5_t *o) {
    c->version = NODE_CONFIG_VERSION;
    memcpy(c->pos_mm, o->pos_mm, sizeof(c->pos_mm));
    c->scan_interval_ms   = o->scan_interval_ms;
    c->scan_window_ms     = o->scan_window_ms;
    c->report_period_ms   = o->report_period_ms;
    c->beacon_interval_ms = o->beacon_interval_ms;
    c->display_timeout_s  = o->display_timeout_s;
    c->osc_port           = o->osc_port;
    c->flags              = flag_if(o->adopted, NODE_F_ADOPTED) | flag_if(o->led_enabled, NODE_F_LED) |
               flag_if(o->scan_active, NODE_F_SCAN_ACTIVE) | flag_if(o->display_flip, NODE_F_FLIP) |
               flag_if(o->net_custom, NODE_F_NET_CUSTOM);
    c->role               = o->role;
    c->wifi_tx_dbm        = o->wifi_tx_dbm;
    c->scan_rssi_min      = o->scan_rssi_min;
    c->beacon_tx_dbm      = o->beacon_tx_dbm;
    c->beacon_tx_1m_dbm   = o->beacon_tx_1m_dbm;
    c->display_brightness = o->display_brightness;
    memcpy(c->name, o->name, sizeof(c->name));
    memcpy(c->system_id, o->system_id, sizeof(c->system_id));
    memcpy(c->key, o->key, sizeof(c->key));
    memcpy(c->wifi_ssid, o->wifi_ssid, sizeof(c->wifi_ssid));
    memcpy(c->wifi_pass, o->wifi_pass, sizeof(c->wifi_pass));
    memcpy(c->mqtt_uri, o->mqtt_uri, sizeof(c->mqtt_uri));
    memcpy(c->mqtt_user, o->mqtt_user, sizeof(c->mqtt_user));
    memcpy(c->mqtt_pass, o->mqtt_pass, sizeof(c->mqtt_pass));
    memcpy(c->mqtt_prefix, o->mqtt_prefix, sizeof(c->mqtt_prefix));
    memcpy(c->ntp_server, o->ntp_server, sizeof(c->ntp_server));
}

esp_err_t node_config_init(void) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    set_defaults(&s_cfg);

    ESP_ERROR_CHECK(nvs_open(NVS_NS, NVS_READWRITE, &s_nvs));

    static union { /* static: keeps ~600 B off the main stack */
        node_config_t    cfg;
        node_config_v5_t v5;
        uint32_t         version;
        uint8_t          raw[sizeof(node_config_v5_t) + 64];
    } stored;
    size_t len = sizeof(stored);
    err        = nvs_get_blob(s_nvs, NVS_KEY, &stored, &len);

    if (err == ESP_OK && len == sizeof(node_config_t) && stored.version == NODE_CONFIG_VERSION) {
        s_cfg = stored.cfg;
        ESP_LOGI(TAG, "loaded config, name=%s adopted=%d", s_cfg.name, (s_cfg.flags & NODE_F_ADOPTED) != 0);
    } else if (err == ESP_OK && (stored.version == 5 || stored.version == 4) && len >= V4_END) {
        static node_config_v5_t old; /* v5 defaults, then what was stored */
        unsigned                was = stored.version;
        from_v6_defaults(&old, &s_cfg);
        memcpy(&old, &stored, was == 5 && len == sizeof(old) ? sizeof(old) : V4_END);
        from_v5(&s_cfg, &old);
        nvs_set_blob(s_nvs, NVS_KEY, &s_cfg, sizeof(s_cfg));
        nvs_commit(s_nvs);
        ESP_LOGI(TAG, "migrated config v%u -> v%d, name=%s", was, NODE_CONFIG_VERSION, s_cfg.name);
    } else {
        ESP_LOGW(TAG, "stored config missing or incompatible, using defaults");
    }
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
    return ESP_OK;
}

const node_config_t *node_config(void) { return &s_cfg; }

esp_err_t            node_config_save(const node_config_t *cfg) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    static node_config_t c; /* under s_lock */
    c             = *cfg;
    c.version     = NODE_CONFIG_VERSION;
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

esp_err_t node_config_factory_reset(void) {
    esp_err_t err = nvs_erase_all(s_nvs);
    if (err == ESP_OK) {
        err = nvs_commit(s_nvs);
    }
    set_defaults(&s_cfg);
    return err;
}

#define NVS_KEY_NETGOOD "netgood"

void node_config_net_get(node_net_t *n) {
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

bool node_config_net_good(node_net_t *out) {
    size_t len = sizeof(*out);
    return nvs_get_blob(s_nvs, NVS_KEY_NETGOOD, out, &len) == ESP_OK && len == sizeof(*out);
}

void node_config_net_set_good(const node_net_t *n) {
    nvs_set_blob(s_nvs, NVS_KEY_NETGOOD, n, sizeof(*n));
    nvs_commit(s_nvs);
}

esp_err_t node_config_net_restore(const node_net_t *n) {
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

const char *node_id(void) { return jcl_device_id(); }
