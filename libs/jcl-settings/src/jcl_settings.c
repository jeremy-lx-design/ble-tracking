#include "jcl_settings.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "jcl_json.h"
#include "jcl_no_heap.h"

static const char *TAG = "settings";

#define MAX_LISTENERS 8

static const jcl_settings_cfg_t *s_cfg;
static SemaphoreHandle_t s_lock;
static StaticSemaphore_t s_lock_buf;
static struct { jcl_settings_cb_t cb; void *ctx; } s_listeners[MAX_LISTENERS];
static int s_n_listeners;

void jcl_settings_init(const jcl_settings_cfg_t *cfg)
{
    s_cfg = cfg;
    configASSERT(cfg->count <= JCL_SETTINGS_MAX && cfg->store_size <= JCL_SETTINGS_STORE_MAX);
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
}

const jcl_settings_cfg_t *jcl_settings_cfg(void)
{
    return s_cfg;
}

int jcl_settings_count(void)
{
    return s_cfg->count;
}

const jcl_setting_t *jcl_settings_at(int i)
{
    return i >= 0 && i < s_cfg->count ? &s_cfg->table[i] : NULL;
}

const jcl_setting_t *jcl_settings_find(const char *key)
{
    for (int i = 0; i < s_cfg->count; i++) {
        if (strcmp(s_cfg->table[i].key, key) == 0) {
            return &s_cfg->table[i];
        }
    }
    return NULL;
}

int jcl_settings_index(const jcl_setting_t *s)
{
    return (int)(s - s_cfg->table);
}

bool jcl_settings_available(const jcl_setting_t *s)
{
    return s_cfg->available ? s_cfg->available(s) : true;
}

/* ---- field access ------------------------------------------------ */

static int32_t load(const void *c, const jcl_setting_t *s)
{
    const uint8_t *p = (const uint8_t *)c + s->offset;
    switch (s->size) {
    case 1: return s->is_signed ? *(const int8_t *)p : *(const uint8_t *)p;
    case 2: return s->is_signed ? *(const int16_t *)p : *(const uint16_t *)p;
    default: return *(const int32_t *)p;
    }
}

