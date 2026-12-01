#include "ui_live.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CIMGUI_DEFINE_ENUMS_AND_STRUCTS
#include "cimgui.h"

#include "jcl_floorplan.h"
#include "jcl_mqtt.h"
#include "jcl_ota_host.h"
#include "jcl_paths.h"
#include "jcl_rpc_host.h"
#include "jcl_apple.h"

#define V2(x, y)         ((ImVec2_c){(float)(x), (float)(y)})
#define V4(r, g, b, a)   ((ImVec4_c){(float)(r), (float)(g), (float)(b), (float)(a)})
#define RGBA(r, g, b, a) ((ImU32)(((a) << 24) | ((b) << 16) | ((g) << 8) | (r)))
#define COL_DIM          V4(0.55, 0.58, 0.62, 1)
#define COL_OK           V4(0.40, 0.85, 0.45, 1)
#define COL_WARN         V4(0.95, 0.75, 0.30, 1)
#define COL_BAD          V4(0.95, 0.40, 0.40, 1)

struct live {
    settings_t         *set;
    const jcl_system_t *sys;
    jcl_mqtt_t         *m;
    tracker_t           trk;
    jcl_floorplan_t     fp;
    char                fp_msg[200];

    bool                want; /* user asked to be connected */
    char                status[200];
    double              now, next_update, next_retry;
    long                messages;

    FILE               *rec;
    char                rec_path[512];
    long                rec_count;

    /* map view */
    double              cx, cy, scale; /* world center, px per meter */
    bool                view_init;
    bool                placing;
    bool                show_nodes_est;
    bool                show_unplaced;
    int                 map_filter;    /* 0 tracked, 1 heard by 3+, 2 all */
    int                 map_labels;    /* 0 off, 1 named devices, 2 all */
    int                 placing_known; /* 1-based tracked index being placed */
    char                sel[13];       /* selected device (heatmap) */

    /* calibration */
    trk_cal_t          *cal;
    int                 n_cal;
    int                 cal_beacon; /* index into the beacon choices */
    int                 cal_point;  /* index into floorplan calibration points, -1 custom */
    float               cal_pos[3];
    int                 cal_secs;
    double              cal_until; /* capturing until (0 = idle) */
    char                cal_addr[13];
    char                cal_msg[160];

    /* devices */
    char                filter[64];
    int                 min_rssi;
    bool                only_pos;

    /* remote management */
    live_rsp_cb         rsp_cb;
    void               *rsp_user;
    uint64_t            last_ts;
    jcl_fw_image_t      fw;
    char                fw_msg[200];
    ota_xfer_t          ota[TRK_MAX_NODES];
    char                place_msg[256];
    struct {
        char   id[13];
        cJSON *json;
    } node_set[TRK_MAX_NODES];
    int n_node_set;
};

static void send_node_positions(live_t *l);

/* ------------------------------------------------------------------ */
/* Lifecycle / MQTT                                                    */

static void load_floorplan(live_t *l) {
    jcl_fp_free(&l->fp);
    l->fp_msg[0] = '\0';
    if (!l->set->floorplan[0]) {
        return;
    }
    trk_set_geometry(&l->trk, NULL);
    if (!jcl_fp_load(&l->fp, l->set->floorplan, l->fp_msg, sizeof(l->fp_msg))) {
        return;
    }
    trk_set_geometry(&l->trk, &l->fp);
    snprintf(l->fp_msg, sizeof(l->fp_msg), "%d walls, %d objects, %d calibration points, %d node markers",
             l->fp.n_walls, l->fp.n_objects, l->fp.n_points, l->fp.n_nodes);
    l->view_init = false;
}

live_t *live_create(settings_t *set, const jcl_system_t *sys) {
    live_t *l = calloc(1, sizeof(*l));
    l->set    = set;
    l->sys    = sys;
    l->m      = jcl_mqtt_new();
    trk_init(&l->trk);
    l->min_rssi      = -100;
    l->show_unplaced = true;
    l->map_filter    = set->n_tracked ? 0 : 1;
    l->map_labels    = 1;
    l->cal           = calloc(TRK_MAX_CAL, sizeof(trk_cal_t));
    l->cal_point     = -1;
    l->cal_secs      = 20;
    snprintf(l->status, sizeof(l->status), "not connected");
    load_floorplan(l);
    live_load_calibration(l);
    l->want = set->autoconnect && set->broker[0];
    if (set->firmware[0]) {
        char err[200];
        if (!jcl_fw_image_load(&l->fw, set->firmware, err, sizeof(err))) {
            snprintf(l->fw_msg, sizeof(l->fw_msg), "%s", err);
        }
    }
    return l;
}

void live_destroy(live_t *l) {
    if (!l) return;
    if (l->rec) fclose(l->rec);
    jcl_mqtt_free(l->m);
    trk_free(&l->trk);
    jcl_fp_free(&l->fp);
    jcl_fw_image_free(&l->fw);
    free(l->cal);
    for (int k = 0; k < l->n_node_set; k++) cJSON_Delete(l->node_set[k].json);
    free(l);
}

const tracker_t   *live_tracker(const live_t *l) { return &l->trk; }

static ota_xfer_t *find_xfer(live_t *l, const char *id) {
    for (int i = 0; i < TRK_MAX_NODES; i++) {
        if (l->ota[i].used && strcmp(l->ota[i].id, id) == 0) return &l->ota[i];
    }
    return NULL;
}

/* .../node/<id>/<kind>: rsp, ota, ota/req (status/report go to the tracker). */
static bool on_mgmt(live_t *l, const char *topic, const uint8_t *payload, size_t len) {
    char pre[160];
    int  n = snprintf(pre, sizeof(pre), "%s/%s/node/", l->set->prefix, l->sys->id);
    if (strncmp(topic, pre, (size_t)n) != 0 || strlen(topic) < (size_t)n + 14) return false;
    char id[13];
    memcpy(id, topic + n, 12);
    id[12]           = '\0';
    const char *kind = topic + n + 13;
    char       *json = malloc(len + 1);
    memcpy(json, payload, len);
    json[len]        = '\0';
    bool        mine = true;
    ota_xfer_t *x    = find_xfer(l, id);

    if (strcmp(kind, "rsp") == 0) {
        cJSON       *o   = cJSON_Parse(json);
        const cJSON *rid = cJSON_GetObjectItemCaseSensitive(o, "id");
        if (x && cJSON_IsNumber(rid) && rid->valueint == x->start_id) {
            const cJSON *e = cJSON_GetObjectItemCaseSensitive(o, "e");
            if (e) {
                const cJSON *m = cJSON_GetObjectItemCaseSensitive(e, "msg");
                snprintf(x->state, sizeof(x->state), "failed");
                snprintf(x->msg, sizeof(x->msg), "%s", cJSON_IsString(m) ? m->valuestring : "refused");
            } else {
                snprintf(x->state, sizeof(x->state), "accepted");
            }
        } else if (l->rsp_cb) {
            l->rsp_cb(l->rsp_user, id, json, len);
        }
        cJSON_Delete(o);
    } else if (strcmp(kind, "settings") == 0) {
        cJSON *o = cJSON_Parse(json);
        if (o) {
            int k = 0;
            while (k < l->n_node_set && strcmp(l->node_set[k].id, id) != 0) k++;
            if (k == l->n_node_set && k < TRK_MAX_NODES) snprintf(l->node_set[l->n_node_set++].id, 13, "%s", id);
            if (k < l->n_node_set) {
                cJSON_Delete(l->node_set[k].json);
                l->node_set[k].json = o;
            } else {
                cJSON_Delete(o);
            }
        }
    } else if (strcmp(kind, "ota") == 0 && x) {
        cJSON       *o   = cJSON_Parse(json);
        const cJSON *st  = cJSON_GetObjectItemCaseSensitive(o, "state");
        const cJSON *pct = cJSON_GetObjectItemCaseSensitive(o, "pct");
        const cJSON *m   = cJSON_GetObjectItemCaseSensitive(o, "msg");
        if (cJSON_IsString(st)) snprintf(x->state, sizeof(x->state), "%s", st->valuestring);
        if (cJSON_IsNumber(pct)) x->pct = pct->valueint;
        if (cJSON_IsString(m)) snprintf(x->msg, sizeof(x->msg), "%s", m->valuestring);
        x->last = l->now;
        cJSON_Delete(o);
    } else if (strcmp(kind, "ota/req") == 0 && x && l->fw.data) {
        cJSON       *o    = cJSON_Parse(json);
        const cJSON *off  = cJSON_GetObjectItemCaseSensitive(o, "off");
        const cJSON *want = cJSON_GetObjectItemCaseSensitive(o, "len");
        if (cJSON_IsNumber(off) && cJSON_IsNumber(want) && off->valuedouble >= 0 &&
            (size_t)off->valuedouble < l->fw.size) {
            size_t  a = (size_t)off->valuedouble;
            uint8_t buf[JCL_OTA_HOST_CHUNK_MAX];
            size_t  n = jcl_ota_chunk(&l->fw, a, (size_t)want->valuedouble, buf);
            char    t[200];
            snprintf(t, sizeof(t), "%s%s/ota/data", pre, id);
            jcl_mqtt_publish(l->m, t, buf, n, false);
            x->pct  = (int)((a + n - 4) * 100 / l->fw.size);
            x->last = l->now;
        }
        cJSON_Delete(o);
    } else {
        mine = false;
    }
    free(json);
    return mine;
}

static void on_msg(void *user, const char *topic, const uint8_t *payload, size_t len) {
    live_t *l = user;
    l->messages++;
    if (on_mgmt(l, topic, payload, len)) return;
    if (trk_on_message(&l->trk, l->set->prefix, l->sys->id, topic, payload, len, l->now) && l->rec) {
        fprintf(l->rec, "{\"t\":%lld,\"topic\":\"%s\",\"payload\":", (long long)jcl_epoch_ms(), topic);
        if (len) fwrite(payload, 1, len, l->rec);
        else fputs("null", l->rec);
        fputs("}\n", l->rec);
        l->rec_count++;
    }
}

