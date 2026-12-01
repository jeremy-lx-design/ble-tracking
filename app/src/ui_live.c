#include "ui_live.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CIMGUI_DEFINE_ENUMS_AND_STRUCTS
#include "cimgui.h"

#include "floorplan.h"
#include "mqtt.h"
#include "remote.h"

#define V2(x, y)        ((ImVec2_c){ (float)(x), (float)(y) })
#define V4(r, g, b, a)  ((ImVec4_c){ (float)(r), (float)(g), (float)(b), (float)(a) })
#define RGBA(r, g, b, a) ((ImU32)(((a) << 24) | ((b) << 16) | ((g) << 8) | (r)))
#define COL_OK          V4(0.40, 0.85, 0.45, 1)
#define COL_WARN        V4(0.95, 0.75, 0.30, 1)
#define COL_BAD         V4(0.95, 0.40, 0.40, 1)

struct live {
    settings_t        *set;
    const bt_system_t *sys;
    mqtt_t            *m;
    tracker_t          trk;
    floorplan_t        fp;
    char               fp_msg[200];

    bool               want;          /* user asked to be connected */
    char               status[200];
    double             now, next_update, next_retry;
    long               messages;

    FILE              *rec;
    char               rec_path[512];
    long               rec_count;

    /* map view */
    double             cx, cy, scale; /* world center, px per meter */
    bool               view_init;
    bool               placing;
    bool               show_nodes_est;
    bool               show_unplaced;

    /* devices */
    char               filter[64];
    int                min_rssi;
    bool               only_pos;

    /* remote management */
    live_rsp_cb        rsp_cb;
    void              *rsp_user;
    uint64_t           last_ts;
    fwimage_t          fw;
    char               fw_msg[200];
    ota_xfer_t         ota[TRK_MAX_NODES];
    char               place_msg[256];
};

static void send_node_positions(live_t *l);

/* ------------------------------------------------------------------ */
/* Lifecycle / MQTT                                                    */

static void load_floorplan(live_t *l)
{
    fp_free(&l->fp);
    l->fp_msg[0] = '\0';
    if (!l->set->floorplan[0]) {
        return;
    }
    if (!fp_load(&l->fp, l->set->floorplan, l->fp_msg, sizeof(l->fp_msg))) {
        return;
    }
    snprintf(l->fp_msg, sizeof(l->fp_msg), "%d walls, %d calibration points, %d node markers", l->fp.n_walls,
             l->fp.n_points, l->fp.n_nodes);
    l->view_init = false;
}

live_t *live_create(settings_t *set, const bt_system_t *sys)
{
    live_t *l = calloc(1, sizeof(*l));
    l->set = set;
    l->sys = sys;
    l->m = mqtt_new();
    trk_init(&l->trk);
    l->min_rssi = -100;
    l->show_unplaced = true;
    snprintf(l->status, sizeof(l->status), "not connected");
    load_floorplan(l);
    l->want = set->autoconnect && set->broker[0];
    if (set->firmware[0]) {
        char err[200];
        if (!fwimage_load(&l->fw, set->firmware, err, sizeof(err))) {
            snprintf(l->fw_msg, sizeof(l->fw_msg), "%s", err);
        }
    }
    return l;
}

void live_destroy(live_t *l)
{
    if (!l) return;
    if (l->rec) fclose(l->rec);
    mqtt_free(l->m);
    trk_free(&l->trk);
    fp_free(&l->fp);
    fwimage_free(&l->fw);
    free(l);
}

const tracker_t *live_tracker(const live_t *l)
{
    return &l->trk;
}

static ota_xfer_t *find_xfer(live_t *l, const char *id)
{
    for (int i = 0; i < TRK_MAX_NODES; i++) {
        if (l->ota[i].used && strcmp(l->ota[i].id, id) == 0) return &l->ota[i];
    }
    return NULL;
}

