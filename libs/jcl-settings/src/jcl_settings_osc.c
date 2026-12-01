/*
 * OSC connector (UDP, port = osc.port setting, 0 = off).
 *
 *   <prefix>/set/<key> <value>          change a setting (i, f, s, T, F)
 *   <prefix>/get/<key>                  reply <prefix>/value/<key> <value>
 *   <prefix>/get                        reply every setting
 *   <prefix>/identify [seconds]
 *
 * Insert a device id or name after <prefix>/ to address one device when
 * broadcasting: /bletrack/bletrack-1a2b/set/scan.active T.
 * OSC has no authentication, so only settings flagged JCL_SETF_LAN can be changed
 * (no network, MQTT or naming settings). Replies go to the sender's address.
 */
#include "jcl_settings_osc.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "jcl_esp_base.h"
#include "jcl_settings.h"
#include "jcl_no_heap.h"

static const char *TAG = "osc";

#define OSC_STACK 4096
#define PKT_MAX   512

static StackType_t s_stack[OSC_STACK];
static StaticTask_t s_task;
static int s_sock = -1;
static uint8_t s_rx[PKT_MAX], s_tx[PKT_MAX];
static const jcl_settings_osc_cfg_t *s_cfg;
static char s_root[40]; /* "<prefix>/" */
static size_t s_root_len;

static int pad4(int n)
{
    return (n + 3) & ~3;
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = v >> 24;
    p[1] = v >> 16;
    p[2] = v >> 8;
    p[3] = v;
}

/* Appends a padded OSC string; returns new length or -1. */
static int put_str(uint8_t *b, int n, const char *s)
{
    int l = (int)strlen(s) + 1, e = n + pad4(l);
    if (e > PKT_MAX) return -1;
    memset(b + n, 0, e - n);
    memcpy(b + n, s, l);
    return e;
}

static void reply(const struct sockaddr_in *to, const char *addr, const jcl_setting_t *s)
{
    int n = put_str(s_tx, 0, addr);
    if (n < 0) return;
    char tag[4] = { ',', 0, 0, 0 };
    char val[256];
    if (s->type == JCL_SET_STR) {
        tag[1] = 's';
        snprintf(val, sizeof(val), "%s", jcl_settings_get_str(s));
    } else if (s->type == JCL_SET_BOOL) {
        tag[1] = jcl_settings_get_int(s) ? 'T' : 'F';
    } else {
        tag[1] = s->decimals ? 'f' : 'i';
    }
    n = put_str(s_tx, n, tag);
    if (n < 0) return;
    if (tag[1] == 's') {
        n = put_str(s_tx, n, val);
    } else if (tag[1] == 'i' || tag[1] == 'f') {
        if (n + 4 > PKT_MAX) return;
        int32_t v = jcl_settings_get_int(s);
        if (tag[1] == 'f') {
            float f = (float)v;
            for (int i = 0; i < s->decimals; i++) f /= 10.0f;
            uint32_t bits;
            memcpy(&bits, &f, 4);
            put32(s_tx + n, bits);
        } else {
            put32(s_tx + n, (uint32_t)v);
        }
        n += 4;
    }
    if (n > 0) sendto(s_sock, s_tx, n, 0, (const struct sockaddr *)to, sizeof(*to));
}

static void reply_error(const struct sockaddr_in *to, const char *msg)
{
    char a[48];
    snprintf(a, sizeof(a), "%serror", s_root);
    int n = put_str(s_tx, 0, a);
    if (n >= 0) n = put_str(s_tx, n, ",s");
    if (n >= 0) n = put_str(s_tx, n, msg);
    if (n > 0) sendto(s_sock, s_tx, n, 0, (const struct sockaddr *)to, sizeof(*to));
}