static void try_connect(live_t *l) {
    char cid[64], err[160], sub[160];
    snprintf(cid, sizeof(cid), "bletrack-app-%08x", (unsigned)(jcl_epoch_ms() & 0xffffffff));
    jcl_mqtt_opts_t o = {0};
    o.uri             = l->set->broker;
    o.client_id       = cid;
    o.username        = l->set->mqtt_user;
    o.password        = l->set->mqtt_pass;
    o.timeout_ms      = 2000;
    if (!jcl_mqtt_connect(l->m, &o, err, sizeof(err))) {
        snprintf(l->status, sizeof(l->status), "%s (retrying)", err);
        l->next_retry = l->now + 5;
        return;
    }
    snprintf(sub, sizeof(sub), "%s/%s/node/#", l->set->prefix, l->sys->id);
    jcl_mqtt_subscribe(l->m, sub);
    snprintf(l->status, sizeof(l->status), "connected");
}

void live_tick(live_t *l, double now) {
    l->now = now;
    if (l->want && !jcl_mqtt_connected(l->m) && now >= l->next_retry) {
        try_connect(l);
    }
    if (jcl_mqtt_connected(l->m)) {
        if (!jcl_mqtt_loop(l->m, 0, on_msg, l)) {
            snprintf(l->status, sizeof(l->status), "%s (reconnecting)", jcl_mqtt_error(l->m));
            l->next_retry = now + 2;
        }
    }
    if (now >= l->next_update) {
        l->next_update = now + 1.0;
        trk_anchor_t an[TRK_MAX_ANCHORS];
        int          na = 0;
        for (int i = 0; i < l->set->n_tracked && na < TRK_MAX_ANCHORS; i++) {
            const tracked_t *tr = &l->set->tracked[i];
            if (!tr->has_pos || !tr->anchor) continue;
            snprintf(an[na].addr, sizeof(an[na].addr), "%s", tr->addr);
            memcpy(an[na].pos, tr->pos, sizeof(an[na].pos));
            na++;
        }
        trk_set_anchors(&l->trk, an, na);
        trk_update(&l->trk, now);
        bool changed = false;
        for (int i = 0; i < l->set->n_tracked; i++) {
            tracked_t          *tr = &l->set->tracked[i];
            const trk_device_t *d  = trk_find_device(&l->trk, tr->addr);
            if (d && !d->merged) {
                tr->identity = d->identity;
                continue;
            }
            if (!tr->identity) continue;
            for (int k = 0; k < l->trk.n_devs; k++) {
                const trk_device_t *n = &l->trk.devs[k];
                if (n->identity == tr->identity && !n->merged && strcmp(n->addr, tr->addr) != 0) {
                    if (strcmp(l->sel, tr->addr) == 0) snprintf(l->sel, sizeof(l->sel), "%s", n->addr);
                    snprintf(tr->addr, sizeof(tr->addr), "%s", n->addr);
                    changed = true;
                    break;
                }
            }
        }
        if (changed) settings_save(l->set);
    }
}

/* ------------------------------------------------------------------ */
/* Sidebar                                                             */

static void start_recording(live_t *l) {
    char      name[64];
    time_t    t = time(NULL);
    struct tm tmv;
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    strftime(name, sizeof(name), "record-%Y%m%d-%H%M%S.jsonl", &tmv);
    jcl_config_path(name, l->rec_path, sizeof(l->rec_path));
    l->rec       = fopen(l->rec_path, "wb");
    l->rec_count = 0;
}

void live_draw_connection(live_t *l) {
    igSeparatorText("Live data (MQTT)");
    bool up = jcl_mqtt_connected(l->m);
    igBeginDisabled(up || l->want);
    igInputTextWithHint("Broker", "mqtt://192.168.1.10:1883", l->set->broker, sizeof(l->set->broker), 0, NULL, NULL);
    igInputText("Prefix", l->set->prefix, sizeof(l->set->prefix), 0, NULL, NULL);
    igInputText("User", l->set->mqtt_user, sizeof(l->set->mqtt_user), 0, NULL, NULL);
    igInputText("Password", l->set->mqtt_pass, sizeof(l->set->mqtt_pass), ImGuiInputTextFlags_Password, NULL, NULL);
    igEndDisabled();
    if (!l->want) {
        if (igButton("Connect", V2(0, 0)) && l->set->broker[0]) {
            l->want             = true;
            l->next_retry       = 0;
            l->set->autoconnect = true;
            settings_save(l->set);
        }
    } else {
        if (igButton("Disconnect", V2(0, 0))) {
            l->want = false;
            jcl_mqtt_disconnect(l->m);
            snprintf(l->status, sizeof(l->status), "not connected");
            l->set->autoconnect = false;
            settings_save(l->set);
        }
    }
    igSameLine(0, -1);
    igTextColored(up ? COL_OK : (l->want ? COL_WARN : V4(0.6, 0.6, 0.6, 1)), "%s", l->status);
    if (up) {
        igTextDisabled("%ld messages, %d nodes, %d devices", l->messages, l->trk.n_nodes, l->trk.n_devs);
    }

    if (!l->rec) {
        igBeginDisabled(!up);
        if (igButton("Record", V2(0, 0))) {
            start_recording(l);
        }
        igEndDisabled();
        if (igIsItemHovered(0)) igSetTooltip("Save every node message to a JSONL file");
    } else {
        if (igButton("Stop recording", V2(0, 0))) {
            fclose(l->rec);
            l->rec = NULL;
        }
        igSameLine(0, -1);
        igTextColored(COL_BAD, "REC %ld", l->rec_count);
        if (igIsItemHovered(0)) igSetTooltip("%s", l->rec_path);
    }

    igSeparatorText("Floorplan");
    igInputTextWithHint("##fp", "floorplan.json or .scene.json", l->set->floorplan, sizeof(l->set->floorplan), 0, NULL,
                        NULL);
    igSameLine(0, -1);
    if (igButton("Load", V2(0, 0))) {
        load_floorplan(l);
        settings_save(l->set);
    }
    if (l->fp_msg[0]) {
        igTextColored(l->fp.loaded ? V4(0.6, 0.6, 0.6, 1) : COL_BAD, "%s", l->fp_msg);
    }
    if (l->fp.n_nodes > 0) {
        char lab[64];
        snprintf(lab, sizeof(lab), "Send %d node positions", l->fp.n_nodes);
        igBeginDisabled(!jcl_mqtt_connected(l->m));
        if (igButton(lab, V2(0, 0))) send_node_positions(l);
        igEndDisabled();
        if (igIsItemHovered(0)) {
            igSetTooltip("Set each node's position from the node markers placed in bletrack-scene.\n"
                         "A marker matches a node by name (e.g. bletrack-1a2b) or id (24a160a11a2b).");
        }
        if (l->place_msg[0]) igTextWrapped("%s", l->place_msg);
    }
}

/* ------------------------------------------------------------------ */
/* Map                                                                 */

typedef struct {
    ImVec2_c o, sz;
    double   cx, cy, s;
} view_t;

static ImVec2_c w2s(const view_t *v, double x, double y) {
    return V2(v->o.x + v->sz.x / 2 + (x - v->cx) * v->s, v->o.y + v->sz.y / 2 - (y - v->cy) * v->s);
}

static void s2w(const view_t *v, ImVec2_c p, double *x, double *y) {
    *x = v->cx + (p.x - v->o.x - v->sz.x / 2) / v->s;
    *y = v->cy - (p.y - v->o.y - v->sz.y / 2) / v->s;
}

static void fit_view(live_t *l, ImVec2_c sz) {
    double mn[2] = {1e9, 1e9}, mx[2] = {-1e9, -1e9};
    if (l->fp.loaded) {
        mn[0] = l->fp.min[0];
        mn[1] = l->fp.min[1];
        mx[0] = l->fp.max[0];
        mx[1] = l->fp.max[1];
    }
    for (int i = 0; i < l->trk.n_nodes; i++) {
        const double *p = l->trk.nodes[i].pos;
        if (p[0] < mn[0]) mn[0] = p[0];
        if (p[1] < mn[1]) mn[1] = p[1];
        if (p[0] > mx[0]) mx[0] = p[0];
        if (p[1] > mx[1]) mx[1] = p[1];
    }
    if (mn[0] > mx[0]) {
        mn[0] = mn[1] = -2;
        mx[0] = mx[1] = 2;
    }
    double w = mx[0] - mn[0], h = mx[1] - mn[1];
    if (w < 2) {
        mn[0] -= (2 - w) / 2;
        w = 2;
    }
    if (h < 2) {
        mn[1] -= (2 - h) / 2;
        h = 2;
    }
    l->cx     = mn[0] + w / 2;
    l->cy     = mn[1] + h / 2;
    double sx = sz.x / (w * 1.2), sy = sz.y / (h * 1.2);
    l->scale     = sx < sy ? sx : sy;
    l->view_init = true;
}

static ImU32 wall_color(const char *mat) {
    if (strcmp(mat, "concrete") == 0 || strcmp(mat, "brick") == 0) return RGBA(200, 200, 210, 255);
    if (strcmp(mat, "glass") == 0) return RGBA(120, 180, 230, 255);
    if (strcmp(mat, "metal") == 0) return RGBA(230, 160, 90, 255);
    return RGBA(160, 160, 170, 255);
}

static const char *dev_label(const trk_device_t *d, char *buf, size_t cap) {
    if (d->name[0]) {
        snprintf(buf, cap, "%s", d->name);
    } else if (d->model[0]) {
        snprintf(buf, cap, "%s", d->model);
    } else {
        const char *co = trk_company_name(d->company);
        snprintf(buf, cap, "%s %.4s..", co ? co : "?", d->addr);
    }
    return buf;
}

static const char *dev_battery(const trk_device_t *d, char *buf, size_t cap);

/* Sensor readings, then battery: "22.3°C 40%  100%". */
static const char *dev_status(const trk_device_t *d, char *buf, size_t cap) {
    char bat[64];
    dev_battery(d, bat, sizeof(bat));
    if (!d->has_env) {
        snprintf(buf, cap, "%s", bat);
    } else if (d->humidity >= 0) {
        snprintf(buf, cap,
                 "%.1f\xc2\xb0"
                 "C %d%%%s%s",
                 d->temp_c, d->humidity, bat[0] ? "  " : "", bat);
    } else {
        snprintf(buf, cap,
                 "%.1f\xc2\xb0"
                 "C%s%s",
                 d->temp_c, bat[0] ? "  " : "", bat);
    }
    return buf;
}

