#pragma once

#include <stdbool.h>
#include <stddef.h>

/* MQTT publisher for reports and node status. */
void reporter_init(void);

/* Re-read MQTT settings (URI, credentials, prefix, name...) and reconnect. */
void reporter_apply_config(void);

bool reporter_connected(void);

/* Publish one report window (QoS 0). Returns false if not sent. */
bool reporter_publish_report(const char *json, size_t len);

/* Publish the retained status message now. */
void reporter_publish_status(void);
