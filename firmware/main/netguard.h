/*
 * Network rollback: after the Wi-Fi / MQTT settings change, the node gets
 * NETGUARD_TRIAL_S to reach the server. If it doesn't, the last settings that
 * did are restored and it restarts. A wrong SSID or password pushed to every
 * node at once can't strand them.
 */
#pragma once

#define NETGUARD_TRIAL_S 120

/* At boot, after the config is loaded. */
void netguard_start(void);

/* Call whenever the node is fully online (cheap after the first time). */
void netguard_on_online(void);

/* Seconds left before reverting, 0 if not on trial. */
int netguard_trial_left_s(void);