static void handle(int len, const struct sockaddr_in *from)
{
    /* address */
    const char *addr = (const char *)s_rx;
    int alen = (int)strnlen(addr, len);
    if (alen >= len || strncmp(addr, s_root, s_root_len) != 0) return;
    int p = pad4(alen + 1);
    const char *tags = "";
    if (p < len && s_rx[p] == ',') {
        tags = (const char *)s_rx + p + 1;
        int tl = (int)strnlen((const char *)s_rx + p, len - p);
        p += pad4(tl + 1);
    }

    /* optional node selector */
    const char *rest = addr + s_root_len;
    const char *slash = strchr(rest, '/');
    size_t seg = slash ? (size_t)(slash - rest) : strlen(rest);
    bool verb = (seg == 3 && (!strncmp(rest, "set", 3) || !strncmp(rest, "get", 3))) ||
                (seg == 8 && !strncmp(rest, "identify", 8));
    if (!verb) {
        const char *name = s_cfg->name(), *id = s_cfg->id();
        bool me = (seg == strlen(id) && !strncmp(rest, id, seg)) ||
                  (seg == strlen(name) && !strncmp(rest, name, seg));
        if (!me || !slash) return; /* for another node */
        rest = slash + 1;
    }

    char out[64];
    if (!strncmp(rest, "identify", 8)) {
        int secs = 10;
        if (tags[0] == 'i' && p + 4 <= len) secs = (int)be32(s_rx + p);
        if (s_cfg->identify) s_cfg->identify(secs < 1 ? 1 : secs > 120 ? 120 : secs);
        return;
    }
    if (!strcmp(rest, "get")) {
        for (int i = 0; i < jcl_settings_count(); i++) {
            const jcl_setting_t *s = jcl_settings_at(i);
            if (s->flags & JCL_SETF_SECRET) continue;
            snprintf(out, sizeof(out), "%svalue/%s", s_root, s->key);
            reply(from, out, s);
        }
        return;
    }
    bool is_set = !strncmp(rest, "set/", 4);
    if (!is_set && strncmp(rest, "get/", 4)) return;
    const jcl_setting_t *s = jcl_settings_find(rest + 4);
    if (!s) {
        snprintf(out, sizeof(out), "unknown setting %.40s", rest + 4);
        reply_error(from, out);
        return;
    }
    snprintf(out, sizeof(out), "%svalue/%s", s_root, s->key);
    if (!is_set) {
        if (!(s->flags & JCL_SETF_SECRET)) reply(from, out, s);
        return;
    }
    if (!(s->flags & JCL_SETF_LAN)) {
        snprintf(out, sizeof(out), "%s can't be changed over OSC", s->key);
        reply_error(from, out);
        return;
    }
    static jcl_settings_txn_t t; /* osc task only */
    jcl_settings_begin(&t);
    bool ok = false;
    char tag = tags[0];
    if (tag == 'T' || tag == 'F') {
        ok = jcl_settings_set_int(&t, s, tag == 'T');
    } else if ((tag == 'i' || tag == 'f') && p + 4 <= len) {
        uint32_t raw = be32(s_rx + p);
        int32_t v;
        if (tag == 'i') {
            v = (int32_t)raw;
            for (int i = 0; i < s->decimals; i++) v *= 10;
        } else {
            float f;
            memcpy(&f, &raw, 4);
            for (int i = 0; i < s->decimals; i++) f *= 10.0f;
            v = (int32_t)(f < 0 ? f - 0.5f : f + 0.5f);
        }
        ok = jcl_settings_set_int(&t, s, v);
    } else if (tag == 's' && s->type == JCL_SET_STR) {
        ok = jcl_settings_set_str(&t, s, (const char *)s_rx + p);
    } else {
        t.error = "unsupported argument type";
    }
    bool reboot = false;
    if (ok && jcl_settings_commit(&t, JCL_SRC_OSC, &reboot)) {
        reply(from, out, s);
        if (reboot) jcl_reboot_later(500);
    } else {
        snprintf(out, sizeof(out), "%s: %s", s->key, t.error ? t.error : "failed");
        reply_error(from, out);
    }
}

static void osc_task(void *arg)
{
    for (;;) {
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        int n = recvfrom(s_sock, s_rx, sizeof(s_rx) - 1, 0, (struct sockaddr *)&from, &fl);
        if (n <= 0) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        s_rx[n] = 0;
        handle(n, &from);
    }
}

void jcl_settings_osc_start(const jcl_settings_osc_cfg_t *cfg)
{
    s_cfg = cfg;
    s_root_len = (size_t)snprintf(s_root, sizeof(s_root), "%s/", cfg->prefix);
    uint16_t port = cfg->port;
    if (!port) return;
    s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (s_sock < 0 || bind(s_sock, (struct sockaddr *)&a, sizeof(a)) < 0) {
        ESP_LOGE(TAG, "can't listen on UDP %u", port);
        return;
    }
    xTaskCreateStatic(osc_task, "osc", OSC_STACK, NULL, 4, s_stack, &s_task);
    ESP_LOGI(TAG, "listening on UDP %u", port);
}
