#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * Firmware update over MQTT.
 *
 * 1. An authenticated `ota.start` RPC gives the image size and SHA-256.
 * 2. The node requests chunks: publishes {"off":N,"len":L} on .../ota/req.
 * 3. The updater publishes binary [4-byte LE offset][data] on .../ota/data.
 * 4. When complete and the SHA-256 matches, the node boots the new image.
 * 5. The new image must reach MQTT within OTA_CONFIRM_S or the bootloader
 *    rolls back to the previous one.
 */

#define OTA_CHUNK       4096
#define OTA_CONFIRM_S   300

void ota_init(void);

/* Start an update. Returns NULL on success, else a reason. */
const char *ota_start(size_t size, const uint8_t sha256[32]);

/* MQTT data on .../ota/data (fragment-aware: offset/total as esp-mqtt gives them). */
void ota_on_data(const char *data, size_t len, size_t offset, size_t total);

/* Called when the node is fully up (MQTT connected): confirms a new image. */
void ota_on_healthy(void);

/* "idle", "downloading", "verifying", "rebooting", "failed" */
const char *ota_state(void);
