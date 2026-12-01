#pragma once

#include <stdint.h>

/* Register the GATT config service. Call before the NimBLE host starts. */
void config_svc_register(void);

/* Start the RPC worker task. */
void config_svc_start(void);

/* Connection lifecycle, called from the GAP event handler. */
void config_svc_on_connect(uint16_t conn);
void config_svc_on_disconnect(uint16_t conn);
