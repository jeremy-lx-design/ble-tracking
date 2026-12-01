#include "ui.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CIMGUI_DEFINE_ENUMS_AND_STRUCTS
#include "cimgui.h"

#include "bletrack_proto.h"
#include "node.h"
#include "settings.h"
#include "ui_live.h"

#define MAX_SEEN        64
#define SEEN_TIMEOUT_S  15.0
#define STATS_PERIOD_S  2.0
#define REBOOT_WAIT_S   6.0

#define V2(x, y)         ((ImVec2_c){ (float)(x), (float)(y) })
#define V4(r, g, b, a)   ((ImVec4_c){ (float)(r), (float)(g), (float)(b), (float)(a) })
#define COL_OK           V4(0.40, 0.85, 0.45, 1)
#define COL_WARN         V4(0.95, 0.75, 0.30, 1)
#define COL_BAD          V4(0.95, 0.40, 0.40, 1)
#define COL_DIM          V4(0.60, 0.60, 0.60, 1)

typedef struct {
    bool     used;
    uint64_t addr;
    char     name[32];
    int8_t   rssi;
    uint8_t  flags;
    int8_t   tx1m;
    uint8_t  role;
    double   last_seen;
} seen_t;

/* Editable copy of the node config. */
typedef struct {
    char  name[24];
    float pos[3];
    int   role;
    bool  led;

    char  ssid[33];
    char  pass[65];
    bool  pass_set;
    int   tx_dbm;
    char  mqtt_uri[128];
    char  mqtt_user[64];
    char  mqtt_pass[64];
    bool  mqtt_pass_set;
    char  mqtt_prefix[32];
    char  ntp[64];
    bool  custom;       /* own network instead of the system's */

    int   scan_interval, scan_window;
    bool  scan_active;
    int   rssi_min;
    int   report_period;
    int   beacon_interval, beacon_tx, beacon_tx1m;
} form_t;

typedef struct {
    char  ssid[33];
    int   rssi;
    int   auth;
} ap_t;

struct ui {
    blelink_t   *ble;
    bt_system_t *sys;
    char         banner[256];   /* persistent error (e.g. no adapter) */
    char         toast[256];
    double       toast_until;
    double       now;

    seen_t       seen[MAX_SEEN];

    node_t       node;
    const cJSON *form_src;      /* config object the form was loaded from */
    form_t       form;
    double       next_stats;
    bool         stats_tab;

    ap_t         aps[16];
    int          n_aps;
    bool         scanning_wifi;

    double       reconnect_at;  /* auto-reconnect after a reboot */
    uint64_t     reconnect_addr;
    char         reconnect_name[32];
    bool         reconnect_remote;
    char         reconnect_id[13];
    bool         select_configure;

    bool         show_key;
    sys_net_t    net_edit;      /* system network form */
    bool         net_loaded;

    settings_t   set;
    live_t      *live;
    char         imp_id[SYSTEM_ID_MAX];
    char         imp_key[65];
};

static void toast(ui_t *ui, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(ui->toast, sizeof(ui->toast), fmt, ap);
    va_end(ap);
    ui->toast_until = ui->now + 6.0;
}

static void on_rsp(void *user, const char *node_id, const char *json, size_t len);

ui_t *ui_create(blelink_t *ble, bt_system_t *sys, const char *startup_error)
{
    ui_t *ui = calloc(1, sizeof(*ui));
    ui->ble = ble;
    ui->sys = sys;
    ui->node.ble = ble;
    ui->node.sys = sys;
    if (startup_error) {
        snprintf(ui->banner, sizeof(ui->banner), "%s", startup_error);
    }
    if (ble) {
        blelink_scan_start(ble);
    }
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
    node_close(&ui->node);
    live_destroy(ui->live);
    free(ui);
}

/* ------------------------------------------------------------------ */
/* Scan list                                                           */