/* "80%", "L 80% R 70% case 50%+", "low" ... or empty. */
static const char *dev_battery(const trk_device_t *d, char *buf, size_t cap) {
    buf[0] = '\0';
    if (d->batt_left >= 0 || d->batt_right >= 0 || d->batt_case >= 0) {
        size_t n = 0;
        if (d->batt_left >= 0) n += snprintf(buf + n, cap - n, "L %d%% ", d->batt_left);
        if (d->batt_right >= 0 && n < cap) n += snprintf(buf + n, cap - n, "R %d%% ", d->batt_right);
        if (d->batt_case >= 0 && n < cap)
            snprintf(buf + n, cap - n, "case %d%%%s", d->batt_case, d->case_charging ? "+" : "");
    } else if (d->batt_pct >= 0) {
        snprintf(buf, cap, "%d%%", d->batt_pct);
    } else if (d->batt_level >= 0) {
        snprintf(buf, cap, "battery %s", apple_batt_level_name(d->batt_level));
    }
    return buf;
}

static void device_details(const live_t *l, const trk_device_t *d);

static void device_tooltip(const live_t *l, const trk_device_t *d) {
    igBeginTooltip();
    device_details(l, d);
    igEndTooltip();
}

/* Everything we know about a device (tooltip and the pinned side panel). */
static void device_details(const live_t *l, const trk_device_t *d) {
    char lab[64];
    igText("%s", dev_label(d, lab, sizeof(lab)));
    igTextDisabled("%s (%s)", d->addr, d->addr_type ? "random" : "public");
    if (d->model[0] && d->name[0]) igText("%s", d->model);
    char bat[64];
    if (dev_battery(d, bat, sizeof(bat))[0]) igText("battery: %s", bat);
    if (d->activity) igText("activity: %s", d->activity);
    if (d->has_env) {
        if (d->humidity >= 0)
            igText("temperature %.1f \xc2\xb0"
                   "C, humidity %d %%",
                   d->temp_c, d->humidity);
        else
            igText("temperature %.1f \xc2\xb0"
                   "C",
                   d->temp_c);
    }
    if (d->separated) igTextColored(COL_WARN, "Find My: away from its owner");
    if (d->aliases)
        igTextDisabled("identity #%d, followed across %d address change%s", d->identity, d->aliases,
                       d->aliases > 1 ? "s" : "");
    if (d->has_pos) igText("pos %.2f, %.2f  +/- %.2f m", d->pos[0], d->pos[1], d->err);
    igText("heard by %d node%s, not heard by %d", d->used, d->used == 1 ? "" : "s", d->missing);
    if (d->p0_known) igText("advertised RSSI at 1 m: %d dBm", d->p0);
    for (int k = 0; k < l->trk.n_nodes; k++) {
        const trk_link_t *ln = &d->links[k];
        if (ln->used && l->now - ln->last_seen <= l->trk.params.link_fresh) {
            const char *nm = l->trk.nodes[k].name[0] ? l->trk.nodes[k].name : l->trk.nodes[k].id;
            igText("  %-20s %6.1f dBm", nm, ln->ema);
        }
    }
}

static int fresh_nodes(const live_t *l, const trk_device_t *d) {
    int n = 0;
    for (int k = 0; k < l->trk.n_nodes; k++) {
        const trk_link_t *ln = &d->links[k];
        if (ln->used && l->now - ln->last_seen <= l->trk.params.link_fresh) n++;
    }
    return n;
}

static bool show_device(const live_t *l, const trk_device_t *d, const tracked_t *tr) {
    if (d->node >= 0) return l->show_nodes_est;
    switch (l->map_filter) {
    case 0:  return tr != NULL;
    case 1:  return tr != NULL || (d->last_full > 0 && l->now - d->last_full < 15); /* no blinking */
    default: return true;
    }
}

static void draw_heatmap(live_t *l, ImDrawList *dl, const view_t *v, const trk_device_t *d) {
    const trk_grid_t *g = &l->trk.grid;
    if (!d->post || !g->inside) return;
    int   nc   = g->nx * g->ny;
    float pmax = 0;
    for (int c = 0; c < nc; c++)
        if (d->post[c] > pmax) pmax = d->post[c];
    if (pmax <= 0) return;
    for (int c = 0; c < nc; c++) {
        float p = d->post[c] / pmax;
        if (p < 0.03f) continue;
        double   x = g->x0 + (c % g->nx) * g->cell, y = g->y0 + (c / g->nx) * g->cell;
        ImVec2_c a = w2s(v, x, y + g->cell), b = w2s(v, x + g->cell, y);
        unsigned alpha = (unsigned)(30 + 180 * p);
        ImDrawList_AddRectFilled(dl, a, b, RGBA(255, 120, 40, alpha), 0, 0);
    }
}

static void draw_tracked_panel(live_t *l) {
    igSeparatorText("Tracked devices");
    if (!l->set->n_tracked) {
        igTextWrapped("None yet. Tick 'Track' on devices in the Devices tab (things whose location you know: "
                      "TV, speaker, a tag...), then set where they really are here.");
        return;
    }
    double sum_err = 0;
    int    n_err   = 0;
    for (int i = 0; i < l->set->n_tracked; i++) {
        tracked_t          *tr = &l->set->tracked[i];
        const trk_device_t *d  = trk_find_device(&l->trk, tr->addr);
        igPushID_Int(i);
        bool sel = strcmp(l->sel, tr->addr) == 0;
        char lab[64];
        snprintf(lab, sizeof(lab), "%s##sel", tr->label[0] ? tr->label : tr->addr);
        if (igSelectable_Bool(lab, sel, 0, V2(0, 0))) {
            snprintf(l->sel, sizeof(l->sel), "%s", sel ? "" : tr->addr);
        }
        if (!d) {
            igTextDisabled("  not seen");
        } else {
            char line[96];
            int  n = snprintf(line, sizeof(line), "  %d nodes", d->used);
            if (d->has_pos && tr->has_pos) {
                double e = hypot(d->pos[0] - tr->pos[0], d->pos[1] - tr->pos[1]);
                snprintf(line + n, sizeof(line) - n, ", error %.1f m (+/-%.1f)%s", e, d->err,
                         tr->anchor ? ", anchor" : "");
                sum_err += e;
                n_err++;
            } else if (d->has_pos) {
                snprintf(line + n, sizeof(line) - n, ", +/-%.1f m", d->err);
            }
            igTextDisabled("%s", line);
        }
        if (sel) {
            igSetNextItemWidth(-1);
            if (igInputTextWithHint("##label", "label", tr->label, sizeof(tr->label), 0, NULL, NULL))
                settings_save(l->set);
            bool placing = l->placing_known == i + 1;
            if (igSmallButton(placing       ? "Click the map (Esc)"
                              : tr->has_pos ? "Move known position"
                                            : "Set known position")) {
                l->placing_known = placing ? 0 : i + 1;
                l->placing       = false;
            }
            if (tr->has_pos) {
                igSameLine(0, -1);
                if (igSmallButton("Clear")) {
                    tr->has_pos = false;
                    settings_save(l->set);
                }
                float z = (float)tr->pos[2];
                igSetNextItemWidth(120);
                if (igInputFloat("height (m)", &z, 0.1f, 0.5f, "%.2f", 0)) {
                    tr->pos[2] = z;
                    settings_save(l->set);
                }
                if (igCheckbox("anchor (never moves: use it to fit the model)", &tr->anchor)) settings_save(l->set);
            }
            igSameLine(0, -1);
            if (igSmallButton("Untrack")) {
                l->sel[0] = '\0';
                settings_untrack(l->set, tr->addr);
                settings_save(l->set);
                igPopID();
                break;
            }
        }
        igPopID();
    }
    if (n_err) {
        igSpacing();
        igText("Mean error: %.2f m over %d device%s", sum_err / n_err, n_err, n_err > 1 ? "s" : "");
    }
}

static int cmp_label(const void *a, const void *b) {
    return strcmp(((const char(*)[64])a)[0] + 13, ((const char(*)[64])b)[0] + 13);
}

/* Devices currently shown on the map (same filter), sorted by name. */
static void draw_device_list(live_t *l) {
    igSeparatorText("On the map");
    /* rows: addr (13) + label */
    static char rows[512][64];
    int         n = 0;
    for (int i = 0; i < l->trk.n_devs && n < 512; i++) {
        const trk_device_t *d  = &l->trk.devs[i];
        const tracked_t    *tr = settings_tracked(l->set, d->addr);
        if (d->merged || !d->has_pos || d->node >= 0 || !show_device(l, d, tr)) continue;
        char lab[48];
        if (tr && tr->label[0]) snprintf(lab, sizeof(lab), "%s", tr->label);
        else dev_label(d, lab, sizeof(lab));
        snprintf(rows[n], 13, "%s", d->addr);
        snprintf(rows[n] + 13, 64 - 13, "%s", lab);
        n++;
    }
    qsort(rows, (size_t)n, sizeof(rows[0]), cmp_label);
    igTextDisabled("%d device%s", n, n == 1 ? "" : "s");
    for (int i = 0; i < n; i++) {
        const trk_device_t *d = trk_find_device(&l->trk, rows[i]);
        if (!d) continue;
        char bat[64], item[128];
        dev_status(d, bat, sizeof(bat));
        snprintf(item, sizeof(item), "%s%s%s##%s", rows[i] + 13, bat[0] ? "  " : "", bat, rows[i]);
        bool sel = strcmp(l->sel, rows[i]) == 0;
        if (igSelectable_Bool(item, sel, 0, V2(0, 0))) snprintf(l->sel, sizeof(l->sel), "%s", sel ? "" : rows[i]);
        if (igIsItemHovered(0)) device_tooltip(l, d);
    }
}

