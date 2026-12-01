/*
 * GATT config service: JSON RPC over a write characteristic (rx) and a notify
 * characteristic (tx). See docs/design.md.
 */
#include "config_svc.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ble.h"
#include "bletrack_proto.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "host/ble_hs.h"
#include "mbedtls/md.h"
#include "net.h"
#include "node_config.h"
#include "reporter.h"
#include "stats.h"
#include "ui.h"

static const char *TAG = "cfgsvc";

#define MAX_CONN    CONFIG_BT_NIMBLE_MAX_CONNECTIONS
#define NONCE_LEN   16
#define MAX_MSG     BLETRACK_RPC_MAX_MSG

enum rpc_err {
    ERR_PARSE =     1,
    ERR_METHOD =    2,
    ERR_AUTH =      3,
    ERR_PARAM =     4,
    ERR_STATE =     5,
    ERR_INTERNAL =  6,
};

typedef struct {
    bool        used;
    uint16_t    conn;
    bool        authed;
    uint8_t     nonce[NONCE_LEN];
    size_t      len;
    bool        overflow;
    char        buf[MAX_MSG + 1];
} conn_state_t;

typedef struct {
    uint16_t conn;
    char    *msg;
} rpc_job_t;

static const ble_uuid128_t UUID_SVC = BLE_UUID128_INIT(BLETRACK_UUID128(BLETRACK_SVC));
static const ble_uuid128_t UUID_RX =  BLE_UUID128_INIT(BLETRACK_UUID128(BLETRACK_RX));
static const ble_uuid128_t UUID_TX =  BLE_UUID128_INIT(BLETRACK_UUID128(BLETRACK_TX));

static uint16_t             s_tx_handle;
static conn_state_t         s_conns[MAX_CONN];
static SemaphoreHandle_t    s_lock;
static QueueHandle_t        s_jobs;

/* ------------------------------------------------------------------ */
/* Connection state                                                    */

static conn_state_t *find_conn(uint16_t conn)
{
    for (int i = 0; i < MAX_CONN; i++) {
        if (s_conns[i].used && s_conns[i].conn == conn) {
            return &s_conns[i];
        }
    }
    return NULL;
}

void config_svc_on_connect(uint16_t conn)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < MAX_CONN; i++) {
        if (!s_conns[i].used) {
            conn_state_t *c = &s_conns[i];
            c->used =     true;
            c->conn =     conn;
            c->authed =   false;
            c->len =      0;
            c->overflow = false;
            
            esp_fill_random(c->nonce, NONCE_LEN);
            break;
        }
    }
    xSemaphoreGive(s_lock);
}

void config_svc_on_disconnect(uint16_t conn)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    conn_state_t *c = find_conn(conn);
    if (c) {
        c->used = false;
    }
    xSemaphoreGive(s_lock);
}

/* ------------------------------------------------------------------ */
/* GATT                                                                */

static int on_rx(uint16_t conn, const uint8_t *data, uint16_t len)
{
    if (len < 1) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    uint8_t hdr = data[0];
    data++;
    len--;

    char *done = NULL;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    conn_state_t *c = find_conn(conn);
    if (c) {
        if ((hdr & BLETRACK_FRAME_SEQ_MASK) == 0) {
            c->len = 0; /* first frame of a message */
            c->overflow = false;
        }
        if (c->len + len > MAX_MSG) {
            c->overflow = true;
        } else {
            memcpy(c->buf + c->len, data, len);
            c->len += len;
        }
        if (hdr & BLETRACK_FRAME_FINAL) {
            if (!c->overflow) {
                done = malloc(c->len + 1);
                if (done) {
                    memcpy(done, c->buf, c->len);
                    done[c->len] = '\0';
                }
            } else {
                ESP_LOGW(TAG, "message too large, dropped");
            }
            c->len = 0;
            c->overflow = false;
        }
    }
    xSemaphoreGive(s_lock);

    if (done) {
        rpc_job_t job = { .conn = conn, .msg = done };
        if (xQueueSend(s_jobs, &job, 0) != pdTRUE) {
            free(done);
            ESP_LOGW(TAG, "rpc queue full");
        }
    }
    return 0;
}

