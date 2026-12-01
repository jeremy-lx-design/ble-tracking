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
 * migrate the previous layout in node_config.c.
 * User-facing fields are described in node_settings.c; change them through
 * jcl_settings_commit(), not node_config_save().
 */
/* node_config_t.flags */
#define NODE_F_ADOPTED     (1u << 0) /* in a system (key below)                         */
#define NODE_F_LED         (1u << 1) /* status LED on                                    */
#define NODE_F_SCAN_ACTIVE (1u << 2) /* request scan responses                           */
#define NODE_F_FLIP        (1u << 3) /* screen rotated 180 degrees                       */
#define NODE_F_NET_CUSTOM  (1u << 4) /* own Wi-Fi / MQTT: the app doesn't sync the system's */

/* Largest fields first: no padding inside the struct. */
typedef struct {
    uint32_t version;
    int32_t  pos_mm[3];                  /* x/y/z in the floorplan frame, millimeters */

    uint16_t scan_interval_ms;
    uint16_t scan_window_ms;
    uint16_t report_period_ms;
    uint16_t beacon_interval_ms;
    uint16_t display_timeout_s;          /* 0 = always on */
    uint16_t osc_port;                   /* 0 = OSC off   */

    uint8_t  flags;                      /* NODE_F_*                    */
    uint8_t  role;                       /* enum bletrack_role          */
    int8_t   wifi_tx_dbm;                /* max Wi-Fi TX power, 2..20   */
    int8_t   scan_rssi_min;
    int8_t   beacon_tx_dbm;
    int8_t   beacon_tx_1m_dbm;
    uint8_t  display_brightness;         /* %                           */

    char     name[NODE_NAME_MAX];
    char     system_id[NODE_SYSID_MAX];
    uint8_t  key[NODE_KEY_LEN];
    char     wifi_ssid[NODE_SSID_MAX];
    char     wifi_pass[NODE_PASS_MAX];
    char     mqtt_uri[NODE_URI_MAX];
    char     mqtt_user[NODE_CRED_MAX];
    char     mqtt_pass[NODE_CRED_MAX];
    char     mqtt_prefix[NODE_PREFIX_MAX];
    char     ntp_server[NODE_HOST_MAX];
} node_config_t;

#define NODE_CONFIG_VERSION 6

/* Load from NVS (or defaults). Must be called once at boot. */
esp_err_t node_config_init(void);

/* Current config. Read-only; use node_config_save() after editing a copy. */
const node_config_t *node_config(void);

static inline bool node_flag(uint8_t f) { return node_config()->flags & f; }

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