bool live_draw_map(live_t *l, const char *place_id, const char *place_name, double out_xy[2]) {
    bool                placed = false;
    const trk_device_t *seld   = l->sel[0] ? trk_find_device(&l->trk, l->sel) : NULL;
    if (igButton("Fit", V2(0, 0))) l->view_init = false;
    igSameLine(0, -1);
    static const char *filters[] = {"Tracked only", "Heard by 3+ nodes", "All devices"};
    igSetNextItemWidth(160);
    igCombo_Str_arr("##filter", &l->map_filter, filters, 3, -1);
    igSameLine(0, -1);
    static const char *labels[] = {"No labels", "Label named devices", "Label all devices"};
    igSetNextItemWidth(170);
    igCombo_Str_arr("##labels", &l->map_labels, labels, 3, -1);
    if (igIsItemHovered(0))
        igSetTooltip("Names come from the devices' own advertisements (BLE has no hostnames).\n"
                     "Turn on active scanning on the nodes to get more of them.");
    igSameLine(0, -1);
    igCheckbox("Node self-estimates", &l->show_nodes_est);
    if (igIsItemHovered(0))
        igSetTooltip("Where the model places each node from the others' signals.\nCompare with its real position to "
                     "judge accuracy.");
    if (place_id) {
        igSameLine(0, -1);
        char lab[80];
        snprintf(lab, sizeof(lab), l->placing ? "Click the map to place %s (Esc)" : "Place %s", place_name);
        if (igButton(lab, V2(0, 0))) {
            l->placing       = !l->placing;
            l->placing_known = 0;
        }
    } else {
        l->placing = false;
    }
    igSameLine(0, -1);
    igTextDisabled("model %s, n=%.2f, rms %.1f dB, %d anchor%s", l->trk.model.fit, l->trk.model.n, l->trk.model.rmse,
                   l->trk.model.anchors, l->trk.model.anchors == 1 ? "" : "s");

    ImVec2_c full = igGetContentRegionAvail();
    float    side = 290;
    if (full.x < 400) side = 0;
    if (igBeginChild_Str("mapview", V2(full.x - side - (side ? 8 : 0), 0), 0, ImGuiWindowFlags_NoScrollbar)) {
        ImVec2_c avail = igGetContentRegionAvail();
        if (avail.x > 50 && avail.y > 50) {
            ImVec2_c origin = igGetCursorScreenPos();
            igInvisibleButton("map", avail, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
            bool     hovered     = igIsItemHovered(0);
            bool     active      = igIsItemActive();
            ImGuiIO *io          = igGetIO_Nil();
            bool     placing_any = l->placing || l->placing_known;

            if (!l->view_init) fit_view(l, avail);
            view_t v = {origin, avail, l->cx, l->cy, l->scale};

            if (hovered && io->MouseWheel != 0) {
                double wx, wy;
                s2w(&v, io->MousePos, &wx, &wy);
                double f = pow(1.15, io->MouseWheel);
                l->scale = fmin(fmax(l->scale * f, 5), 2000);
                l->cx    = wx - (io->MousePos.x - origin.x - avail.x / 2) / l->scale;
                l->cy    = wy + (io->MousePos.y - origin.y - avail.y / 2) / l->scale;
                v.cx     = l->cx;
                v.cy     = l->cy;
                v.s      = l->scale;
            }
            if (active && (igIsMouseDragging(ImGuiMouseButton_Right, 0) ||
                           (!placing_any && igIsMouseDragging(ImGuiMouseButton_Left, 2)))) {
                l->cx -= io->MouseDelta.x / l->scale;
                l->cy += io->MouseDelta.y / l->scale;
                v.cx = l->cx;
                v.cy = l->cy;
            }
            if (placing_any && hovered) {
                igSetMouseCursor(ImGuiMouseCursor_Hand);
                if (igIsMouseClicked_Bool(ImGuiMouseButton_Left, false)) {
                    double wx, wy;
                    s2w(&v, io->MousePos, &wx, &wy);
                    wx = round(wx * 100) / 100;
                    wy = round(wy * 100) / 100;
                    if (l->placing) {
                        out_xy[0]  = wx;
                        out_xy[1]  = wy;
                        placed     = true;
                        l->placing = false;
                    } else if (l->placing_known > 0 && l->placing_known <= l->set->n_tracked) {
                        tracked_t *tr = &l->set->tracked[l->placing_known - 1];
                        if (!tr->has_pos) tr->pos[2] = l->trk.params.device_z;
                        tr->pos[0]  = wx;
                        tr->pos[1]  = wy;
                        tr->has_pos = true;
                        settings_save(l->set);
                        l->placing_known = 0;
                    }
                }
            }
            if (placing_any && igIsKeyPressed_Bool(ImGuiKey_Escape, false)) {
                l->placing       = false;
                l->placing_known = 0;
            }

            ImDrawList *dl = igGetWindowDrawList();
            ImVec2_c    br = V2(origin.x + avail.x, origin.y + avail.y);
            ImDrawList_AddRectFilled(dl, origin, br, RGBA(24, 24, 28, 255), 0, 0);
            ImDrawList_PushClipRect(dl, origin, br, true);

            /* grid */
            double step = v.s > 40 ? 1 : v.s > 8 ? 5 : 10;
            double x0, y0, x1, y1;
            s2w(&v, origin, &x0, &y1);
            s2w(&v, br, &x1, &y0);
            for (double gx = floor(x0 / step) * step; gx <= x1; gx += step) {
                ImDrawList_AddLine(dl, w2s(&v, gx, y0), w2s(&v, gx, y1), RGBA(45, 45, 52, 255), 1, 0);
            }
            for (double gy = floor(y0 / step) * step; gy <= y1; gy += step) {
                ImDrawList_AddLine(dl, w2s(&v, x0, gy), w2s(&v, x1, gy), RGBA(45, 45, 52, 255), 1, 0);
            }
            char sc[32];
            snprintf(sc, sizeof(sc), "grid %.0f m", step);
            ImDrawList_AddText_Vec2(dl, V2(origin.x + 6, br.y - 18), RGBA(110, 110, 120, 255), sc, NULL);

            /* probability of the selected device */
            if (seld) draw_heatmap(l, dl, &v, seld);

            /* objects (faint), walls, calibration points */
            for (int i = 0; i < l->fp.n_objects; i++) {
                const jcl_fp_object_t *o  = &l->fp.objects[i];
                ImU32                  oc = RGBA(70, 70, 80, 255);
                if (o->cylinder) {
                    ImDrawList_AddCircle(dl, w2s(&v, o->center[0], o->center[1]), (float)(o->size[0] / 2 * v.s), oc, 0,
                                         1, 0);
                    continue;
                }
                double   c = cos(o->yaw * 3.14159265 / 180), s = sin(o->yaw * 3.14159265 / 180);
                double   hx = o->size[0] / 2, hy = o->size[1] / 2;
                ImVec2_c pts[4];
                for (int k = 0; k < 4; k++) {
                    double sx = (k == 0 || k == 3) ? hx : -hx, sy = k < 2 ? hy : -hy;
                    pts[k] = w2s(&v, o->center[0] + c * sx - s * sy, o->center[1] + s * sx + c * sy);
                }
                ImDrawList_AddPolyline(dl, pts, 4, oc, 1, ImDrawFlags_Closed);
            }
            for (int i = 0; i < l->fp.n_walls; i++) {
                const jcl_fp_wall_t *w = &l->fp.walls[i];
                ImDrawList_AddLine(dl, w2s(&v, w->a[0], w->a[1]), w2s(&v, w->b[0], w->b[1]), wall_color(w->material), 3,
                                   0);
            }
            for (int i = 0; i < l->fp.n_points; i++) {
                const jcl_fp_point_t *p = &l->fp.points[i];
                ImVec2_c              c = w2s(&v, p->pos[0], p->pos[1]);
                ImDrawList_AddLine(dl, V2(c.x - 5, c.y - 5), V2(c.x + 5, c.y + 5), RGBA(200, 120, 220, 255), 2, 0);
                ImDrawList_AddLine(dl, V2(c.x - 5, c.y + 5), V2(c.x + 5, c.y - 5), RGBA(200, 120, 220, 255), 2, 0);
                ImDrawList_AddText_Vec2(dl, V2(c.x + 7, c.y - 7), RGBA(200, 120, 220, 255), p->id, NULL);
            }

            /* devices */
            const trk_device_t *hover = NULL;
            float               best  = 10;
            for (int i = 0; i < l->trk.n_devs; i++) {
                const trk_device_t *d  = &l->trk.devs[i];
                const tracked_t    *tr = settings_tracked(l->set, d->addr);
                if (d->merged || !d->has_pos || !show_device(l, d, tr)) continue;
                bool     is_node = d->node >= 0;
                ImVec2_c c       = w2s(&v, d->pos[0], d->pos[1]);
                ImU32 col = is_node ? RGBA(120, 220, 140, 255) : tr ? RGBA(255, 210, 70, 255) : RGBA(90, 170, 250, 255);
                if (d->used < 3 && !tr && !is_node) col = (col & 0x00ffffff) | 0x70000000;
                bool  selected = d == seld;
                float r        = (float)(d->err * v.s);
                if ((tr || selected) && r > 4 && r < 4000)
                    ImDrawList_AddCircle(dl, c, r, (col & 0x00ffffff) | 0x50000000, 0, 1, 0);
                if (is_node) ImDrawList_AddCircle(dl, c, 5, col, 0, 2, 0);
                else ImDrawList_AddCircleFilled(dl, c, tr ? 6.0f : 4.0f, col, 0);
                if (selected) ImDrawList_AddCircle(dl, c, 9, RGBA(255, 255, 255, 255), 0, 2, 0);
                bool named = d->name[0] || d->model[0];
                char bat[64];
                dev_status(d, bat, sizeof(bat));
                if (!tr && !is_node && (l->map_labels == 2 || (l->map_labels == 1 && named))) {
                    char lab[48];
                    dev_label(d, lab, sizeof(lab));
                    ImDrawList_AddText_Vec2(dl, V2(c.x + 7, c.y - 7),
                                            named ? RGBA(200, 220, 255, 230) : RGBA(150, 160, 180, 170), lab, NULL);
                    if (bat[0]) ImDrawList_AddText_Vec2(dl, V2(c.x + 7, c.y + 6), RGBA(140, 230, 140, 220), bat, NULL);
                }
                if (tr && bat[0])
                    ImDrawList_AddText_Vec2(dl, V2(c.x + 8, c.y + 6), RGBA(140, 230, 140, 230), bat, NULL);
                if (tr) {
                    const char *name = tr->label[0] ? tr->label : tr->addr;
                    ImDrawList_AddText_Vec2(dl, V2(c.x + 8, c.y - 7), RGBA(255, 220, 120, 255), name, NULL);
                    if (tr->has_pos) {
                        ImVec2_c k = w2s(&v, tr->pos[0], tr->pos[1]);
                        ImDrawList_AddLine(dl, k, c, RGBA(255, 210, 70, 140), 1, 0);
                        ImVec2_c dm[4] = {V2(k.x, k.y - 7), V2(k.x + 7, k.y), V2(k.x, k.y + 7), V2(k.x - 7, k.y)};
                        ImDrawList_AddPolyline(dl, dm, 4, RGBA(255, 210, 70, 255), 2, ImDrawFlags_Closed);
                        char e[24];
                        snprintf(e, sizeof(e), "%.1f m", hypot(d->pos[0] - tr->pos[0], d->pos[1] - tr->pos[1]));
                        ImDrawList_AddText_Vec2(dl, V2((k.x + c.x) / 2 + 4, (k.y + c.y) / 2), RGBA(255, 220, 120, 200),
                                                e, NULL);
                    }
                }
                if (hovered) {
                    float dx = io->MousePos.x - c.x, dy = io->MousePos.y - c.y;
                    float dd = sqrtf(dx * dx + dy * dy);
                    if (dd < best) {
                        best  = dd;
                        hover = d;
                    }
                }
            }

            /* nodes */
            for (int i = 0; i < l->trk.n_nodes; i++) {
                const trk_node_t *n   = &l->trk.nodes[i];
                ImVec2_c          c   = w2s(&v, n->pos[0], n->pos[1]);
                ImU32             col = n->online ? RGBA(90, 220, 120, 255) : RGBA(120, 120, 120, 255);
                bool              sel = place_id && strcmp(place_id, n->id) == 0;
                ImDrawList_AddRectFilled(dl, V2(c.x - 6, c.y - 6), V2(c.x + 6, c.y + 6), col, 2, 0);
                if (sel)
                    ImDrawList_AddRect(dl, V2(c.x - 9, c.y - 9), V2(c.x + 9, c.y + 9), RGBA(255, 255, 255, 255), 2, 2,
                                       0);
                ImDrawList_AddText_Vec2(dl, V2(c.x + 9, c.y - 8), RGBA(220, 220, 220, 255),
                                        n->name[0] ? n->name : n->id, NULL);
            }
            if (placing_any && hovered) {
                double wx, wy;
                s2w(&v, io->MousePos, &wx, &wy);
                char t[48];
                snprintf(t, sizeof(t), "%.2f, %.2f", wx, wy);
                ImDrawList_AddText_Vec2(dl, V2(io->MousePos.x + 14, io->MousePos.y + 4), RGBA(255, 255, 255, 255), t,
                                        NULL);
            }
            ImDrawList_PopClipRect(dl);

            /* click a device to select it (and see its probability map) */
            if (hovered && !placing_any && igIsMouseReleased_Nil(ImGuiMouseButton_Left) &&
                !igIsMouseDragging(ImGuiMouseButton_Left, 2)) {
                ImVec2_c dd = igGetMouseDragDelta(ImGuiMouseButton_Left, 0);
                if (fabsf(dd.x) + fabsf(dd.y) < 3) snprintf(l->sel, sizeof(l->sel), "%s", hover ? hover->addr : "");
            }
            if (hover && !placing_any) device_tooltip(l, hover);
        }
    }
    igEndChild();

    if (side) {
        igSameLine(0, 8);
        if (igBeginChild_Str("mapside", V2(0, 0), ImGuiChildFlags_Borders, 0)) {
            draw_tracked_panel(l);
            if (seld) {
                igSeparatorText("Selected");
                device_details(l, seld);
                if (igSmallButton("Deselect")) l->sel[0] = '\0';
            }
            if (seld && !settings_tracked(l->set, seld->addr)) {
                igSameLine(0, -1);
                if (igSmallButton("Track this device")) {
                    tracked_t *tr = settings_track(l->set, seld->addr);
                    if (tr) {
                        dev_label(seld, tr->label, sizeof(tr->label));
                        settings_save(l->set);
                    }
                }
            }
            draw_device_list(l);
            igSpacing();
            igTextDisabled("Click a device (here or on the map) to pin its details and see where it could be (orange = "
                           "more likely).");
        }
        igEndChild();
    }
    return placed;
}
/* ------------------------------------------------------------------ */
/* Devices                                                             */

static double best_rssi(const live_t *l, const trk_device_t *d, int *count) {
    double b = -200;
    int    n = 0;
    for (int k = 0; k < l->trk.n_nodes; k++) {
        const trk_link_t *ln = &d->links[k];
        if (ln->used && l->now - ln->last_seen <= l->trk.params.link_fresh) {
            n++;
            if (ln->ema > b) b = ln->ema;
        }
    }
    if (count) *count = n;
    return b;
}

static const live_t *s_sort_ctx;

static int           cmp_dev(const void *a, const void *b) {
    const trk_device_t *x  = &s_sort_ctx->trk.devs[*(const int *)a];
    const trk_device_t *y  = &s_sort_ctx->trk.devs[*(const int *)b];
    double              rx = best_rssi(s_sort_ctx, x, NULL), ry = best_rssi(s_sort_ctx, y, NULL);
    return rx < ry ? 1 : rx > ry ? -1 : 0;
}

void live_draw_devices(live_t *l) {
    igSetNextItemWidth(200);
    igInputTextWithHint("##filter", "filter (name, address, company)", l->filter, sizeof(l->filter), 0, NULL, NULL);
    igSameLine(0, -1);
    igSetNextItemWidth(160);
    igSliderInt("Min RSSI", &l->min_rssi, -110, -30, "%d dBm", 0);
    igSameLine(0, -1);
    igCheckbox("With position only", &l->only_pos);

    int *idx = malloc(sizeof(int) * (size_t)(l->trk.n_devs + 1));
    int  n   = 0;
    for (int i = 0; i < l->trk.n_devs; i++) {
        const trk_device_t *d = &l->trk.devs[i];
        int                 cnt;
        double              br      = best_rssi(l, d, &cnt);
        bool                tracked = settings_tracked(l->set, d->addr) != NULL;
        if (d->merged) continue;
        if (!tracked && (cnt == 0 || br < l->min_rssi)) continue;
        if (l->only_pos && !d->has_pos) continue;
        if (l->filter[0]) {
            const char *co = trk_company_name(d->company);
            if (!strstr(d->addr, l->filter) && !strstr(d->name, l->filter) && !(co && strstr(co, l->filter))) continue;
        }
        idx[n++] = i;
    }
    s_sort_ctx = l;
    qsort(idx, (size_t)n, sizeof(int), cmp_dev);

    igText("%d devices", n);
    igSameLine(0, -1);
    igTextDisabled("(tick Track for devices you know the location of; 'r' = random address, may change)");
    ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV |
                         ImGuiTableFlags_SizingStretchProp;
    if (igBeginTable("devs", 8, tf, V2(0, 0), 0)) {
        igTableSetupScrollFreeze(0, 1);
        igTableSetupColumn("Track", 0, 0.6f, 0);
        igTableSetupColumn("Device", 0, 3, 0);
        igTableSetupColumn("Address", 0, 2, 0);
        igTableSetupColumn("Kind", 0, 1.5f, 0);
        igTableSetupColumn("Nodes", 0, 0.8f, 0);
        igTableSetupColumn("Best RSSI", 0, 1, 0);
        igTableSetupColumn("Position", 0, 2, 0);
        igTableSetupColumn("Age", 0, 0.8f, 0);
        igTableHeadersRow();
        for (int r = 0; r < n; r++) {
            const trk_device_t *d = &l->trk.devs[idx[r]];
            int                 cnt;
            double              br = best_rssi(l, d, &cnt);
            char                lab[64];
            tracked_t          *tr = settings_tracked(l->set, d->addr);
            igPushID_Str(d->addr);
            igTableNextRow(0, 0);
            igTableNextColumn();
            bool on = tr != NULL;
            if (igCheckbox("##t", &on)) {
                if (on) {
                    tracked_t *t = settings_track(l->set, d->addr);
                    if (t) dev_label(d, t->label, sizeof(t->label));
                } else {
                    settings_untrack(l->set, d->addr);
                }
                settings_save(l->set);
                tr = settings_tracked(l->set, d->addr);
            }
            igTableNextColumn();
            if (tr && tr->label[0]) igTextColored(V4(1, 0.85, 0.4, 1), "%s", tr->label);
            else igTextUnformatted(dev_label(d, lab, sizeof(lab)), NULL);
            if (igIsItemHovered(0)) device_tooltip(l, d);
            igTableNextColumn();
            igTextDisabled("%s%s", d->addr, d->addr_type ? " r" : "");
            igTableNextColumn();
            const char *co = trk_company_name(d->company);
            if (d->kind == TRK_KIND_NODE) igText("bletrack node");
            else if (d->model[0]) {
                char bat[64];
                dev_status(d, bat, sizeof(bat));
                igText("%s%s%s", d->model, bat[0] ? ", " : "", bat);
            } else igText("%s", d->kind == TRK_KIND_IBEACON ? "iBeacon" : co ? co : "-");
            igTableNextColumn();
            igText("%d", cnt);
            igTableNextColumn();
            if (cnt) igText("%.1f", br);
            else igTextDisabled("-");
            igTableNextColumn();
            if (d->has_pos) igText("%.2f, %.2f +/-%.1f", d->pos[0], d->pos[1], d->err);
            else igTextDisabled("-");
            igTableNextColumn();
            igText("%.0fs", l->now - d->last_seen);
            igPopID();
        }
        igEndTable();
    }
    free(idx);
}

/* ------------------------------------------------------------------ */
/* Links / model                                                       */

static void draw_model(live_t *l) {
    const trk_model_t *m = &l->trk.model;
    igText("Path-loss exponent n = %.2f +/- %.2f", m->n, m->n_sd);
    igTextDisabled("%s from %d observations (node-to-node links + %d calibration captures), residual RMS %.1f dB",
                   m->fit, m->samples, l->n_cal, m->rmse);
    if (!l->fp.loaded) igTextColored(COL_WARN, "No floorplan loaded: walls and objects are not modelled.");

    if (igBeginTable("losses", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp, V2(0, 0), 0)) {
        igTableSetupColumn("Loss per crossing", 0, 2, 0);
        igTableSetupColumn("dB", 0, 1, 0);
        igTableSetupColumn("+/-", 0, 1, 0);
        igTableSetupColumn("Observations through it", 0, 2, 0);
        igTableHeadersRow();
        for (int i = 0; i < l->trk.n_mats; i++) {
            const trk_mat_t *t = &l->trk.mats[i];
            igTableNextRow(0, 0);
            igTableNextColumn();
            igText("%s %s", t->object ? "object:" : "wall:", t->name);
            igTableNextColumn();
            igText("%.1f", t->value);
            igTableNextColumn();
            igTextColored(t->sd < t->prior_sd * 0.7 ? COL_OK : V4(0.6, 0.6, 0.6, 1), "%.1f", t->sd);
            if (igIsItemHovered(0))
                igSetTooltip("prior %.1f +/- %.1f dB; green = the data has narrowed it down", t->prior, t->prior_sd);
            igTableNextColumn();
            igText("%d", t->uses);
        }
        igEndTable();
    }
}

void live_draw_links(live_t *l) {
    igSeparatorText("Propagation model");
    draw_model(l);
    if (igButton("Reset link statistics", V2(0, 0))) trk_reset_stats(&l->trk);
    if (igIsItemHovered(0)) igSetTooltip("Start a fresh measurement (mean/std/windows)");

    igSeparatorText("Nodes");
    if (igBeginTable("nodes", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp, V2(0, 0), 0)) {
        igTableSetupColumn("Node", 0, 2, 0);
        igTableSetupColumn("Position (m)", 0, 2.5f, 0);
        igTableSetupColumn("RSSI@1m", 0, 1, 0);
        igTableSetupColumn("RX gain", 0, 1, 0);
        igTableSetupColumn("TX gain", 0, 1, 0);
        igTableSetupColumn("State", 0, 1, 0);
        igTableHeadersRow();
        for (int i = 0; i < l->trk.n_nodes; i++) {
            const trk_node_t *n = &l->trk.nodes[i];
            igTableNextRow(0, 0);
            igTableNextColumn();
            igText("%s", n->name[0] ? n->name : n->id);
            igTableNextColumn();
            igText("%.2f, %.2f, %.2f", n->pos[0], n->pos[1], n->pos[2]);
            igTableNextColumn();
            igText("%d", n->tx1m);
            igTableNextColumn();
            igText("%+.1f", l->trk.model.grx[i]);
            igTableNextColumn();
            igText("%+.1f", l->trk.model.gtx[i]);
            igTableNextColumn();
            igTextColored(n->online ? COL_OK : COL_BAD, "%s", n->online ? "online" : "offline");
        }
        igEndTable();
    }

    igSeparatorText("Node-to-node links");
    ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
    if (igBeginTable("links", 8, tf, V2(0, 0), 0)) {
        igTableSetupScrollFreeze(0, 1);
        igTableSetupColumn("Receiver", 0, 2, 0);
        igTableSetupColumn("Transmitter", 0, 2, 0);
        igTableSetupColumn("Distance", 0, 1, 0);
        igTableSetupColumn("Now", 0, 1, 0);
        igTableSetupColumn("Mean", 0, 1, 0);
        igTableSetupColumn("Std", 0, 1, 0);
        igTableSetupColumn("Windows", 0, 1, 0);
        igTableSetupColumn("Model (residual)", 0, 1.5f, 0);
        igTableHeadersRow();
        for (int i = 0; i < l->trk.n_devs; i++) {
            const trk_device_t *d = &l->trk.devs[i];
            if (d->node < 0) continue;
            for (int rx = 0; rx < l->trk.n_nodes; rx++) {
                const trk_link_t *ln = &d->links[rx];
                if (!ln->used || rx == d->node) continue;
                const trk_node_t *R = &l->trk.nodes[rx], *T = &l->trk.nodes[d->node];
                double            dist  = trk_node_distance(&l->trk, rx, d->node);
                double            pred  = trk_link_predict(&l->trk, rx, d->node);
                double            sd    = ln->windows > 1 ? sqrt(ln->m2 / (ln->windows - 1)) : 0;
                bool              fresh = l->now - ln->last_seen <= l->trk.params.link_fresh;
                igTableNextRow(0, 0);
                igTableNextColumn();
                igText("%s", R->name[0] ? R->name : R->id);
                igTableNextColumn();
                igText("%s", T->name[0] ? T->name : T->id);
                igTableNextColumn();
                igText("%.2f m", dist);
                igTableNextColumn();
                if (fresh) igText("%.1f", ln->ema);
                else igTextDisabled("stale");
                igTableNextColumn();
                igText("%.1f", ln->mean);
                igTableNextColumn();
                igText("%.1f", sd);
                igTableNextColumn();
                igText("%u", ln->windows);
                igTableNextColumn();
                igText("%.1f (%+.1f)", pred, ln->mean - pred);
            }
        }
        igEndTable();
    }
}

/* ------------------------------------------------------------------ */
/* Calibration                                                         */

static void cal_save(live_t *l) {
    cJSON *a = cJSON_CreateArray();
    for (int i = 0; i < l->n_cal; i++) {
        const trk_cal_t *c = &l->cal[i];
        cJSON           *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "beacon", c->beacon);
        cJSON_AddStringToObject(e, "point", c->point);
        cJSON *p = cJSON_AddArrayToObject(e, "pos");
        for (int k = 0; k < 3; k++) cJSON_AddItemToArray(p, cJSON_CreateNumber(c->pos[k]));
        cJSON *obs = cJSON_AddArrayToObject(e, "obs");
        for (int k = 0; k < c->n; k++) {
            cJSON *o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "node", c->obs[k].node);
            cJSON_AddNumberToObject(o, "mean", round(c->obs[k].mean * 100) / 100);
            cJSON_AddNumberToObject(o, "sd", round(c->obs[k].sd * 100) / 100);
            cJSON_AddNumberToObject(o, "windows", c->obs[k].windows);
            cJSON_AddItemToArray(obs, o);
        }
        cJSON_AddItemToArray(a, e);
    }
    char *txt = cJSON_Print(a);
    cJSON_Delete(a);
    char path[512];
    jcl_config_path("calibration.json", path, sizeof(path));
    FILE *f = fopen(path, "wb");
    if (f) {
        fputs(txt, f);
        fclose(f);
    }
    cJSON_free(txt);
    trk_set_calibration(&l->trk, l->cal, l->n_cal);
}

