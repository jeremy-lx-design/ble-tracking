/*
 * Tracking engine shared by the desktop app and the hub.
 *
 * Inputs:  node status and report messages (docs/design.md, MQTT section).
 * Outputs: per-link RSSI statistics, a fitted path-loss model, and a position
 *          estimate per device.
 *
 * Model (log-distance path loss):
 *     rssi(d) = P0 + b - 10 * n * log10(d)
 * P0 is the transmitter's expected RSSI at 1 m (node beacon tx1m, iBeacon
 * measured power, advertised TX power - 41, or a default). b (global offset)
 * and n (path-loss exponent) are fitted from node-to-node links whose
 * distance is known from the node positions.
 */
#ifndef BLETRACK_TRACKER_H
#define BLETRACK_TRACKER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TRK_MAX_NODES 32
#define TRK_ADDR_LEN  13   /* 12 hex + NUL */

typedef enum {
    TRK_KIND_OTHER = 0,
    TRK_KIND_NODE,         /* a bletrack node beacon */
    TRK_KIND_IBEACON,
} trk_kind_t;

typedef struct {
    char    id[TRK_ADDR_LEN];
    char    name[32];
    char    fw[32];        /* firmware version */
    char    slot[8];       /* running app partition */
    bool    ota;           /* has an OTA slot (can be updated remotely) */
    double  pos[3];
    bool    online;
    int     tx1m;
    int     rssi_wifi;
    double  heap;
    double  last_status;
    double  last_report;
} trk_node_t;

/* RSSI from one device as heard by one node. */
typedef struct {
    bool    used;
    double  ema;           /* smoothed RSSI (positioning) */
    double  last;          /* last window mean */
    /* statistics over window means since the last reset */
    uint32_t windows;
    uint32_t adv_count;
    double  mean, m2;      /* Welford */
    double  last_seen;
} trk_link_t;

typedef struct {
    char        addr[TRK_ADDR_LEN];
    int         addr_type;
    char        name[32];
    trk_kind_t  kind;
    int         company;   /* -1 if none */
    int         p0;        /* expected RSSI at 1 m */
    bool        p0_known;  /* from the advertisement rather than the default */
    int         node;      /* index into nodes if this is a node, else -1 */
    trk_link_t  links[TRK_MAX_NODES];
    double      last_seen;

    bool        has_pos;
    double      pos[2];
    double      err;       /* weighted RMS range residual, m */
    int         used;      /* nodes used for the estimate */
} trk_device_t;

typedef struct {
    double      n;
    double      b;
    int         samples;
    double      rmse;
    const char *fit;       /* "default", "offset" or "full" */
} trk_model_t;

typedef struct {
    double default_p0;     /* -59 */
    double default_n;      /* 2.0 */
    double device_z;       /* assumed device height, m (1.0) */
    double ema_alpha;      /* RSSI smoothing per window (0.3) */
    double pos_alpha;      /* position smoothing (0.35) */
    double link_timeout;   /* s a link counts for positioning (10) */
    double device_timeout; /* s before a device is forgotten (60) */
    int    min_windows;    /* link windows before it's used in the fit (5) */
} trk_params_t;

typedef struct {
    trk_params_t  params;
    trk_node_t    nodes[TRK_MAX_NODES];
    int           n_nodes;
    trk_device_t *devs;
    int           n_devs, cap_devs;
    trk_model_t   model;
} tracker_t;

void trk_init(tracker_t *t);
void trk_free(tracker_t *t);

/* Feed messages. now is any monotonic clock in seconds. */
void trk_on_status(tracker_t *t, const char *node_id, const char *json, double now);
void trk_on_report(tracker_t *t, const char *node_id, const char *json, double now);

/*
 * Route a raw MQTT message: "<prefix>/<system>/node/<id>/status|report".
 * system may be "+" to accept any. Returns true if it was consumed.
 */
bool trk_on_message(tracker_t *t, const char *prefix, const char *system, const char *topic,
                    const uint8_t *payload, size_t len, double now);

/* Refit the model, solve positions, forget stale devices. Call ~1/s. */
void trk_update(tracker_t *t, double now);

/* Forget link statistics (keeps EMAs), e.g. when starting a measurement. */
void trk_reset_stats(tracker_t *t);

int  trk_find_node(const tracker_t *t, const char *id);
const trk_device_t *trk_find_device(const tracker_t *t, const char *addr);

/* Distance between two nodes (3D). */
double trk_node_distance(const tracker_t *t, int a, int b);

/* Model prediction for a transmitter P0 at distance d. */
double trk_predict(const tracker_t *t, double p0, double d);

/* Snapshot for publishing (caller frees). */
cJSON *trk_state_json(const tracker_t *t, double now);

const char *trk_company_name(int company);

#ifdef __cplusplus
}
#endif

#endif
