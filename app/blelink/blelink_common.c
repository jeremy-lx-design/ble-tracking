#include "blelink.h"

#include <stdio.h>

void blelink_addr_str(uint64_t addr, char *buf)
{
    snprintf(buf, 18, "%02x:%02x:%02x:%02x:%02x:%02x",
             (unsigned)(addr >> 40) & 0xff, (unsigned)(addr >> 32) & 0xff,
             (unsigned)(addr >> 24) & 0xff, (unsigned)(addr >> 16) & 0xff,
             (unsigned)(addr >> 8) & 0xff, (unsigned)addr & 0xff);
}