void live_load_calibration(live_t *l) {
    char path[512];
    jcl_config_path("calibration.json", path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char  *buf = malloc((size_t)sz + 1);
    size_t rd  = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd]  = '\0';
    cJSON *a = cJSON_Parse(buf);
    free(buf);
    const cJSON *e;
    cJSON_ArrayForEach(e, a) {
        if (l->n_cal >= TRK_MAX_CAL) break;
        trk_cal_t *c = &l->cal[l->n_cal];
        memset(c, 0, sizeof(*c));
        const cJSON *v;
        if (cJSON_IsString(v = cJSON_GetObjectItemCaseSensitive(e, "beacon")))
            snprintf(c->beacon, sizeof(c->beacon), "%s", v->valuestring);
        if (cJSON_IsString(v = cJSON_GetObjectItemCaseSensitive(e, "point")))
            snprintf(c->point, sizeof(c->point), "%s", v->valuestring);
        v = cJSON_GetObjectItemCaseSensitive(e, "pos");
        for (int k = 0; k < 3 && cJSON_GetArraySize(v) == 3; k++) c->pos[k] = cJSON_GetArrayItem(v, k)->valuedouble;
        const cJSON *o;
        cJSON_ArrayForEach(o, cJSON_GetObjectItemCaseSensitive(e, "obs")) {
            if (c->n >= TRK_MAX_NODES) break;
            const cJSON *nd = cJSON_GetObjectItemCaseSensitive(o, "node");
            if (!cJSON_IsString(nd)) continue;
            snprintf(c->obs[c->n].node, sizeof(c->obs[c->n].node), "%s", nd->valuestring);
            c->obs[c->n].mean    = cJSON_GetObjectItemCaseSensitive(o, "mean")->valuedouble;
            c->obs[c->n].sd      = cJSON_GetObjectItemCaseSensitive(o, "sd")->valuedouble;
            c->obs[c->n].windows = cJSON_GetObjectItemCaseSensitive(o, "windows")->valueint;
            c->n++;
        }
        l->n_cal++;
    }
    cJSON_Delete(a);
    trk_set_calibration(&l->trk, l->cal, l->n_cal);
}

