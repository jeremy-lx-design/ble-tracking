#include "jcl_apple.h"

#include <stdio.h>
#include <string.h>

enum {
    T_IBEACON = 0x02,
    T_AIRDROP = 0x05,
    T_AIRPODS = 0x07,     /* proximity pairing */
    T_HEYSIRI = 0x08,
    T_AIRPLAY_TARGET = 0x09,
    T_AIRPLAY_SOURCE = 0x0a,
    T_WATCH = 0x0b,       /* magic switch */
    T_HANDOFF = 0x0c,
    T_TETHER_TARGET = 0x0d,
    T_TETHER_SOURCE = 0x0e, /* instant hotspot */
    T_NEARBY_ACTION = 0x0f,
    T_NEARBY_INFO = 0x10,
    T_FINDMY = 0x12,
};

static uint32_t fnv(uint32_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) {
        h ^= b[i];
        h *= 16777619u;
    }
    return h;
}

static const char *airpods_model(unsigned id)
{
    switch (id) {
    case 0x0220: return "AirPods";
    case 0x0f20: return "AirPods 2";
    case 0x1320: return "AirPods 3";
    case 0x1920: return "AirPods 4";
    case 0x1b20: return "AirPods 4 ANC";
    case 0x0e20: return "AirPods Pro";
    case 0x1420: return "AirPods Pro 2";
    case 0x2420: return "AirPods Pro 2 USB-C";
    case 0x2720: return "AirPods Pro 3";
    case 0x0a20: return "AirPods Max";
    case 0x1f20: return "AirPods Max USB-C";
    case 0x0320: return "Powerbeats3";
    case 0x0b20: return "Powerbeats Pro";
    case 0x0520: return "BeatsX";
    case 0x1020: return "Beats Flex";
    case 0x0620: return "Beats Solo3";
    case 0x0920: return "Beats Studio3";
    case 0x1120: return "Beats Studio Buds";
    case 0x1220: return "Beats Fit Pro";
    case 0x1620: return "Beats Studio Buds+";
    case 0x1720: return "Beats Studio Pro";
    default: return NULL;
    }
}

static const char *nearby_activity(unsigned code)
{
    switch (code) {
    case 0x03: return "idle";
    case 0x05: return "audio, locked";
    case 0x07: return "screen on";
    case 0x09: return "video";
    case 0x0a: return "watch on wrist";
    case 0x0b: return "recently used";
    case 0x0d: return "driving";
    case 0x0e: return "on a call";
    case 0x0c: return "playing audio / call"; /* seen on iOS 26 for music and calls */
    default: return NULL;
    }
}

const char *apple_batt_level_name(int level)
{
    static const char *n[] = { "full", "medium", "low", "critical" };
    return level >= 0 && level < 4 ? n[level] : "?";
}

static int nib_pct(unsigned v)
{
    return v <= 10 ? (int)v * 10 : -1; /* 15 = unknown */
}

bool apple_decode(const uint8_t *d, size_t n, apple_info_t *o)
{
    memset(o, 0, sizeof(*o));
    o->batt_pct = o->batt_left = o->batt_right = o->batt_case = o->batt_level = -1;
    uint32_t fp = 2166136261u;
    const char *airpods = NULL;
    int findmy_type = -1;

    for (size_t i = 0; i + 2 <= n;) {
        unsigned type = d[i], len = d[i + 1];
        const uint8_t *v = d + i + 2;
        if (i + 2 + len > n) break;
        if (type < 32) o->types |= 1u << type;
        o->valid = true;

        switch (type) {
        case T_AIRPODS:
            if (len >= 9 && v[0] == 0x01 && v[2] == 0x20) {
                unsigned model = (unsigned)v[1] << 8 | v[2];
                airpods = airpods_model(model);
                if (!airpods) {
                    static char buf[32];
                    snprintf(buf, sizeof(buf), "AirPods/Beats %04x", model);
                    airpods = buf;
                }
                o->batt_left = nib_pct(v[4] >> 4);
                o->batt_right = nib_pct(v[4] & 0x0f);
                o->batt_case = nib_pct(v[5] & 0x0f);
                o->case_charging = (v[5] >> 4) & 0x04;
                int lo = -1;
                if (o->batt_left >= 0) lo = o->batt_left;
                if (o->batt_right >= 0 && (lo < 0 || o->batt_right < lo)) lo = o->batt_right;
                o->batt_pct = lo;
                /* model + colour + status are stable across address changes */
                fp = fnv(fp, v + 1, 2);
                if (len >= 8) fp = fnv(fp, v + 7, 1);
            }
            break;
        case T_FINDMY:
            if (len >= 1) {
                o->findmy = true;
                findmy_type = (v[0] >> 4) & 0x03;
                o->batt_level = (v[0] >> 6) & 0x03;
                o->separated = len >= 25; /* long form: owner not nearby */
                uint8_t t = (uint8_t)findmy_type;
                fp = fnv(fp, &t, 1);
            }
            break;
        case T_NEARBY_INFO:
            if (len >= 2) {
                o->activity = nearby_activity(v[0] & 0x0f);
                /* iOS 26 mostly sends 0x8 / 0x9 codes; bit 6 tracks the screen */
                if (!o->activity) o->activity = (v[0] & 0x40) ? "screen on" : "screen off";
                uint8_t f[2] = { (uint8_t)(v[0] & 0xf0), v[1] }; /* status flags, wifi state */
                fp = fnv(fp, f, 2);
            }
            break;
        case T_TETHER_SOURCE:
            if (len >= 3 && v[2] <= 100) o->batt_pct = v[2];
            break;
        default:
            break;
        }
        i += 2 + len;
    }
    if (!o->valid) return false;

    const char *model = "Apple device";
    if (airpods) model = airpods;
    else if (findmy_type == 1) model = "AirTag";
    else if (findmy_type == 3) model = "AirPods (Find My)";
    else if (findmy_type == 2) model = "Find My tag";
    else if (o->types & (1u << T_WATCH)) model = "Apple Watch";
    else if (o->types & (1u << T_AIRPLAY_TARGET)) model = "AirPlay receiver";
    else if (o->types & (1u << T_TETHER_SOURCE)) model = "iPhone/iPad (hotspot)";
    else if (o->types & ((1u << T_NEARBY_INFO) | (1u << T_HANDOFF))) model = "iPhone/iPad/Mac";
    else if (o->types & (1u << T_IBEACON)) model = "iBeacon";
    snprintf(o->model, sizeof(o->model), "%s", model);

    fp = fnv(fp, &o->types, sizeof(o->types));
    fp = fnv(fp, o->model, strlen(o->model));
    o->fingerprint = fp ? fp : 1;
    return true;
}
