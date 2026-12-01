/*
 * The node's settings: one table (jcl-settings) over node_config_t, plus the
 * hooks that make them take effect. Every connector (BLE / MQTT RPC, OSC,
 * screen and buttons) goes through this.
 */
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "jcl_ble.h"
#include "jcl_board.h"
#include "jcl_json.h"
#include "jcl_mqtt_session.h"
#include "jcl_settings.h"
#include "node_config.h"
#include "jcl_no_heap.h"

_Static_assert(sizeof(node_config_t) <= JCL_SETTINGS_STORE_MAX, "raise CONFIG_JCL_SETTINGS_STORE_MAX");
_Static_assert(sizeof(node_config_t) == 560, "node_config_t changed size: update CONFIG_JCL_SETTINGS_STORE_MAX");

static const char *const   k_roles[]     = {"Scanner + beacon", "Beacon only"};

static const int32_t       p_scan_ms[]   = {30, 50, 100, 200, 500, 1000};
static const int32_t       p_rssi[]      = {-100, -95, -90, -85, -80, -75, -70};
static const int32_t       p_report[]    = {250, 500, 1000, 2000, 5000};
static const int32_t       p_beacon_ms[] = {20, 50, 100, 200, 500, 1000};
static const int32_t       p_tx[]        = {-12, -6, 0, 3, 6, 9, 12, 15, 18, 20};
static const int32_t       p_wifi_tx[]   = {2, 5, 8, 11, 14, 17, 20};
static const int32_t       p_bright[]    = {5, 10, 25, 40, 60, 80, 100};
static const int32_t       p_timeout[]   = {0, 15, 30, 60, 120, 300, 900};
static const int32_t       p_osc[]       = {0, 8000, 9000, 9001};