/* Beacon choices: tracked devices, then nodes (a node in beacon role is ideal). */
static int beacon_choices(live_t *l, char addrs[][13], char labels[][48], int max) {
    int n = 0;
    for (int i = 0; i < l->set->n_tracked && n < max; i++) {
        snprintf(addrs[n], 13, "%s", l->set->tracked[i].addr);
        snprintf(labels[n], 48, "%s", l->set->tracked[i].label[0] ? l->set->tracked[i].label : l->set->tracked[i].addr);
        n++;
    }
    for (int i = 0; i < l->trk.n_nodes && n < max; i++) {
        snprintf(addrs[n], 13, "%s", l->trk.nodes[i].id);
        snprintf(labels[n], 48, "node %s", l->trk.nodes[i].name[0] ? l->trk.nodes[i].name : l->trk.nodes[i].id);
        n++;
    }
    return n;
}

static void cal_finish(live_t *l) {
    l->cal_until          = 0;
    const trk_device_t *d = trk_find_device(&l->trk, l->cal_addr);
    if (!d || l->n_cal >= TRK_MAX_CAL) {
        snprintf(l->cal_msg, sizeof(l->cal_msg), "capture failed: the beacon was never heard");
        return;
    }
    trk_cal_t *c = &l->cal[l->n_cal];
    memset(c, 0, sizeof(*c));
    snprintf(c->beacon, sizeof(c->beacon), "%s", l->cal_addr);
    if (l->cal_point >= 0 && l->cal_point < l->fp.n_points) {
        snprintf(c->point, sizeof(c->point), "%s", l->fp.points[l->cal_point].id);
    } else {
        snprintf(c->point, sizeof(c->point), "custom");
    }
    for (int k = 0; k < 3; k++) c->pos[k] = l->cal_pos[k];
    int heard = 0;
    for (int i = 0; i < l->trk.n_nodes; i++) {
        if (i == d->node || !l->trk.nodes[i].online) continue;
        const trk_link_t *ln = &d->links[i];
        snprintf(c->obs[c->n].node, sizeof(c->obs[c->n].node), "%s", l->trk.nodes[i].id);
        c->obs[c->n].windows = (int)ln->windows;
        c->obs[c->n].mean    = ln->mean;
        c->obs[c->n].sd      = ln->windows > 1 ? sqrt(ln->m2 / (ln->windows - 1)) : 0;
        heard += ln->windows > 0;
        c->n++;
    }
    l->n_cal++;
    cal_save(l);
    snprintf(l->cal_msg, sizeof(l->cal_msg), "captured %s: heard by %d of %d nodes", c->point, heard, c->n);
}