static void store(void *c, const jcl_setting_t *s, int32_t v)
{
    uint8_t *p = (uint8_t *)c + s->offset;
    switch (s->size) {
    case 1:
        if (s->type == JCL_SET_BOOL) *(bool *)p = v != 0;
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

int32_t jcl_settings_get_int(const jcl_setting_t *s)
{
    return load(s_cfg->current(), s);
}

int32_t jcl_settings_int(const char *key)
{
    const jcl_setting_t *s = jcl_settings_find(key);
    return s ? jcl_settings_get_int(s) : 0;
}

const char *jcl_settings_get_str(const jcl_setting_t *s)
{
    if (s->flags & JCL_SETF_SECRET) {
        return "";
    }
    return (const char *)s_cfg->current() + s->offset;
}

bool jcl_settings_is_set(const jcl_setting_t *s)
{
    return ((const char *)s_cfg->current() + s->offset)[0] != '\0';
}

void jcl_settings_format(const jcl_setting_t *s, int32_t v, char *buf, int cap)
{
    switch (s->type) {
    case JCL_SET_BOOL:
        snprintf(buf, cap, "%s", v ? "On" : "Off");
        return;
    case JCL_SET_ENUM:
        snprintf(buf, cap, "%s", v >= s->min && v <= s->max ? s->names[v - s->min] : "?");
        return;
    case JCL_SET_INT: {
        if (s->zero_label && v == 0) {
            snprintf(buf, cap, "%s", s->zero_label);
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

void jcl_settings_format_current(const jcl_setting_t *s, char *buf, int cap)
{
    if (s->type == JCL_SET_STR) {
        if (s->flags & JCL_SETF_SECRET) {
            snprintf(buf, cap, "%s", jcl_settings_is_set(s) ? "(set)" : "(not set)");
        } else {
            const char *v = jcl_settings_get_str(s);
            snprintf(buf, cap, "%s", v[0] ? v : "-");
        }
        return;
    }
    jcl_settings_format(s, jcl_settings_get_int(s), buf, cap);
}

int32_t jcl_settings_next(const jcl_setting_t *s, int32_t v, int dir)
{
    if (s->type == JCL_SET_BOOL) {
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

void jcl_settings_mark(jcl_settings_txn_t *t, const jcl_setting_t *s)
{
    int i = jcl_settings_index(s);
    t->changed[i / 32] |= 1u << (i % 32);
}

static bool is_marked(const uint32_t *bits, int i)
{
    return bits[i / 32] & (1u << (i % 32));
}

void jcl_settings_begin(jcl_settings_txn_t *t)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(t->store, s_cfg->current(), s_cfg->store_size);
    xSemaphoreGive(s_lock);
    memset(t->changed, 0, sizeof(t->changed));
    memset(t->given, 0, sizeof(t->given));
    t->error = NULL;
}

bool jcl_settings_txn_changed(const jcl_settings_txn_t *t, const jcl_setting_t *s)
{
    return is_marked(t->changed, jcl_settings_index(s));
}

bool jcl_settings_txn_given(const jcl_settings_txn_t *t, const jcl_setting_t *s)
{
    return is_marked(t->given, jcl_settings_index(s));
}

bool jcl_settings_set_int(jcl_settings_txn_t *t, const jcl_setting_t *s, int32_t v)
{
    if (!s || s->type == JCL_SET_STR) {
        t->error = "not a number setting";
        return false;
    }
    if (s->type == JCL_SET_BOOL) {
        v = v != 0;
    } else if (v < s->min || v > s->max) {
        t->error = "out of range";
        return false;
    }
    store(t->store, s, v);
    jcl_settings_mark(t, s);
    return true;
}

bool jcl_settings_set_str(jcl_settings_txn_t *t, const jcl_setting_t *s, const char *v)
{
    if (!s || s->type != JCL_SET_STR) {
        t->error = "not a text setting";
        return false;
    }
    size_t n = strlen(v);
    if (n >= s->size) {
        t->error = "too long";
        return false;
    }
    char *dst = (char *)t->store + s->offset;
    memcpy(dst, v, n + 1);
    jcl_settings_mark(t, s);
    return true;
}

bool jcl_settings_commit(jcl_settings_txn_t *t, jcl_set_src_t src, bool *reboot)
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

    static uint8_t merged[JCL_SETTINGS_STORE_MAX], before[JCL_SETTINGS_STORE_MAX]; /* under s_lock */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(merged, s_cfg->current(), s_cfg->store_size);
    memcpy(before, merged, s_cfg->store_size);
    memcpy(t->given, t->changed, sizeof(t->given));
    uint8_t apply = 0;
    for (int i = 0; i < s_cfg->count; i++) {
        if (!is_marked(t->changed, i)) continue;
        const jcl_setting_t *s = &s_cfg->table[i];
        bool differs = s->type == JCL_SET_STR
                           ? strcmp((char *)merged + s->offset, (char *)t->store + s->offset) != 0
                           : load(t->store, s) != load(merged, s);
        memcpy(merged + s->offset, t->store + s->offset, s->size);
        if (!differs) {
            t->changed[i / 32] &= ~(1u << (i % 32)); /* no-op: don't apply or notify */
            continue;
        }
        apply |= s->apply;
    }
    if (s_cfg->derive) {
        s_cfg->derive(t, merged, before);
    }
    const char *err = s_cfg->validate ? s_cfg->validate(merged) : NULL;
    if (!err && apply == 0) {
        any = false;
        for (size_t i = 0; i < sizeof(t->changed) / sizeof(t->changed[0]); i++) any |= t->changed[i] != 0;
        if (!any) {
            xSemaphoreGive(s_lock);
            return true; /* nothing actually changed */
        }
    }
    if (!err && !s_cfg->save(merged)) {
        err = "save failed";
    }
    xSemaphoreGive(s_lock);
    if (err) {
        t->error = err;
        return false;
    }
    ESP_LOGI(TAG, "committed (source %d, apply 0x%02x)", src, apply);

    if (s_cfg->apply) {
        s_cfg->apply(apply, src);
    }
    if (reboot) *reboot = (apply & JCL_SETA_REBOOT) != 0;
    for (int i = 0; i < s_n_listeners; i++) {
        s_listeners[i].cb(t->changed, src, s_listeners[i].ctx);
    }
    return true;
}

void jcl_settings_to_json(jw_t *w)
{
    if (s_cfg->json_extra) {
        s_cfg->json_extra(w);
    }
    for (int i = 0; i < s_cfg->count; i++) {
        const jcl_setting_t *s = &s_cfg->table[i];
        if (s->flags & JCL_SETF_NO_JSON) continue;
        if (s->type == JCL_SET_STR) {
            if (s->flags & JCL_SETF_SECRET) {
                char k[40];
                snprintf(k, sizeof(k), "%s_set", s->key);
                jw_kbool(w, k, jcl_settings_is_set(s));
            } else {
                jw_kstr(w, s->key, jcl_settings_get_str(s));
            }
        } else if (s->type == JCL_SET_BOOL) {
            jw_kbool(w, s->key, jcl_settings_get_int(s) != 0);
        } else if (s->decimals) {
            jw_key(w, s->key);
            jw_fixed(w, jcl_settings_get_int(s), s->decimals);
        } else {
            jw_kint(w, s->key, jcl_settings_get_int(s));
        }
    }
}

void jcl_settings_subscribe(jcl_settings_cb_t cb, void *ctx)
{
    if (s_n_listeners < MAX_LISTENERS) {
        s_listeners[s_n_listeners].cb = cb;
        s_listeners[s_n_listeners].ctx = ctx;
        s_n_listeners++;
    }
}