static int gatt_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    uint8_t frame[BLE_ATT_MTU_MAX];
    uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    if (len > sizeof(frame)) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    if (ble_hs_mbuf_to_flat(ctxt->om, frame, sizeof(frame), &len) != 0) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    return on_rx(conn, frame, len);
}

static const struct ble_gatt_svc_def s_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &UUID_SVC.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = &UUID_RX.u,
                .access_cb = gatt_access,
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
            },
            {
                .uuid = &UUID_TX.u,
                .access_cb = gatt_access,
                .flags = BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &s_tx_handle,
            },
            { 0 },
        },
    },
    { 0 },
};

void config_svc_register(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_jobs = xQueueCreate(4, sizeof(rpc_job_t));
    ESP_ERROR_CHECK(ble_gatts_count_cfg(s_svcs));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(s_svcs));
}

/* Send one message as notification frames sized to the connection MTU. */
static void send_message(uint16_t conn, const char *msg)
{
    size_t total = strlen(msg);
    uint16_t mtu = ble_att_mtu(conn);
    if (mtu < 23) {
        return; /* gone */
    }
    size_t chunk = mtu - 3 - 1; /* ATT notify header + our frame header */
    size_t off = 0;
    uint8_t seq = 0;
    uint8_t frame[BLE_ATT_MTU_MAX];

    do {
        size_t n = total - off < chunk ? total - off : chunk;
        bool final = off + n >= total;
        frame[0] = (seq & BLETRACK_FRAME_SEQ_MASK) | (final ? BLETRACK_FRAME_FINAL : 0);
        memcpy(frame + 1, msg + off, n);

        int rc;
        int tries = 0;
        do {
            struct os_mbuf *om = ble_hs_mbuf_from_flat(frame, n + 1);
            rc = om ? ble_gatts_notify_custom(conn, s_tx_handle, om) : BLE_HS_ENOMEM;
            if (rc == BLE_HS_ENOMEM) {
                vTaskDelay(pdMS_TO_TICKS(10)); /* out of mbufs, let the stack drain */
            }
        } while (rc == BLE_HS_ENOMEM && ++tries < 50);
        if (rc != 0) {
            ESP_LOGW(TAG, "notify failed rc=%d", rc);
            return;
        }
        off += n;
        seq++;
    } while (off < total);
}

/* ------------------------------------------------------------------ */
/* Helpers                                                             */

static void to_hex(const uint8_t *in, size_t n, char *out)
{
    static const char h[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = h[in[i] >> 4];
        out[2 * i + 1] = h[in[i] & 0xf];
    }
    out[2 * n] = '\0';
}

static bool from_hex(const char *s, uint8_t *out, size_t n)
{
    if (!s || strlen(s) != 2 * n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(s + 2 * i, "%2x", &v) != 1) {
            return false;
        }
        out[i] = v;
    }
    return true;
}

/* Constant-time compare. */
static bool ct_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) {
        d |= a[i] ^ b[i];
    }
    return d == 0;
}

static bool copy_str(cJSON *p, const char *key, char *dst, size_t cap, bool *found, bool *bad)
{
    cJSON *v = cJSON_GetObjectItemCaseSensitive(p, key);
    if (!v) {
        return false;
    }
    if (!cJSON_IsString(v) || strlen(v->valuestring) >= cap) {
        *bad = true;
        return false;
    }
    strcpy(dst, v->valuestring);
    *found = true;
    return true;
}

static bool get_num(cJSON *p, const char *key, double lo, double hi, double *out, bool *bad)
{
    cJSON *v = cJSON_GetObjectItemCaseSensitive(p, key);
    if (!v) {
        return false;
    }
    if (!cJSON_IsNumber(v) || v->valuedouble < lo || v->valuedouble > hi) {
        *bad = true;
        return false;
    }
    *out = v->valuedouble;
    return true;
}

/* ------------------------------------------------------------------ */
/* Methods. Each returns a result object, or NULL and sets *err.       */

/* Connection fields copied at dispatch time (not the 4 KiB rx buffer). */
typedef struct {
    uint16_t conn;
    bool     authed;
    uint8_t  nonce[NONCE_LEN];
} conn_snap_t;

typedef struct {
    conn_snap_t snap;
    int         err;
    const char *errmsg;
} rpc_ctx_t;

