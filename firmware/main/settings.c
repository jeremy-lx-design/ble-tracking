#include "settings.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "ble.h"
#include "board.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "jcl_json.h"
#include "reporter.h"
#include "jcl_no_heap.h"

static const char *TAG = "settings";

/* ---- registry ---------------------------------------------------- */

#define FLD(f) .offset = offsetof(node_config_t, f), .size = sizeof(((node_config_t *)0)->f), \
               .is_signed = ((__typeof__(((node_config_t *)0)->f))-1 < 0)
#define FLDS(f) .offset = offsetof(node_config_t, f), .size = sizeof(((node_config_t *)0)->f)
#define PRESETS(a) .presets = a, .n_presets = sizeof(a) / sizeof(a[0])

static const char *const k_roles[] = { "Scanner + beacon", "Beacon only" };

static const int32_t p_scan_ms[]   = { 30, 50, 100, 200, 500, 1000 };
static const int32_t p_rssi[]      = { -100, -95, -90, -85, -80, -75, -70 };
static const int32_t p_report[]    = { 250, 500, 1000, 2000, 5000 };
static const int32_t p_beacon_ms[] = { 20, 50, 100, 200, 500, 1000 };
static const int32_t p_tx[]        = { -12, -6, 0, 3, 6, 9, 12, 15, 18, 20 };
static const int32_t p_wifi_tx[]   = { 2, 5, 8, 11, 14, 17, 20 };
static const int32_t p_bright[]    = { 5, 10, 25, 40, 60, 80, 100 };
static const int32_t p_timeout[]   = { 0, 15, 30, 60, 120, 300, 900 };
static const int32_t p_osc[]       = { 0, 8000, 9000, 9001 };

