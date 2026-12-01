/* The node's on-screen status pages (jcl-esp-ui). */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "jcl_board.h"
#include "jcl_mqtt_session.h"
#include "jcl_netguard.h"
#include "jcl_ota.h"
#include "jcl_settings.h"
#include "jcl_ui.h"
#include "jcl_wifi.h"
#include "node_config.h"
#include "stats.h"
#include "jcl_no_heap.h"

#define OK   JCL_LVL_OK
#define WARN JCL_LVL_WARN
#define BAD  JCL_LVL_BAD

#define row  jcl_view_info /* row(view, label, level, fmt, ...) */

/* clang-format off */
static void uptime_row(jcl_view_t *v) {
    int64_t s = esp_timer_get_time() / 1000000;
    if      (s >= 86400) row(v, "Up", OK, "%lld d %lld h",   s / 86400, s % 86400 / 3600);
    else if (s >= 3600)  row(v, "Up", OK, "%lld h %lld min", s / 3600,  s % 3600 / 60);
    else                 row(v, "Up", OK, "%lld min",        s / 60);
}

static inline void corner(jcl_view_t *v, const char *text, uint8_t level) {
    snprintf(v->corner, sizeof(v->corner), "%s", text);
    v->corner_level = level;
}

static inline const char *or_dash(const char *s) { return s[0] ? s : "-"; }

/* Page 0: is it working? */
static void page_health(jcl_view_t *v, const node_config_t *c, uint32_t st) {
    bool wifi = st & JCL_ST_WIFI;
    bool mqtt = st & JCL_ST_SERVER;

    if ((st & JCL_ST_NET_TRIAL) && !(wifi && mqtt)) row(v, "Wi-Fi", WARN, "New settings, revert in %d s", jcl_netguard_trial_left_s());
    else if (wifi)                                  row(v, "Wi-Fi", OK,   "Connected, %d dBm", jcl_wifi_rssi());
    else if (!c->wifi_ssid[0])                      row(v, "Wi-Fi", WARN, "Not set up");
    else                                            row(v, "Wi-Fi", BAD,  "Connecting...");

    if (mqtt)                  row(v, "Server", OK,   "Connected");
    else if (c->mqtt_uri[0])   row(v, "Server", WARN, "Offline");
    else                       row(v, "Server", WARN, "Not set up");

    if (st & JCL_ST_ADOPTED)   row(v, "System", OK,   "%s", c->system_id);
    else                       row(v, "System", WARN, "Adopt it in the app");

    row(v, "Radio", OK, "%lu adv/s, %u devices", (unsigned long)g_stats.adv_per_s, g_stats.devices);
    uptime_row(v);
}

/* Page 1: where is it on the network? */
static void page_network(jcl_view_t *v, const node_config_t *c, uint32_t st) {
    bool wifi = st & JCL_ST_WIFI;
    char ip[20];
    jcl_wifi_ip(ip, sizeof(ip));

    row(v, "IP",      OK, "%s",    wifi ? ip : "-");
    row(v, "Network", OK, "%s",    or_dash(c->wifi_ssid));
    if (wifi) row(v, "Signal", OK, "%d dBm", jcl_wifi_rssi());
    else      row(v, "Signal", OK, "-");
    row(v, "Broker",  OK, "%.39s", or_dash(c->mqtt_uri));
    row(v, "Node ID", OK, "%s",    node_id());
}
/* clang-format on */

/* Page 2: what is it running? */
static void page_system(jcl_view_t *v) {
    const esp_partition_t *run = esp_ota_get_running_partition();

    row(v, "Firmware", OK, "%s", esp_app_get_description()->version);
    row(v, "Board", OK, "%s", jcl_board_id());
    row(v, "Slot", OK, "%s, update %s", run ? run->label : "?", jcl_ota_state());
    row(v, "Memory", OK, "%lu KB free, min %lu", (unsigned long)(esp_get_free_heap_size() / 1024),
        (unsigned long)(esp_get_minimum_free_heap_size() / 1024));

    jcl_view_row_t *r = row(v, "Role", OK, "%s", "");
    jcl_settings_format_current(jcl_settings_find("role"), r->value, sizeof(r->value));
}

void status_page(int page, jcl_view_t *v) {
    const node_config_t *c  = node_config();
    uint32_t             st = jcl_status();

    snprintf(v->title, sizeof(v->title), "%s", c->name);

    /* clang-format off */
    if (!(st & JCL_ST_ADOPTED))     corner(v, "not adopted", WARN);
    else if (!(st & JCL_ST_WIFI))   corner(v, "no Wi-Fi",    BAD);
    else if (!(st & JCL_ST_SERVER)) corner(v, "no server",   WARN);
    else                            corner(v, "online",      OK);

    switch (page) {
    case 0:  page_health(v, c, st);  break;
    case 1:  page_network(v, c, st); break;
    default: page_system(v);         break;
    }
    /* clang-format on */
}
