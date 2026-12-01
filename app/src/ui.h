#pragma once

#include "blelink.h"
#include "jcl_system.h"

typedef struct ui ui_t;

ui_t             *ui_create(blelink_t *ble, jcl_system_t *sys, const char *startup_error);
void              ui_destroy(ui_t *ui);

/* Drain BLE events and draw one frame. */
void              ui_frame(ui_t *ui, double now);
