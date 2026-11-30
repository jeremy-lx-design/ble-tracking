#include "report.h"

#include <inttypes.h>
#include <stdio.h>

#include "bletrack_proto.h"

/* Fixed part of one entry, without the adv payload:
 * {"a":"xxxxxxxxxxxx","at":1,"n":65535,"r":-100.0,"rmax":-100,"adv":""}, */
#define ENTRY_FIXED 80
#define HEADER_MAX  64

size_t report_max_size(int n)
{
    return HEADER_MAX + (size_t)n * (ENTRY_FIXED + 2 * SCANNER_ADV_MAX) + 4;
}

#define APPEND(...)                                              \
    do {                                                         \
        int w_ = snprintf(buf + len, cap - len, __VA_ARGS__);   \
        if (w_ < 0 || (size_t)w_ >= cap - len) return -1;        \
        len += w_;                                               \
    } while (0)

int report_build_json(char *buf, size_t cap, int64_t t_ms, uint32_t window_ms,
                      const scanner_entry_t *entries, int n)
{
    static const char hex[] = "0123456789abcdef";
    size_t len = 0;

    APPEND("{\"v\":%d,\"t\":%" PRId64 ",\"w\":%" PRIu32 ",\"d\":[",
           BLETRACK_REPORT_VERSION, t_ms, window_ms);

    for (int i = 0; i < n; i++) {
        const scanner_entry_t *e = &entries[i];
        const uint8_t *a = e->addr;
        /* NimBLE stores the address little endian; print MSB first. */
        APPEND("%s{\"a\":\"%02x%02x%02x%02x%02x%02x\",\"at\":%d,\"n\":%u,"
               "\"r\":%.1f,\"rmax\":%d",
               i ? "," : "", a[5], a[4], a[3], a[2], a[1], a[0],
               e->addr_type, e->count, (double)e->rssi_sum / e->count, e->rssi_max);

        if (e->adv_changed) {
            APPEND(",\"adv\":\"");
            if (cap - len < (size_t)e->adv_len * 2 + 1) {
                return -1;
            }
            for (int j = 0; j < e->adv_len; j++) {
                buf[len++] = hex[e->adv[j] >> 4];
                buf[len++] = hex[e->adv[j] & 0xf];
            }
            buf[len] = '\0';
            APPEND("\"");
        }
        APPEND("}");
    }
    APPEND("]}");
    return (int)len;
}