static void on_adv(ui_t *ui, const blelink_event_t *ev)
{
    if (!ev->has_mfg || ev->mfg_company != BLETRACK_COMPANY_ID || ev->mfg_len < 6 ||
        ev->mfg[0] != BLETRACK_MAGIC_0 || ev->mfg[1] != BLETRACK_MAGIC_1) {
        return;
    }
    seen_t *slot = NULL, *oldest = NULL;
    for (int i = 0; i < MAX_SEEN; i++) {
        seen_t *s = &ui->seen[i];
        if (s->used && s->addr == ev->addr) {
            slot = s;
            break;
        }
        if (!s->used && !slot) {
            slot = s;
        }
        if (!oldest || s->last_seen < oldest->last_seen) {
            oldest = s;
        }
    }
    if (!slot) {
        slot = oldest;
    }
    if (!slot->used || slot->addr != ev->addr) {
        memset(slot, 0, sizeof(*slot));
        slot->used = true;
        slot->addr = ev->addr;
    }
    if (ev->name[0]) {
        snprintf(slot->name, sizeof(slot->name), "%s", ev->name);
    }
    slot->rssi = ev->rssi;
    /* mfg payload: magic(2) version(1) flags(1) tx1m(1) role(1) */
    slot->flags = ev->mfg[3];
    slot->tx1m = (int8_t)ev->mfg[4];
    slot->role = ev->mfg[5];
    slot->last_seen = ui->now;
}

static void connect_to(ui_t *ui, uint64_t addr, const char *name)
{
    ui->form_src = NULL;
    ui->n_aps = 0;
    ui->reconnect_at = 0;
    node_open(&ui->node, ui->ble, ui->sys, addr, name);
    ui->select_configure = true;
}

static void connect_remote(ui_t *ui, const char *id, const char *name)
{
    ui->form_src = NULL;
    ui->n_aps = 0;
    ui->reconnect_at = 0;
    node_open_remote(&ui->node, live_mqtt(ui->live), ui->sys, live_prefix(ui->live), id, name);
    ui->select_configure = true;
}

static void schedule_reconnect(ui_t *ui)
{
    /* over the network the node also has to rejoin Wi-Fi and the broker */
    ui->reconnect_at = ui->now + (ui->node.remote ? 15.0 : REBOOT_WAIT_S);
    ui->reconnect_addr = ui->node.addr;
    ui->reconnect_remote = ui->node.remote;
    snprintf(ui->reconnect_id, sizeof(ui->reconnect_id), "%s", ui->node.node_id);
    snprintf(ui->reconnect_name, sizeof(ui->reconnect_name), "%s", ui->node.name);
}

static void on_rsp(void *user, const char *node_id, const char *json, size_t len)
{
    ui_t *ui = user;
    (void)len;
    node_handle_rsp(&ui->node, node_id, json);
}

static void flag(const char *label, bool on, ImVec4_c on_col)
{
    igTextColored(on ? on_col : COL_DIM, "%s", label);
}

static void draw_nodes(ui_t *ui)
{
    igSeparatorText("Nearby nodes");
    if (!ui->ble) {
        igTextColored(COL_BAD, "Bluetooth unavailable");
        return;
    }
    ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH;
    if (igBeginTable("nodes", 3, tf, V2(0, 0), 0)) {
        igTableSetupColumn("Node", ImGuiTableColumnFlags_WidthStretch, 0, 0);
        igTableSetupColumn("RSSI", ImGuiTableColumnFlags_WidthFixed, 40, 0);
        igTableSetupColumn("State", ImGuiTableColumnFlags_WidthFixed, 150, 0);
        igTableHeadersRow();
        int shown = 0;
        for (int i = 0; i < MAX_SEEN; i++) {
            seen_t *s = &ui->seen[i];
            if (!s->used) {
                continue;
            }
            if (ui->now - s->last_seen > SEEN_TIMEOUT_S) {
                s->used = false;
                continue;
            }
            shown++;
            igPushID_Ptr(s);
            igTableNextRow(0, 0);
            igTableNextColumn();
            char addr[18];
            blelink_addr_str(s->addr, addr);
            char label[80];
            snprintf(label, sizeof(label), "%s\n%s", s->name[0] ? s->name : "(no name)", addr);
            bool selected = ui->node.addr == s->addr && ui->node.state != NODE_IDLE;
            if (igSelectable_Bool(label, selected, ImGuiSelectableFlags_SpanAllColumns, V2(0, 0))) {
                connect_to(ui, s->addr, s->name);
            }
            igTableNextColumn();
            igText("%d", s->rssi);
            igTableNextColumn();
            flag("adopted", s->flags & BLETRACK_FLAG_ADOPTED, COL_OK);
            igSameLine(0, 4);
            flag("wifi", s->flags & BLETRACK_FLAG_WIFI, COL_OK);
            igSameLine(0, 4);
            flag("mqtt", s->flags & BLETRACK_FLAG_MQTT, COL_OK);
            igPopID();
        }
        igEndTable();
        if (!shown) {
            igTextDisabled("Scanning... (power a node within range)");
        }
    }
}