static const setting_t k_settings[] = {
    { .key = "name", .label = "Name", .group = "Node", .type = SET_STR,
      .flags = SETF_NO_LOCAL, .apply = SETA_BLE | SETA_STATUS, FLDS(name) },
    { .key = "role", .label = "Role", .group = "Node", .type = SET_ENUM, .names = k_roles,
      .min = 0, .max = 1, .step = 1, .apply = SETA_BLE | SETA_STATUS, FLD(role) },
    { .key = "pos.x", .label = "Position X", .group = "Node", .unit = "m", .type = SET_INT,
      .decimals = 3, .min = -1000000, .max = 1000000, .step = 100, .flags = SETF_NO_LOCAL,
      .apply = SETA_STATUS, FLD(pos_mm[0]) },
    { .key = "pos.y", .label = "Position Y", .group = "Node", .unit = "m", .type = SET_INT,
      .decimals = 3, .min = -1000000, .max = 1000000, .step = 100, .flags = SETF_NO_LOCAL,
      .apply = SETA_STATUS, FLD(pos_mm[1]) },
    { .key = "pos.z", .label = "Position Z", .group = "Node", .unit = "m", .type = SET_INT,
      .decimals = 3, .min = -1000000, .max = 1000000, .step = 100, .flags = SETF_NO_LOCAL,
      .apply = SETA_STATUS, FLD(pos_mm[2]) },

    { .key = "net.custom", .label = "Own network (not synced)", .group = "Network", .type = SET_BOOL,
      .min = 0, .max = 1, FLD(net_custom) },
    { .key = "wifi.ssid", .label = "Wi-Fi network", .group = "Network", .type = SET_STR,
      .flags = SETF_NO_LOCAL, .apply = SETA_REBOOT, FLDS(wifi_ssid) },
    { .key = "wifi.pass", .label = "Wi-Fi password", .group = "Network", .type = SET_STR,
      .flags = SETF_NO_LOCAL | SETF_SECRET, .apply = SETA_REBOOT, FLDS(wifi_pass) },
    { .key = "wifi.tx_dbm", .label = "Wi-Fi TX power", .group = "Network", .unit = "dBm",
      .type = SET_INT, .min = 2, .max = 20, .step = 1, .apply = SETA_REBOOT, FLD(wifi_tx_dbm),
      PRESETS(p_wifi_tx) },
    { .key = "ntp.server", .label = "Time server", .group = "Network", .type = SET_STR,
      .flags = SETF_NO_LOCAL, .apply = SETA_REBOOT, FLDS(ntp_server) },

    { .key = "mqtt.uri", .label = "Broker", .group = "MQTT", .type = SET_STR,
      .flags = SETF_NO_LOCAL, .apply = SETA_REBOOT, FLDS(mqtt_uri) },
    { .key = "mqtt.user", .label = "User", .group = "MQTT", .type = SET_STR,
      .flags = SETF_NO_LOCAL, .apply = SETA_REBOOT, FLDS(mqtt_user) },
    { .key = "mqtt.pass", .label = "Password", .group = "MQTT", .type = SET_STR,
      .flags = SETF_NO_LOCAL | SETF_SECRET, .apply = SETA_REBOOT, FLDS(mqtt_pass) },
    { .key = "mqtt.prefix", .label = "Topic prefix", .group = "MQTT", .type = SET_STR,
      .flags = SETF_NO_LOCAL, .apply = SETA_REBOOT, FLDS(mqtt_prefix) },

    { .key = "scan.active", .label = "Active scan", .group = "Scanning", .type = SET_BOOL,
      .min = 0, .max = 1, .flags = SETF_LAN, .apply = SETA_BLE, FLD(scan_active) },
    { .key = "scan.interval_ms", .label = "Scan interval", .group = "Scanning", .unit = "ms",
      .type = SET_INT, .min = 10, .max = 10240, .step = 10, .flags = SETF_LAN, .apply = SETA_BLE,
      FLD(scan_interval_ms), PRESETS(p_scan_ms) },
    { .key = "scan.window_ms", .label = "Scan window", .group = "Scanning", .unit = "ms",
      .type = SET_INT, .min = 10, .max = 10240, .step = 10, .flags = SETF_LAN, .apply = SETA_BLE,
      FLD(scan_window_ms), PRESETS(p_scan_ms) },
    { .key = "scan.rssi_min", .label = "Ignore weaker than", .group = "Scanning", .unit = "dBm",
      .type = SET_INT, .min = -127, .max = 0, .step = 1, .flags = SETF_LAN, FLD(scan_rssi_min),
      PRESETS(p_rssi) },
    { .key = "report.period_ms", .label = "Report every", .group = "Scanning", .unit = "ms",
      .type = SET_INT, .min = 200, .max = 60000, .step = 100, .flags = SETF_LAN,
      FLD(report_period_ms), PRESETS(p_report) },

    { .key = "beacon.interval_ms", .label = "Beacon interval", .group = "Beacon", .unit = "ms",
      .type = SET_INT, .min = 20, .max = 10240, .step = 10, .flags = SETF_LAN, .apply = SETA_BLE,
      FLD(beacon_interval_ms), PRESETS(p_beacon_ms) },
    { .key = "beacon.tx_dbm", .label = "Beacon TX power", .group = "Beacon", .unit = "dBm",
      .type = SET_INT, .min = -24, .max = 20, .step = 1, .flags = SETF_LAN,
      .apply = SETA_BLE | SETA_STATUS, FLD(beacon_tx_dbm), PRESETS(p_tx) },
    { .key = "beacon.tx_1m_dbm", .label = "RSSI at 1 m", .group = "Beacon", .unit = "dBm",
      .type = SET_INT, .min = -100, .max = 0, .step = 1, .flags = SETF_LAN,
      .apply = SETA_BLE | SETA_STATUS, FLD(beacon_tx_1m_dbm) },

    { .key = "led", .label = "Status LED", .group = "Display", .type = SET_BOOL, .min = 0,
      .max = 1, .flags = SETF_LAN, FLD(led_enabled) },
    { .key = "display.brightness", .label = "Brightness", .group = "Display", .unit = "%",
      .type = SET_INT, .min = 1, .max = 100, .step = 5, .flags = SETF_LAN | SETF_DISPLAY,
      FLD(display_brightness), PRESETS(p_bright) },
    { .key = "display.timeout_s", .label = "Screen off after", .group = "Display", .unit = "s",
      .type = SET_INT, .min = 0, .max = 3600, .step = 15, .flags = SETF_LAN | SETF_DISPLAY,
      FLD(display_timeout_s), PRESETS(p_timeout) },
    { .key = "display.flip", .label = "Upside down", .group = "Display", .type = SET_BOOL,
      .min = 0, .max = 1, .flags = SETF_LAN | SETF_DISPLAY, FLD(display_flip) },

    { .key = "osc.port", .label = "OSC port (0 = off)", .group = "Connectors", .type = SET_INT,
      .min = 0, .max = 65535, .step = 1, .apply = SETA_REBOOT, FLD(osc_port), PRESETS(p_osc) },
};

