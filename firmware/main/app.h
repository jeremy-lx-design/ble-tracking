/* Glue between the bletrack node's modules and the jcl-* libraries. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "jcl_ble.h"
#include "jcl_status.h"
#include "jcl_view.h"

/* Apply bits of the node's settings (jcl-settings reserves 0x80 for reboot). */
#define SETA_BLE          0x01 /* advertising / scanning reconfigured live */
#define SETA_STATUS       0x02 /* status message republished */

/* Application bits of the status register (jcl_status.h). */
#define BT_ST_SCANNING    JCL_ST_APP(0) /* scanning for advertisements */
#define BT_ST_BEACON_ONLY JCL_ST_APP(1) /* role: beacon only            */

/* Role / scan bits from the config (boot and after changes). */
void                       app_status_from_config(void);

/* node_settings.c: the settings table and its hooks. */
void                       app_settings_init(void);

/* beacon.c: what the node advertises, and the BLE host callbacks. */
extern const jcl_ble_cfg_t g_ble_cfg;
void                       beacon_update_flags(void);

/* status_pages.c: on-screen status pages. */
#define STATUS_PAGES 3
void status_page(int page, jcl_view_t *v);