void live_draw_calibrate(live_t *l) {
    if (l->cal_until > 0 && l->now >= l->cal_until) cal_finish(l);

    igTextWrapped("Put a beacon at a known spot, capture ~20 s, move to the next spot. Every capture adds "
                  "observations to the propagation model (wall and object losses, node gains) and gives a "
                  "real localisation error. Best beacon: a spare node set to 'Beacon only'; any tracked "
                  "device works (its transmit power is fitted).");
    igSpacing();

    char addrs[64][13], labels[64][48];
    int  nb = beacon_choices(l, addrs, labels, 64);
    if (!nb) {
        igTextColored(COL_WARN, "Track a device (Devices tab) or connect to the broker to see nodes.");
        return;
    }
    if (l->cal_beacon >= nb) l->cal_beacon = 0;
    const char *items[64];
    for (int i = 0; i < nb; i++) items[i] = labels[i];
    bool busy = l->cal_until > 0;
    igBeginDisabled(busy);
    igSetNextItemWidth(260);
    igCombo_Str_arr("Beacon", &l->cal_beacon, items, nb, -1);

    /* calibration points from the floorplan, or custom */
    const char *pitems[TRK_MAX_CAL + 1];
    int         np = l->fp.n_points < TRK_MAX_CAL ? l->fp.n_points : TRK_MAX_CAL;
    for (int i = 0; i < np; i++) pitems[i] = l->fp.points[i].id;
    pitems[np] = "custom position";
    int psel   = l->cal_point < 0 || l->cal_point >= np ? np : l->cal_point;
    igSetNextItemWidth(260);
    if (igCombo_Str_arr("Point", &psel, pitems, np + 1, -1)) {
        l->cal_point = psel == np ? -1 : psel;
        if (l->cal_point >= 0) {
            for (int k = 0; k < 3; k++) l->cal_pos[k] = (float)l->fp.points[l->cal_point].pos[k];
        }
    }
    if (np == 0) igTextDisabled("Add calibration markers in bletrack-scene (+Calibration) to pick points here.");
    igInputFloat3("Position (m)", l->cal_pos, "%.2f", 0);
    if (l->cal_secs <= 0) l->cal_secs = 20;
    igSetNextItemWidth(160);
    igSliderInt("Duration", &l->cal_secs, 10, 60, "%d s", 0);
    igEndDisabled();

    const trk_device_t *d = trk_find_device(&l->trk, busy ? l->cal_addr : addrs[l->cal_beacon]);
    if (!busy) {
        igBeginDisabled(!d);
        if (igButton("Capture", V2(140, 0))) {
            snprintf(l->cal_addr, sizeof(l->cal_addr), "%s", addrs[l->cal_beacon]);
            trk_reset_device_stats(&l->trk, l->cal_addr);
            l->cal_until  = l->now + l->cal_secs;
            l->cal_msg[0] = '\0';
        }
        igEndDisabled();
        if (!d) {
            igSameLine(0, -1);
            igTextColored(COL_WARN, "beacon not heard right now");
        }
    } else {
        float frac = 1.0f - (float)((l->cal_until - l->now) / l->cal_secs);
        char  ov[32];
        snprintf(ov, sizeof(ov), "%.0f s left", l->cal_until - l->now);
        igProgressBar(frac, V2(300, 0), ov);
        igSameLine(0, -1);
        if (igButton("Cancel", V2(0, 0))) l->cal_until = 0;
    }
    if (d) {
        for (int i = 0; i < l->trk.n_nodes; i++) {
            if (i == d->node) continue;
            const trk_link_t *ln    = &d->links[i];
            bool              fresh = ln->used && l->now - ln->last_seen <= l->trk.params.link_fresh;
            const char       *nm    = l->trk.nodes[i].name[0] ? l->trk.nodes[i].name : l->trk.nodes[i].id;
            if (fresh) igText("  %-18s %6.1f dBm  (%u windows)", nm, ln->ema, ln->windows);
            else igTextDisabled("  %-18s not heard", nm);
        }
    }
    if (l->cal_msg[0]) igTextColored(COL_OK, "%s", l->cal_msg);

    igSeparatorText("Captures");
    double sum = 0;
    int    ne  = 0;
    if (igBeginTable("caps", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY,
                     V2(0, 220), 0)) {
        igTableSetupScrollFreeze(0, 1);
        igTableSetupColumn("Point", 0, 1.5f, 0);
        igTableSetupColumn("Beacon", 0, 1.5f, 0);
        igTableSetupColumn("Heard by", 0, 1, 0);
        igTableSetupColumn("Located error", 0, 1.5f, 0);
        igTableSetupColumn("", 0, 0.6f, 0);
        igTableHeadersRow();
        for (int i = 0; i < l->n_cal; i++) {
            trk_cal_t *c = &l->cal[i];
            igPushID_Int(i);
            igTableNextRow(0, 0);
            igTableNextColumn();
            igText("%s (%.1f, %.1f)", c->point, c->pos[0], c->pos[1]);
            igTableNextColumn();
            const tracked_t *tr = settings_tracked(l->set, c->beacon);
            int              bn = trk_find_node(&l->trk, c->beacon);
            igText("%s", tr && tr->label[0] ? tr->label : bn >= 0 ? l->trk.nodes[bn].name : c->beacon);
            int heard = 0;
            for (int k = 0; k < c->n; k++) heard += c->obs[k].windows > 0;
            igTableNextColumn();
            igText("%d / %d", heard, c->n);
            igTableNextColumn();
            const trk_device_t *bd = trk_find_device(&l->trk, c->beacon);
            double              p0 = 0, p0_sd = -1;
            if (bn >= 0) {
                p0    = l->trk.nodes[bn].tx1m + l->trk.model.gtx[bn];
                p0_sd = 2;
            } else if (bd && bd->p0_known) {
                p0    = bd->p0;
                p0_sd = 4;
            }
            double est[2], err;
            if (trk_locate(&l->trk, c, p0, p0_sd, est, &err)) {
                double e = hypot(est[0] - c->pos[0], est[1] - c->pos[1]);
                sum += e;
                ne++;
                igText("%.2f m", e);
                if (igIsItemHovered(0)) igSetTooltip("located at %.2f, %.2f (+/-%.1f m)", est[0], est[1], err);
            } else {
                igTextDisabled("-");
            }
            igTableNextColumn();
            if (igSmallButton("x")) {
                memmove(&l->cal[i], &l->cal[i + 1], sizeof(trk_cal_t) * (size_t)(l->n_cal - i - 1));
                l->n_cal--;
                cal_save(l);
                igPopID();
                break;
            }
            igPopID();
        }
        igEndTable();
    }
    if (ne) {
        igText("Mean localisation error over %d captures: %.2f m", ne, sum / ne);
        igTextDisabled("(in-sample: the same captures also train the model)");
    }

    igSeparatorText("Model");
    draw_model(l);
}

/* ------------------------------------------------------------------ */
/* Remote management                                                   */

jcl_mqtt_t *live_mqtt(live_t *l) { return l->m; }

const char *live_prefix(const live_t *l) { return l->set->prefix; }

void        live_set_rsp_handler(live_t *l, live_rsp_cb cb, void *user) {
    l->rsp_cb   = cb;
    l->rsp_user = user;
}

static bool xfer_active(const ota_xfer_t *x) {
    return x && x->used && strcmp(x->state, "failed") != 0 && strcmp(x->state, "done") != 0;
}

static void ota_start(live_t *l, const trk_node_t *n) {
    ota_xfer_t *x = find_xfer(l, n->id);
    if (!x) {
        for (int i = 0; i < TRK_MAX_NODES && !x; i++)
            if (!l->ota[i].used) x = &l->ota[i];
    }
    if (!x || !l->fw.data || !jcl_mqtt_connected(l->m)) return;
    memset(x, 0, sizeof(*x));
    x->used = true;
    snprintf(x->id, sizeof(x->id), "%s", n->id);
    snprintf(x->state, sizeof(x->state), "starting");
    x->started = x->last = l->now;
    x->start_id          = 500000 + (int)(jcl_epoch_ms() % 400000);

    cJSON *p             = cJSON_CreateObject();
    cJSON_AddNumberToObject(p, "size", (double)l->fw.size);
    cJSON_AddStringToObject(p, "sha256", l->fw.sha256);
    char *env = jcl_rpc_envelope(l->sys->key, JCL_SYSTEM_KEY_LEN, x->start_id, "ota.start", p, &l->last_ts);
    char  t[200];
    snprintf(t, sizeof(t), "%s/%s/node/%s/cmd", l->set->prefix, l->sys->id, n->id);
    jcl_mqtt_publish(l->m, t, env, strlen(env), false);
    cJSON_free(env);
}

