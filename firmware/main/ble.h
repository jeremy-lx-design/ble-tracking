#pragma once

#include <stdint.h>

/* Start the NimBLE host: beacon advertising + scanning (per role). */
void ble_start(void);

/* Re-read name / role / scan / beacon settings and restart GAP activity. */
void ble_apply_config(void);

/* Update the BLETRACK_FLAG_* bits in the beacon (wifi/mqtt state etc). */
void ble_set_beacon_flags(uint8_t flags);
