/*
 * jcl-ota, host side (desktop, portable C): load an ESP-IDF app image and
 * serve chunks to a device that pulls them (see jcl_ota.h for the protocol).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "jcl_ota_image.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t *data;
    size_t   size;
    char     sha256[65];
    char     version[33];   /* from the image's app descriptor */
    char     project[33];
    char     board[28];     /* jcl_ota_image_board_t, JCL_OTA_IMAGE_BOARD_LEGACY if none */
    char     path[512];
} jcl_fw_image_t;

bool jcl_fw_image_load(jcl_fw_image_t *img, const char *path, char *err, int cap);
void jcl_fw_image_free(jcl_fw_image_t *img);

/*
 * Answer a chunk request {"off":N,"len":L}: writes [4-byte LE offset][data]
 * into out (JCL_OTA_HOST_CHUNK_MAX bytes). Returns the message length, 0 if
 * the request is outside the image.
 */
#define JCL_OTA_HOST_CHUNK_MAX (4 + 4096)
size_t jcl_ota_chunk(const jcl_fw_image_t *img, size_t off, size_t len, uint8_t *out);

#ifdef __cplusplus
}
#endif