static const jcl_setting_t k_settings[]  = {
    {.key   = "name",
     .label = "Name",
     .group = "Node",
     .type  = JCL_SET_STR,
     .flags = JCL_SETF_NO_LOCAL,
     .apply = SETA_BLE | SETA_STATUS,
     JCL_SET_STRF(node_config_t, name)},
    {.key   = "role",
     .label = "Role",
     .group = "Node",
     .type  = JCL_SET_ENUM,
     .names = k_roles,
     .min   = 0,
     .max   = 1,
     .step  = 1,
     .apply = SETA_BLE | SETA_STATUS,
     JCL_SET_FIELD(node_config_t, role)},
    {.key      = "pos.x",
     .label    = "Position X",
     .group    = "Node",
     .unit     = "m",
     .type     = JCL_SET_INT,
     .decimals = 3,
     .min      = -1000000,
     .max      = 1000000,
     .step     = 100,
     .flags    = JCL_SETF_NO_LOCAL | JCL_SETF_NO_JSON,
     .apply    = SETA_STATUS,
     JCL_SET_FIELD(node_config_t, pos_mm[0])},
    {.key      = "pos.y",
     .label    = "Position Y",
     .group    = "Node",
     .unit     = "m",
     .type     = JCL_SET_INT,
     .decimals = 3,
     .min      = -1000000,
     .max      = 1000000,
     .step     = 100,
     .flags    = JCL_SETF_NO_LOCAL | JCL_SETF_NO_JSON,
     .apply    = SETA_STATUS,
     JCL_SET_FIELD(node_config_t, pos_mm[1])},
    {.key      = "pos.z",
     .label    = "Position Z",
     .group    = "Node",
     .unit     = "m",
     .type     = JCL_SET_INT,
     .decimals = 3,
     .min      = -1000000,
     .max      = 1000000,
     .step     = 100,
     .flags    = JCL_SETF_NO_LOCAL | JCL_SETF_NO_JSON,
     .apply    = SETA_STATUS,
     JCL_SET_FIELD(node_config_t, pos_mm[2])},

    {.key   = "net.custom",
     .label = "Own network (not synced)",
     .group = "Network",
     .type  = JCL_SET_BOOL,
     .min   = 0,
     .max   = 1,
     JCL_SET_FLAG(node_config_t, flags, NODE_F_NET_CUSTOM)},
    {.key   = "wifi.ssid",
     .label = "Wi-Fi network",
     .group = "Network",
     .type  = JCL_SET_STR,
     .flags = JCL_SETF_NO_LOCAL,
     .apply = JCL_SETA_REBOOT,
     JCL_SET_STRF(node_config_t, wifi_ssid)},
    {.key   = "wifi.pass",
     .label = "Wi-Fi password",
     .group = "Network",
     .type  = JCL_SET_STR,
     .flags = JCL_SETF_NO_LOCAL | JCL_SETF_SECRET,
     .apply = JCL_SETA_REBOOT,
     JCL_SET_STRF(node_config_t, wifi_pass)},
    {.key   = "wifi.tx_dbm",
     .label = "Wi-Fi TX power",
     .group = "Network",
     .unit  = "dBm",
     .type  = JCL_SET_INT,
     .min   = 2,
     .max   = 20,
     .step  = 1,
     .apply = JCL_SETA_REBOOT,
     JCL_SET_FIELD(node_config_t, wifi_tx_dbm),
     JCL_SET_PRESETS(p_wifi_tx)},
    {.key   = "ntp.server",
     .label = "Time server",
     .group = "Network",
     .type  = JCL_SET_STR,
     .flags = JCL_SETF_NO_LOCAL,
     .apply = JCL_SETA_REBOOT,
     JCL_SET_STRF(node_config_t, ntp_server)},

    {.key   = "mqtt.uri",
     .label = "Broker",
     .group = "MQTT",
     .type  = JCL_SET_STR,
     .flags = JCL_SETF_NO_LOCAL,
     .apply = JCL_SETA_REBOOT,
     JCL_SET_STRF(node_config_t, mqtt_uri)},
    {.key   = "mqtt.user",
     .label = "User",
     .group = "MQTT",
     .type  = JCL_SET_STR,
     .flags = JCL_SETF_NO_LOCAL,
     .apply = JCL_SETA_REBOOT,
     JCL_SET_STRF(node_config_t, mqtt_user)},
    {.key   = "mqtt.pass",
     .label = "Password",
     .group = "MQTT",
     .type  = JCL_SET_STR,
     .flags = JCL_SETF_NO_LOCAL | JCL_SETF_SECRET,
     .apply = JCL_SETA_REBOOT,
     JCL_SET_STRF(node_config_t, mqtt_pass)},
    {.key   = "mqtt.prefix",
     .label = "Topic prefix",
     .group = "MQTT",
     .type  = JCL_SET_STR,
     .flags = JCL_SETF_NO_LOCAL,
     .apply = JCL_SETA_REBOOT,
     JCL_SET_STRF(node_config_t, mqtt_prefix)},

    {.key   = "scan.active",
     .label = "Active scan",
     .group = "Scanning",
     .type  = JCL_SET_BOOL,
     .min   = 0,
     .max   = 1,
     .flags = JCL_SETF_LAN,
     .apply = SETA_BLE,
     JCL_SET_FLAG(node_config_t, flags, NODE_F_SCAN_ACTIVE)},
    {.key   = "scan.interval_ms",
     .label = "Scan interval",
     .group = "Scanning",
     .unit  = "ms",
     .type  = JCL_SET_INT,
     .min   = 10,
     .max   = 10240,
     .step  = 10,
     .flags = JCL_SETF_LAN,
     .apply = SETA_BLE,
     JCL_SET_FIELD(node_config_t, scan_interval_ms),
     JCL_SET_PRESETS(p_scan_ms)},
    {.key   = "scan.window_ms",
     .label = "Scan window",
     .group = "Scanning",
     .unit  = "ms",
     .type  = JCL_SET_INT,
     .min   = 10,
     .max   = 10240,
     .step  = 10,
     .flags = JCL_SETF_LAN,
     .apply = SETA_BLE,
     JCL_SET_FIELD(node_config_t, scan_window_ms),
     JCL_SET_PRESETS(p_scan_ms)},
    {.key   = "scan.rssi_min",
     .label = "Ignore weaker than",
     .group = "Scanning",
     .unit  = "dBm",
     .type  = JCL_SET_INT,
     .min   = -127,
     .max   = 0,
     .step  = 1,
     .flags = JCL_SETF_LAN,
     JCL_SET_FIELD(node_config_t, scan_rssi_min),
     JCL_SET_PRESETS(p_rssi)},
    {.key   = "report.period_ms",
     .label = "Report every",
     .group = "Scanning",
     .unit  = "ms",
     .type  = JCL_SET_INT,
     .min   = 200,
     .max   = 60000,
     .step  = 100,
     .flags = JCL_SETF_LAN,
     JCL_SET_FIELD(node_config_t, report_period_ms),
     JCL_SET_PRESETS(p_report)},

    {.key   = "beacon.interval_ms",
     .label = "Beacon interval",
     .group = "Beacon",
     .unit  = "ms",
     .type  = JCL_SET_INT,
     .min   = 20,
     .max   = 10240,
     .step  = 10,
     .flags = JCL_SETF_LAN,
     .apply = SETA_BLE,
     JCL_SET_FIELD(node_config_t, beacon_interval_ms),
     JCL_SET_PRESETS(p_beacon_ms)},
    {.key   = "beacon.tx_dbm",
     .label = "Beacon TX power",
     .group = "Beacon",
     .unit  = "dBm",
     .type  = JCL_SET_INT,
     .min   = -24,
     .max   = 20,
     .step  = 1,
     .flags = JCL_SETF_LAN,
     .apply = SETA_BLE | SETA_STATUS,
     JCL_SET_FIELD(node_config_t, beacon_tx_dbm),
     JCL_SET_PRESETS(p_tx)},
    {.key   = "beacon.tx_1m_dbm",
     .label = "RSSI at 1 m",
     .group = "Beacon",
     .unit  = "dBm",
     .type  = JCL_SET_INT,
     .min   = -100,
     .max   = 0,
     .step  = 1,
     .flags = JCL_SETF_LAN,
     .apply = SETA_BLE | SETA_STATUS,
     JCL_SET_FIELD(node_config_t, beacon_tx_1m_dbm)},

    {.key   = "led",
     .label = "Status LED",
     .group = "Display",
     .type  = JCL_SET_BOOL,
     .min   = 0,
     .max   = 1,
     .flags = JCL_SETF_LAN,
     JCL_SET_FLAG(node_config_t, flags, NODE_F_LED)},
    {.key   = "display.brightness",
     .label = "Brightness",
     .group = "Display",
     .unit  = "%",
     .type  = JCL_SET_INT,
     .min   = 1,
     .max   = 100,
     .step  = 5,
     .flags = JCL_SETF_LAN | JCL_SETF_DISPLAY,
     JCL_SET_FIELD(node_config_t, display_brightness),
     JCL_SET_PRESETS(p_bright)},
    {.key   = "display.timeout_s",
     .label = "Screen off after",
     .group = "Display",
     .unit  = "s",
     .type  = JCL_SET_INT,
     .min   = 0,
     .max   = 3600,
     .step  = 15,
     .flags = JCL_SETF_LAN | JCL_SETF_DISPLAY,
     JCL_SET_FIELD(node_config_t, display_timeout_s),
     JCL_SET_PRESETS(p_timeout),
     .zero_label = "Never"},
    {.key   = "display.flip",
     .label = "Upside down",
     .group = "Display",
     .type  = JCL_SET_BOOL,
     .min   = 0,
     .max   = 1,
     .flags = JCL_SETF_LAN | JCL_SETF_DISPLAY,
     JCL_SET_FLAG(node_config_t, flags, NODE_F_FLIP)},

    {.key   = "osc.port",
     .label = "OSC port (0 = off)",
     .group = "Connectors",
     .type  = JCL_SET_INT,
     .min   = 0,
     .max   = 65535,
     .step  = 1,
     .apply = JCL_SETA_REBOOT,
     JCL_SET_FIELD(node_config_t, osc_port),
     JCL_SET_PRESETS(p_osc),
     .zero_label = "Off"},
};

