/*
 * Decoder for Apple's BLE manufacturer data (company 0x004C): Continuity
 * messages and Find My. Formats from public research (furiousMAC
 * "continuity", SEEMOO AirGuard / OpenHaystack); best effort, fields may be
 * missing or wrong on unknown firmware.
 */
#ifndef BLETRACK_APPLE_H
#define BLETRACK_APPLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool        valid;
    char        model[32];     /* "AirTag", "AirPods Pro 2", "iPhone/iPad/Mac", ... */
    uint32_t    types;         /* bit n set: message type n present (n < 32) */

    /* battery: exact % (AirPods min of buds, hotspot) or Find My level */
    int         batt_pct;      /* -1 unknown */
    int         batt_left, batt_right, batt_case;  /* AirPods %, -1 unknown */
    bool        case_charging;
    int         batt_level;    /* Find My: 0 full, 1 medium, 2 low, 3 critical, -1 */

    const char *activity;      /* Nearby Info, NULL if none */
    bool        findmy;
    bool        separated;     /* Find My: away from its owner */

    uint32_t    fingerprint;   /* stable-ish traits, for linking rotating addresses */
} apple_info_t;

/* data = manufacturer payload after the 2-byte company id. */
bool apple_decode(const uint8_t *data, size_t len, apple_info_t *out);

/* "full", "medium", "low", "critical" */
const char *apple_batt_level_name(int level);

#ifdef __cplusplus
}
#endif

#endif