#define N_SETTINGS ((int)(sizeof(k_settings) / sizeof(k_settings[0])))
_Static_assert(N_SETTINGS <= SETTINGS_MAX, "raise SETTINGS_MAX");

/* ---- state ------------------------------------------------------- */

#define MAX_LISTENERS 8

static SemaphoreHandle_t s_lock;
static StaticSemaphore_t s_lock_buf;
static struct { settings_cb_t cb; void *ctx; } s_listeners[MAX_LISTENERS];
static int s_n_listeners;
static esp_timer_handle_t s_reboot_timer;

static void reboot_cb(void *arg)
{
    esp_restart();
}

void settings_init(void)
{
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
    const esp_timer_create_args_t ta = { .callback = reboot_cb, .name = "reboot" };
    esp_timer_create(&ta, &s_reboot_timer);
}

int settings_count(void)
{
    return N_SETTINGS;
}

const setting_t *settings_at(int i)
{
    return i >= 0 && i < N_SETTINGS ? &k_settings[i] : NULL;
}

const setting_t *settings_find(const char *key)
{
    for (int i = 0; i < N_SETTINGS; i++) {
        if (strcmp(k_settings[i].key, key) == 0) {
            return &k_settings[i];
        }
    }
    return NULL;
}

int settings_index(const setting_t *s)
{
    return (int)(s - k_settings);
}

bool settings_available(const setting_t *s)
{
    if ((s->flags & SETF_DISPLAY) && !(board_caps() & BOARD_CAP_SCREEN)) {
        return false;
    }
    if (strcmp(s->key, "led") == 0 && !(board_caps() & BOARD_CAP_LED)) {
        return false;
    }
    return true;
}

/* ---- field access ------------------------------------------------ */

static int32_t load(const node_config_t *c, const setting_t *s)
{
    const uint8_t *p = (const uint8_t *)c + s->offset;
    switch (s->size) {
    case 1: return s->is_signed ? *(const int8_t *)p : *(const uint8_t *)p;
    case 2: return s->is_signed ? *(const int16_t *)p : *(const uint16_t *)p;
    default: return *(const int32_t *)p;
    }
}

static void store(node_config_t *c, const setting_t *s, int32_t v)
{
    uint8_t *p = (uint8_t *)c + s->offset;
    switch (s->size) {
    case 1:
        if (s->type == SET_BOOL) *(bool *)p = v != 0;
        else if (s->is_signed) *(int8_t *)p = (int8_t)v;
        else *(uint8_t *)p = (uint8_t)v;
        break;
    case 2:
        if (s->is_signed) *(int16_t *)p = (int16_t)v;
        else *(uint16_t *)p = (uint16_t)v;
        break;
    default:
        *(int32_t *)p = v;
        break;
    }
}

int32_t settings_get_int(const setting_t *s)
{
    return load(node_config(), s);
}

const char *settings_get_str(const setting_t *s)
{
    if (s->flags & SETF_SECRET) {
        return "";
    }
    return (const char *)node_config() + s->offset;
}

bool settings_is_set(const setting_t *s)
{
    return ((const char *)node_config() + s->offset)[0] != '\0';
}