#define FAIL(code, msg) do { ctx->err = (code); ctx->errmsg = (msg); return NULL; } while (0)

static cJSON *m_info(rpc_ctx_t *ctx, cJSON *p)
{
    const node_config_t *c = node_config();
    char nonce[NONCE_LEN * 2 + 1];
    to_hex(ctx->snap.nonce, NONCE_LEN, nonce);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddNumberToObject(r, "proto", BLETRACK_PROTO_VERSION);
    cJSON_AddStringToObject(r, "fw", esp_app_get_description()->version);
    cJSON_AddStringToObject(r, "chip", CONFIG_IDF_TARGET);
    cJSON_AddStringToObject(r, "id", node_id());
    cJSON_AddStringToObject(r, "name", c->name);
    cJSON_AddBoolToObject(r, "adopted", c->adopted);
    cJSON_AddStringToObject(r, "system_id", c->system_id);
    cJSON_AddStringToObject(r, "nonce", nonce);
    cJSON_AddBoolToObject(r, "authed", ctx->snap.authed);
    return r;
}

static void set_authed(uint16_t conn)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    conn_state_t *c = find_conn(conn);
    if (c) {
        c->authed = true;
    }
    xSemaphoreGive(s_lock);
}

static cJSON *m_adopt(rpc_ctx_t *ctx, cJSON *p)
{
    if (node_config()->adopted) {
        FAIL(ERR_STATE, "already adopted");
    }
    cJSON *sid = cJSON_GetObjectItemCaseSensitive(p, "system_id");
    cJSON *key = cJSON_GetObjectItemCaseSensitive(p, "key");
    if (!cJSON_IsString(sid) || !sid->valuestring[0] ||
        strlen(sid->valuestring) >= NODE_SYSID_MAX || !cJSON_IsString(key)) {
        FAIL(ERR_PARAM, "system_id and key required");
    }
    for (const char *s = sid->valuestring; *s; s++) {
        if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'z') || *s == '-')) {
            FAIL(ERR_PARAM, "system_id: [0-9a-z-] only");
        }
    }
    node_config_t c = *node_config();
    if (!from_hex(key->valuestring, c.key, NODE_KEY_LEN)) {
        FAIL(ERR_PARAM, "key: 64 hex chars");
    }
    strcpy(c.system_id, sid->valuestring);
    c.adopted = true;
    if (node_config_save(&c) != ESP_OK) {
        FAIL(ERR_INTERNAL, "save failed");
    }
    ESP_LOGI(TAG, "adopted into system %s", c.system_id);
    set_authed(ctx->snap.conn);
    ble_apply_config();
    reporter_apply_config(); /* topics contain the system id */
    return cJSON_CreateObject();
}

static cJSON *m_auth(rpc_ctx_t *ctx, cJSON *p)
{
    const node_config_t *c = node_config();
    if (!c->adopted) {
        FAIL(ERR_STATE, "not adopted");
    }
    cJSON *mac = cJSON_GetObjectItemCaseSensitive(p, "mac");
    uint8_t got[32];
    if (!cJSON_IsString(mac) || !from_hex(mac->valuestring, got, sizeof(got))) {
        FAIL(ERR_PARAM, "mac: 64 hex chars");
    }
    uint8_t want[32];
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (mbedtls_md_hmac(md, c->key, NODE_KEY_LEN, ctx->snap.nonce, NONCE_LEN, want) != 0) {
        FAIL(ERR_INTERNAL, "hmac failed");
    }
    if (!ct_equal(got, want, sizeof(want))) {
        FAIL(ERR_AUTH, "bad mac");
    }
    set_authed(ctx->snap.conn);
    return cJSON_CreateObject();
}

static cJSON *m_identify(rpc_ctx_t *ctx, cJSON *p)
{
    double secs = 5;
    bool bad = false;
    get_num(p, "seconds", 0, 120, &secs, &bad);
    if (bad) {
        FAIL(ERR_PARAM, "seconds: 0..120");
    }
    ui_identify((int)secs);
    return cJSON_CreateObject();
}

