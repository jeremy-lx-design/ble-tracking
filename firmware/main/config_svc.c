/*
 * GATT config service: JSON RPC over a write characteristic (rx) and a notify
 * characteristic (tx). See docs/design.md.
 *
 * No heap: requests are assembled into a fixed pool of slots that are handed
 * to the RPC task by index; responses are built in one static buffer.
 */
#include "config_svc.h"

#include <stdio.h>
#include <sys/time.h>
#include <string.h>

#include "ble.h"
#include "board.h"
#include "bletrack_proto.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "jcl_json.h"
#include "mbedtls/sha256.h"
#include "net.h"
#include "ota.h"
#include "node_config.h"
#include "reporter.h"
#include "settings.h"
#include "stats.h"
#include "ui.h"
#include "jcl_no_heap.h"

static const char *TAG = "cfgsvc";

#define MAX_CONN    CONFIG_BT_NIMBLE_MAX_CONNECTIONS
#define NONCE_LEN   16
#define MAX_REQ     BLETRACK_RPC_MAX_REQ
#define MAX_RESP    BLETRACK_RPC_MAX_RESP
#define NUM_SLOTS   (MAX_CONN + 1)  /* one assembling per connection + one in flight */
#define MAX_TOKENS  96
#define RPC_STACK   6144            /* bytes (ESP-IDF FreeRTOS) */

enum rpc_err {
    ERR_PARSE =     1,
    ERR_METHOD =    2,
    ERR_AUTH =      3,
    ERR_PARAM =     4,
    ERR_STATE =     5,
    ERR_INTERNAL =  6,
    ERR_BUSY =      7,
};

typedef struct {
    bool        used;
    uint16_t    conn;
    bool        authed;
    uint8_t     nonce[NONCE_LEN];
    int         slot;       /* request slot being assembled, -1 if none */
    size_t      len;
    bool        overflow;
} conn_state_t;

typedef struct {
    uint16_t    conn;
    uint8_t     slot;
    uint16_t    len;
} rpc_job_t;

static const ble_uuid128_t UUID_SVC = BLE_UUID128_INIT(BLETRACK_UUID128(BLETRACK_SVC));
static const ble_uuid128_t UUID_RX =  BLE_UUID128_INIT(BLETRACK_UUID128(BLETRACK_RX));
static const ble_uuid128_t UUID_TX =  BLE_UUID128_INIT(BLETRACK_UUID128(BLETRACK_TX));

static uint16_t             s_tx_handle;
static conn_state_t         s_conns[MAX_CONN];

static SemaphoreHandle_t    s_lock;
static StaticSemaphore_t    s_lock_buf;

static char                 s_slots[NUM_SLOTS][MAX_REQ + 1];
static QueueHandle_t        s_free;                     /* uint8_t slot indices */
static StaticQueue_t        s_free_q;
static uint8_t              s_free_storage[NUM_SLOTS];

static QueueHandle_t        s_jobs;
static StaticQueue_t        s_jobs_q;
static uint8_t              s_jobs_storage[NUM_SLOTS * sizeof(rpc_job_t)];

/* Owned by the RPC task. */
static char                 s_resp[MAX_RESP];
static jsmntok_t            s_toks[MAX_TOKENS];
static uint8_t              s_frame[BLE_ATT_MTU_MAX];
static StackType_t          s_stack[RPC_STACK];
static StaticTask_t         s_task;

/* MQTT transport (RPC task only) */
#define CONN_MQTT           0xffff
static char                 s_mqtt_msg[MAX_REQ + 1];
static uint64_t             s_last_ts;      /* replay protection */

static esp_timer_handle_t   s_restart_timer;
static volatile bool        s_restart_factory;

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