/* .../node/<id>/<kind>: rsp, ota, ota/req (status/report go to the tracker). */
static bool on_mgmt(live_t *l, const char *topic, const uint8_t *payload, size_t len)
{
    char pre[160];
    int n = snprintf(pre, sizeof(pre), "%s/%s/node/", l->set->prefix, l->sys->id);
    if (strncmp(topic, pre, (size_t)n) != 0 || strlen(topic) < (size_t)n + 14) return false;
    char id[13];
    memcpy(id, topic + n, 12);
    id[12] = '\0';
    const char *kind = topic + n + 13;
    char *json = malloc(len + 1);
    memcpy(json, payload, len);
    json[len] = '\0';
    bool mine = true;
    ota_xfer_t *x = find_xfer(l, id);

    if (strcmp(kind, "rsp") == 0) {
        cJSON *o = cJSON_Parse(json);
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
    } else if (strcmp(kind, "ota") == 0 && x) {
        cJSON *o = cJSON_Parse(json);
        const cJSON *st = cJSON_GetObjectItemCaseSensitive(o, "state");
        const cJSON *pct = cJSON_GetObjectItemCaseSensitive(o, "pct");
        const cJSON *m = cJSON_GetObjectItemCaseSensitive(o, "msg");
        if (cJSON_IsString(st)) snprintf(x->state, sizeof(x->state), "%s", st->valuestring);
        if (cJSON_IsNumber(pct)) x->pct = pct->valueint;
        if (cJSON_IsString(m)) snprintf(x->msg, sizeof(x->msg), "%s", m->valuestring);
        x->last = l->now;
        cJSON_Delete(o);
    } else if (strcmp(kind, "ota/req") == 0 && x && l->fw.data) {
        cJSON *o = cJSON_Parse(json);
        const cJSON *off = cJSON_GetObjectItemCaseSensitive(o, "off");
        const cJSON *want = cJSON_GetObjectItemCaseSensitive(o, "len");
        if (cJSON_IsNumber(off) && cJSON_IsNumber(want) && off->valuedouble >= 0 &&
            (size_t)off->valuedouble < l->fw.size) {
            size_t a = (size_t)off->valuedouble, k = (size_t)want->valuedouble;
            if (k > 4096) k = 4096;
            if (a + k > l->fw.size) k = l->fw.size - a;
            uint8_t buf[4 + 4096];
            buf[0] = (uint8_t)a; buf[1] = (uint8_t)(a >> 8); buf[2] = (uint8_t)(a >> 16); buf[3] = (uint8_t)(a >> 24);
            memcpy(buf + 4, l->fw.data + a, k);
            char t[200];
            snprintf(t, sizeof(t), "%s%s/ota/data", pre, id);
            mqtt_publish(l->m, t, buf, 4 + k, false);
            x->pct = (int)((a + k) * 100 / l->fw.size);
            x->last = l->now;
        }
        cJSON_Delete(o);
    } else {
        mine = false;
    }
    free(json);
    return mine;
}

static void on_msg(void *user, const char *topic, const uint8_t *payload, size_t len)
{
    live_t *l = user;
    l->messages++;
    if (on_mgmt(l, topic, payload, len)) return;
    if (trk_on_message(&l->trk, l->set->prefix, l->sys->id, topic, payload, len, l->now) && l->rec) {
        fprintf(l->rec, "{\"t\":%lld,\"topic\":\"%s\",\"payload\":", (long long)epoch_ms(), topic);
        if (len) fwrite(payload, 1, len, l->rec); else fputs("null", l->rec);
        fputs("}\n", l->rec);
        l->rec_count++;
    }
}

static void try_connect(live_t *l)
{
    char cid[64], err[160], sub[160];
    snprintf(cid, sizeof(cid), "bletrack-app-%08x", (unsigned)(epoch_ms() & 0xffffffff));
    mqtt_opts_t o = { 0 };
    o.uri = l->set->broker;
    o.client_id = cid;
    o.username = l->set->mqtt_user;
    o.password = l->set->mqtt_pass;
    o.timeout_ms = 2000;
    if (!mqtt_connect(l->m, &o, err, sizeof(err))) {
        snprintf(l->status, sizeof(l->status), "%s (retrying)", err);
        l->next_retry = l->now + 5;
        return;
    }
    snprintf(sub, sizeof(sub), "%s/%s/node/#", l->set->prefix, l->sys->id);
    mqtt_subscribe(l->m, sub);
    snprintf(l->status, sizeof(l->status), "connected");
}

void live_tick(live_t *l, double now)
{
    l->now = now;
    if (l->want && !mqtt_connected(l->m) && now >= l->next_retry) {
        try_connect(l);
    }
    if (mqtt_connected(l->m)) {
        if (!mqtt_loop(l->m, 0, on_msg, l)) {
            snprintf(l->status, sizeof(l->status), "%s (reconnecting)", mqtt_error(l->m));
            l->next_retry = now + 2;
        }
    }
    if (now >= l->next_update) {
        l->next_update = now + 1.0;
        trk_update(&l->trk, now);
    }
}

