/* Remote node management over MQTT: signed RPC envelopes, firmware images. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "system.h"

uint64_t epoch_ms(void);

/*
 * Signed request for <prefix>/<system>/node/<id>/cmd:
 *   {"msg":"{\"id\":..,\"m\":..,\"p\":..,\"ts\":..}","mac":"<HMAC-SHA256(key, msg)>"}
 * ts is strictly increasing per sender (*last_ts). Takes ownership of params.
 * Returns a malloc'd string.
 */
char *remote_envelope(const bt_system_t *sys, int id, const char *method, cJSON *params, uint64_t *last_ts);

typedef struct {
    uint8_t *data;
    size_t   size;
    char     sha256[65];
    char     version[33];   /* from the image's app descriptor */
    char     project[33];
    char     path[512];
} fwimage_t;

bool fwimage_load(fwimage_t *img, const char *path, char *err, int cap);
void fwimage_free(fwimage_t *img);