static cJSON *m_config_get(rpc_ctx_t *ctx, cJSON *p)
{
    const node_config_t *c = node_config();
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "name", c->name);
    cJSON *pos = cJSON_AddArrayToObject(r, "pos");
    for (int i = 0; i < 3; i++) {
        cJSON_AddItemToArray(pos, cJSON_CreateNumber(c->pos[i]));
    }
    cJSON_AddNumberToObject(r, "role", c->role);
    cJSON_AddBoolToObject(r, "led", c->led_enabled);
    cJSON_AddStringToObject(r, "wifi.ssid", c->wifi_ssid);
    cJSON_AddBoolToObject(r, "wifi.pass_set", c->wifi_pass[0] != '\0');
    cJSON_AddStringToObject(r, "mqtt.uri", c->mqtt_uri);
    cJSON_AddStringToObject(r, "mqtt.user", c->mqtt_user);
    cJSON_AddBoolToObject(r, "mqtt.pass_set", c->mqtt_pass[0] != '\0');
    cJSON_AddStringToObject(r, "mqtt.prefix", c->mqtt_prefix);
    cJSON_AddStringToObject(r, "ntp.server", c->ntp_server);
    cJSON_AddNumberToObject(r, "scan.interval_ms", c->scan_interval_ms);
    cJSON_AddNumberToObject(r, "scan.window_ms", c->scan_window_ms);
    cJSON_AddBoolToObject(r, "scan.active", c->scan_active);
    cJSON_AddNumberToObject(r, "scan.rssi_min", c->scan_rssi_min);
    cJSON_AddNumberToObject(r, "report.period_ms", c->report_period_ms);
    cJSON_AddNumberToObject(r, "beacon.interval_ms", c->beacon_interval_ms);
    cJSON_AddNumberToObject(r, "beacon.tx_dbm", c->beacon_tx_dbm);
    cJSON_AddNumberToObject(r, "beacon.tx_1m_dbm", c->beacon_tx_1m_dbm);
    return r;
}

static cJSON *m_config_set(rpc_ctx_t *ctx, cJSON *p)
{
    if (!cJSON_IsObject(p)) {
        FAIL(ERR_PARAM, "object expected");
    }
    node_config_t c = *node_config();
    bool bad = false, ch_ble = false, ch_net = false, ch_mqtt = false;
    double v;

    copy_str(p, "name", c.name, sizeof(c.name), &ch_ble, &bad);
    if (c.name[0] == '\0') {
        bad = true;
    }
    cJSON *pos = cJSON_GetObjectItemCaseSensitive(p, "pos");
    if (pos) {
        if (!cJSON_IsArray(pos) || cJSON_GetArraySize(pos) != 3) {
            bad = true;
        } else {
            for (int i = 0; i < 3; i++) {
                cJSON *e = cJSON_GetArrayItem(pos, i);
                if (!cJSON_IsNumber(e) || !isfinite(e->valuedouble)) {
                    bad = true;
                } else {
                    c.pos[i] = e->valuedouble;
                }
            }
            ch_mqtt = true; /* position is published in status */
        }
    }
    if (get_num(p, "role", 0, 1, &v, &bad)) { c.role = v; ch_ble = true; }
    cJSON *led = cJSON_GetObjectItemCaseSensitive(p, "led");
    if (led) {
        if (!cJSON_IsBool(led)) bad = true; else c.led_enabled = cJSON_IsTrue(led);
    }

    copy_str(p, "wifi.ssid", c.wifi_ssid, sizeof(c.wifi_ssid), &ch_net, &bad);
    copy_str(p, "wifi.pass", c.wifi_pass, sizeof(c.wifi_pass), &ch_net, &bad);
    copy_str(p, "ntp.server", c.ntp_server, sizeof(c.ntp_server), &ch_net, &bad);
    copy_str(p, "mqtt.uri", c.mqtt_uri, sizeof(c.mqtt_uri), &ch_mqtt, &bad);
    copy_str(p, "mqtt.user", c.mqtt_user, sizeof(c.mqtt_user), &ch_mqtt, &bad);
    copy_str(p, "mqtt.pass", c.mqtt_pass, sizeof(c.mqtt_pass), &ch_mqtt, &bad);
    copy_str(p, "mqtt.prefix", c.mqtt_prefix, sizeof(c.mqtt_prefix), &ch_mqtt, &bad);
    if (c.mqtt_prefix[0] == '\0') {
        bad = true;
    }

    if (get_num(p, "scan.interval_ms", 10, 10240, &v, &bad)) { c.scan_interval_ms = v; ch_ble = true; }
    if (get_num(p, "scan.window_ms", 10, 10240, &v, &bad)) { c.scan_window_ms = v; ch_ble = true; }
    cJSON *active = cJSON_GetObjectItemCaseSensitive(p, "scan.active");
    if (active) {
        if (!cJSON_IsBool(active)) bad = true; else { c.scan_active = cJSON_IsTrue(active); ch_ble = true; }
    }
    if (get_num(p, "scan.rssi_min", -127, 0, &v, &bad)) c.scan_rssi_min = v;
    if (get_num(p, "report.period_ms", 200, 60000, &v, &bad)) c.report_period_ms = v;
    if (get_num(p, "beacon.interval_ms", 20, 10240, &v, &bad)) { c.beacon_interval_ms = v; ch_ble = true; }
    if (get_num(p, "beacon.tx_dbm", -24, 20, &v, &bad)) { c.beacon_tx_dbm = v; ch_ble = true; }
    if (get_num(p, "beacon.tx_1m_dbm", -100, 0, &v, &bad)) { c.beacon_tx_1m_dbm = v; ch_ble = true; ch_mqtt = true; }

    if (c.scan_window_ms > c.scan_interval_ms) {
        FAIL(ERR_PARAM, "scan.window_ms must be <= scan.interval_ms");
    }
    if (bad) {
        FAIL(ERR_PARAM, "invalid value");
    }
    if (node_config_save(&c) != ESP_OK) {
        FAIL(ERR_INTERNAL, "save failed");
    }

    if (ch_ble) ble_apply_config();
    if (ch_net) net_apply_config();
    if (ch_mqtt || ch_ble) reporter_apply_config(); /* name/pos/tx1m are in status */
    return cJSON_CreateObject();
}