void settings_format(const setting_t *s, int32_t v, char *buf, int cap)
{
    switch (s->type) {
    case SET_BOOL:
        snprintf(buf, cap, "%s", v ? "On" : "Off");
        return;
    case SET_ENUM:
        snprintf(buf, cap, "%s", v >= s->min && v <= s->max ? s->names[v - s->min] : "?");
        return;
    case SET_INT: {
        if (strcmp(s->key, "osc.port") == 0 && v == 0) {
            snprintf(buf, cap, "Off");
            return;
        }
        if (strcmp(s->key, "display.timeout_s") == 0 && v == 0) {
            snprintf(buf, cap, "Never");
            return;
        }
        const char *u = s->unit ? s->unit : "";
        const char *sp = s->unit && strcmp(u, "%") != 0 ? " " : "";
        if (s->decimals) {
            int32_t div = 1;
            for (int i = 0; i < s->decimals; i++) div *= 10;
            int32_t a = v < 0 ? -v : v;
            snprintf(buf, cap, "%s%ld.%0*ld%s%s", v < 0 ? "-" : "", (long)(a / div), s->decimals,
                     (long)(a % div), sp, u);
        } else {
            snprintf(buf, cap, "%ld%s%s", (long)v, sp, u);
        }
        return;
    }
    default:
        snprintf(buf, cap, "?");
        return;
    }
}

void settings_format_current(const setting_t *s, char *buf, int cap)
{
    if (s->type == SET_STR) {
        if (s->flags & SETF_SECRET) {
            snprintf(buf, cap, "%s", settings_is_set(s) ? "(set)" : "(not set)");
        } else {
            const char *v = settings_get_str(s);
            snprintf(buf, cap, "%s", v[0] ? v : "-");
        }
        return;
    }
    settings_format(s, settings_get_int(s), buf, cap);
}

int32_t settings_next(const setting_t *s, int32_t v, int dir)
{
    if (s->type == SET_BOOL) {
        return !v;
    }
    if (s->n_presets) {
        int n = s->n_presets;
        if (dir > 0) {
            for (int i = 0; i < n; i++) if (s->presets[i] > v) return s->presets[i];
            return s->presets[0];
        }
        for (int i = n - 1; i >= 0; i--) if (s->presets[i] < v) return s->presets[i];
        return s->presets[n - 1];
    }
    int32_t step = s->step > 0 ? s->step : 1;
    int32_t n = v + (dir > 0 ? step : -step);
    if (n > s->max) n = s->min;
    if (n < s->min) n = s->max;
    return n;
}

/* ---- transactions ------------------------------------------------ */

static void mark(settings_txn_t *t, const setting_t *s)
{
    int i = settings_index(s);
    t->changed[i / 32] |= 1u << (i % 32);
}

static bool is_marked(const uint32_t *changed, int i)
{
    return changed[i / 32] & (1u << (i % 32));
}

void settings_begin(settings_txn_t *t)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    t->cfg = *node_config();
    xSemaphoreGive(s_lock);
    memset(t->changed, 0, sizeof(t->changed));
    t->error = NULL;
}

bool settings_txn_changed(const settings_txn_t *t, const setting_t *s)
{
    return is_marked(t->changed, settings_index(s));
}

bool settings_set_int(settings_txn_t *t, const setting_t *s, int32_t v)
{
    if (!s || s->type == SET_STR) {
        t->error = "not a number setting";
        return false;
    }
    if (s->type == SET_BOOL) {
        v = v != 0;
    } else if (v < s->min || v > s->max) {
        t->error = "out of range";
        return false;
    }
    store(&t->cfg, s, v);
    mark(t, s);
    return true;
}

bool settings_set_str(settings_txn_t *t, const setting_t *s, const char *v)
{
    if (!s || s->type != SET_STR) {
        t->error = "not a text setting";
        return false;
    }
    size_t n = strlen(v);
    if (n >= s->size) {
        t->error = "too long";
        return false;
    }
    char *dst = (char *)&t->cfg + s->offset;
    memcpy(dst, v, n + 1);
    mark(t, s);
    return true;
}

static const char *validate(const node_config_t *c)
{
    if (!c->name[0]) return "name can't be empty";
    if (!c->mqtt_prefix[0]) return "mqtt.prefix can't be empty";
    if (c->scan_window_ms > c->scan_interval_ms) return "scan.window_ms must be <= scan.interval_ms";
    return NULL;
}

