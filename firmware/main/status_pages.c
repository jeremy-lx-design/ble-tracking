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

static void uptime(char *buf, int cap)
{
    int64_t s = esp_timer_get_time() / 1000000;
    if (s >= 86400) snprintf(buf, cap, "%lld d %lld h", s / 86400, s % 86400 / 3600);
    else if (s >= 3600) snprintf(buf, cap, "%lld h %lld min", s / 3600, s % 3600 / 60);
    else snprintf(buf, cap, "%lld min", s / 60);
}

static inline void corner(jcl_view_t *v, const char *text, uint8_t level)
{
    snprintf(v->corner, sizeof(v->corner), "%s", text);
    v->corner_level = level;
}

void status_page(int page, jcl_view_t *v)
{
    const node_config_t *c    = node_config();
    uint32_t             st   = jcl_status();
    bool                 wifi = st & JCL_ST_WIFI, mqtt = st & JCL_ST_SERVER;
    snprintf(v->title, sizeof(v->title), "%s", c->name);
    if (!(st & JCL_ST_ADOPTED)) corner(v, "not adopted", JCL_LVL_WARN);
    else if (!wifi)             corner(v, "no Wi-Fi", JCL_LVL_BAD);
    else if (!mqtt)             corner(v, "no server", JCL_LVL_WARN);
    else                        corner(v, "online", JCL_LVL_OK);
    jcl_view_row_t *r;
    char ip[20];
    switch (page) {
    case 0:
        r = jcl_view_add(v, "Wi-Fi", JCL_ROW_INFO);
        if ((st & JCL_ST_NET_TRIAL) && !(wifi && mqtt)) {
            snprintf(r->value, sizeof(r->value), "New settings, revert in %d s", jcl_netguard_trial_left_s());
            r->level = JCL_LVL_WARN;
        } else if (wifi) snprintf(r->value, sizeof(r->value), "Connected, %d dBm", jcl_wifi_rssi());
        else if (!c->wifi_ssid[0]) { snprintf(r->value, sizeof(r->value), "Not set up"); r->level = JCL_LVL_WARN; }
        else { snprintf(r->value, sizeof(r->value), "Connecting..."); r->level = JCL_LVL_BAD; }
        r = jcl_view_add(v, "Server", JCL_ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%s", mqtt ? "Connected" : c->mqtt_uri[0] ? "Offline" : "Not set up");
        if (!mqtt) r->level = JCL_LVL_WARN;
        r = jcl_view_add(v, "System", JCL_ROW_INFO);
        if (st & JCL_ST_ADOPTED) snprintf(r->value, sizeof(r->value), "%s", c->system_id);
        else { snprintf(r->value, sizeof(r->value), "Adopt it in the app"); r->level = JCL_LVL_WARN; }
        r = jcl_view_add(v, "Radio", JCL_ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%lu adv/s, %u devices", (unsigned long)g_stats.adv_per_s, g_stats.devices);
        r = jcl_view_add(v, "Up", JCL_ROW_INFO);
        uptime(r->value, sizeof(r->value));
        break;
    case 1:
        jcl_wifi_ip(ip, sizeof(ip));
        r = jcl_view_add(v, "IP", JCL_ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%s", wifi ? ip : "-");
        r = jcl_view_add(v, "Network", JCL_ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%s", c->wifi_ssid[0] ? c->wifi_ssid : "-");
        r = jcl_view_add(v, "Signal", JCL_ROW_INFO);
        if (wifi) snprintf(r->value, sizeof(r->value), "%d dBm", jcl_wifi_rssi()); else snprintf(r->value, sizeof(r->value), "-");
        r = jcl_view_add(v, "Broker", JCL_ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%.39s", c->mqtt_uri[0] ? c->mqtt_uri : "-");
        r = jcl_view_add(v, "Node ID", JCL_ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%s", node_id());
        break;
    default: {
        const esp_partition_t *run = esp_ota_get_running_partition();
        r = jcl_view_add(v, "Firmware", JCL_ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%s", esp_app_get_description()->version);
        r = jcl_view_add(v, "Board", JCL_ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%s", jcl_board_id());
        r = jcl_view_add(v, "Slot", JCL_ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%s, update %s", run ? run->label : "?", jcl_ota_state());
        r = jcl_view_add(v, "Memory", JCL_ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%lu KB free, min %lu", (unsigned long)(esp_get_free_heap_size() / 1024),
                 (unsigned long)(esp_get_minimum_free_heap_size() / 1024));
        r = jcl_view_add(v, "Role", JCL_ROW_INFO);
        jcl_settings_format_current(jcl_settings_find("role"), r->value, sizeof(r->value));
        break;
    }
    }
}
