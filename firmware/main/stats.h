#pragma once

#include <stdint.h>

/* Live counters, written by their owning module, read by RPC/status. */
typedef struct {
    uint32_t adv_per_s;       /* advertisements received, last window, per second */
    uint16_t devices;         /* devices in the last window */
    uint16_t tracked;         /* devices in the scanner table */
    uint32_t reports_sent;
    uint32_t reports_failed;
} node_stats_t;

extern volatile node_stats_t g_stats;
