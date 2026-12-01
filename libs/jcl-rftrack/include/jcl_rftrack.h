/*
 * Tracking engine shared by the desktop app and the hub.
 *
 * Inputs:  node status and report messages (docs/design.md, MQTT section),
 *          optional floorplan geometry (walls by material, objects by type),
 *          optional calibration captures.
 * Outputs: per-link RSSI statistics, a fitted propagation model, and a
 *          position probability grid per device.
 *
 * Propagation model (dB):
 *     rssi = P0_tx + gtx_tx + grx_rx - 10 n log10(d) - sum_m L_m * crossings_m
 * P0_tx: transmitter's RSSI at 1 m (node tx1m, iBeacon power, unknown for
 * most devices: estimated per position). gtx / grx: per-node TX / RX gain
 * offsets. L_m: loss per crossing for each wall material and object type.
 * All parameters are fitted (ridge regression around physical priors) from
 * node-to-node links and calibration captures.
 *
 * Positioning: Bayesian grid filter over the floorplan. Each update multiplies
 * the motion-blurred previous posterior by the likelihood of what each node
 * heard (Gaussian residual) and of what nodes did not hear (below
 * sensitivity), with the device's P0 estimated per cell.
 */
#ifndef BLETRACK_TRACKER_H
#define BLETRACK_TRACKER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "jcl_floorplan.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TRK_MAX_NODES 32
#define TRK_MAX_MAT   32
#define TRK_MAX_CAL   256
#define TRK_ADDR_LEN  13   /* 12 hex + NUL */
#define TRK_MAX_ANCHORS 32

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
    bool     used;
    double   ema;          /* smoothed RSSI (positioning) */
    double   last;         /* last window mean */
    uint32_t windows;      /* statistics over window means since the last reset */
    uint32_t adv_count;
    double   mean, m2;     /* Welford */
    double   last_seen;
} trk_link_t;

typedef struct {
    char        addr[TRK_ADDR_LEN];
    int         addr_type;
    char        name[32];
    trk_kind_t  kind;
    int         company;   /* -1 if none */
    int         p0;        /* expected RSSI at 1 m, if known */
    bool        p0_known;  /* from the advertisement rather than the default */
    int         node;      /* index into nodes if this is a node, else -1 */
    trk_link_t  links[TRK_MAX_NODES];
    double      first_seen;
    double      last_seen;

    /* decoded from the advertisement (Apple Continuity / Find My) */
    char        model[32];  /* "AirTag", "AirPods Pro 2", ...; empty if unknown */
    int         batt_pct;   /* -1 unknown */
    int         batt_level; /* Find My level 0 full .. 3 critical, -1 */
    int         batt_left, batt_right, batt_case;
    bool        case_charging;
    const char *activity;   /* "screen on", "on a call", ... or NULL */
    bool        separated;  /* Find My: away from its owner */

    /* environment sensors broadcasting readings (ThermoPro, ...) */
    bool        has_env;
    double      temp_c;
    int         humidity;   /* %, -1 unknown */

    /* identity across rotating random addresses */
    uint32_t    fp;         /* fingerprint (name / Apple traits), 0 = none */
    int         identity;   /* stable id, shared by linked addresses; 0 = not yet assigned */
    int         aliases;    /* earlier addresses linked into this one */
    bool        merged;     /* superseded by a newer address of the same identity */

    /* position filter */
    float      *post;      /* posterior over the grid (NULL until first update) */
    double      post_t;
    bool        has_pos;
    double      pos[2];    /* posterior mean */
    double      err;       /* 1-sigma radius, m */
    int         used;      /* nodes that heard it in the last update */
    double      last_full; /* last time it was heard by 3+ nodes */
    int         missing;   /* online nodes that did not */
} trk_device_t;

/* One parameter of the propagation model. */
typedef struct {
    char   name[20];
    bool   object;         /* object type (else wall material) */
    double prior, prior_sd;
    double value, sd;      /* fitted */
    int    uses;           /* observations crossing it */
} trk_mat_t;

typedef struct {
    double      n, n_sd;
    double      grx[TRK_MAX_NODES], gtx[TRK_MAX_NODES];
    double      grx_sd[TRK_MAX_NODES], gtx_sd[TRK_MAX_NODES];
    int         samples;   /* observations used in the last fit */
    int         anchors;   /* anchors that contributed */
    double      rmse;      /* residual RMS, dB */
    const char *fit;       /* "prior" or "fitted" */
} trk_model_t;

/* A calibration capture: a transmitter at a known position, RSSI per node. */
typedef struct {
    char   beacon[TRK_ADDR_LEN];  /* transmitter address */
    char   point[32];             /* calibration point id (informational) */
    double pos[3];
    int    n;
    struct {
        char   node[TRK_ADDR_LEN];
        double mean, sd;
        int    windows;           /* 0 = node did not hear it */
    } obs[TRK_MAX_NODES];
} trk_cal_t;

