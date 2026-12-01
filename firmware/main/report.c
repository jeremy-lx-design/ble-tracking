#include "report.h"

#include "bletrack_proto.h"
#include "jcl_no_heap.h"

/* Worst-case size of one entry:
 * {"a":"xxxxxxxxxxxx","at":1,"n":65535,"r":-127.0,"rmax":-127,"adv":"<62 hex>"}, */
#define ENTRY_MAX (90 + 4 * JCL_SCANNER_ADV_MAX)
/* Closing: ],"end":true} */
#define TAIL_MAX  16

static void open_part(report_t *r) {
    jw_init(&r->w, r->buf, r->cap);
    jw_obj(&r->w);
    jw_kint(&r->w, "v", BLETRACK_REPORT_VERSION);
    jw_kint(&r->w, "t", r->t_ms);
    jw_kint(&r->w, "w", r->window_ms);
    jw_kint(&r->w, "p", r->part);
    jw_key(&r->w, "d");
    jw_arr(&r->w);
    r->in_part = 0;
}

static void close_part(report_t *r, bool last) {
    jw_arr_end(&r->w);
    if (last) {
        jw_kbool(&r->w, "end", true);
    }
    jw_obj_end(&r->w);
    if (jw_failed(&r->w) || !r->publish(r->buf, r->w.len)) {
        r->parts_failed++;
    }
    r->part++;
}

void report_begin(report_t *r, char *buf, size_t cap, report_publish_fn publish, int64_t t_ms, uint32_t window_ms) {
    r->buf          = buf;
    r->cap          = cap;
    r->publish      = publish;
    r->t_ms         = t_ms;
    r->window_ms    = window_ms;
    r->part         = 0;
    r->parts_failed = 0;
    open_part(r);
}

void report_add(const jcl_scan_entry_t *e, void *ctx) {
    report_t *r = ctx;
    if (r->in_part > 0 && jw_room(&r->w) < ENTRY_MAX + TAIL_MAX) {
        close_part(r, false);
        open_part(r);
    }

    const uint8_t *a      = e->addr;
    /* NimBLE stores the address little endian; send MSB first. */
    uint8_t        msb[6] = {a[5], a[4], a[3], a[2], a[1], a[0]};
    /* Mean RSSI in tenths of a dB, rounded half away from zero. */
    int32_t        sum10  = e->rssi_sum * 10;
    int32_t        mean10 = sum10 >= 0 ? (sum10 + e->count / 2) / e->count : (sum10 - e->count / 2) / e->count;

    jw_t          *w      = &r->w;
    jw_obj(w);
    jw_key(w, "a");
    jw_hex(w, msb, 6);
    jw_kint(w, "at", e->addr_type);
    jw_kint(w, "n", e->count);
    jw_key(w, "r");
    jw_fixed(w, mean10, 1);
    jw_kint(w, "rmax", e->rssi_max);
    if (jcl_scan_rsp_changed(e)) {
        jw_key(w, "rsp");
        jw_hex(w, e->rsp, e->rsp_len);
    }
    if (jcl_scan_adv_changed(e)) {
        jw_key(w, "adv");
        jw_hex(w, e->adv, e->adv_len);
    }
    jw_obj_end(w);
    r->in_part++;
}

int report_end(report_t *r) {
    close_part(r, true);
    return r->parts_failed;
}