static void ota_housekeeping(live_t *l) {
    for (int i = 0; i < TRK_MAX_NODES; i++) {
        ota_xfer_t *x = &l->ota[i];
        if (!x->used) continue;
        int               ni = trk_find_node(&l->trk, x->id);
        const trk_node_t *n  = ni >= 0 ? &l->trk.nodes[ni] : NULL;
        if (strcmp(x->state, "rebooting") == 0 && n && l->fw.data && strcmp(n->fw, l->fw.version) == 0 &&
            n->last_status > x->last) {
            snprintf(x->state, sizeof(x->state), "done");
        } else if (xfer_active(x) && l->now - x->last > 60) {
            snprintf(x->state, sizeof(x->state), "failed");
            snprintf(x->msg, sizeof(x->msg), "no progress for 60 s");
        }
    }
}

bool live_draw_network(live_t *l, char out_id[13], char out_name[32]) {
    bool clicked = false;
    ota_housekeeping(l);

    igSeparatorText("On the network");
    if (!jcl_mqtt_connected(l->m)) {
        igTextDisabled("Connect to the broker (Live data) to manage nodes remotely.");
        return false;
    }
    int outdated = 0;
    if (igBeginTable("netnodes", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH, V2(0, 0), 0)) {
        igTableSetupColumn("Node", ImGuiTableColumnFlags_WidthStretch, 0, 0);
        igTableSetupColumn("Firmware", ImGuiTableColumnFlags_WidthFixed, 150, 0);
        igTableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 125, 0);
        igTableHeadersRow();
        for (int i = 0; i < l->trk.n_nodes; i++) {
            const trk_node_t *n    = &l->trk.nodes[i];
            ota_xfer_t       *x    = find_xfer(l, n->id);
            bool              same = l->fw.data && strcmp(n->fw, l->fw.version) == 0;
            if (l->fw.data && n->online && n->ota && !same && !xfer_active(x)) outdated++;
            igPushID_Str(n->id);
            igTableNextRow(0, 0);
            igTableNextColumn();
            igTextColored(n->online ? COL_OK : V4(0.6, 0.6, 0.6, 1), "%s", n->name[0] ? n->name : n->id);
            igTableNextColumn();
            if (!n->fw[0]) {
                igTextDisabled("?");
            } else if (!n->ota) {
                igTextColored(COL_WARN, "%.13s (USB)", n->fw);
                if (igIsItemHovered(0)) {
                    igSetTooltip("Old flash layout without an OTA slot: flash once over USB.\n"
                                 "After that, updates are remote.");
                }
            } else {
                igTextColored(same || !l->fw.data ? V4(0.8, 0.8, 0.8, 1) : COL_WARN, "%.13s %s", n->fw, n->slot);
            }
            igTableNextColumn();
            if (xfer_active(x)) {
                char ov[32];
                snprintf(ov, sizeof(ov), "%s %d%%", x->state, x->pct);
                igProgressBar(x->pct / 100.0f, V2(-1, 0), ov);
            } else {
                igBeginDisabled(!n->online);
                if (igSmallButton("Configure")) {
                    snprintf(out_id, 13, "%s", n->id);
                    snprintf(out_name, 32, "%s", n->name);
                    clicked = true;
                }
                igEndDisabled();
                igSameLine(0, -1);
                igBeginDisabled(!n->online || !n->ota || !l->fw.data || same);
                if (igSmallButton("Update")) ota_start(l, n);
                igEndDisabled();
                if (x && x->used && (strcmp(x->state, "failed") == 0 || strcmp(x->state, "done") == 0)) {
                    bool ok = strcmp(x->state, "done") == 0;
                    igTextColored(ok ? COL_OK : COL_BAD, "%s%s%s", x->state, ok ? "" : ": ", ok ? "" : x->msg);
                    if (!ok && igIsItemHovered(0)) igSetTooltip("%s", x->msg);
                }
            }
            igPopID();
        }
        igEndTable();
    }

    igSeparatorText("Firmware");
    igInputTextWithHint("##fw", "path to bletrack-node.bin", l->set->firmware, sizeof(l->set->firmware), 0, NULL, NULL);
    igSameLine(0, -1);
    if (igButton("Load##fw", V2(0, 0))) {
        char err[200];
        bool busy = false;
        for (int i = 0; i < TRK_MAX_NODES; i++) busy |= xfer_active(&l->ota[i]);
        if (busy) {
            snprintf(l->fw_msg, sizeof(l->fw_msg), "wait for the running updates to finish");
        } else if (jcl_fw_image_load(&l->fw, l->set->firmware, err, sizeof(err))) {
            l->fw_msg[0] = '\0';
            settings_save(l->set);
        } else {
            snprintf(l->fw_msg, sizeof(l->fw_msg), "%s", err);
        }
    }
    if (l->fw.data) {
        igTextDisabled("%s %s, %.0f KB", l->fw.project, l->fw.version, l->fw.size / 1024.0);
        igBeginDisabled(outdated == 0);
        char lab[48];
        snprintf(lab, sizeof(lab), "Update all (%d)", outdated);
        if (igButton(lab, V2(0, 0))) {
            for (int i = 0; i < l->trk.n_nodes; i++) {
                const trk_node_t *n = &l->trk.nodes[i];
                if (n->online && n->ota && strcmp(n->fw, l->fw.version) != 0 && !xfer_active(find_xfer(l, n->id))) {
                    ota_start(l, n);
                }
            }
        }
        igEndDisabled();
    }
    if (l->fw_msg[0]) {
        igTextColored(COL_BAD, "%s", l->fw_msg);
    }
    return clicked;
}

const cJSON *live_node_settings(live_t *l, const char *node_id) {
    for (int k = 0; k < l->n_node_set; k++) {
        if (strcmp(l->node_set[k].id, node_id) == 0) return l->node_set[k].json;
    }
    return NULL;
}

static bool same_str(const cJSON *o, const char *key, const char *want) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) && strcmp(v->valuestring, want) == 0;
}

const char *live_net_status(live_t *l, const char *node_id) {
    const cJSON *s = live_node_settings(l, node_id);
    if (!s) return "unknown";
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(s, "net.custom"))) return "own network";
    const jcl_sys_net_t *n    = &l->sys->net;
    bool                 same = same_str(s, "wifi.ssid", n->ssid) && same_str(s, "mqtt.uri", n->mqtt_uri) &&
                same_str(s, "mqtt.user", n->mqtt_user) &&
                same_str(s, "mqtt.prefix", n->mqtt_prefix[0] ? n->mqtt_prefix : "bletrack");
    return same ? "in sync" : "differs";
}

void live_draw_net_status(live_t *l) {
    if (!l->trk.n_nodes) return;
    if (igBeginTable("netsync", 2, ImGuiTableFlags_SizingFixedFit, V2(0, 0), 0)) {
        for (int i = 0; i < l->trk.n_nodes; i++) {
            const trk_node_t *n  = &l->trk.nodes[i];
            const char       *st = live_net_status(l, n->id);
            igTableNextRow(0, 0);
            igTableNextColumn();
            igText("%s", n->name[0] ? n->name : n->id);
            igTableNextColumn();
            ImVec4_c c = strcmp(st, "in sync") == 0 ? COL_OK : strcmp(st, "differs") == 0 ? COL_WARN : COL_DIM;
            igTextColored(c, "%s%s", st, strcmp(st, "unknown") == 0 ? " (older firmware)" : "");
        }
        igEndTable();
    }
}

int live_push_network(live_t *l, int *skipped_custom) {
    int sent = 0, custom = 0;
    for (int i = 0; i < l->trk.n_nodes; i++) {
        const trk_node_t *n = &l->trk.nodes[i];
        if (!n->online) continue;
        if (strcmp(live_net_status(l, n->id), "own network") == 0) {
            custom++;
            continue;
        }
        char *env = jcl_rpc_envelope(l->sys->key, JCL_SYSTEM_KEY_LEN, 910000 + i, "config.set",
                                     jcl_system_net_params(l->sys), &l->last_ts);
        char  t[200];
        snprintf(t, sizeof(t), "%s/%s/node/%s/cmd", l->set->prefix, l->sys->id, n->id);
        jcl_mqtt_publish(l->m, t, env, strlen(env), false);
        cJSON_free(env);
        sent++;
    }
    if (skipped_custom) *skipped_custom = custom;
    return sent;
}

/* Push node marker positions from the floorplan to the matching nodes (signed RPC). */
static void send_node_positions(live_t *l) {
    int  sent         = 0;
    char missing[160] = "";
    for (int i = 0; i < l->fp.n_nodes; i++) {
        const jcl_fp_point_t *m = &l->fp.nodes[i];
        const trk_node_t     *n = NULL;
        for (int k = 0; k < l->trk.n_nodes && !n; k++) {
            if (strcmp(l->trk.nodes[k].name, m->id) == 0 || strcmp(l->trk.nodes[k].id, m->id) == 0) {
                n = &l->trk.nodes[k];
            }
        }
        if (!n || !n->online) {
            size_t len = strlen(missing);
            snprintf(missing + len, sizeof(missing) - len, "%s%s", len ? ", " : "", m->id);
            continue;
        }
        cJSON *p   = cJSON_CreateObject();
        cJSON *pos = cJSON_AddArrayToObject(p, "pos");
        for (int k = 0; k < 3; k++) cJSON_AddItemToArray(pos, cJSON_CreateNumber(round(m->pos[k] * 1000) / 1000));
        char *env = jcl_rpc_envelope(l->sys->key, JCL_SYSTEM_KEY_LEN, 900000 + i, "config.set", p, &l->last_ts);
        char  t[200];
        snprintf(t, sizeof(t), "%s/%s/node/%s/cmd", l->set->prefix, l->sys->id, n->id);
        jcl_mqtt_publish(l->m, t, env, strlen(env), false);
        cJSON_free(env);
        sent++;
    }
    snprintf(l->place_msg, sizeof(l->place_msg), "sent %d%s%s%s", sent, missing[0] ? "; no online node named: " : "",
             missing, sent ? " (nodes need remote management firmware)" : "");
}
