#pragma once

#include <stdbool.h>
#include <stdint.h>

#define SCANNER_MAX_DEVICES 256
#define SCANNER_ADV_MAX     31

/* One device's aggregated advertisements over a report window. */
typedef struct {
    uint8_t addr[6];        /* as received (little endian, NimBLE order) */
    uint8_t addr_type;      /* 0 public, 1 random (BLE_ADDR_*) */
    uint16_t count;
    int32_t rssi_sum;
    int8_t rssi_max;
    uint8_t adv_len;
    bool adv_changed;       /* payload differs from the last one reported */
    uint8_t adv[SCANNER_ADV_MAX];
    uint8_t rsp_len;        /* scan response (active scanning), 0 if none */
    bool rsp_changed;
    uint8_t rsp[SCANNER_ADV_MAX];
} scanner_entry_t;

typedef struct {
    uint32_t adv_total;     /* advertisements received (before filtering) */
    uint32_t adv_dropped;   /* dropped: below rssi_min or table full */
    uint16_t tracked;       /* entries currently in the table */
} scanner_stats_t;

void scanner_init(void);

/* Called from the BLE host for every advertising report or scan response
 * (is_rsp: the payload is stored separately; names often live there). */
void scanner_on_adv(const uint8_t addr[6], uint8_t addr_type, int8_t rssi,
                    const uint8_t *data, uint8_t len, bool is_rsp);

typedef void (*scanner_cb_t)(const scanner_entry_t *e, void *ctx);

/*
 * Call cb for every device seen since the last flush, reset their window
 * counters, and evict stale entries. cb runs outside the table lock with a
 * private copy of the entry. Returns the number of devices reported.
 */
int scanner_flush(scanner_cb_t cb, void *ctx, scanner_stats_t *stats);
