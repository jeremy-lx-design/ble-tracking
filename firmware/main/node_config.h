#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define NODE_NAME_MAX      24
#define NODE_SSID_MAX      33
#define NODE_PASS_MAX      65
#define NODE_URI_MAX       128
#define NODE_CRED_MAX      64
#define NODE_PREFIX_MAX    32
#define NODE_HOST_MAX      64
#define NODE_SYSID_MAX     17
#define NODE_KEY_LEN       32

/*
 * Persisted node configuration. Bump NODE_CONFIG_VERSION on layout change and
 * only ever append fields (node_config.c migrates older blobs by prefix).
 * User-facing fields are described in node_settings.c; change them through
 * jcl_settings_commit(), not node_config_save().
 */
typedef struct {
    uint32_t version;

    char name[NODE_NAME_MAX];
    int32_t pos_mm[3];      /* x/y/z in the floorplan frame, millimeters */
    uint8_t role;           /* enum bletrack_role */
    bool led_enabled;

    /* adoption */
    bool adopted;
    char system_id[NODE_SYSID_MAX];
    uint8_t key[NODE_KEY_LEN];

    /* network */
    char wifi_ssid[NODE_SSID_MAX];
    char wifi_pass[NODE_PASS_MAX];
    int8_t wifi_tx_dbm;     /* max Wi-Fi TX power, 2..20 */
    char mqtt_uri[NODE_URI_MAX];
    char mqtt_user[NODE_CRED_MAX];
    char mqtt_pass[NODE_CRED_MAX];
    char mqtt_prefix[NODE_PREFIX_MAX];
    char ntp_server[NODE_HOST_MAX];

    /* scanning */
    uint16_t scan_interval_ms;
    uint16_t scan_window_ms;
    bool scan_active;
    int8_t scan_rssi_min;
    uint16_t report_period_ms;

    /* beacon */
    uint16_t beacon_interval_ms;
    int8_t beacon_tx_dbm;
    int8_t beacon_tx_1m_dbm;

    /* v5: local UI and connectors */
    uint8_t display_brightness; /* % */
    uint16_t display_timeout_s; /* 0 = always on */
    bool display_flip;          /* rotate 180 degrees */
    uint16_t osc_port;          /* 0 = OSC off */
    bool net_custom;            /* own Wi-Fi / MQTT: the app doesn't sync the system's */
} node_config_t;

#define NODE_CONFIG_VERSION 5

/* Load from NVS (or defaults). Must be called once at boot. */
esp_err_t node_config_init(void);

/* Current config. Read-only; use node_config_save() after editing a copy. */
const node_config_t *node_config(void);

/* Replace and persist the config (thread-safe). */
esp_err_t node_config_save(const node_config_t *cfg);

/* Erase config and key, back to defaults. */
esp_err_t node_config_factory_reset(void);

/* Network part of the config (what a bad push could break). Zero-padded: memcmp-able. */
typedef struct {
    char ssid[NODE_SSID_MAX];
    char pass[NODE_PASS_MAX];
    char mqtt_uri[NODE_URI_MAX];
    char mqtt_user[NODE_CRED_MAX];
    char mqtt_pass[NODE_CRED_MAX];
    char mqtt_prefix[NODE_PREFIX_MAX];
    char ntp[NODE_HOST_MAX];
} node_net_t;

void node_config_net_get(node_net_t *out);
/* Last network config that reached the server; false if none yet. */
bool node_config_net_good(node_net_t *out);
void node_config_net_set_good(const node_net_t *n);
/* Put n back into the config and persist. */
esp_err_t node_config_net_restore(const node_net_t *n);

/* 12 hex chars, lowercase, of the BT MAC. */
const char *node_id(void);
