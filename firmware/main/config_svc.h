#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Register the GATT config service. Call before the NimBLE host starts. */
void config_svc_register(void);

/* Start the RPC worker task. */
void config_svc_start(void);

/* Queue a signed RPC envelope received over MQTT. False if busy / too large. */
bool config_svc_submit_mqtt(const char *data, size_t len);

/* Connection lifecycle, called from the GAP event handler. */
void config_svc_on_connect(uint16_t conn);
void config_svc_on_disconnect(uint16_t conn);