/* ------------------------------------------------------------------ */
/* System                                                              */

static void draw_system_network(ui_t *ui);

static void draw_system(ui_t *ui)
{
    igSeparatorText("System");
    igText("ID: %s", ui->sys->id);
    if (igIsItemHovered(0)) {
        igSetTooltip("Stored in %s", ui->sys->path);
    }
    char hex[65];
    system_key_hex(ui->sys, hex);
    igCheckbox("Show key", &ui->show_key);
    if (ui->show_key) {
        igTextWrapped("%s", hex);
        if (igSmallButton("Copy key")) {
            igSetClipboardText(hex);
        }
        igSpacing();
        igTextDisabled("Import (use the same system on another computer):");
        igInputTextWithHint("##impid", "system id", ui->imp_id, sizeof(ui->imp_id), 0, NULL, NULL);
        igInputTextWithHint("##impkey", "key (64 hex)", ui->imp_key, sizeof(ui->imp_key),
                            ImGuiInputTextFlags_CharsNoBlank, NULL, NULL);
        if (igButton("Import", V2(0, 0))) {
            char msg[160];
            if (system_import(ui->sys, ui->imp_id, ui->imp_key, msg, sizeof(msg))) {
                toast(ui, "System imported: %s", ui->sys->id);
                ui->imp_id[0] = ui->imp_key[0] = '\0';
            } else {
                toast(ui, "%s", msg);
            }
        }
    }
    draw_system_network(ui);
}

static void draw_system_network(ui_t *ui)
{
    sys_net_t *e = &ui->net_edit;
    if (!ui->net_loaded) {
        *e = ui->sys->net;
        ui->net_loaded = true;
    }
    if (!igCollapsingHeader_TreeNodeFlags("Network (all nodes)", system_net_ready(ui->sys) ? 0 : ImGuiTreeNodeFlags_DefaultOpen)) {
        return;
    }
    igTextDisabled("Every node uses this unless it's set to its own network.");
    igInputText("Wi-Fi SSID", e->ssid, sizeof(e->ssid), 0, NULL, NULL);
    igInputText("Wi-Fi password", e->pass, sizeof(e->pass), ImGuiInputTextFlags_Password, NULL, NULL);
    igInputTextWithHint("Broker", "mqtt://192.168.1.10:1883", e->mqtt_uri, sizeof(e->mqtt_uri),
                        ImGuiInputTextFlags_CharsNoBlank, NULL, NULL);
    igInputText("MQTT user", e->mqtt_user, sizeof(e->mqtt_user), 0, NULL, NULL);
    igInputText("MQTT password", e->mqtt_pass, sizeof(e->mqtt_pass), ImGuiInputTextFlags_Password, NULL, NULL);
    igInputTextWithHint("Topic prefix", "bletrack", e->mqtt_prefix, sizeof(e->mqtt_prefix),
                        ImGuiInputTextFlags_CharsNoBlank, NULL, NULL);
    igInputTextWithHint("NTP server", "pool.ntp.org", e->ntp, sizeof(e->ntp), ImGuiInputTextFlags_CharsNoBlank,
                        NULL, NULL);
    bool changed = memcmp(e, &ui->sys->net, sizeof(*e)) != 0;
    igBeginDisabled(!changed);
    if (igButton("Save", V2(0, 0))) {
        char msg[160];
        ui->sys->net = *e;
        if (system_save(ui->sys, msg, sizeof(msg))) toast(ui, "System network saved"); else toast(ui, "%s", msg);
    }
    igEndDisabled();
    igSameLine(0, -1);
    igBeginDisabled(!e->ssid[0] || !e->mqtt_uri[0]);
    if (igButton("Save and send to nodes", V2(0, 0))) {
        char msg[160];
        ui->sys->net = *e;
        if (!system_save(ui->sys, msg, sizeof(msg))) {
            toast(ui, "%s", msg);
        } else {
            int custom = 0, sent = live_push_network(ui->live, &custom);
            toast(ui, "Sent to %d node%s%s. Nodes that can't connect go back to their previous network after 2 min.",
                  sent, sent == 1 ? "" : "s", custom ? " (skipped nodes with their own network)" : "");
        }
    }
    igEndDisabled();
    live_draw_net_status(ui->live);
}

