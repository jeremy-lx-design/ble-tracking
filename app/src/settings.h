#pragma once

#include <stdbool.h>

/* App preferences, stored as app.json next to system.json. */
typedef struct {
    char broker[256];      /* mqtt://host:port */
    char mqtt_user[64];
    char mqtt_pass[64];
    char prefix[32];
    char floorplan[512];   /* path to floorplan.json */
    char firmware[512];    /* node firmware image for OTA updates */
    bool autoconnect;
} settings_t;

void settings_load(settings_t *s);
void settings_save(const settings_t *s);

/* Per-user config directory path for a file name. */
void config_path(const char *file, char *out, int cap);