bool settings_commit(settings_txn_t *t, set_src_t src, bool *reboot)
{
    if (reboot) *reboot = false;
    if (t->error) {
        return false;
    }
    bool any = false;
    for (size_t i = 0; i < sizeof(t->changed) / sizeof(t->changed[0]); i++) any |= t->changed[i] != 0;
    if (!any) {
        return true;
    }

    static node_config_t merged; /* under s_lock */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    merged = *node_config();
    uint8_t apply = 0;
    const setting_t *tx = settings_find("beacon.tx_dbm");
    bool tx1m_given = settings_txn_changed(t, settings_find("beacon.tx_1m_dbm"));
    int32_t tx_before = INT32_MIN;
    for (int i = 0; i < N_SETTINGS; i++) {
        if (!is_marked(t->changed, i)) continue;
        const setting_t *s = &k_settings[i];
        int32_t before = s->type == SET_STR ? 0 : load(&merged, s);
        bool differs = s->type == SET_STR
                           ? strcmp((char *)&merged + s->offset, (char *)&t->cfg + s->offset) != 0
                           : load(&t->cfg, s) != before;
        memcpy((uint8_t *)&merged + s->offset, (uint8_t *)&t->cfg + s->offset, s->size);
        if (!differs) {
            t->changed[i / 32] &= ~(1u << (i % 32)); /* no-op: don't apply or notify */
            continue;
        }
        apply |= s->apply;
        if (s == tx) tx_before = before;
    }
    /* RSSI at 1 m follows the TX power unless it was set in the same transaction. */
    if (tx_before != INT32_MIN && !tx1m_given) {
        int32_t shifted = merged.beacon_tx_1m_dbm + (merged.beacon_tx_dbm - tx_before);
        merged.beacon_tx_1m_dbm = shifted > 0 ? 0 : shifted < -100 ? -100 : shifted;
        mark(t, settings_find("beacon.tx_1m_dbm"));
    }
    const char *err = validate(&merged);
    if (!err && apply == 0) {
        any = false;
        for (size_t i = 0; i < sizeof(t->changed) / sizeof(t->changed[0]); i++) any |= t->changed[i] != 0;
        if (!any) {
            xSemaphoreGive(s_lock);
            return true; /* nothing actually changed */
        }
    }
    if (!err && node_config_save(&merged) != ESP_OK) {
        err = "save failed";
    }
    xSemaphoreGive(s_lock);
    if (err) {
        t->error = err;
        return false;
    }
    ESP_LOGI(TAG, "committed (source %d, apply 0x%02x)", src, apply);

    if (apply & SETA_BLE) {
        ble_apply_config();
    }
    if ((apply & (SETA_BLE | SETA_STATUS)) && !(apply & SETA_REBOOT)) {
        reporter_publish_status();
    }
    if (reboot) *reboot = (apply & SETA_REBOOT) != 0;
    for (int i = 0; i < s_n_listeners; i++) {
        s_listeners[i].cb(t->changed, src, s_listeners[i].ctx);
    }
    return true;
}

void settings_to_json(jw_t *w)
{
    const node_config_t *c = node_config();
    jw_key(w, "pos"); /* also pos.x / pos.y / pos.z */
    jw_arr(w);
    for (int i = 0; i < 3; i++) {
        jw_fixed(w, c->pos_mm[i], 3);
    }
    jw_arr_end(w);
    for (int i = 0; i < N_SETTINGS; i++) {
        const setting_t *s = &k_settings[i];
        if (strncmp(s->key, "pos.", 4) == 0) continue;
        if (s->type == SET_STR) {
            if (s->flags & SETF_SECRET) {
                char k[40];
                snprintf(k, sizeof(k), "%s_set", s->key);
                jw_kbool(w, k, settings_is_set(s));
            } else {
                jw_kstr(w, s->key, settings_get_str(s));
            }
        } else if (s->type == SET_BOOL) {
            jw_kbool(w, s->key, settings_get_int(s) != 0);
        } else if (s->decimals) {
            jw_key(w, s->key);
            jw_fixed(w, settings_get_int(s), s->decimals);
        } else {
            jw_kint(w, s->key, settings_get_int(s));
        }
    }
}

void settings_subscribe(settings_cb_t cb, void *ctx)
{
    if (s_n_listeners < MAX_LISTENERS) {
        s_listeners[s_n_listeners].cb = cb;
        s_listeners[s_n_listeners].ctx = ctx;
        s_n_listeners++;
    }
}

void settings_reboot_later(int ms)
{
    esp_timer_stop(s_reboot_timer);
    esp_timer_start_once(s_reboot_timer, (uint64_t)ms * 1000);
}