static void release_slot(int slot)
{
    uint8_t s = (uint8_t)slot;
    xQueueSend(s_free, &s, 0);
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
            c->slot =     -1;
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
        if (c->slot >= 0) {
            release_slot(c->slot);
        }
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

    xSemaphoreTake(s_lock, portMAX_DELAY);
    conn_state_t *c = find_conn(conn);
    if (!c) {
        xSemaphoreGive(s_lock);
        return 0;
    }
    if ((hdr & BLETRACK_FRAME_SEQ_MASK) == 0) {
        /* First frame of a message: (re)start assembly. */
        c->len = 0;
        c->overflow = false;
        if (c->slot < 0) {
            uint8_t s;
            if (xQueueReceive(s_free, &s, 0) == pdTRUE) {
                c->slot = s;
            }
        }
    }
    if (c->slot < 0 || c->len + len > MAX_REQ) {
        c->overflow = true;
    } else {
        memcpy(s_slots[c->slot] + c->len, data, len);
        c->len += len;
    }
    if (hdr & BLETRACK_FRAME_FINAL) {
        if (!c->overflow) {
            s_slots[c->slot][c->len] = '\0';
            rpc_job_t job = { .conn = conn, .slot = (uint8_t)c->slot, .len = (uint16_t)c->len };
            /* Can't fail: the queue holds as many jobs as there are slots. */
            xQueueSend(s_jobs, &job, 0);
            c->slot = -1;
        } else {
            ESP_LOGW(TAG, "request dropped (too large or busy)");
        }
        c->len = 0;
        c->overflow = false;
    }
    xSemaphoreGive(s_lock);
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
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
    s_free = xQueueCreateStatic(NUM_SLOTS, sizeof(uint8_t), s_free_storage, &s_free_q);
    s_jobs = xQueueCreateStatic(NUM_SLOTS, sizeof(rpc_job_t), s_jobs_storage, &s_jobs_q);
    for (int i = 0; i < NUM_SLOTS; i++) {
        release_slot(i);
    }
    ESP_ERROR_CHECK(ble_gatts_count_cfg(s_svcs));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(s_svcs));
}