#define N_SETTINGS ((int)(sizeof(k_settings) / sizeof(k_settings[0])))
_Static_assert(N_SETTINGS <= JCL_SETTINGS_MAX, "raise JCL_SETTINGS_MAX");

static const void *current(void) { return node_config(); }

static bool        save(const void *store) { return node_config_save(store) == ESP_OK; }

static const char *validate(const void *store) {
    const node_config_t *c = store;
    if (!c->name[0]) return "name can't be empty";
    if (!c->mqtt_prefix[0]) return "mqtt.prefix can't be empty";
    if (c->scan_window_ms > c->scan_interval_ms) return "scan.window_ms must be <= scan.interval_ms";
    return NULL;
}

/* RSSI at 1 m follows the TX power unless it was set in the same transaction. */
static void derive(jcl_settings_txn_t *t, void *mergedp, const void *beforep) {
    node_config_t       *m    = mergedp;
    const node_config_t *b    = beforep;
    const jcl_setting_t *tx1m = jcl_settings_find("beacon.tx_1m_dbm");
    if (m->beacon_tx_dbm != b->beacon_tx_dbm && !jcl_settings_txn_given(t, tx1m)) {
        int32_t shifted     = m->beacon_tx_1m_dbm + (m->beacon_tx_dbm - b->beacon_tx_dbm);
        m->beacon_tx_1m_dbm = shifted > 0 ? 0 : shifted < -100 ? -100 : shifted;
        jcl_settings_mark(t, tx1m);
    }
}

