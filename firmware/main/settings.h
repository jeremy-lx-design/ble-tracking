/*
 * Settings: the single source of truth for everything a user can change.
 *
 * The registry (settings.c) describes each setting once: key, label, group,
 * type, range, presets, flags and how it takes effect. Values live in
 * node_config_t. Every connector (BLE / MQTT RPC, OSC, buttons, touch,
 * screens) reads through settings_get_*() and writes through a transaction:
 *
 *     static settings_txn_t t;
 *     settings_begin(&t);
 *     settings_set_int(&t, settings_find("scan.active"), 1);
 *     bool reboot;
 *     if (!settings_commit(&t, SRC_LOCAL, &reboot)) ... t.error ...
 *
 * Commit validates, merges only the changed settings into the current config
 * (so concurrent writers don't clobber each other), persists, applies (BLE,
 * status, ...) and notifies listeners (screens refresh, MQTT republishes).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "node_config.h"

typedef enum { SET_BOOL, SET_INT, SET_STR, SET_ENUM } set_type_t;

/* flags */
#define SETF_SECRET   0x01 /* write-only: readers only learn whether it's set */
#define SETF_NO_LOCAL 0x02 /* not editable on the device itself (needs text entry) */
#define SETF_LAN      0x04 /* may be changed by unauthenticated LAN connectors (OSC) */
#define SETF_DISPLAY  0x08 /* only meaningful on boards with a screen */

/* how a change takes effect */
#define SETA_BLE    0x01 /* advertising / scanning reconfigured live */
#define SETA_STATUS 0x02 /* status message republished */
#define SETA_REBOOT 0x04 /* needs a restart (Wi-Fi, MQTT, ...) */

typedef struct {
    const char *key;      /* "scan.active": wire name, stable */
    const char *label;    /* "Active scan": for menus */
    const char *group;    /* "Scanning" */
    const char *unit;     /* "ms", "dBm", "m", "%" or NULL */
    uint8_t type;         /* set_type_t */
    uint8_t flags;
    uint8_t apply;
    uint8_t decimals;     /* SET_INT: stored value / 10^decimals is shown */
    uint16_t offset;      /* in node_config_t */
    uint8_t size;         /* field size (string capacity for SET_STR) */
    bool is_signed;
    int32_t min, max, step;
    const char *const *names;  /* SET_ENUM: label for each value min..max */
    const int32_t *presets;    /* suggested values for on-device editing */
    uint8_t n_presets;
} setting_t;

typedef enum { SRC_BOOT, SRC_BLE, SRC_MQTT, SRC_LOCAL, SRC_OSC } set_src_t;

#define SETTINGS_MAX 64

void settings_init(void);

int settings_count(void);
const setting_t *settings_at(int i);
const setting_t *settings_find(const char *key);
int settings_index(const setting_t *s);

/* Whether this board shows the setting at all (e.g. display settings need a screen). */
bool settings_available(const setting_t *s);

/* Current values. */
int32_t settings_get_int(const setting_t *s);     /* SET_BOOL / SET_INT / SET_ENUM */
const char *settings_get_str(const setting_t *s); /* SET_STR; "" for secrets */
bool settings_is_set(const setting_t *s);         /* SET_STR not empty */

/* Human readable value: "On", "100 ms", "1.250 m", "(set)". */
void settings_format(const setting_t *s, int32_t v, char *buf, int cap);
void settings_format_current(const setting_t *s, char *buf, int cap);

/* Next / previous value for on-device editing (presets, else step), wrapping. */
int32_t settings_next(const setting_t *s, int32_t v, int dir);

typedef struct {
    node_config_t cfg;
    uint32_t changed[(SETTINGS_MAX + 31) / 32];
    const char *error;
} settings_txn_t;

void settings_begin(settings_txn_t *t);
bool settings_set_int(settings_txn_t *t, const setting_t *s, int32_t v);
bool settings_set_str(settings_txn_t *t, const setting_t *s, const char *v);
bool settings_txn_changed(const settings_txn_t *t, const setting_t *s);

/*
 * Validate, persist, apply, notify. On failure returns false with t->error.
 * *reboot (may be NULL) tells the caller a restart is needed; schedule it
 * (settings_reboot_later) once any response has been sent.
 */
bool settings_commit(settings_txn_t *t, set_src_t src, bool *reboot);

/* Listeners: called after every successful commit, in the committing task. */
typedef void (*settings_cb_t)(const uint32_t *changed, set_src_t src, void *ctx);
void settings_subscribe(settings_cb_t cb, void *ctx);

/* All settings as JSON object members (secrets as "<key>_set": bool, plus "pos": [x,y,z]). */
struct jw;
void settings_to_json(struct jw *w);

/* Restart after ms (lets a response or a "restarting" screen go out first). */
void settings_reboot_later(int ms);