/* ------------------------------------------------------------------ */
/* Node panel                                                          */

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

static void load_form(ui_t *ui, const cJSON *c)
{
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
    snprintf(f->ssid, sizeof(f->ssid), "%s", jstr(c, "wifi.ssid", ""));
    f->pass_set = jbool(c, "wifi.pass_set");
    f->tx_dbm = (int)jnum(c, "wifi.tx_dbm", 20);
    f->custom = jbool(c, "net.custom");
    snprintf(f->mqtt_uri, sizeof(f->mqtt_uri), "%s", jstr(c, "mqtt.uri", ""));
    snprintf(f->mqtt_user, sizeof(f->mqtt_user), "%s", jstr(c, "mqtt.user", ""));
    f->mqtt_pass_set = jbool(c, "mqtt.pass_set");
    snprintf(f->mqtt_prefix, sizeof(f->mqtt_prefix), "%s", jstr(c, "mqtt.prefix", "bletrack"));
    snprintf(f->ntp, sizeof(f->ntp), "%s", jstr(c, "ntp.server", ""));
    f->scan_interval = (int)jnum(c, "scan.interval_ms", 100);
    f->scan_window = (int)jnum(c, "scan.window_ms", 100);
    f->scan_active = jbool(c, "scan.active");
    f->rssi_min = (int)jnum(c, "scan.rssi_min", -100);
    f->report_period = (int)jnum(c, "report.period_ms", 1000);
    f->beacon_interval = (int)jnum(c, "beacon.interval_ms", 200);
    f->beacon_tx = (int)jnum(c, "beacon.tx_dbm", 0);
    f->beacon_tx1m = (int)jnum(c, "beacon.tx_1m_dbm", -59);
}

static void on_saved(void *user, const cJSON *res, const cJSON *err)
{
    ui_t *ui = user;
    if (err) {
        toast(ui, "Save failed: %s", jstr(err, "msg", "?"));
        return;
    }
    if (jbool(res, "reboot")) {
        toast(ui, "Saved. Node is rebooting to apply network settings...");
        ui->node.rebooting = true;
        schedule_reconnect(ui);
    } else {
        toast(ui, "Saved");
        node_refresh_config(&ui->node);
    }
}

static void on_simple(void *user, const cJSON *res, const cJSON *err)
{
    ui_t *ui = user;
    if (err) {
        toast(ui, "Failed: %s", jstr(err, "msg", "?"));
    }
}

static void on_stats(void *user, const cJSON *res, const cJSON *err)
{
    ui_t *ui = user;
    if (res) {
        cJSON_Delete(ui->node.stats);
        ui->node.stats = cJSON_Duplicate(res, 1);
    }
}

static void on_wifi_scan(void *user, const cJSON *res, const cJSON *err)
{
    ui_t *ui = user;
    ui->scanning_wifi = false;
    if (err) {
        toast(ui, "Wi-Fi scan failed: %s", jstr(err, "msg", "?"));
        return;
    }
    ui->n_aps = 0;
    const cJSON *a;
    cJSON_ArrayForEach(a, cJSON_GetObjectItemCaseSensitive(res, "aps"))
    {
        if (ui->n_aps >= (int)(sizeof(ui->aps) / sizeof(ui->aps[0]))) {
            break;
        }
        ap_t *ap = &ui->aps[ui->n_aps++];
        snprintf(ap->ssid, sizeof(ap->ssid), "%s", jstr(a, "ssid", ""));
        ap->rssi = (int)jnum(a, "rssi", 0);
        ap->auth = (int)jnum(a, "auth", 0);
    }
}

