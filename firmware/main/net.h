#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char ssid[33];
    int8_t rssi;
    uint8_t channel;
    uint8_t auth;   /* wifi_auth_mode_t */
} net_ap_t;

/* Init Wi-Fi station + SNTP. Connects if an SSID is configured. */
void net_init(void);

/* Re-read Wi-Fi / NTP settings from the config and reconnect. */
void net_apply_config(void);

bool net_connected(void);
int8_t net_rssi(void);
void net_ip(char *buf, int cap);

/* Refresh wifi/mqtt bits in the BLE beacon. */
void net_update_beacon(void);

/* Blocking Wi-Fi scan (a few seconds). Returns number of APs written. */
int net_scan(net_ap_t *out, int max);