/* ------------------------------------------------------------------ */
/* Sidebar                                                             */

static void start_recording(live_t *l)
{
    char name[64];
    time_t t = time(NULL);
    struct tm tmv;
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    strftime(name, sizeof(name), "record-%Y%m%d-%H%M%S.jsonl", &tmv);
    config_path(name, l->rec_path, sizeof(l->rec_path));
    l->rec = fopen(l->rec_path, "wb");
    l->rec_count = 0;
}

void live_draw_connection(live_t *l)
{
    igSeparatorText("Live data (MQTT)");
    bool up = mqtt_connected(l->m);
    igBeginDisabled(up || l->want);
    igInputTextWithHint("Broker", "mqtt://192.168.1.10:1883", l->set->broker, sizeof(l->set->broker), 0, NULL, NULL);
    igInputText("Prefix", l->set->prefix, sizeof(l->set->prefix), 0, NULL, NULL);
    igInputText("User", l->set->mqtt_user, sizeof(l->set->mqtt_user), 0, NULL, NULL);
    igInputText("Password", l->set->mqtt_pass, sizeof(l->set->mqtt_pass), ImGuiInputTextFlags_Password, NULL, NULL);
    igEndDisabled();
    if (!l->want) {
        if (igButton("Connect", V2(0, 0)) && l->set->broker[0]) {
            l->want = true;
            l->next_retry = 0;
            l->set->autoconnect = true;
            settings_save(l->set);
        }
    } else {
        if (igButton("Disconnect", V2(0, 0))) {
            l->want = false;
            mqtt_disconnect(l->m);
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
    igInputTextWithHint("##fp", "floorplan.json or .scene.json", l->set->floorplan, sizeof(l->set->floorplan), 0, NULL, NULL);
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
        igBeginDisabled(!mqtt_connected(l->m));
        if (igButton(lab, V2(0, 0))) send_node_positions(l);
        igEndDisabled();
        if (igIsItemHovered(0)) {
            igSetTooltip("Set each node's position from the node markers placed in bletrack-scene.\n"
                         "A marker matches a node by name (e.g. bletrack-babe) or id (ccba970bbabe).");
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

static ImVec2_c w2s(const view_t *v, double x, double y)
{
    return V2(v->o.x + v->sz.x / 2 + (x - v->cx) * v->s, v->o.y + v->sz.y / 2 - (y - v->cy) * v->s);
}

static void s2w(const view_t *v, ImVec2_c p, double *x, double *y)
{
    *x = v->cx + (p.x - v->o.x - v->sz.x / 2) / v->s;
    *y = v->cy - (p.y - v->o.y - v->sz.y / 2) / v->s;
}

static void fit_view(live_t *l, ImVec2_c sz)
{
    double mn[2] = { 1e9, 1e9 }, mx[2] = { -1e9, -1e9 };
    if (l->fp.loaded) {
        mn[0] = l->fp.min[0]; mn[1] = l->fp.min[1];
        mx[0] = l->fp.max[0]; mx[1] = l->fp.max[1];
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
    if (w < 2) { mn[0] -= (2 - w) / 2; w = 2; }
    if (h < 2) { mn[1] -= (2 - h) / 2; h = 2; }
    l->cx = mn[0] + w / 2;
    l->cy = mn[1] + h / 2;
    double sx = sz.x / (w * 1.2), sy = sz.y / (h * 1.2);
    l->scale = sx < sy ? sx : sy;
    l->view_init = true;
}

static ImU32 wall_color(const char *mat)
{
    if (strcmp(mat, "concrete") == 0 || strcmp(mat, "brick") == 0) return RGBA(200, 200, 210, 255);
    if (strcmp(mat, "glass") == 0) return RGBA(120, 180, 230, 255);
    if (strcmp(mat, "metal") == 0) return RGBA(230, 160, 90, 255);
    return RGBA(160, 160, 170, 255);
}

static const char *dev_label(const trk_device_t *d, char *buf, size_t cap)
{
    if (d->name[0]) {
        snprintf(buf, cap, "%s", d->name);
    } else {
        const char *co = trk_company_name(d->company);
        snprintf(buf, cap, "%s %.4s..", co ? co : "?", d->addr);
    }
    return buf;
}

static void device_tooltip(const live_t *l, const trk_device_t *d)
{
    char lab[64];
    igBeginTooltip();
    igText("%s", dev_label(d, lab, sizeof(lab)));
    igTextDisabled("%s (%s)", d->addr, d->addr_type ? "random" : "public");
    if (d->has_pos) igText("pos %.2f, %.2f  +/- %.2f m  (%d nodes)", d->pos[0], d->pos[1], d->err, d->used);
    igText("P0 %d dBm%s", d->p0, d->p0_known ? "" : " (default)");
    for (int k = 0; k < l->trk.n_nodes; k++) {
        const trk_link_t *ln = &d->links[k];
        if (ln->used && l->now - ln->last_seen <= l->trk.params.link_timeout) {
            const char *nm = l->trk.nodes[k].name[0] ? l->trk.nodes[k].name : l->trk.nodes[k].id;
            igText("  %-20s %6.1f dBm", nm, ln->ema);
        }
    }
    igEndTooltip();
}

bool live_draw_map(live_t *l, const char *place_id, const char *place_name, double out_xy[2])
{
    bool placed = false;
    if (igButton("Fit", V2(0, 0))) l->view_init = false;
    igSameLine(0, -1);
    igCheckbox("Node self-estimates", &l->show_nodes_est);
    if (igIsItemHovered(0)) igSetTooltip("Where the model places each node from the others' RSSI.\nCompare with its real position to judge accuracy.");
    igSameLine(0, -1);
    igCheckbox("Devices without position", &l->show_unplaced);
    if (place_id) {
        igSameLine(0, -1);
        char lab[80];
        snprintf(lab, sizeof(lab), l->placing ? "Click the map to place %s (Esc)" : "Place %s", place_name);
        if (igButton(lab, V2(0, 0))) l->placing = !l->placing;
    } else {
        l->placing = false;
    }
    igSameLine(0, -1);
    igTextDisabled("model n=%.2f b=%+.1f (%s)", l->trk.model.n, l->trk.model.b, l->trk.model.fit);

    ImVec2_c avail = igGetContentRegionAvail();
    if (avail.x < 50 || avail.y < 50) return false;
    ImVec2_c origin = igGetCursorScreenPos();
    igInvisibleButton("map", avail, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    bool hovered = igIsItemHovered(0);
    bool active = igIsItemActive();
    ImGuiIO *io = igGetIO_Nil();

    if (!l->view_init) fit_view(l, avail);
    view_t v = { origin, avail, l->cx, l->cy, l->scale };

    /* interaction */
    if (hovered && io->MouseWheel != 0) {
        double wx, wy;
        s2w(&v, io->MousePos, &wx, &wy);
        double f = pow(1.15, io->MouseWheel);
        l->scale = fmin(fmax(l->scale * f, 5), 2000);
        /* keep the point under the cursor fixed */
        l->cx = wx - (io->MousePos.x - origin.x - avail.x / 2) / l->scale;
        l->cy = wy + (io->MousePos.y - origin.y - avail.y / 2) / l->scale;
        v.cx = l->cx; v.cy = l->cy; v.s = l->scale;
    }
    if (active && (igIsMouseDragging(ImGuiMouseButton_Right, 0) ||
                   (!l->placing && igIsMouseDragging(ImGuiMouseButton_Left, 2)))) {
        l->cx -= io->MouseDelta.x / l->scale;
        l->cy += io->MouseDelta.y / l->scale;
        v.cx = l->cx; v.cy = l->cy;
    }
    if (l->placing && hovered) {
        igSetMouseCursor(ImGuiMouseCursor_Hand);
        if (igIsMouseClicked_Bool(ImGuiMouseButton_Left, false)) {
            s2w(&v, io->MousePos, &out_xy[0], &out_xy[1]);
            out_xy[0] = round(out_xy[0] * 100) / 100;
            out_xy[1] = round(out_xy[1] * 100) / 100;
            placed = true;
            l->placing = false;
        }
    }
    if (l->placing && igIsKeyPressed_Bool(ImGuiKey_Escape, false)) l->placing = false;

    ImDrawList *dl = igGetWindowDrawList();
    ImVec2_c br = V2(origin.x + avail.x, origin.y + avail.y);
    ImDrawList_AddRectFilled(dl, origin, br, RGBA(24, 24, 28, 255), 0, 0);
    ImDrawList_PushClipRect(dl, origin, br, true);

    /* grid */
    double step = v.s > 40 ? 1 : v.s > 8 ? 5 : 10;
    double x0, y0, x1, y1;
    s2w(&v, origin, &x0, &y1);
    s2w(&v, br, &x1, &y0);
    for (double gx = floor(x0 / step) * step; gx <= x1; gx += step) {
        ImU32 c = fabs(gx) < 1e-9 ? RGBA(90, 90, 110, 255) : RGBA(45, 45, 52, 255);
        ImDrawList_AddLine(dl, w2s(&v, gx, y0), w2s(&v, gx, y1), c, 1, 0);
    }
    for (double gy = floor(y0 / step) * step; gy <= y1; gy += step) {
        ImU32 c = fabs(gy) < 1e-9 ? RGBA(90, 90, 110, 255) : RGBA(45, 45, 52, 255);
        ImDrawList_AddLine(dl, w2s(&v, x0, gy), w2s(&v, x1, gy), c, 1, 0);
    }
    char sc[32];
    snprintf(sc, sizeof(sc), "grid %.0f m", step);
    ImDrawList_AddText_Vec2(dl, V2(origin.x + 6, br.y - 18), RGBA(110, 110, 120, 255), sc, NULL);

    /* floorplan */
    for (int i = 0; i < l->fp.n_rooms; i++) {
        const fp_room_t *r = &l->fp.rooms[i];
        ImVec2_c pts[256];
        int n = r->n < 256 ? r->n : 256;
        double cxr = 0, cyr = 0;
        for (int k = 0; k < n; k++) {
            pts[k] = w2s(&v, r->pts[2 * k], r->pts[2 * k + 1]);
            cxr += r->pts[2 * k];
            cyr += r->pts[2 * k + 1];
        }
        ImDrawList_AddPolyline(dl, pts, n, RGBA(70, 70, 90, 255), 1, ImDrawFlags_Closed);
        if (r->name[0]) {
            ImDrawList_AddText_Vec2(dl, w2s(&v, cxr / n, cyr / n), RGBA(100, 100, 120, 255), r->name, NULL);
        }
    }
    for (int i = 0; i < l->fp.n_walls; i++) {
        const fp_wall_t *w = &l->fp.walls[i];
        ImDrawList_AddLine(dl, w2s(&v, w->a[0], w->a[1]), w2s(&v, w->b[0], w->b[1]), wall_color(w->material), 3, 0);
    }
    for (int i = 0; i < l->fp.n_points; i++) {
        const fp_point_t *p = &l->fp.points[i];
        ImVec2_c c = w2s(&v, p->pos[0], p->pos[1]);
        ImDrawList_AddLine(dl, V2(c.x - 5, c.y - 5), V2(c.x + 5, c.y + 5), RGBA(200, 120, 220, 255), 2, 0);
        ImDrawList_AddLine(dl, V2(c.x - 5, c.y + 5), V2(c.x + 5, c.y - 5), RGBA(200, 120, 220, 255), 2, 0);
        ImDrawList_AddText_Vec2(dl, V2(c.x + 7, c.y - 7), RGBA(200, 120, 220, 255), p->id, NULL);
    }

    /* devices */
    const trk_device_t *hover = NULL;
    float best = 10;
    for (int i = 0; i < l->trk.n_devs; i++) {
        const trk_device_t *d = &l->trk.devs[i];
        if (!d->has_pos || d->used == 0) continue;
        bool is_node = d->node >= 0;
        if (is_node && !l->show_nodes_est) continue;
        if (!is_node && !l->show_unplaced && d->used < 3) continue;
        ImVec2_c c = w2s(&v, d->pos[0], d->pos[1]);
        float r = (float)(d->err * v.s);
        ImU32 col = is_node ? RGBA(120, 220, 140, 255) : d->kind == TRK_KIND_IBEACON ? RGBA(240, 200, 80, 255)
                                                                                    : RGBA(90, 170, 250, 255);
        if (r > 4 && r < 4000) ImDrawList_AddCircle(dl, c, r, (col & 0x00ffffff) | 0x40000000, 0, 1, 0);
        if (is_node) {
            ImDrawList_AddCircle(dl, c, 5, col, 0, 2, 0);
        } else {
            ImDrawList_AddCircleFilled(dl, c, 4, col, 0);
        }
        if (hovered) {
            float dx = io->MousePos.x - c.x, dy = io->MousePos.y - c.y;
            float dd = sqrtf(dx * dx + dy * dy);
            if (dd < best) { best = dd; hover = d; }
        }
    }

    /* nodes */
    for (int i = 0; i < l->trk.n_nodes; i++) {
        const trk_node_t *n = &l->trk.nodes[i];
        ImVec2_c c = w2s(&v, n->pos[0], n->pos[1]);
        ImU32 col = n->online ? RGBA(90, 220, 120, 255) : RGBA(120, 120, 120, 255);
        bool sel = place_id && strcmp(place_id, n->id) == 0;
        ImDrawList_AddRectFilled(dl, V2(c.x - 6, c.y - 6), V2(c.x + 6, c.y + 6), col, 2, 0);
        if (sel) ImDrawList_AddRect(dl, V2(c.x - 9, c.y - 9), V2(c.x + 9, c.y + 9), RGBA(255, 255, 255, 255), 2, 2, 0);
        ImDrawList_AddText_Vec2(dl, V2(c.x + 9, c.y - 8), RGBA(220, 220, 220, 255), n->name[0] ? n->name : n->id, NULL);
    }
    if (l->placing && hovered) {
        double wx, wy;
        s2w(&v, io->MousePos, &wx, &wy);
        char t[48];
        snprintf(t, sizeof(t), "%.2f, %.2f", wx, wy);
        ImDrawList_AddText_Vec2(dl, V2(io->MousePos.x + 14, io->MousePos.y + 4), RGBA(255, 255, 255, 255), t, NULL);
    }
    ImDrawList_PopClipRect(dl);

    if (hover && !l->placing) device_tooltip(l, hover);
    return placed;
}

/* ------------------------------------------------------------------ */
/* Devices                                                             */

static double best_rssi(const live_t *l, const trk_device_t *d, int *count)
{
    double b = -200;
    int n = 0;
    for (int k = 0; k < l->trk.n_nodes; k++) {
        const trk_link_t *ln = &d->links[k];
        if (ln->used && l->now - ln->last_seen <= l->trk.params.link_timeout) {
            n++;
            if (ln->ema > b) b = ln->ema;
        }
    }
    if (count) *count = n;
    return b;
}

static const live_t *s_sort_ctx;

static int cmp_dev(const void *a, const void *b)
{
    const trk_device_t *x = &s_sort_ctx->trk.devs[*(const int *)a];
    const trk_device_t *y = &s_sort_ctx->trk.devs[*(const int *)b];
    double rx = best_rssi(s_sort_ctx, x, NULL), ry = best_rssi(s_sort_ctx, y, NULL);
    return rx < ry ? 1 : rx > ry ? -1 : 0;
}

void live_draw_devices(live_t *l)
{
    igSetNextItemWidth(200);
    igInputTextWithHint("##filter", "filter (name, address, company)", l->filter, sizeof(l->filter), 0, NULL, NULL);
    igSameLine(0, -1);
    igSetNextItemWidth(160);
    igSliderInt("Min RSSI", &l->min_rssi, -110, -30, "%d dBm", 0);
    igSameLine(0, -1);
    igCheckbox("With position only", &l->only_pos);

    int *idx = malloc(sizeof(int) * (size_t)(l->trk.n_devs + 1));
    int n = 0;
    for (int i = 0; i < l->trk.n_devs; i++) {
        const trk_device_t *d = &l->trk.devs[i];
        int cnt;
        double br = best_rssi(l, d, &cnt);
        if (cnt == 0 || br < l->min_rssi) continue;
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
    ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV |
                         ImGuiTableFlags_SizingStretchProp;
    if (igBeginTable("devs", 7, tf, V2(0, 0), 0)) {
        igTableSetupScrollFreeze(0, 1);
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
            int cnt;
            double br = best_rssi(l, d, &cnt);
            char lab[64];
            igTableNextRow(0, 0);
            igTableNextColumn();
            igTextUnformatted(dev_label(d, lab, sizeof(lab)), NULL);
            if (igIsItemHovered(0)) device_tooltip(l, d);
            igTableNextColumn();
            igTextDisabled("%s%s", d->addr, d->addr_type ? " r" : "");
            igTableNextColumn();
            const char *co = trk_company_name(d->company);
            igText("%s", d->kind == TRK_KIND_NODE ? "bletrack node" : d->kind == TRK_KIND_IBEACON ? "iBeacon" : co ? co : "-");
            igTableNextColumn();
            igText("%d", cnt);
            igTableNextColumn();
            igText("%.1f", br);
            igTableNextColumn();
            if (d->has_pos) igText("%.2f, %.2f +/-%.1f", d->pos[0], d->pos[1], d->err); else igTextDisabled("-");
            igTableNextColumn();
            igText("%.0fs", l->now - d->last_seen);
        }
        igEndTable();
    }
    free(idx);
}

/* ------------------------------------------------------------------ */
/* Links                                                               */

void live_draw_links(live_t *l)
{
    const trk_model_t *m = &l->trk.model;
    igSeparatorText("Path-loss model");
    igText("rssi(d) = P0 %+.1f - 10 x %.2f x log10(d)", m->b, m->n);
    igTextDisabled("fit: %s, %d node-to-node samples, RMS error %.1f dB", m->fit, m->samples, m->rmse);
    if (strcmp(m->fit, "offset") == 0) {
        igTextDisabled("All links are at similar distances: only the offset can be fitted (n stays at default).");
    }
    if (igButton("Reset statistics", V2(0, 0))) trk_reset_stats(&l->trk);
    if (igIsItemHovered(0)) igSetTooltip("Start a fresh measurement (mean/std/windows)");

    igSeparatorText("Nodes");
    if (igBeginTable("nodes", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp, V2(0, 0), 0)) {
        igTableSetupColumn("Node", 0, 2, 0);
        igTableSetupColumn("Id", 0, 2, 0);
        igTableSetupColumn("Position (m)", 0, 2.5f, 0);
        igTableSetupColumn("RSSI@1m", 0, 1, 0);
        igTableSetupColumn("State", 0, 1, 0);
        igTableHeadersRow();
        for (int i = 0; i < l->trk.n_nodes; i++) {
            const trk_node_t *n = &l->trk.nodes[i];
            igTableNextRow(0, 0);
            igTableNextColumn(); igText("%s", n->name);
            igTableNextColumn(); igTextDisabled("%s", n->id);
            igTableNextColumn(); igText("%.2f, %.2f, %.2f", n->pos[0], n->pos[1], n->pos[2]);
            igTableNextColumn(); igText("%d", n->tx1m);
            igTableNextColumn(); igTextColored(n->online ? COL_OK : COL_BAD, "%s", n->online ? "online" : "offline");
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
        igTableSetupColumn("Model", 0, 1.3f, 0);
        igTableHeadersRow();
        for (int i = 0; i < l->trk.n_devs; i++) {
            const trk_device_t *d = &l->trk.devs[i];
            if (d->node < 0) continue;
            for (int rx = 0; rx < l->trk.n_nodes; rx++) {
                const trk_link_t *ln = &d->links[rx];
                if (!ln->used || rx == d->node) continue;
                const trk_node_t *R = &l->trk.nodes[rx], *T = &l->trk.nodes[d->node];
                double dist = trk_node_distance(&l->trk, rx, d->node);
                double pred = trk_predict(&l->trk, T->tx1m, dist);
                double sd = ln->windows > 1 ? sqrt(ln->m2 / (ln->windows - 1)) : 0;
                bool fresh = l->now - ln->last_seen <= l->trk.params.link_timeout;
                igTableNextRow(0, 0);
                igTableNextColumn(); igText("%s", R->name[0] ? R->name : R->id);
                igTableNextColumn(); igText("%s", T->name[0] ? T->name : T->id);
                igTableNextColumn(); igText("%.2f m", dist);
                igTableNextColumn(); if (fresh) igText("%.1f", ln->ema); else igTextDisabled("stale");
                igTableNextColumn(); igText("%.1f", ln->mean);
                igTableNextColumn(); igText("%.1f", sd);
                igTableNextColumn(); igText("%u", ln->windows);
                igTableNextColumn(); igText("%.1f (%+.1f)", pred, ln->mean - pred);
            }
        }
        igEndTable();
    }
}

/* ------------------------------------------------------------------ */
/* Remote management                                                   */

mqtt_t *live_mqtt(live_t *l)
{
    return l->m;
}

const char *live_prefix(const live_t *l)
{
    return l->set->prefix;
}

void live_set_rsp_handler(live_t *l, live_rsp_cb cb, void *user)
{
    l->rsp_cb = cb;
    l->rsp_user = user;
}

static bool xfer_active(const ota_xfer_t *x)
{
    return x && x->used && strcmp(x->state, "failed") != 0 && strcmp(x->state, "done") != 0;
}

static void ota_start(live_t *l, const trk_node_t *n)
{
    ota_xfer_t *x = find_xfer(l, n->id);
    if (!x) {
        for (int i = 0; i < TRK_MAX_NODES && !x; i++) if (!l->ota[i].used) x = &l->ota[i];
    }
    if (!x || !l->fw.data || !mqtt_connected(l->m)) return;
    memset(x, 0, sizeof(*x));
    x->used = true;
    snprintf(x->id, sizeof(x->id), "%s", n->id);
    snprintf(x->state, sizeof(x->state), "starting");
    x->started = x->last = l->now;
    x->start_id = 500000 + (int)(epoch_ms() % 400000);

    cJSON *p = cJSON_CreateObject();
    cJSON_AddNumberToObject(p, "size", (double)l->fw.size);
    cJSON_AddStringToObject(p, "sha256", l->fw.sha256);
    char *env = remote_envelope(l->sys, x->start_id, "ota.start", p, &l->last_ts);
    char t[200];
    snprintf(t, sizeof(t), "%s/%s/node/%s/cmd", l->set->prefix, l->sys->id, n->id);
    mqtt_publish(l->m, t, env, strlen(env), false);
    cJSON_free(env);
}

static void ota_housekeeping(live_t *l)
{
    for (int i = 0; i < TRK_MAX_NODES; i++) {
        ota_xfer_t *x = &l->ota[i];
        if (!x->used) continue;
        int ni = trk_find_node(&l->trk, x->id);
        const trk_node_t *n = ni >= 0 ? &l->trk.nodes[ni] : NULL;
        if (strcmp(x->state, "rebooting") == 0 && n && l->fw.data && strcmp(n->fw, l->fw.version) == 0 &&
            n->last_status > x->last) {
            snprintf(x->state, sizeof(x->state), "done");
        } else if (xfer_active(x) && l->now - x->last > 60) {
            snprintf(x->state, sizeof(x->state), "failed");
            snprintf(x->msg, sizeof(x->msg), "no progress for 60 s");
        }
    }
}

bool live_draw_network(live_t *l, char out_id[13], char out_name[32])
{
    bool clicked = false;
    ota_housekeeping(l);

    igSeparatorText("On the network");
    if (!mqtt_connected(l->m)) {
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
            const trk_node_t *n = &l->trk.nodes[i];
            ota_xfer_t *x = find_xfer(l, n->id);
            bool same = l->fw.data && strcmp(n->fw, l->fw.version) == 0;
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
        } else if (fwimage_load(&l->fw, l->set->firmware, err, sizeof(err))) {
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

/* Push node marker positions from the floorplan to the matching nodes (signed RPC). */
static void send_node_positions(live_t *l)
{
    int sent = 0;
    char missing[160] = "";
    for (int i = 0; i < l->fp.n_nodes; i++) {
        const fp_point_t *m = &l->fp.nodes[i];
        const trk_node_t *n = NULL;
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
        cJSON *p = cJSON_CreateObject();
        cJSON *pos = cJSON_AddArrayToObject(p, "pos");
        for (int k = 0; k < 3; k++) cJSON_AddItemToArray(pos, cJSON_CreateNumber(round(m->pos[k] * 1000) / 1000));
        char *env = remote_envelope(l->sys, 900000 + i, "config.set", p, &l->last_ts);
        char t[200];
        snprintf(t, sizeof(t), "%s/%s/node/%s/cmd", l->set->prefix, l->sys->id, n->id);
        mqtt_publish(l->m, t, env, strlen(env), false);
        cJSON_free(env);
        sent++;
    }
    snprintf(l->place_msg, sizeof(l->place_msg), "sent %d%s%s%s", sent,
             missing[0] ? "; no online node named: " : "", missing, sent ? " (nodes need remote management firmware)" : "");
}
