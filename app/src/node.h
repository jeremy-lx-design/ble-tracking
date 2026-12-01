#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "blelink.h"
#include "jcl_mqtt.h"
#include "cJSON.h"
#include "system.h"

typedef enum {
    NODE_IDLE = 0,
    NODE_CONNECTING,    /* BLE connect + GATT discovery */
    NODE_HANDSHAKE,     /* info / auth in flight */
    NODE_UNADOPTED,     /* connected; node not in any system yet */
    NODE_FOREIGN,       /* connected; adopted by another system */
    NODE_READY,         /* authenticated */
    NODE_FAILED,        /* see status */
} node_state_t;

/* result XOR error is non-NULL. Both are owned by the caller of the callback (don't free). */
typedef void (*node_cb)(void *user, const cJSON *result, const cJSON *error);

typedef struct node_req node_req_t;

typedef struct {
    blelink_t         *ble;
    const bt_system_t *sys;
    int                conn;
    uint64_t           addr;
    char               name[32];
    node_state_t       state;
    char               status[160];
    uint16_t           mtu;

    char              *rx;
    size_t             rx_len, rx_cap;
    bool               rx_bad;

    int                next_id;
    node_req_t        *pending;

    /* remote (MQTT) transport instead of BLE */
    bool               remote;
    jcl_mqtt_t            *mq;
    char               node_id[13];
    char               topic_cmd[160];
    uint64_t           last_ts;

    cJSON             *info;     /* last info result */
    cJSON             *config;   /* last config.get result */
    cJSON             *stats;    /* last stats result */
    bool               rebooting;
} node_t;

void node_open(node_t *n, blelink_t *ble, const bt_system_t *sys, uint64_t addr, const char *name);
void node_close(node_t *n);

/* Open a session over MQTT (adopted nodes on the network; requests are signed). */
void node_open_remote(node_t *n, jcl_mqtt_t *mq, const bt_system_t *sys, const char *prefix,
                      const char *node_id, const char *name);

/* Feed an MQTT response (.../node/<id>/rsp); returns true if it was ours. */
bool node_handle_rsp(node_t *n, const char *node_id, const char *json);

/* Feed a blelink event; returns true if it belonged to this node. */
bool node_handle_event(node_t *n, const blelink_event_t *ev);

/* Timeouts. */
void node_tick(node_t *n, double now);

/* Send an RPC. Takes ownership of params (may be NULL). Returns request id or -1. */
int node_call(node_t *n, const char *method, cJSON *params, node_cb cb, void *user);

/* Adopt into our system (state must be NODE_UNADOPTED). */
void node_adopt(node_t *n);

/* Re-fetch config (after a save). */
void node_refresh_config(node_t *n);

const char *node_state_name(node_state_t s);