static void on_reboot(void *user, const cJSON *res, const cJSON *err)
{
    ui_t *ui = user;
    if (err) {
        toast(ui, "Failed: %s", jstr(err, "msg", "?"));
        return;
    }
    ui->node.rebooting = true;
    schedule_reconnect(ui);
}

static void on_factory_reset(void *user, const cJSON *res, const cJSON *err)
{
    ui_t *ui = user;
    if (err) {
        toast(ui, "Failed: %s", jstr(err, "msg", "?"));
        return;
    }
    toast(ui, "Factory reset. The node will come back unadopted.");
    ui->node.rebooting = true;
}

static void tab_general(ui_t *ui)
{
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
        node_call(&ui->node, "config.set", p, on_saved, ui);
    }
}

static const char *auth_name(int a)
{
    static const char *n[] = { "open", "WEP", "WPA", "WPA2", "WPA/WPA2", "Enterprise",
                               "WPA3", "WPA2/WPA3", "WAPI", "OWE" };
    return a >= 0 && a < (int)(sizeof(n) / sizeof(n[0])) ? n[a] : "?";
}

static void tab_network(ui_t *ui)
{
    form_t *f = &ui->form;
    const sys_net_t *sn = &ui->sys->net;
    igCheckbox("Use its own network instead of the system's", &f->custom);
    if (igIsItemHovered(0)) {
        igSetTooltip("Off: this node uses the network set under System > Network, and follows\n"
                     "changes made there. On: set Wi-Fi and MQTT for this node only.");
    }
    if (!f->custom) {
        igSpacing();
        if (system_net_ready(ui->sys)) {
            igText("Follows the system network: Wi-Fi \"%s\", broker %s", sn->ssid, sn->mqtt_uri);
        } else {
            igTextColored(COL_WARN, "The system network isn't set up yet: System > Network (left panel).");
        }
        igSliderInt("Max TX power", &f->tx_dbm, 2, 20, "%d dBm", 0);
        if (igIsItemHovered(0)) {
            igSetTooltip("Per node (hardware dependent). Lower this if the node can't connect\n"
                         "(AUTH_EXPIRE): some boards can't transmit cleanly at full power.");
        }
        igSpacing();
        igBeginDisabled(!system_net_ready(ui->sys));
        if (igButton("Apply", V2(180, 0))) {
            cJSON *p = system_net_params(ui->sys);
            cJSON_AddNumberToObject(p, "wifi.tx_dbm", f->tx_dbm);
            node_call(&ui->node, "config.set", p, on_saved, ui);
        }
        igEndDisabled();
        igSameLine(0, -1);
        igTextDisabled("restarts the node only if something changed; reverts by itself if it can't connect");
        return;
    }
    igSeparatorText("Wi-Fi");
    igInputText("SSID", f->ssid, sizeof(f->ssid), 0, NULL, NULL);
    igSameLine(0, -1);
    igBeginDisabled(ui->scanning_wifi);
    if (igButton(ui->scanning_wifi ? "Scanning..." : "Scan", V2(0, 0))) {
        ui->scanning_wifi = true;
        node_call(&ui->node, "wifi.scan", NULL, on_wifi_scan, ui);
    }
    igEndDisabled();
    if (ui->n_aps > 0) {
        if (igBeginChild_Str("aps", V2(0, 120), ImGuiChildFlags_Borders, 0)) {
            for (int i = 0; i < ui->n_aps; i++) {
                char label[96];
                snprintf(label, sizeof(label), "%-32s %4d dBm  %s", ui->aps[i].ssid, ui->aps[i].rssi,
                         auth_name(ui->aps[i].auth));
                if (igSelectable_Bool(label, strcmp(f->ssid, ui->aps[i].ssid) == 0, 0, V2(0, 0))) {
                    snprintf(f->ssid, sizeof(f->ssid), "%s", ui->aps[i].ssid);
                }
            }
        }
        igEndChild();
    }
    igInputTextWithHint("Password", f->pass_set ? "(unchanged)" : "", f->pass, sizeof(f->pass),
                        ImGuiInputTextFlags_Password, NULL, NULL);
    igSliderInt("Max TX power", &f->tx_dbm, 2, 20, "%d dBm", 0);
    if (igIsItemHovered(0)) {
        igSetTooltip("Lower this if the node can't connect (AUTH_EXPIRE): some boards\n"
                     "can't transmit cleanly at full power.");
    }

    igSeparatorText("MQTT");
    igInputTextWithHint("Broker URI", "mqtt://192.168.1.10:1883", f->mqtt_uri, sizeof(f->mqtt_uri),
                        ImGuiInputTextFlags_CharsNoBlank, NULL, NULL);
    igInputText("Username", f->mqtt_user, sizeof(f->mqtt_user), 0, NULL, NULL);
    igInputTextWithHint("MQTT password", f->mqtt_pass_set ? "(unchanged)" : "", f->mqtt_pass,
                        sizeof(f->mqtt_pass), ImGuiInputTextFlags_Password, NULL, NULL);
    igInputText("Topic prefix", f->mqtt_prefix, sizeof(f->mqtt_prefix),
                ImGuiInputTextFlags_CharsNoBlank, NULL, NULL);

    igSeparatorText("Time");
    igInputText("NTP server", f->ntp, sizeof(f->ntp), ImGuiInputTextFlags_CharsNoBlank, NULL, NULL);

    igSpacing();
    if (igButton("Apply (reboots node)", V2(180, 0))) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddBoolToObject(p, "net.custom", true);
        cJSON_AddStringToObject(p, "wifi.ssid", f->ssid);
        if (f->pass[0] || !f->pass_set) {
            cJSON_AddStringToObject(p, "wifi.pass", f->pass);
        }
        cJSON_AddNumberToObject(p, "wifi.tx_dbm", f->tx_dbm);
        cJSON_AddStringToObject(p, "mqtt.uri", f->mqtt_uri);
        cJSON_AddStringToObject(p, "mqtt.user", f->mqtt_user);
        if (f->mqtt_pass[0] || !f->mqtt_pass_set) {
            cJSON_AddStringToObject(p, "mqtt.pass", f->mqtt_pass);
        }
        cJSON_AddStringToObject(p, "mqtt.prefix", f->mqtt_prefix);
        cJSON_AddStringToObject(p, "ntp.server", f->ntp);
        node_call(&ui->node, "config.set", p, on_saved, ui);
    }
}