static cJSON *m_wifi_scan(rpc_ctx_t *ctx, cJSON *p)
{
    net_ap_t aps[20];
    int n = net_scan(aps, 20);
    if (n < 0) {
        FAIL(ERR_INTERNAL, "scan failed");
    }
    cJSON *r = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(r, "aps");
    for (int i = 0; i < n; i++) {
        cJSON *a = cJSON_CreateObject();
        cJSON_AddStringToObject(a, "ssid", aps[i].ssid);
        cJSON_AddNumberToObject(a, "rssi", aps[i].rssi);
        cJSON_AddNumberToObject(a, "ch", aps[i].channel);
        cJSON_AddNumberToObject(a, "auth", aps[i].auth);
        cJSON_AddItemToArray(arr, a);
    }
    return r;
}

static cJSON *m_stats(rpc_ctx_t *ctx, cJSON *p)
{
    char ip[16];
    net_ip(ip, sizeof(ip));
    cJSON *r = cJSON_CreateObject();
    cJSON_AddNumberToObject(r, "up", (double)(esp_timer_get_time() / 1000000));
    cJSON_AddNumberToObject(r, "heap", esp_get_free_heap_size());
    cJSON_AddNumberToObject(r, "heap_min", esp_get_minimum_free_heap_size());
    cJSON_AddBoolToObject(r, "wifi", net_connected());
    cJSON_AddNumberToObject(r, "wifi_rssi", net_rssi());
    cJSON_AddStringToObject(r, "ip", ip);
    cJSON_AddBoolToObject(r, "mqtt", reporter_connected());
    cJSON_AddNumberToObject(r, "adv_per_s", g_stats.adv_per_s);
    cJSON_AddNumberToObject(r, "devices", g_stats.devices);
    cJSON_AddNumberToObject(r, "tracked", g_stats.tracked);
    cJSON_AddNumberToObject(r, "reports_sent", g_stats.reports_sent);
    cJSON_AddNumberToObject(r, "reports_failed", g_stats.reports_failed);
    return r;
}

static void restart_cb(void *arg)
{
    if (arg) {
        node_config_factory_reset();
    }
    esp_restart();
}

