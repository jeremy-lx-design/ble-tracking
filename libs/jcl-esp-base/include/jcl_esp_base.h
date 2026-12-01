/*
 * jcl-esp-base: small building blocks for fixed-footprint ESP-IDF firmware.
 * See jcl_no_heap.h for the "no allocation after init" guard.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Call once at boot (allocates the reboot timer). */
void jcl_esp_base_init(void);

/* Stable device id: 12 lowercase hex chars of the Bluetooth MAC. */
const char *jcl_device_id(void);

/* Restart after ms, from a timer (lets a response or a "restarting" screen go out first). */
void jcl_reboot_later(int ms);

#ifdef __cplusplus
}
#endif
