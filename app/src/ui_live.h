#pragma once

#include <stdbool.h>

#include "settings.h"
#include "jcl_system.h"
#include "jcl_rftrack.h"

#include "jcl_mqtt.h"

typedef struct live live_t;

/* Response to a remote RPC (.../node/<id>/rsp), for node sessions. */
typedef void (*live_rsp_cb)(void *user, const char *node_id, const char *json, size_t len);

/* One firmware update in progress. */
typedef struct {
    bool   used;
    char   id[13];
    int    start_id;
    char   state[16]; /* starting, accepted, erasing, downloading, verifying, rebooting, done, failed */
    int    pct;
    char   msg[96];
    double started, last;
} ota_xfer_t;

live_t             *live_create(settings_t *set, const jcl_system_t *sys);
void                live_destroy(live_t *l);

/* Pump MQTT, update the tracker (1 Hz), reconnect. Call every frame. */
void                live_tick(live_t *l, double now);

/* Sidebar: broker connection, recording. */
void                live_draw_connection(live_t *l);

/*
 * Map. If place_id is non-NULL, offers "place <place_name>" mode; returns true
 * (with out_xy) when the user clicked a position for it.
 */
bool                live_draw_map(live_t *l, const char *place_id, const char *place_name, double out_xy[2]);
void                live_draw_devices(live_t *l);
void                live_draw_links(live_t *l);
void                live_draw_calibrate(live_t *l);
void                live_load_calibration(live_t *l);

const tracker_t    *live_tracker(const live_t *l);

jcl_mqtt_t         *live_mqtt(live_t *l);

/* Last retained settings snapshot of a node (newer firmware), or NULL. */
const struct cJSON *live_node_settings(live_t *l, const char *node_id);

/* "in sync", "own network", "differs", "unknown" vs the system network. */
const char         *live_net_status(live_t *l, const char *node_id);

/* Send the system network to every online node that follows it. Returns how many. */
int                 live_push_network(live_t *l, int *skipped_custom);
void                live_draw_net_status(live_t *l);
const char         *live_prefix(const live_t *l);
void                live_set_rsp_handler(live_t *l, live_rsp_cb cb, void *user);

/*
 * Sidebar: nodes seen on the network (MQTT) with firmware versions and OTA
 * updates. Returns true when "Configure" was clicked (out_id / out_name).
 */
bool                live_draw_network(live_t *l, char out_id[13], char out_name[32]);
