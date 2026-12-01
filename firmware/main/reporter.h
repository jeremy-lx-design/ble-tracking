#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "bletrack_proto.h"

/*
 * MQTT publisher for reports and node status, and the network side of remote
 * management: signed RPC requests on .../cmd (answered on .../rsp) and OTA
 * chunks on .../ota/data.
 *
 * The client is created once at boot from the stored config; MQTT settings
 * changes take effect after a reboot.
 */
void reporter_init(void);

bool reporter_connected(void);

/* Publish one report part (QoS 0). Returns false if not sent. */
bool reporter_publish_report(const char *json, size_t len);

/* Publish the retained status message now. */
void reporter_publish_status(void);

/* Retained settings snapshot (<prefix>/<sys>/node/<id>/settings), republished
 * after every change. Call periodically from a task; cheap when nothing changed. */
void reporter_tick(void);

/* RPC response for a request received on .../cmd. */
void reporter_publish_rsp(const char *json, size_t len);

/* OTA progress (pct < 0: none) and chunk requests. */
void reporter_publish_ota(const char *state, int pct, const char *msg);
void reporter_publish_ota_req(size_t off, size_t len);
