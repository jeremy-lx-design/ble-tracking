/* config.get / config.set / settings.schema over jcl-devrpc. */
#include <stdio.h>
#include <string.h>

#include "jcl_rpc.h"
#include "jcl_settings.h"
#include "jcl_no_heap.h"

#define FAIL(code, msg) JCL_RPC_FAIL(ctx, code, msg)

static bool m_config_get(jcl_rpc_ctx_t *ctx, const jr_t *r, int p, jw_t *w)
{
    jcl_settings_to_json(w);
    return true;
}

static char s_errbuf[96]; /* RPC task only */

static bool set_from_json(jcl_settings_txn_t *t, const jcl_setting_t *s, const jr_t *r, int v)
{
    if (s->type == JCL_SET_STR) {
        static char buf[256]; /* RPC task only; largest string setting */
        if (!jr_str(r, v, buf, sizeof(buf))) {
            t->error = "text expected";
            return false;
        }
        return jcl_settings_set_str(t, s, buf);
    }
    int32_t n;
    bool b;
    if (s->type == JCL_SET_BOOL && jr_bool(r, v, &b)) {
        n = b;
    } else if (!(s->decimals ? jr_fixed(r, v, s->decimals, &n) : jr_int(r, v, &n))) {
        t->error = "number expected";
        return false;
    }
    return jcl_settings_set_int(t, s, n);
}

static bool m_config_set(jcl_rpc_ctx_t *ctx, const jr_t *r, int p, jw_t *w)
{
    if (!jr_is_obj(r, p)) {
        FAIL(JCL_RPC_ERR_PARAM, "object expected");
    }
    static jcl_settings_txn_t t; /* RPC task only */
    jcl_settings_begin(&t);
    const jcl_settings_cfg_t *cfg = jcl_settings_cfg();
    for (int k = p + 1, n = 0; n < r->t[p].size; n++) {
        char key[40];
        int v = k + 1;
        if (!jr_str(r, k, key, sizeof(key))) {
            FAIL(JCL_RPC_ERR_PARAM, "bad key");
        }
        const jcl_setting_t *s = jcl_settings_find(key);
        if (!s && cfg->set_extra && cfg->set_extra(&t, key, r, v)) {
            if (t.error) {
                snprintf(s_errbuf, sizeof(s_errbuf), "%s", t.error);
                FAIL(JCL_RPC_ERR_PARAM, s_errbuf);
            }
        } else if (!s) {
            snprintf(s_errbuf, sizeof(s_errbuf), "unknown setting: %s", key);
            FAIL(JCL_RPC_ERR_PARAM, s_errbuf);
        } else if (!set_from_json(&t, s, r, v)) {
            snprintf(s_errbuf, sizeof(s_errbuf), "%s: %s", key, t.error);
            FAIL(JCL_RPC_ERR_PARAM, s_errbuf);
        }
        k = jr_skip(r, v);
    }
    bool reboot = false;
    if (!jcl_settings_commit(&t, ctx->conn == JCL_RPC_CONN_MQTT ? JCL_SRC_MQTT : JCL_SRC_BLE, &reboot)) {
        snprintf(s_errbuf, sizeof(s_errbuf), "%s", t.error ? t.error : "failed");
        FAIL(JCL_RPC_ERR_PARAM, s_errbuf);
    }
    ctx->reboot = reboot;
    jw_kbool(w, "reboot", reboot);
    return true;
}

/*
 * Describe the settings so clients can build forms without hardcoding them.
 * Paged: {"offset":N} -> {"total":T,"next":M,"items":[...]}.
 */
static bool m_settings_schema(jcl_rpc_ctx_t *ctx, const jr_t *r, int p, jw_t *w)
{
    static const char *const types[] = { "bool", "int", "str", "enum" };
    int32_t off = 0;
    bool bad = false;
    jcl_rpc_get_int(r, p, "offset", 0, JCL_SETTINGS_MAX, &off, &bad);
    if (bad) {
        FAIL(JCL_RPC_ERR_PARAM, "offset");
    }
    int count = jcl_settings_count();
    jw_kint(w, "total", count);
    jw_key(w, "items");
    jw_arr(w);
    int i = off;
    for (; i < count && i < off + 4 && jw_room(w) > 600; i++) {
        const jcl_setting_t *s = jcl_settings_at(i);
        jw_obj(w);
        jw_kstr(w, "key", s->key);
        jw_kstr(w, "label", s->label);
        jw_kstr(w, "group", s->group);
        jw_kstr(w, "type", types[s->type]);
        if (s->unit) jw_kstr(w, "unit", s->unit);
        if (s->type == JCL_SET_INT || s->type == JCL_SET_ENUM) {
            jw_key(w, "min"); jw_fixed(w, s->min, s->decimals);
            jw_key(w, "max"); jw_fixed(w, s->max, s->decimals);
            if (s->type == JCL_SET_INT) { jw_key(w, "step"); jw_fixed(w, s->step, s->decimals); }
        }
        if (s->type == JCL_SET_STR) jw_kint(w, "max_len", s->size - 1);
        if (s->decimals) jw_kint(w, "decimals", s->decimals);
        if (s->flags & JCL_SETF_SECRET) jw_kbool(w, "secret", true);
        if (s->apply & JCL_SETA_REBOOT) jw_kbool(w, "reboot", true);
        if (!jcl_settings_available(s)) jw_kbool(w, "hidden", true);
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
    jw_kint(w, "next", i < count ? i : -1);
    return true;
}

static const jcl_rpc_method_t k_methods[] = {
    { "config.get",      true, m_config_get },
    { "config.set",      true, m_config_set },
    { "settings.schema", true, m_settings_schema },
};

void jcl_settings_register_rpc(void)
{
    jcl_rpc_register(k_methods, sizeof(k_methods) / sizeof(k_methods[0]));
}