static void restart_later(bool factory)
{
    /* Give the response time to go out. */
    esp_timer_create_args_t ta = { .callback = restart_cb, .arg = factory ? (void *)1 : NULL,
                                   .name = "restart" };
    esp_timer_handle_t t;
    if (esp_timer_create(&ta, &t) == ESP_OK) {
        esp_timer_start_once(t, 500 * 1000);
    }
}

static cJSON *m_reboot(rpc_ctx_t *ctx, cJSON *p)
{
    restart_later(false);
    return cJSON_CreateObject();
}

static cJSON *m_factory_reset(rpc_ctx_t *ctx, cJSON *p)
{
    restart_later(true);
    return cJSON_CreateObject();
}

typedef struct {
    const char *name;
    bool needs_auth;
    cJSON *(*fn)(rpc_ctx_t *, cJSON *);
} method_t;

static const method_t s_methods[] = {
    { "info",          false, m_info },
    { "adopt",         false, m_adopt },
    { "auth",          false, m_auth },
    { "identify",      false, m_identify },
    { "config.get",    true,  m_config_get },
    { "config.set",    true,  m_config_set },
    { "wifi.scan",     true,  m_wifi_scan },
    { "stats",         true,  m_stats },
    { "reboot",        true,  m_reboot },
    { "factory_reset", true,  m_factory_reset },
};

/* ------------------------------------------------------------------ */
/* Worker                                                              */

static void handle(uint16_t conn, const char *msg)
{
    rpc_ctx_t ctx = { 0 };
    cJSON *resp = cJSON_CreateObject();
    cJSON *req = cJSON_Parse(msg);
    cJSON *id = req ? cJSON_GetObjectItemCaseSensitive(req, "id") : NULL;
    cJSON *m = req ? cJSON_GetObjectItemCaseSensitive(req, "m") : NULL;
    cJSON *p = req ? cJSON_GetObjectItemCaseSensitive(req, "p") : NULL;
    cJSON *result = NULL;

    if (cJSON_IsNumber(id)) {
        cJSON_AddNumberToObject(resp, "id", id->valuedouble);
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    conn_state_t *cs = find_conn(conn);
    bool alive = cs != NULL;
    if (alive) {
        ctx.snap.conn = cs->conn;
        ctx.snap.authed = cs->authed;
        memcpy(ctx.snap.nonce, cs->nonce, NONCE_LEN);
    }
    xSemaphoreGive(s_lock);

    if (!alive) {
        goto out;
    }
    if (!req || !cJSON_IsString(m)) {
        ctx.err = ERR_PARSE;
        ctx.errmsg = "bad request";
    } else {
        const method_t *meth = NULL;
        for (size_t i = 0; i < sizeof(s_methods) / sizeof(s_methods[0]); i++) {
            if (strcmp(s_methods[i].name, m->valuestring) == 0) {
                meth = &s_methods[i];
                break;
            }
        }
        if (!meth) {
            ctx.err = ERR_METHOD;
            ctx.errmsg = "unknown method";
        } else if (meth->needs_auth && !ctx.snap.authed) {
            ctx.err = ERR_AUTH;
            ctx.errmsg = node_config()->adopted ? "auth required" : "not adopted";
        } else {
            ESP_LOGI(TAG, "rpc %s", meth->name);
            result = meth->fn(&ctx, p);
        }
    }

    if (result) {
        cJSON_AddItemToObject(resp, "r", result);
    } else {
        cJSON *e = cJSON_AddObjectToObject(resp, "e");
        cJSON_AddNumberToObject(e, "code", ctx.err ? ctx.err : ERR_INTERNAL);
        cJSON_AddStringToObject(e, "msg", ctx.errmsg ? ctx.errmsg : "error");
    }
    char *out = cJSON_PrintUnformatted(resp);
    if (out) {
        send_message(conn, out);
        cJSON_free(out);
    }
out:
    cJSON_Delete(req);
    cJSON_Delete(resp);
}

static void rpc_task(void *arg)
{
    rpc_job_t job;
    for (;;) {
        if (xQueueReceive(s_jobs, &job, portMAX_DELAY) == pdTRUE) {
            handle(job.conn, job.msg);
            free(job.msg);
        }
    }
}

void config_svc_start(void)
{
    /* wifi.scan blocks for a few seconds; this task absorbs it. */
    xTaskCreate(rpc_task, "rpc", 6144, NULL, 4, NULL);
}
