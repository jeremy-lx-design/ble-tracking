#pragma once

#include <stdint.h>

/* Start the NimBLE host: beacon advertising + scanning (per role). */
void ble_start(void);

/* Update the BLETRACK_FLAG_* bits in the beacon (wifi/mqtt state etc). */
void ble_set_beacon_flags(uint8_t flags);
