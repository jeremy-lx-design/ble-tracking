/*
 * jcl-settings: one source of truth for everything a user can change.
 *
 * The application describes its settings once, in a table (key, label,
 * group, type, range, presets, flags, how a change takes effect), pointing
 * into its own config struct. Every connector reads through
 * jcl_settings_get_*() and writes through a transaction:
 *
 *     static jcl_settings_txn_t t;
 *     jcl_settings_begin(&t);
 *     jcl_settings_set_int(&t, jcl_settings_find("scan.active"), 1);
 *     bool reboot;
 *     if (!jcl_settings_commit(&t, JCL_SRC_LOCAL, &reboot)) ... t.error ...
 *
 * Commit validates, merges only the changed settings into the current config
 * (concurrent writers don't clobber each other), persists, applies and
 * notifies listeners. Connectors included: RPC (config.get / config.set /
 * settings.schema over jcl-devrpc) and OSC (jcl_settings_osc.h).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { JCL_SET_BOOL, JCL_SET_INT, JCL_SET_STR, JCL_SET_ENUM } jcl_set_type_t;

/* flags */
#define JCL_SETF_SECRET   0x01 /* write-only: readers only learn whether it's set */
#define JCL_SETF_NO_LOCAL 0x02 /* not editable on the device itself (needs text entry) */
#define JCL_SETF_LAN      0x04 /* may be changed by unauthenticated LAN connectors (OSC) */
#define JCL_SETF_DISPLAY  0x08 /* only meaningful on devices with a screen */
#define JCL_SETF_NO_JSON  0x10 /* left out of config.get (the app writes it its own way) */

/* apply: bits 0..6 are the application's; this one is reserved */
#define JCL_SETA_REBOOT   0x80 /* needs a restart */

#define JCL_SETTINGS_MAX       64
#ifndef JCL_SETTINGS_STORE_MAX
#define JCL_SETTINGS_STORE_MAX 768 /* bytes: largest config struct supported */
#endif

typedef struct {
    const char *key;      /* "scan.active": wire name, stable */
    const char *label;    /* "Active scan": for menus */
    const char *group;    /* "Scanning" */
    const char *unit;     /* "ms", "dBm", "m", "%" or NULL */
    uint8_t type;         /* jcl_set_type_t */
    uint8_t flags;
    uint8_t apply;
    uint8_t decimals;     /* JCL_SET_INT: stored value / 10^decimals is shown */
    uint16_t offset;      /* in the config struct */
    uint8_t size;         /* field size (string capacity for JCL_SET_STR) */
    bool is_signed;
    int32_t min, max, step;
    const char *const *names;  /* JCL_SET_ENUM: label for each value min..max */
    const int32_t *presets;    /* suggested values for on-device editing */
    uint8_t n_presets;
    const char *zero_label;    /* shown instead of 0 ("Off", "Never"), or NULL */
} jcl_setting_t;

/* Helpers for tables over a config struct type T. */
#define JCL_SET_FIELD(T, f) .offset = offsetof(T, f), .size = sizeof(((T *)0)->f), \
                            .is_signed = ((__typeof__(((T *)0)->f))-1 < 0)
#define JCL_SET_STRF(T, f)  .offset = offsetof(T, f), .size = sizeof(((T *)0)->f)
#define JCL_SET_PRESETS(a)  .presets = a, .n_presets = sizeof(a) / sizeof(a[0])

typedef enum { JCL_SRC_BOOT, JCL_SRC_BLE, JCL_SRC_MQTT, JCL_SRC_LOCAL, JCL_SRC_OSC } jcl_set_src_t;

typedef struct {
    uint8_t store[JCL_SETTINGS_STORE_MAX];
    uint32_t changed[(JCL_SETTINGS_MAX + 31) / 32];
    uint32_t given[(JCL_SETTINGS_MAX + 31) / 32]; /* set by the caller, before merge */
    const char *error;
} jcl_settings_txn_t;

struct jw;
struct jr;

typedef struct {
    const jcl_setting_t *table;
    int count;
    size_t store_size;                       /* sizeof the config struct */
    const void *(*current)(void);            /* current config */
    bool (*save)(const void *store);         /* persist a whole config */
    /* optional */
    const char *(*validate)(const void *store);
    /* adjust merged before saving (derived values); mark what you change */
    void (*derive)(jcl_settings_txn_t *t, void *merged, const void *before);
    void (*apply)(uint8_t apply, jcl_set_src_t src); /* after saving: apply the app's bits */
    bool (*available)(const jcl_setting_t *s);       /* hide settings this device can't use */
    void (*json_extra)(struct jw *w);                /* first members of config.get */
    /* config.set keys that aren't settings (e.g. "pos": [x,y,z]); true if handled */
    bool (*set_extra)(jcl_settings_txn_t *t, const char *key, const struct jr *r, int tok);
} jcl_settings_cfg_t;

/* Once at boot. cfg must stay valid. */
void jcl_settings_init(const jcl_settings_cfg_t *cfg);
const jcl_settings_cfg_t *jcl_settings_cfg(void);

int jcl_settings_count(void);
const jcl_setting_t *jcl_settings_at(int i);
const jcl_setting_t *jcl_settings_find(const char *key);
int jcl_settings_index(const jcl_setting_t *s);
bool jcl_settings_available(const jcl_setting_t *s);

/* Current values. */
int32_t jcl_settings_get_int(const jcl_setting_t *s);     /* BOOL / INT / ENUM */
const char *jcl_settings_get_str(const jcl_setting_t *s); /* STR; "" for secrets */
bool jcl_settings_is_set(const jcl_setting_t *s);         /* STR not empty */
int32_t jcl_settings_int(const char *key);                /* by key, 0 if unknown */

/* Human readable value: "On", "100 ms", "1.250 m", "(set)". */
void jcl_settings_format(const jcl_setting_t *s, int32_t v, char *buf, int cap);
void jcl_settings_format_current(const jcl_setting_t *s, char *buf, int cap);

/* Next / previous value for on-device editing (presets, else step), wrapping. */
int32_t jcl_settings_next(const jcl_setting_t *s, int32_t v, int dir);

void jcl_settings_begin(jcl_settings_txn_t *t);
bool jcl_settings_set_int(jcl_settings_txn_t *t, const jcl_setting_t *s, int32_t v);
bool jcl_settings_set_str(jcl_settings_txn_t *t, const jcl_setting_t *s, const char *v);
bool jcl_settings_txn_changed(const jcl_settings_txn_t *t, const jcl_setting_t *s);
bool jcl_settings_txn_given(const jcl_settings_txn_t *t, const jcl_setting_t *s);
void jcl_settings_mark(jcl_settings_txn_t *t, const jcl_setting_t *s);

/*
 * Validate, persist, apply, notify. On failure returns false with t->error.
 * *reboot (may be NULL): a restart is needed; schedule it once any response is out.
 */
bool jcl_settings_commit(jcl_settings_txn_t *t, jcl_set_src_t src, bool *reboot);

/* Listeners: called after every successful commit, in the committing task. */
typedef void (*jcl_settings_cb_t)(const uint32_t *changed, jcl_set_src_t src, void *ctx);
void jcl_settings_subscribe(jcl_settings_cb_t cb, void *ctx);

/* All settings as JSON object members (secrets as "<key>_set": bool). */
void jcl_settings_to_json(struct jw *w);

/* Register config.get / config.set / settings.schema (jcl-devrpc). */
void jcl_settings_register_rpc(void);

#ifdef __cplusplus
}
#endif
