#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "jcl_json.h"
#include "jcl_scanner.h"

/* Max size of one report message. A window with more devices is split. */
#define REPORT_PART_MAX 4096

typedef bool (*report_publish_fn)(const char *json, size_t len);

/*
 * Streams one report window as v1 JSON parts (see docs/design.md) into a
 * caller-owned buffer, publishing each part when full.
 */
typedef struct {
    char             *buf;
    size_t            cap;
    report_publish_fn publish;
    jw_t              w;
    int64_t           t_ms;
    uint32_t          window_ms;
    int               part;
    int               in_part;      /* entries in the current part */
    int               parts_failed;
} report_t;

void report_begin(report_t *r, char *buf, size_t cap, report_publish_fn publish,
                  int64_t t_ms, uint32_t window_ms);

/* jcl_scan_cb_t compatible: ctx is the report_t. */
void report_add(const jcl_scan_entry_t *e, void *ctx);

/* Publish the final part. Returns the number of parts that failed to send. */
int report_end(report_t *r);
