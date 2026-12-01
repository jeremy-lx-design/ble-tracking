/*
 * jcl-ota, device side (ESP-IDF): pull-based firmware update over any
 * message transport (MQTT in practice), with SHA-256 verification, a board
 * check and bootloader rollback.
 *
 * 1. An authenticated `ota.start` RPC (jcl-devrpc) gives the image size and SHA-256.
 * 2. The device asks for chunks: transport->request(off, len).
 * 3. The updater answers with binary [4-byte LE offset][data] -> jcl_ota_on_data().
 * 4. Complete, SHA-256 and board match: the device boots the new image.
 * 5. The new image must call jcl_ota_on_healthy() within JCL_OTA_CONFIRM_S or
 *    the bootloader rolls back to the previous one.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "jcl_ota_image.h"

#ifdef __cplusplus
extern "C" {
#endif

#define JCL_OTA_CHUNK     4096
#define JCL_OTA_CONFIRM_S 300

typedef struct {
    bool (*ready)(void);                                 /* transport up (refuse to start otherwise) */
    void (*request)(size_t off, size_t len);             /* ask the updater for a chunk */
    void (*progress)(const char *state, int pct, const char *msg); /* pct -1: none */
} jcl_ota_transport_t;

/* At boot. Starts the rollback timer if this image is waiting for confirmation. */
void jcl_ota_init(const jcl_ota_transport_t *t);

/* Register the "ota.start" RPC method (jcl-devrpc). */
void jcl_ota_register_rpc(void);

/* Start an update. Returns NULL on success, else a reason. */
const char *jcl_ota_start(size_t size, const uint8_t sha256[32]);

/* Chunk data (fragment-aware: offset/total within one message, as esp-mqtt gives them). */
void jcl_ota_on_data(const char *data, size_t len, size_t offset, size_t total);

/* The device is fully up: confirms a new image. */
void jcl_ota_on_healthy(void);

/* "idle", "downloading", "verifying", "rebooting", "failed" */
const char *jcl_ota_state(void);

/* Board this image was built for (CONFIG_JCL_BOARD_ID). */
const char *jcl_ota_board(void);

#ifdef __cplusplus
}
#endif