static void apply(uint8_t a, jcl_set_src_t src) {
    if (a & SETA_BLE) {
        jcl_ble_apply();
    }
    if ((a & (SETA_BLE | SETA_STATUS)) && !(a & JCL_SETA_REBOOT)) {
        jcl_mqtt_session_publish_status();
    }
}

static bool available(const jcl_setting_t *s) {
    if ((s->flags & JCL_SETF_DISPLAY) && !(jcl_board_caps() & JCL_BOARD_CAP_SCREEN)) {
        return false;
    }
    if (strcmp(s->key, "led") == 0 && !(jcl_board_caps() & JCL_BOARD_CAP_LED)) {
        return false;
    }
    return true;
}

/* Position as one array, as the app and hub expect (also pos.x / pos.y / pos.z). */
static void json_extra(jw_t *w) {
    const node_config_t *c = node_config();
    jw_key(w, "pos");
    jw_arr(w);
    for (int i = 0; i < 3; i++) {
        jw_fixed(w, c->pos_mm[i], 3);
    }
    jw_arr_end(w);
}

static bool set_extra(jcl_settings_txn_t *t, const char *key, const jr_t *r, int v) {
    static const char *const axes[3] = {"pos.x", "pos.y", "pos.z"};
    if (strcmp(key, "pos") != 0) {
        return false;
    }
    if (!jr_is_arr(r, v) || r->t[v].size != 3) {
        t->error = "pos: [x, y, z] in meters";
        return true;
    }
    for (int i = 0, tt = v + 1; i < 3; i++, tt = jr_skip(r, tt)) {
        int32_t mm;
        if (!jr_fixed(r, tt, 3, &mm) || !jcl_settings_set_int(t, jcl_settings_find(axes[i]), mm)) {
            t->error = "pos: [x, y, z] in meters";
            return true;
        }
    }
    return true;
}

static const jcl_settings_cfg_t k_cfg = {
    .table      = k_settings,
    .count      = N_SETTINGS,
    .store_size = sizeof(node_config_t),
    .current    = current,
    .save       = save,
    .validate   = validate,
    .derive     = derive,
    .apply      = apply,
    .available  = available,
    .json_extra = json_extra,
    .set_extra  = set_extra,
};

void app_settings_init(void) {
    jcl_settings_init(&k_cfg);
    jcl_settings_register_rpc();
}