/* A fixed device at a known position: a free, always-on calibration source. */
typedef struct {
    char   addr[TRK_ADDR_LEN];
    double pos[3];
} trk_anchor_t;

/* Positioning grid over the floorplan. */
typedef struct {
    double   x0, y0, cell;
    int      nx, ny;
    uint8_t *inside;              /* nx * ny */
} trk_grid_t;

typedef struct {
    double default_p0;     /* -59 */
    double default_n;      /* 2.0 */
    double device_z;       /* assumed device height, m (1.0) */
    double ema_alpha;      /* RSSI smoothing per window (0.35) */
    double sigma_db;       /* model + measurement error, dB (5) */
    double sensitivity;    /* weakest RSSI a node reports, dBm (-95) */
    double speed;          /* motion diffusion, m/s (0.2) */
    double link_fresh;     /* s a link counts at full weight (3.5) */
    double link_memory;    /* s a link's last reading is still used, less and less (30) */
    double age_db;         /* extra uncertainty per second of age, dB (0.5) */
    double link_missing;   /* s without hearing before it counts as not heard (60) */
    double evidence_tau;   /* s: each update applies dt / (dt + tau) of the evidence (2) */
    double est_power;      /* position = mean of posterior^p: >1 favours the likeliest area (4) */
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

    /* geometry */
    struct trk_wall { double a[2], b[2]; int mat; } *walls;
    int           n_walls;
    struct trk_obj { double c[2], hx, hy, yaw, z1; int mat; } *objs;
    int           n_objs;
    trk_mat_t     mats[TRK_MAX_MAT];
    int           n_mats;

    /* grid and per-node tables */
    trk_grid_t    grid;
    float        *dist[TRK_MAX_NODES];   /* 3D distance node -> cell (device height) */
    uint8_t      *cross[TRK_MAX_NODES];  /* crossings per material: cell * TRK_MAX_MAT */
    float        *pred[TRK_MAX_NODES];   /* model RSSI without P0 */
    double        table_pos[TRK_MAX_NODES][3];
    bool          tables_ok[TRK_MAX_NODES];
    bool          need_fit;
    bool          need_grid;

    trk_cal_t     cal[TRK_MAX_CAL];
    int           n_cal;
    trk_anchor_t  anchors[TRK_MAX_ANCHORS];
    int           n_anchors;
    int           next_identity;
} tracker_t;

void trk_init(tracker_t *t);
void trk_free(tracker_t *t);

/* Walls (by material) and objects (by type) for the model; NULL clears. */
void trk_set_geometry(tracker_t *t, const jcl_floorplan_t *fp);

/* Calibration captures used by the fit (copied). */
void trk_set_calibration(tracker_t *t, const trk_cal_t *cal, int n);

/*
 * Fixed devices at known positions (3D). Their links are used in the model fit
 * like calibration captures, continuously, each with its own unknown P0.
 */
void trk_set_anchors(tracker_t *t, const trk_anchor_t *a, int n);

/* Feed messages. now is any monotonic clock in seconds. */
void trk_on_status(tracker_t *t, const char *node_id, const char *json, double now);
void trk_on_report(tracker_t *t, const char *node_id, const char *json, double now);

/*
 * Route a raw MQTT message: "<prefix>/<system>/node/<id>/status|report".
 * system may be "+" to accept any. Returns true if it was consumed.
 */
bool trk_on_message(tracker_t *t, const char *prefix, const char *system, const char *topic,
                    const uint8_t *payload, size_t len, double now);

/* Refit the model if needed, update positions, forget stale devices. Call ~1/s. */
void trk_update(tracker_t *t, double now);

/* Forget link statistics (keeps EMAs), for everything or one device. */
void trk_reset_stats(tracker_t *t);
void trk_reset_device_stats(tracker_t *t, const char *addr);

int  trk_find_node(const tracker_t *t, const char *id);
const trk_device_t *trk_find_device(const tracker_t *t, const char *addr);

/* Distance between two nodes (3D). */
double trk_node_distance(const tracker_t *t, int a, int b);

/* Model RSSI for node tx heard by node rx (walls / objects included). */
double trk_link_predict(tracker_t *t, int rx, int tx);

/*
 * One-shot location (uniform prior) from a calibration-style observation set.
 * Returns false if nothing usable. p0_sd < 0: P0 unknown.
 */
bool trk_locate(tracker_t *t, const trk_cal_t *obs, double p0, double p0_sd, double out[2], double *err);

/* Snapshot for publishing (caller frees). */
cJSON *trk_state_json(const tracker_t *t, double now);

const char *trk_company_name(int company);

#ifdef __cplusplus
}
#endif

#endif
