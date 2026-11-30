#pragma once

#include <stddef.h>
#include <stdint.h>

#include "scanner.h"

/*
 * Serialize one report window as v1 JSON (see docs/design.md).
 * Returns the string length, or -1 if buf is too small.
 */
int report_build_json(char *buf, size_t cap, int64_t t_ms, uint32_t window_ms,
                      const scanner_entry_t *entries, int n);

/* Worst-case JSON size for n entries. */
size_t report_max_size(int n);
