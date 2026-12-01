#pragma once

#include <stdbool.h>

#include "settings.h"
#include "system.h"
#include "tracker.h"

typedef struct live live_t;

live_t *live_create(settings_t *set, const bt_system_t *sys);
void    live_destroy(live_t *l);

/* Pump MQTT, update the tracker (1 Hz), reconnect. Call every frame. */
void    live_tick(live_t *l, double now);

/* Sidebar: broker connection, recording. */
void    live_draw_connection(live_t *l);

/*
 * Map. If place_id is non-NULL, offers "place <place_name>" mode; returns true
 * (with out_xy) when the user clicked a position for it.
 */
bool    live_draw_map(live_t *l, const char *place_id, const char *place_name, double out_xy[2]);
void    live_draw_devices(live_t *l);
void    live_draw_links(live_t *l);

const tracker_t *live_tracker(const live_t *l);
