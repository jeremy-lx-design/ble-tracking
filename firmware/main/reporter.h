#pragma once

#include <stdbool.h>
#include <stddef.h>

/*
 * MQTT publisher for reports and node status.
 * The client is created once at boot from the stored config; MQTT settings
 * changes take effect after a reboot.
 */
void reporter_init(void);

bool reporter_connected(void);

/* Publish one report part (QoS 0). Returns false if not sent. */
bool reporter_publish_report(const char *json, size_t len);

/* Publish the retained status message now. */
void reporter_publish_status(void);