static void tab_scanning(ui_t *ui)
{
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
        node_call(&ui->node, "config.set", p, on_saved, ui);
    }
}

static void stat_row(const char *k, const char *fmt, ...)
{
    igTableNextRow(0, 0);
    igTableNextColumn();
    igTextDisabled("%s", k);
    igTableNextColumn();
    char buf[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    igTextUnformatted(buf, NULL);
}

static void tab_stats(ui_t *ui)
{
    ui->stats_tab = true;
    const cJSON *s = ui->node.stats;
    if (!s) {
        igTextDisabled("Loading...");
        return;
    }
    if (igBeginTable("stats", 2, ImGuiTableFlags_RowBg, V2(0, 0), 0)) {
        igTableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed, 160, 0);
        igTableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch, 0, 0);
        int up = (int)jnum(s, "up", 0);
        stat_row("Uptime", "%dd %02d:%02d:%02d", up / 86400, up / 3600 % 24, up / 60 % 60, up % 60);
        stat_row("Free heap", "%.1f KB (min %.1f KB)", jnum(s, "heap", 0) / 1024, jnum(s, "heap_min", 0) / 1024);
        if (jbool(s, "wifi")) {
            stat_row("Wi-Fi", "connected, %d dBm, %s", (int)jnum(s, "wifi_rssi", 0), jstr(s, "ip", ""));
        } else {
            stat_row("Wi-Fi", "not connected");
        }
        stat_row("MQTT", "%s", jbool(s, "mqtt") ? "connected" : "not connected");
        stat_row("Advertisements", "%d / s", (int)jnum(s, "adv_per_s", 0));
        stat_row("Devices (last window)", "%d", (int)jnum(s, "devices", 0));
        stat_row("Devices tracked", "%d", (int)jnum(s, "tracked", 0));
        stat_row("Reports sent", "%d (%d failed)", (int)jnum(s, "reports_sent", 0), (int)jnum(s, "reports_failed", 0));
        igEndTable();
    }
}