/* Send one message as notification frames sized to the connection MTU. */
static void send_message(uint16_t conn, const char *msg, size_t total)
{
    uint16_t mtu = ble_att_mtu(conn);
    if (mtu < 23) {
        return; /* gone */
    }
    size_t chunk = BLETRACK_FRAME_SIZE(mtu) - 1; /* minus our frame header */
    size_t off = 0;
    uint8_t seq = 0;

    do {
        size_t n = total - off < chunk ? total - off : chunk;
        bool final = off + n >= total;
        s_frame[0] = (seq & BLETRACK_FRAME_SEQ_MASK) | (final ? BLETRACK_FRAME_FINAL : 0);
        memcpy(s_frame + 1, msg + off, n);

        int rc;
        int tries = 0;
        do {
            /* mbufs come from NimBLE's preallocated pool, not the heap. */
            struct os_mbuf *om = ble_hs_mbuf_from_flat(s_frame, n + 1);
            rc = om ? ble_gatts_notify_custom(conn, s_tx_handle, om) : BLE_HS_ENOMEM;
            if (rc == BLE_HS_ENOMEM) {
                vTaskDelay(pdMS_TO_TICKS(10)); /* pool empty, let the stack drain */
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

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool from_hex(const char *s, uint8_t *out, size_t n)
{
    if (strlen(s) != 2 * n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        int hi = hexval(s[2 * i]), lo = hexval(s[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = (uint8_t)(hi << 4 | lo);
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

/* HMAC-SHA256 with stack contexts (mbedtls_md_setup would allocate). key <= 64 B. */
static void hmac_sha256(const uint8_t *key, size_t klen, const uint8_t *msg, size_t mlen,
                        uint8_t out[32])
{
    uint8_t k[64] = { 0 };
    uint8_t pad[64];
    uint8_t inner[32];
    mbedtls_sha256_context ctx;

    memcpy(k, key, klen);

    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, pad, 64);
    mbedtls_sha256_update(&ctx, msg, mlen);
    mbedtls_sha256_finish(&ctx, inner);

    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, pad, 64);
    mbedtls_sha256_update(&ctx, inner, 32);
    mbedtls_sha256_finish(&ctx, out);
    mbedtls_sha256_free(&ctx);

    memset(k, 0, sizeof(k));
    memset(pad, 0, sizeof(pad));
}

static bool get_int(const jr_t *r, int p, const char *key, int32_t lo, int32_t hi,
                    int32_t *out, bool *bad)
{
    int i = jr_find(r, p, key);
    if (i < 0) {
        return false;
    }
    int32_t v;
    if (!jr_int(r, i, &v) || v < lo || v > hi) {
        *bad = true;
        return false;
    }
    *out = v;
    return true;
}

/* ------------------------------------------------------------------ */
/* Methods. Each writes its result fields into w, or sets ctx->err.    */

typedef struct {
    uint16_t    conn;
    bool        authed;
    uint8_t     nonce[NONCE_LEN];
    int         err;
    const char *errmsg;
    bool        reboot;     /* restart after the response is sent */
} rpc_ctx_t;

#define FAIL(code, msg) do { ctx->err = (code); ctx->errmsg = (msg); return false; } while (0)

typedef bool (*method_fn)(rpc_ctx_t *ctx, const jr_t *r, int p, jw_t *w);

static bool m_info(rpc_ctx_t *ctx, const jr_t *r, int p, jw_t *w)
{
    const node_config_t *c = node_config();
    jw_kint(w,  "proto",     BLETRACK_PROTO_VERSION);
    jw_kstr(w,  "fw",        esp_app_get_description()->version);
    jw_kstr(w,  "chip",      CONFIG_IDF_TARGET);
    jw_kstr(w,  "board",     board_id());
    jw_kstr(w,  "id",        node_id());
    jw_kstr(w,  "name",      c->name);
    jw_kbool(w, "adopted",   c->adopted);
    jw_kstr(w,  "system_id", c->system_id);
    jw_key(w,   "nonce");
    jw_hex(w,   ctx->nonce, NONCE_LEN);
    jw_kbool(w, "authed",    ctx->authed);
    return true;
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

static bool m_adopt(rpc_ctx_t *ctx, const jr_t *r, int p, jw_t *w)
{
    if (node_config()->adopted) {
        FAIL(ERR_STATE, "already adopted");
    }
    static node_config_t c; /* RPC task only */
    c = *node_config();

    char key_hex[2 * NODE_KEY_LEN + 1];
    if (!jr_str(r, jr_find(r, p, "system_id"), c.system_id, sizeof(c.system_id)) ||
        !c.system_id[0] ||
        !jr_str(r, jr_find(r, p, "key"), key_hex, sizeof(key_hex))) {
        FAIL(ERR_PARAM, "system_id and key required");
    }
    for (const char *s = c.system_id; *s; s++) {
        if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'z') || *s == '-')) {
            FAIL(ERR_PARAM, "system_id: [0-9a-z-] only");
        }
    }
    if (!from_hex(key_hex, c.key, NODE_KEY_LEN)) {
        FAIL(ERR_PARAM, "key: 64 hex chars");
    }
    c.adopted = true;
    if (node_config_save(&c) != ESP_OK) {
        FAIL(ERR_INTERNAL, "save failed");
    }
    ESP_LOGI(TAG, "adopted into system %s", c.system_id);
    set_authed(ctx->conn);
    ble_apply_config();
    /* MQTT topics contain the system id; they're built at boot. */
    ctx->reboot = c.mqtt_uri[0] != '\0';
    jw_kbool(w, "reboot", ctx->reboot);
    return true;
}

static bool m_auth(rpc_ctx_t *ctx, const jr_t *r, int p, jw_t *w)
{
    const node_config_t *c = node_config();
    if (!c->adopted) {
        FAIL(ERR_STATE, "not adopted");
    }
    char mac_hex[65];
    uint8_t got[32];
    if (!jr_str(r, jr_find(r, p, "mac"), mac_hex, sizeof(mac_hex)) ||
        !from_hex(mac_hex, got, sizeof(got))) {
        FAIL(ERR_PARAM, "mac: 64 hex chars");
    }
    uint8_t want[32];
    hmac_sha256(c->key, NODE_KEY_LEN, ctx->nonce, NONCE_LEN, want);
    if (!ct_equal(got, want, sizeof(want))) {
        FAIL(ERR_AUTH, "bad mac");
    }
    set_authed(ctx->conn);
    return true;
}

static bool m_identify(rpc_ctx_t *ctx, const jr_t *r, int p, jw_t *w)
{
    int32_t secs = 5;
    bool bad = false;
    get_int(r, p, "seconds", 0, 120, &secs, &bad);
    if (bad) {
        FAIL(ERR_PARAM, "seconds: 0..120");
    }
    ui_identify((int)secs);
    return true;
}

static bool m_config_get(rpc_ctx_t *ctx, const jr_t *r, int p, jw_t *w)
{
    settings_to_json(w);
    return true;
}

static char s_errbuf[96]; /* RPC task only */

static bool set_from_json(settings_txn_t *t, const setting_t *s, const jr_t *r, int v)
{
    if (s->type == SET_STR) {
        static char buf[NODE_URI_MAX]; /* RPC task only; largest string setting */
        if (!jr_str(r, v, buf, sizeof(buf))) {
            t->error = "text expected";
            return false;
        }
        return settings_set_str(t, s, buf);
    }
    int32_t n;
    bool b;
    if (s->type == SET_BOOL && jr_bool(r, v, &b)) {
        n = b;
    } else if (!(s->decimals ? jr_fixed(r, v, s->decimals, &n) : jr_int(r, v, &n))) {
        t->error = "number expected";
        return false;
    }
    return settings_set_int(t, s, n);
}

static bool m_config_set(rpc_ctx_t *ctx, const jr_t *r, int p, jw_t *w)
{
    if (!jr_is_obj(r, p)) {
        FAIL(ERR_PARAM, "object expected");
    }
    static settings_txn_t t; /* RPC task only */
    static const char *const axes[3] = { "pos.x", "pos.y", "pos.z" };
    settings_begin(&t);
    for (int k = p + 1, n = 0; n < r->t[p].size; n++) {
        char key[40];
        int v = k + 1;
        if (!jr_str(r, k, key, sizeof(key))) {
            FAIL(ERR_PARAM, "bad key");
        }
        if (strcmp(key, "pos") == 0) {
            if (!jr_is_arr(r, v) || r->t[v].size != 3) {
                FAIL(ERR_PARAM, "pos: [x, y, z] in meters");
            }
            for (int i = 0, tt = v + 1; i < 3; i++, tt = jr_skip(r, tt)) {
                int32_t mm;
                if (!jr_fixed(r, tt, 3, &mm) || !settings_set_int(&t, settings_find(axes[i]), mm)) {
                    FAIL(ERR_PARAM, "pos: [x, y, z] in meters");
                }
            }
        } else {
            const setting_t *s = settings_find(key);
            if (!s) {
                snprintf(s_errbuf, sizeof(s_errbuf), "unknown setting: %s", key);
                FAIL(ERR_PARAM, s_errbuf);
            }
            if (!set_from_json(&t, s, r, v)) {
                snprintf(s_errbuf, sizeof(s_errbuf), "%s: %s", key, t.error);
                FAIL(ERR_PARAM, s_errbuf);
            }
        }
        k = jr_skip(r, v);
    }
    bool reboot = false;
    if (!settings_commit(&t, ctx->conn == CONN_MQTT ? SRC_MQTT : SRC_BLE, &reboot)) {
        snprintf(s_errbuf, sizeof(s_errbuf), "%s", t.error ? t.error : "failed");
        FAIL(ERR_PARAM, s_errbuf);
    }
    /* Wi-Fi / MQTT / NTP clients are set up once at boot. */
    ctx->reboot = reboot;
    jw_kbool(w, "reboot", reboot);
    return true;
}

/*
 * Describe the settings so clients can build forms without hardcoding them.
 * Paged: {"offset":N} -> {"total":T,"next":M,"items":[...]}.
 */
static bool m_settings_schema(rpc_ctx_t *ctx, const jr_t *r, int p, jw_t *w)
{
    static const char *const types[] = { "bool", "int", "str", "enum" };
    int32_t off = 0;
    bool bad = false;
    get_int(r, p, "offset", 0, SETTINGS_MAX, &off, &bad);
    if (bad) {
        FAIL(ERR_PARAM, "offset");
    }
    jw_kint(w, "total", settings_count());
    jw_key(w, "items");
    jw_arr(w);
    int i = off;
    for (; i < settings_count() && i < off + 4 && jw_room(w) > 600; i++) {
        const setting_t *s = settings_at(i);
        jw_obj(w);
        jw_kstr(w, "key", s->key);
        jw_kstr(w, "label", s->label);
        jw_kstr(w, "group", s->group);
        jw_kstr(w, "type", types[s->type]);
        if (s->unit) jw_kstr(w, "unit", s->unit);
        if (s->type == SET_INT || s->type == SET_ENUM) {
            jw_key(w, "min"); jw_fixed(w, s->min, s->decimals);
            jw_key(w, "max"); jw_fixed(w, s->max, s->decimals);
            if (s->type == SET_INT) { jw_key(w, "step"); jw_fixed(w, s->step, s->decimals); }
        }
        if (s->type == SET_STR) jw_kint(w, "max_len", s->size - 1);
        if (s->decimals) jw_kint(w, "decimals", s->decimals);
        if (s->flags & SETF_SECRET) jw_kbool(w, "secret", true);
        if (s->apply & SETA_REBOOT) jw_kbool(w, "reboot", true);
        if (!settings_available(s)) jw_kbool(w, "hidden", true);
        if (s->names) {
            jw_key(w, "options");
            jw_arr(w);
            for (int k = 0; k <= s->max - s->min; k++) jw_str(w, s->names[k]);
            jw_arr_end(w);
        }
        if (s->n_presets) {
            jw_key(w, "presets");
            jw_arr(w);
            for (int k = 0; k < s->n_presets; k++) jw_fixed(w, s->presets[k], s->decimals);
            jw_arr_end(w);
        }
        jw_obj_end(w);
    }
    jw_arr_end(w);
    jw_kint(w, "next", i < settings_count() ? i : -1);
    return true;
}

static bool m_wifi_scan(rpc_ctx_t *ctx, const jr_t *r, int p, jw_t *w)
{
    static net_ap_t aps[16]; /* RPC task only */
    int n = net_scan(aps, 16);
    if (n < 0) {
        FAIL(ERR_INTERNAL, "scan failed");
    }
    jw_key(w, "aps");
    jw_arr(w);
    for (int i = 0; i < n; i++) {
        jw_obj(w);
        jw_kstr(w, "ssid", aps[i].ssid);
        jw_kint(w, "rssi", aps[i].rssi);
        jw_kint(w, "ch",   aps[i].channel);
        jw_kint(w, "auth", aps[i].auth);
        jw_obj_end(w);
    }
    jw_arr_end(w);
    return true;
}

static bool m_stats(rpc_ctx_t *ctx, const jr_t *r, int p, jw_t *w)
{
    char ip[16];
    net_ip(ip, sizeof(ip));
    jw_kint(w,  "up",             esp_timer_get_time() / 1000000);
    jw_kint(w,  "heap",           esp_get_free_heap_size());
    jw_kint(w,  "heap_min",       esp_get_minimum_free_heap_size());
    jw_kbool(w, "wifi",           net_connected());
    jw_kint(w,  "wifi_rssi",      net_rssi());
    jw_kstr(w,  "ip",             ip);
    jw_kbool(w, "mqtt",           reporter_connected());
    jw_kint(w,  "adv_per_s",      g_stats.adv_per_s);
    jw_kint(w,  "devices",        g_stats.devices);
    jw_kint(w,  "tracked",        g_stats.tracked);
    jw_kint(w,  "reports_sent",   g_stats.reports_sent);
    jw_kint(w,  "reports_failed", g_stats.reports_failed);
    return true;
}

static bool m_reboot(rpc_ctx_t *ctx, const jr_t *r, int p, jw_t *w)
{
    ctx->reboot = true;
    return true;
}

static bool m_factory_reset(rpc_ctx_t *ctx, const jr_t *r, int p, jw_t *w)
{
    s_restart_factory = true;
    ctx->reboot = true;
    return true;
}

static bool m_ota_start(rpc_ctx_t *ctx, const jr_t *r, int p, jw_t *w)
{
    char sha_hex[65];
    uint8_t sha[32];
    int32_t size = 0;
    bool bad = false;
    if (!get_int(r, p, "size", 1024, 8 * 1024 * 1024, &size, &bad) ||
        !jr_str(r, jr_find(r, p, "sha256"), sha_hex, sizeof(sha_hex)) || !from_hex(sha_hex, sha, 32)) {
        FAIL(ERR_PARAM, "size and sha256 required");
    }
    const char *why = ota_start((size_t)size, sha);
    if (why) {
        FAIL(ERR_STATE, why);
    }
    return true;
}

typedef struct {
    const char *name;
    bool        needs_auth;
    method_fn   fn;
} method_t;

static const method_t s_methods[] = {
    { "info",          false, m_info },
    { "adopt",         false, m_adopt },
    { "auth",          false, m_auth },
    { "identify",      false, m_identify },
    { "config.get",    true,  m_config_get },
    { "config.set",    true,  m_config_set },
    { "settings.schema", true, m_settings_schema },
    { "wifi.scan",     true,  m_wifi_scan },
    { "stats",         true,  m_stats },
    { "reboot",        true,  m_reboot },
    { "factory_reset", true,  m_factory_reset },
    { "ota.start",     true,  m_ota_start },
};

/* ------------------------------------------------------------------ */
/* Worker                                                              */

static void restart_cb(void *arg)
{
    if (s_restart_factory) {
        node_config_factory_reset();
    }
    esp_restart();
}

static bool time_valid(uint64_t *now_ms)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    *now_ms = (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
    return tv.tv_sec > 1700000000;
}

/*
 * MQTT envelope: {"msg":"<request JSON>","mac":"<hex HMAC-SHA256(key, msg)>"}.
 * On success the request is in s_mqtt_msg. Unauthenticated messages are
 * dropped silently.
 */
static bool open_envelope(const char *env, size_t len, size_t *out_len)
{
    const node_config_t *c = node_config();
    jr_t r;
    char mac_hex[65];
    uint8_t got[32], want[32];
    if (!c->adopted || !jr_parse(&r, env, len, s_toks, MAX_TOKENS) || !jr_is_obj(&r, 0) ||
        !jr_str(&r, jr_find(&r, 0, "msg"), s_mqtt_msg, sizeof(s_mqtt_msg)) ||
        !jr_str(&r, jr_find(&r, 0, "mac"), mac_hex, sizeof(mac_hex)) || !from_hex(mac_hex, got, 32)) {
        ESP_LOGW(TAG, "mqtt rpc: malformed envelope");
        return false;
    }
    *out_len = strlen(s_mqtt_msg);
    hmac_sha256(c->key, NODE_KEY_LEN, (const uint8_t *)s_mqtt_msg, *out_len, want);
    if (!ct_equal(got, want, 32)) {
        ESP_LOGW(TAG, "mqtt rpc: bad signature");
        return false;
    }
    return true;
}

static void handle(uint16_t conn, const char *msg, size_t len)
{
    rpc_ctx_t ctx = { 0 };

    if (conn == CONN_MQTT) {
        if (!open_envelope(msg, len, &len)) {
            return;
        }
        msg = s_mqtt_msg;
        ctx.conn = CONN_MQTT;
        ctx.authed = true; /* signed with the system key */
    } else {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        conn_state_t *cs = find_conn(conn);
        bool alive = cs != NULL;
        if (alive) {
            ctx.conn =   cs->conn;
            ctx.authed = cs->authed;
            memcpy(ctx.nonce, cs->nonce, NONCE_LEN);
        }
        xSemaphoreGive(s_lock);
        if (!alive) {
            return;
        }
    }

    jr_t r;
    int32_t id = -1;
    int p = -1;
    char m[24] = "";
    const method_t *meth = NULL;

    if (!jr_parse(&r, msg, len, s_toks, MAX_TOKENS) || !jr_is_obj(&r, 0) ||
        !jr_str(&r, jr_find(&r, 0, "m"), m, sizeof(m))) {
        ctx.err = ERR_PARSE;
        ctx.errmsg = "bad request";
    } else {
        jr_int(&r, jr_find(&r, 0, "id"), &id);
        p = jr_find(&r, 0, "p");
        if (conn == CONN_MQTT) {
            /* Replay protection: strictly increasing timestamps, and close to
             * our clock once SNTP has set it. */
            uint64_t ts = 0, now;
            bool clock = time_valid(&now);
            if (!jr_u64(&r, jr_find(&r, 0, "ts"), &ts) || ts <= s_last_ts ||
                (clock && (ts + 300000 < now || ts > now + 300000))) {
                ESP_LOGW(TAG, "mqtt rpc: stale or replayed request");
                return;
            }
            s_last_ts = ts;
        }
        for (size_t i = 0; i < sizeof(s_methods) / sizeof(s_methods[0]); i++) {
            if (strcmp(s_methods[i].name, m) == 0) {
                meth = &s_methods[i];
                break;
            }
        }
        if (!meth) {
            ctx.err = ERR_METHOD;
            ctx.errmsg = "unknown method";
        } else if (meth->needs_auth && !ctx.authed) {
            ctx.err = ERR_AUTH;
            ctx.errmsg = node_config()->adopted ? "auth required" : "not adopted";
        }
    }

    jw_t w;
    jw_init(&w, s_resp, sizeof(s_resp));
    jw_obj(&w);
    if (id >= 0) {
        jw_kint(&w, "id", id);
    }
    jw_t mark = w; /* rewind point if the method fails */

    bool ok = false;
    if (meth && !ctx.err) {
        ESP_LOGI(TAG, "rpc %s", meth->name);
        jw_key(&w, "r");
        jw_obj(&w);
        ok = meth->fn(&ctx, &r, p, &w);
        jw_obj_end(&w);
        if (ok && w.err) {
            ok = false;
            ctx.err = ERR_INTERNAL;
            ctx.errmsg = "response too large";
        }
    }
    if (!ok) {
        w = mark;
        jw_key(&w, "e");
        jw_obj(&w);
        jw_kint(&w, "code", ctx.err ? ctx.err : ERR_INTERNAL);
        jw_kstr(&w, "msg", ctx.errmsg ? ctx.errmsg : "error");
        jw_obj_end(&w);
    }
    jw_obj_end(&w);

    if (!w.err) {
        if (conn == CONN_MQTT) {
            reporter_publish_rsp(s_resp, w.len);
        } else {
            send_message(conn, s_resp, w.len);
        }
    }
    if (ok && ctx.reboot) {
        /* Give the response time to go out. */
        esp_timer_start_once(s_restart_timer, 500 * 1000);
    }
}

static void rpc_task(void *arg)
{
    rpc_job_t job;
    for (;;) {
        if (xQueueReceive(s_jobs, &job, portMAX_DELAY) == pdTRUE) {
            handle(job.conn, s_slots[job.slot], job.len);
            release_slot(job.slot);
        }
    }
}

bool config_svc_submit_mqtt(const char *data, size_t len)
{
    if (len > MAX_REQ) {
        return false;
    }
    uint8_t slot;
    if (xQueueReceive(s_free, &slot, 0) != pdTRUE) {
        return false; /* busy */
    }
    memcpy(s_slots[slot], data, len);
    s_slots[slot][len] = '\0';
    rpc_job_t job = { .conn = CONN_MQTT, .slot = slot, .len = (uint16_t)len };
    xQueueSend(s_jobs, &job, 0);
    return true;
}

void config_svc_start(void)
{
    esp_timer_create_args_t ta = { .callback = restart_cb, .name = "restart" };
    ESP_ERROR_CHECK(esp_timer_create(&ta, &s_restart_timer));

    /* wifi.scan blocks for a few seconds; this task absorbs it. */
    xTaskCreateStatic(rpc_task, "rpc", RPC_STACK, NULL, 4, s_stack, &s_task);
}
