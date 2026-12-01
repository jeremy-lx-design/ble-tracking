/* Placeholder backend for platforms without an implementation yet. */
#include "blelink.h"

blelink_t *blelink_open(void) { return NULL; }
void blelink_close(blelink_t *b) { (void)b; }
int  blelink_scan_start(blelink_t *b) { (void)b; return -1; }
void blelink_scan_stop(blelink_t *b) { (void)b; }
int  blelink_connect(blelink_t *b, uint64_t addr, const char *s, const char *w, const char *n)
{
    (void)b; (void)addr; (void)s; (void)w; (void)n;
    return -1;
}
int  blelink_write(blelink_t *b, int conn, const uint8_t *d, size_t len)
{
    (void)b; (void)conn; (void)d; (void)len;
    return -1;
}
void blelink_disconnect(blelink_t *b, int conn) { (void)b; (void)conn; }
bool blelink_poll(blelink_t *b, blelink_event_t *ev) { (void)b; (void)ev; return false; }