static void tab_maintenance(ui_t *ui)
{
    const cJSON *i = ui->node.info;
    igText("Firmware %s on %s, id %s", jstr(i, "fw", "?"), jstr(i, "chip", "?"), jstr(i, "id", "?"));
    igSpacing();
    if (igButton("Reboot", V2(140, 0))) {
        node_call(&ui->node, "reboot", NULL, on_reboot, ui);
    }
    igSameLine(0, -1);
    igPushStyleColor_Vec4(ImGuiCol_Button, V4(0.55, 0.15, 0.15, 1));
    if (igButton("Factory reset...", V2(140, 0))) {
        igOpenPopup_Str("Factory reset?", 0);
    }
    igPopStyleColor(1);
    if (igBeginPopupModal("Factory reset?", NULL, ImGuiWindowFlags_AlwaysAutoResize)) {
        igText("Erase all settings on %s and remove it from system %s?", ui->node.name, ui->sys->id);
        if (igButton("Erase", V2(120, 0))) {
            node_call(&ui->node, "factory_reset", NULL, on_factory_reset, ui);
            igCloseCurrentPopup();
        }
        igSameLine(0, -1);
        if (igButton("Cancel", V2(120, 0))) {
            igCloseCurrentPopup();
        }
        igEndPopup();
    }
}

static void draw_node(ui_t *ui)
{
    node_t *n = &ui->node;
    if (n->state == NODE_IDLE) {
        igTextDisabled("Select a node on the left to configure it.");
        return;
    }
    char addr[18];
    blelink_addr_str(n->addr, addr);
    igText("%s", n->name[0] ? n->name : "(no name)");
    igSameLine(0, -1);
    igTextDisabled("%s%s", addr, n->remote ? "  (over the network)" : "  (Bluetooth)");

    ImVec4_c col = n->state == NODE_READY ? COL_OK : n->state == NODE_FAILED ? COL_BAD : COL_WARN;
    igTextColored(col, "%s", n->status);
    if (ui->reconnect_at > 0) {
        igSameLine(0, -1);
        igTextDisabled("(reconnecting in %.0f s)", ui->reconnect_at - ui->now);
    }

    if (n->conn > 0 && n->state != NODE_CONNECTING) {
        if (igButton("Identify", V2(0, 0))) {
            cJSON *p = cJSON_CreateObject();
            cJSON_AddNumberToObject(p, "seconds", 5);
            node_call(n, "identify", p, on_simple, ui);
        }
        igSameLine(0, -1);
    }
    if (n->conn > 0 || n->remote || n->state == NODE_FAILED) {
        if (igButton(n->conn > 0 || (n->remote && n->state != NODE_FAILED) ? "Disconnect" : "Close", V2(0, 0))) {
            node_close(n);
            ui->reconnect_at = 0;
            return;
        }
        if (n->state == NODE_FAILED && !n->rebooting) {
            igSameLine(0, -1);
            if (igButton("Retry", V2(0, 0))) {
                char name[32], id[13];
                snprintf(name, sizeof(name), "%s", n->name);
                snprintf(id, sizeof(id), "%s", n->node_id);
                if (n->remote) connect_remote(ui, id, name); else connect_to(ui, n->addr, name);
            }
        }
    }
    igSeparator();

    if (n->state == NODE_UNADOPTED) {
        igTextWrapped("This node isn't part of a system yet. Adopting it gives it this "
                      "system's key; after that only computers with the key can configure it.");
        igSpacing();
        char label[64];
        snprintf(label, sizeof(label), "Adopt into %s", ui->sys->id);
        if (igButton(label, V2(220, 0))) {
            node_adopt(n);
        }
        return;
    }
    if (n->state != NODE_READY) {
        return;
    }

    if (n->config && n->config != ui->form_src) {
        load_form(ui, n->config);
        ui->form_src = n->config;
    }
    if (!n->config) {
        igTextDisabled("Loading config...");
        return;
    }

    ui->stats_tab = false;
    if (igBeginTabBar("tabs", 0)) {
        if (igBeginTabItem("General", NULL, 0)) {
            tab_general(ui);
            igEndTabItem();
        }
        if (igBeginTabItem("Network", NULL, 0)) {
            tab_network(ui);
            igEndTabItem();
        }
        if (igBeginTabItem("Scanning", NULL, 0)) {
            tab_scanning(ui);
            igEndTabItem();
        }
        if (igBeginTabItem("Stats", NULL, 0)) {
            tab_stats(ui);
            igEndTabItem();
        }
        if (igBeginTabItem("Maintenance", NULL, 0)) {
            tab_maintenance(ui);
            igEndTabItem();
        }
        igEndTabBar();
    }
}

