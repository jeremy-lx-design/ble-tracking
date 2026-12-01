/*
 * bletrack app window: node management (jcl-devhost-ui) on the left and in
 * the Configure tab, live tracking views (ui_live.c) in the other tabs.
 */
#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CIMGUI_DEFINE_ENUMS_AND_STRUCTS
#include "cimgui.h"

#include "bletrack_proto.h"
#include "jcl_dhui.h"
#include "settings.h"
#include "ui_live.h"

#define V2(x, y)         ((ImVec2_c){ (float)(x), (float)(y) })
#define V4(r, g, b, a)   ((ImVec4_c){ (float)(r), (float)(g), (float)(b), (float)(a) })
#define COL_WARN         V4(0.95, 0.75, 0.30, 1)

/* Editable copy of the bletrack-specific part of a node's config. */
typedef struct {
    char  name[24];
    float pos[3];
    int   role;
    bool  led;

    int   scan_interval, scan_window;
    bool  scan_active;
    int   rssi_min;
    int   report_period;
    int   beacon_interval, beacon_tx, beacon_tx1m;
} form_t;

struct ui {
    jcl_dhui_t  *dh;
    form_t       form;
    settings_t   set;
    live_t      *live;
};

/* ------------------------------------------------------------------ */
/* jcl-devhost-ui hooks                                                */

static const char *jstr(const cJSON *o, const char *k, const char *def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) ? v->valuestring : def;
}

static double jnum(const cJSON *o, const char *k, double def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? v->valuedouble : def;
}

static bool jbool(const cJSON *o, const char *k)
{
    return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, k));
}

static void on_config(void *user, const cJSON *c)
{
    ui_t *ui = user;
    form_t *f = &ui->form;
    memset(f, 0, sizeof(*f));
    snprintf(f->name, sizeof(f->name), "%s", jstr(c, "name", ""));
    const cJSON *pos = cJSON_GetObjectItemCaseSensitive(c, "pos");
    for (int i = 0; i < 3 && cJSON_IsArray(pos); i++) {
        const cJSON *e = cJSON_GetArrayItem(pos, i);
        f->pos[i] = cJSON_IsNumber(e) ? (float)e->valuedouble : 0;
    }
    f->role = (int)jnum(c, "role", 0);
    f->led = jbool(c, "led");
    f->scan_interval = (int)jnum(c, "scan.interval_ms", 100);
    f->scan_window = (int)jnum(c, "scan.window_ms", 100);
    f->scan_active = jbool(c, "scan.active");
    f->rssi_min = (int)jnum(c, "scan.rssi_min", -100);
    f->report_period = (int)jnum(c, "report.period_ms", 1000);
    f->beacon_interval = (int)jnum(c, "beacon.interval_ms", 200);
    f->beacon_tx = (int)jnum(c, "beacon.tx_dbm", 0);
    f->beacon_tx1m = (int)jnum(c, "beacon.tx_1m_dbm", -59);
}

static void tab_general(void *user)
{
    ui_t *ui = user;
    form_t *f = &ui->form;
    igInputText("Name", f->name, sizeof(f->name), 0, NULL, NULL);
    igInputFloat3("Position (m)", f->pos, "%.3f", 0);
    if (igIsItemHovered(0)) {
        igSetTooltip("x, y, z in the floorplan frame (z = height above the floor)");
    }
    static const char *roles[] = { "Scanner + beacon", "Beacon only (calibration point)" };
    igCombo_Str_arr("Role", &f->role, roles, 2, -1);
    igCheckbox("Status LED", &f->led);
    igSpacing();
    if (igButton("Save", V2(120, 0))) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "name", f->name);
        cJSON *pos = cJSON_AddArrayToObject(p, "pos");
        for (int i = 0; i < 3; i++) {
            /* round to mm so the JSON stays short and exact */
            cJSON_AddItemToArray(pos, cJSON_CreateNumber((double)(int)(f->pos[i] * 1000 + (f->pos[i] < 0 ? -0.5f : 0.5f)) / 1000.0));
        }
        cJSON_AddNumberToObject(p, "role", f->role);
        cJSON_AddBoolToObject(p, "led", f->led);
        jcl_node_call(jcl_dhui_node(ui->dh), "config.set", p, jcl_dhui_on_saved, ui->dh);
    }
}

