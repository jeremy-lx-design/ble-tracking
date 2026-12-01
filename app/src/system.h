#pragma once

#include <stdbool.h>
#include <stdint.h>

#define SYSTEM_ID_MAX  17
#define SYSTEM_KEY_LEN 32

/*
 * The "system" a set of nodes belongs to: an id (used in MQTT topics) and a
 * shared secret used to authenticate to adopted nodes. Created on first run
 * and stored in the per-user config directory.
 */
typedef struct {
    char    id[SYSTEM_ID_MAX];
    uint8_t key[SYSTEM_KEY_LEN];
    char    path[512];
} bt_system_t;

/* Load, or create and save. Returns false (with msg) if neither worked. */
bool system_load_or_create(bt_system_t *s, char *msg, int msg_cap);

/* Replace with an imported id/key (64 hex) and save. */
bool system_import(bt_system_t *s, const char *id, const char *key_hex, char *msg, int msg_cap);

void system_key_hex(const bt_system_t *s, char out[2 * SYSTEM_KEY_LEN + 1]);

/* Cryptographically random bytes from the OS. */
bool os_random(void *buf, int n);