/* ------------------------------------------------------------------ */
/* Map                                                                 */

static void draw_map(ui_t *ui)
{
    node_t *n = &ui->node;
    const char *id = NULL;
    if (n->state == NODE_READY && n->config) {
        id = jstr(n->info, "id", NULL);
    }
    double xy[2];
    if (live_draw_map(ui->live, id, n->name, xy)) {
        cJSON *p = cJSON_CreateObject();
        cJSON *pos = cJSON_AddArrayToObject(p, "pos");
        cJSON_AddItemToArray(pos, cJSON_CreateNumber(xy[0]));
        cJSON_AddItemToArray(pos, cJSON_CreateNumber(xy[1]));
        cJSON_AddItemToArray(pos, cJSON_CreateNumber(ui->form.pos[2]));
        node_call(n, "config.set", p, on_saved, ui);
        toast(ui, "Moving %s to %.2f, %.2f", n->name, xy[0], xy[1]);
    }
}

/* ------------------------------------------------------------------ */
/* Frame                                                               */

void ui_frame(ui_t *ui, double now)
{
    ui->now = now;

    blelink_event_t ev;
    while (ui->ble && blelink_poll(ui->ble, &ev)) {
        if (ev.type == BLELINK_EV_ADV) {
            on_adv(ui, &ev);
        } else if (ev.type == BLELINK_EV_ERROR) {
            toast(ui, "Bluetooth: %s", ev.msg);
        } else {
            node_handle_event(&ui->node, &ev);
        }
    }
    node_tick(&ui->node, now);
    live_tick(ui->live, now);

    if (ui->reconnect_at > 0 && now >= ui->reconnect_at) {
        ui->reconnect_at = 0;
        if (ui->reconnect_remote) {
            connect_remote(ui, ui->reconnect_id, ui->reconnect_name);
        } else {
            connect_to(ui, ui->reconnect_addr, ui->reconnect_name);
        }
    }
    if (ui->stats_tab && ui->node.state == NODE_READY && now >= ui->next_stats) {
        ui->next_stats = now + STATS_PERIOD_S;
        node_call(&ui->node, "stats", NULL, on_stats, ui);
    }

    const ImGuiViewport *vp = igGetMainViewport();
    igSetNextWindowPos(vp->WorkPos, ImGuiCond_Always, V2(0, 0));
    igSetNextWindowSize(vp->WorkSize, ImGuiCond_Always);
    igBegin("bletrack", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                  ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);

    if (ui->banner[0]) {
        igTextColored(COL_BAD, "%s", ui->banner);
        igSeparator();
    }

    float left_w = 420;
    float bottom = igGetFrameHeightWithSpacing() + 4;
    if (igBeginChild_Str("left", V2(left_w, -bottom), ImGuiChildFlags_Borders, 0)) {
        draw_nodes(ui);
        igSpacing();
        live_draw_connection(ui->live);
        igSpacing();
        char rid[13], rname[32];
        if (live_draw_network(ui->live, rid, rname)) {
            connect_remote(ui, rid, rname);
        }
        igSpacing();
        draw_system(ui);
    }
    igEndChild();
    igSameLine(0, -1);
    if (igBeginChild_Str("right", V2(0, -bottom), ImGuiChildFlags_Borders, 0)) {
        if (igBeginTabBar("views", 0)) {
            if (igBeginTabItem("Configure", NULL, ui->select_configure ? ImGuiTabItemFlags_SetSelected : 0)) {
                ui->select_configure = false;
                draw_node(ui);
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

    if (now < ui->toast_until) {
        igTextColored(COL_WARN, "%s", ui->toast);
    } else {
        igTextDisabled("bletrack");
    }
    igEnd();
}