static void tab_scanning(void *user)
{
    ui_t *ui = user;
    form_t *f = &ui->form;
    igSeparatorText("Scanning");
    igSliderInt("Min RSSI", &f->rssi_min, -127, 0, "%d dBm", 0);
    if (igIsItemHovered(0)) {
        igSetTooltip("Advertisements weaker than this are dropped at the node");
    }
    igInputInt("Interval (ms)", &f->scan_interval, 10, 100, 0);
    igInputInt("Window (ms)", &f->scan_window, 10, 100, 0);
    igCheckbox("Active scan (request scan responses)", &f->scan_active);
    igInputInt("Report period (ms)", &f->report_period, 100, 1000, 0);

    igSeparatorText("Beacon");
    igInputInt("Beacon interval (ms)", &f->beacon_interval, 10, 100, 0);
    igSliderInt("Beacon TX power", &f->beacon_tx, -24, 20, "%d dBm", 0);
    igSliderInt("RSSI at 1 m", &f->beacon_tx1m, -100, 0, "%d dBm", 0);
    if (igIsItemHovered(0)) {
        igSetTooltip("Measured RSSI of this node's beacon at 1 m (used by the hub)");
    }

    igSpacing();
    if (igButton("Save", V2(120, 0))) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddNumberToObject(p, "scan.rssi_min", f->rssi_min);
        cJSON_AddNumberToObject(p, "scan.interval_ms", f->scan_interval);
        cJSON_AddNumberToObject(p, "scan.window_ms", f->scan_window);
        cJSON_AddBoolToObject(p, "scan.active", f->scan_active);
        cJSON_AddNumberToObject(p, "report.period_ms", f->report_period);
        cJSON_AddNumberToObject(p, "beacon.interval_ms", f->beacon_interval);
        cJSON_AddNumberToObject(p, "beacon.tx_dbm", f->beacon_tx);
        cJSON_AddNumberToObject(p, "beacon.tx_1m_dbm", f->beacon_tx1m);
        jcl_node_call(jcl_dhui_node(ui->dh), "config.set", p, jcl_dhui_on_saved, ui->dh);
    }
}

static void stats_rows(void *user, const cJSON *s)
{
    jcl_dhui_stat_row("Advertisements", "%d / s", (int)jnum(s, "adv_per_s", 0));
    jcl_dhui_stat_row("Devices (last window)", "%d", (int)jnum(s, "devices", 0));
    jcl_dhui_stat_row("Devices tracked", "%d", (int)jnum(s, "tracked", 0));
    jcl_dhui_stat_row("Reports sent", "%d (%d failed)", (int)jnum(s, "reports_sent", 0), (int)jnum(s, "reports_failed", 0));
}

static jcl_mqtt_t *dh_mqtt(void *user) { return live_mqtt(((ui_t *)user)->live); }
static const char *dh_prefix(void *user) { return live_prefix(((ui_t *)user)->live); }
static int dh_push(void *user, int *skipped) { return live_push_network(((ui_t *)user)->live, skipped); }
static void dh_net_status(void *user) { live_draw_net_status(((ui_t *)user)->live); }

static const jcl_dhui_tab_t k_tabs[] = {
    { "General", tab_general },
    { "Network", NULL },
    { "Scanning", tab_scanning },
    { "Stats", NULL },
    { "Maintenance", NULL },
};

static void on_rsp(void *user, const char *node_id, const char *json, size_t len)
{
    ui_t *ui = user;
    (void)len;
    jcl_node_handle_rsp(jcl_dhui_node(ui->dh), node_id, json);
}

ui_t *ui_create(blelink_t *ble, jcl_system_t *sys, const char *startup_error)
{
    ui_t *ui = calloc(1, sizeof(*ui));
    jcl_node_set_service(BLETRACK_UUID_SVC_STR, BLETRACK_UUID_RX_STR, BLETRACK_UUID_TX_STR);
    jcl_dhui_cfg_t cfg = {
        .ble = ble,
        .sys = sys,
        .banner = startup_error,
        .beacon = { .company = BLETRACK_COMPANY_ID, .magic = { BLETRACK_MAGIC_0, BLETRACK_MAGIC_1 },
                    .flag_adopted = BLETRACK_FLAG_ADOPTED, .flag_wifi = BLETRACK_FLAG_WIFI,
                    .flag_server = BLETRACK_FLAG_MQTT },
        .mqtt = dh_mqtt,
        .prefix = dh_prefix,
        .push_network = dh_push,
        .draw_net_status = dh_net_status,
        .tabs = k_tabs,
        .n_tabs = sizeof(k_tabs) / sizeof(k_tabs[0]),
        .on_config = on_config,
        .stats_rows = stats_rows,
        .user = ui,
    };
    ui->dh = jcl_dhui_create(&cfg);
    settings_load(&ui->set);
    ui->live = live_create(&ui->set, sys);
    live_set_rsp_handler(ui->live, on_rsp, ui);
    return ui;
}

