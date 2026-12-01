#pragma once

#include <stdbool.h>

#define MAX_TRACKED 32

/* A device the user follows, optionally with where it really is. */
typedef struct {
    char   addr[13];
    char   label[32];
    bool   has_pos;
    double pos[3];
    bool   anchor;     /* fixed: use it to fit the propagation model */
    int    identity;   /* runtime: tracker identity, to follow address changes */
} tracked_t;

/* App preferences, stored as app.json next to system.json. */
typedef struct {
    char broker[256];      /* mqtt://host:port */
    char mqtt_user[64];
    char mqtt_pass[64];
    char prefix[32];
    char floorplan[512];   /* path to floorplan.json */
    char firmware[512];    /* node firmware image for OTA updates */
    bool autoconnect;
    tracked_t tracked[MAX_TRACKED];
    int  n_tracked;
} settings_t;

tracked_t *settings_tracked(settings_t *s, const char *addr);
tracked_t *settings_track(settings_t *s, const char *addr);
void       settings_untrack(settings_t *s, const char *addr);

void settings_load(settings_t *s);
void settings_save(const settings_t *s);

/* Per-user config directory path for a file name. */
void config_path(const char *file, char *out, int cap);