void ui_destroy(ui_t *ui)
{
    if (!ui) {
        return;
    }
    jcl_dhui_destroy(ui->dh);
    live_destroy(ui->live);
    free(ui);
}

/* ------------------------------------------------------------------ */
/* Map                                                                 */

static void draw_map(ui_t *ui)
{
    jcl_node_t *n = jcl_dhui_node(ui->dh);
    const char *id = NULL;
    if (n->state == JCL_NODE_READY && n->config) {
        id = jstr(n->info, "id", NULL);
    }
    double xy[2];
    if (live_draw_map(ui->live, id, n->name, xy)) {
        cJSON *p = cJSON_CreateObject();
        cJSON *pos = cJSON_AddArrayToObject(p, "pos");
        cJSON_AddItemToArray(pos, cJSON_CreateNumber(xy[0]));
        cJSON_AddItemToArray(pos, cJSON_CreateNumber(xy[1]));
        cJSON_AddItemToArray(pos, cJSON_CreateNumber(ui->form.pos[2]));
        jcl_node_call(n, "config.set", p, jcl_dhui_on_saved, ui->dh);
        jcl_dhui_toast(ui->dh, "Moving %s to %.2f, %.2f", n->name, xy[0], xy[1]);
    }
}

/* ------------------------------------------------------------------ */
/* Frame                                                               */

void ui_frame(ui_t *ui, double now)
{
    jcl_dhui_tick(ui->dh, now);
    live_tick(ui->live, now);

    const ImGuiViewport *vp = igGetMainViewport();
    igSetNextWindowPos(vp->WorkPos, ImGuiCond_Always, V2(0, 0));
    igSetNextWindowSize(vp->WorkSize, ImGuiCond_Always);
    igBegin("bletrack", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                  ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);

    jcl_dhui_draw_banner(ui->dh);

    float left_w = 420;
    float bottom = igGetFrameHeightWithSpacing() + 4;
    if (igBeginChild_Str("left", V2(left_w, -bottom), ImGuiChildFlags_Borders, 0)) {
        jcl_dhui_draw_nodes(ui->dh);
        igSpacing();
        live_draw_connection(ui->live);
        igSpacing();
        char rid[13], rname[32];
        if (live_draw_network(ui->live, rid, rname)) {
            jcl_dhui_connect_remote(ui->dh, rid, rname);
        }
        igSpacing();
        jcl_dhui_draw_system(ui->dh);
    }
    igEndChild();
    igSameLine(0, -1);
    if (igBeginChild_Str("right", V2(0, -bottom), ImGuiChildFlags_Borders, 0)) {
        if (igBeginTabBar("views", 0)) {
            if (igBeginTabItem("Configure", NULL, jcl_dhui_select_pending(ui->dh) ? ImGuiTabItemFlags_SetSelected : 0)) {
                jcl_dhui_clear_select(ui->dh);
                jcl_dhui_draw_node(ui->dh);
                igEndTabItem();
            }
            if (igBeginTabItem("Map", NULL, 0)) {
                draw_map(ui);
                igEndTabItem();
            }
            if (igBeginTabItem("Devices", NULL, 0)) {
                live_draw_devices(ui->live);
                igEndTabItem();
            }
            if (igBeginTabItem("Links", NULL, 0)) {
                live_draw_links(ui->live);
                igEndTabItem();
            }
            if (igBeginTabItem("Calibrate", NULL, 0)) {
                live_draw_calibrate(ui->live);
                igEndTabItem();
            }
            igEndTabBar();
        }
    }
    igEndChild();

    const char *t = jcl_dhui_toast_text(ui->dh);
    if (t) {
        igTextColored(COL_WARN, "%s", t);
    } else {
        igTextDisabled("bletrack");
    }
    igEnd();
}
