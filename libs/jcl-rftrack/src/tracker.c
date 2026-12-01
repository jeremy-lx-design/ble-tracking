#include "jcl_rftrack.h"

#include "jcl_apple.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEG2RAD (3.14159265358979 / 180.0)
#define MAX_CELLS 25000

/* ------------------------------------------------------------------ */
/* Materials                                                           */

/* Loss per crossing (dB): prior mean and spread. Fitted from data. */
static const struct { const char *name; bool object; double prior, sd; } PRIORS[] = {
    { "drywall", false, 3, 2 },  { "concrete", false, 10, 4 }, { "brick", false, 8, 4 },
    { "wood", false, 4, 2 },     { "glass", false, 2, 2 },     { "metal", false, 15, 5 },
    { "bed", true, 2, 2 },       { "sofa", true, 2, 2 },       { "table", true, 1, 1 },
    { "desk", true, 1.5, 1.5 },  { "chair", true, 0.5, 1 },    { "cabinet", true, 3, 2 },
    { "shelf", true, 3, 2 },     { "counter", true, 3, 2 },    { "appliance", true, 8, 4 },
    { "tv", true, 4, 3 },        { "plant", true, 1, 1 },      { "round", true, 1, 1 },
    { "object", true, 2, 2 },
};

static int mat_index(tracker_t *t, const char *name, bool object)
{
    if (!name || !name[0]) name = object ? "object" : "drywall";
    for (int i = 0; i < t->n_mats; i++) {
        if (t->mats[i].object == object && strcmp(t->mats[i].name, name) == 0) return i;
    }
    if (t->n_mats >= TRK_MAX_MAT) return 0;
    trk_mat_t *m = &t->mats[t->n_mats];
    memset(m, 0, sizeof(*m));
    snprintf(m->name, sizeof(m->name), "%s", name);
    m->object = object;
    m->prior = object ? 2 : 3;
    m->prior_sd = 2;
    for (size_t k = 0; k < sizeof(PRIORS) / sizeof(PRIORS[0]); k++) {
        if (PRIORS[k].object == object && strcmp(PRIORS[k].name, name) == 0) {
            m->prior = PRIORS[k].prior;
            m->prior_sd = PRIORS[k].sd;
        }
    }
    m->value = m->prior;
    m->sd = m->prior_sd;
    return t->n_mats++;
}

/* ------------------------------------------------------------------ */
/* Setup                                                               */

void trk_init(tracker_t *t)
{
    memset(t, 0, sizeof(*t));
    t->params.default_p0 = -59;
    t->params.default_n = 2.0;
    t->params.device_z = 1.0;
    t->params.ema_alpha = 0.35;
    t->params.sigma_db = 5;
    t->params.sensitivity = -95;
    t->params.speed = 0.2;
    t->params.link_fresh = 3.5;
    t->params.link_memory = 30;
    t->params.age_db = 0.5;
    t->params.link_missing = 60;
    t->params.evidence_tau = 2;
    t->params.est_power = 4;
    t->params.device_timeout = 60;
    t->params.min_windows = 5;
    t->model.n = t->params.default_n;
    t->model.n_sd = 0.6;
    t->model.fit = "prior";
    t->need_grid = true;
    t->need_fit = true;
}

static void free_tables(tracker_t *t)
{
    for (int i = 0; i < TRK_MAX_NODES; i++) {
        free(t->dist[i]);
        free(t->cross[i]);
        free(t->pred[i]);
        t->dist[i] = NULL;
        t->cross[i] = NULL;
        t->pred[i] = NULL;
        t->tables_ok[i] = false;
    }
}

static void free_posteriors(tracker_t *t)
{
    for (int i = 0; i < t->n_devs; i++) {
        free(t->devs[i].post);
        t->devs[i].post = NULL;
        t->devs[i].has_pos = false;
    }
}

void trk_free(tracker_t *t)
{
    free_posteriors(t);
    free(t->devs);
    t->devs = NULL;
    t->n_devs = t->cap_devs = 0;
    free_tables(t);
    free(t->grid.inside);
    t->grid.inside = NULL;
    free(t->walls);
    free(t->objs);
    t->walls = NULL;
    t->objs = NULL;
    t->n_walls = t->n_objs = 0;
}

void trk_set_geometry(tracker_t *t, const jcl_floorplan_t *fp)
{
    free(t->walls);
    free(t->objs);
    t->walls = NULL;
    t->objs = NULL;
    t->n_walls = t->n_objs = 0;
    if (fp && fp->loaded) {
        t->walls = calloc((size_t)fp->n_walls + 1, sizeof(*t->walls));
        for (int i = 0; i < fp->n_walls; i++) {
            memcpy(t->walls[i].a, fp->walls[i].a, sizeof(t->walls[i].a));
            memcpy(t->walls[i].b, fp->walls[i].b, sizeof(t->walls[i].b));
            t->walls[i].mat = mat_index(t, fp->walls[i].material, false);
        }
        t->n_walls = fp->n_walls;
        t->objs = calloc((size_t)fp->n_objects + 1, sizeof(*t->objs));
        for (int i = 0; i < fp->n_objects; i++) {
            const jcl_fp_object_t *o = &fp->objects[i];
            t->objs[i].c[0] = o->center[0];
            t->objs[i].c[1] = o->center[1];
            t->objs[i].hx = o->size[0] / 2;
            t->objs[i].hy = (o->cylinder ? o->size[0] : o->size[1]) / 2;
            t->objs[i].yaw = o->cylinder ? 0 : o->yaw * DEG2RAD;
            t->objs[i].z1 = o->center[2] + o->size[2] / 2;
            t->objs[i].mat = mat_index(t, o->type, true);
        }
        t->n_objs = fp->n_objects;
    }
    t->need_grid = true;
    t->need_fit = true;
}

void trk_set_calibration(tracker_t *t, const trk_cal_t *cal, int n)
{
    if (n > TRK_MAX_CAL) n = TRK_MAX_CAL;
    if (n > 0) memcpy(t->cal, cal, sizeof(*cal) * (size_t)n);
    t->n_cal = n < 0 ? 0 : n;
    t->need_fit = true;
}

void trk_set_anchors(tracker_t *t, const trk_anchor_t *a, int n)
{
    if (n > TRK_MAX_ANCHORS) n = TRK_MAX_ANCHORS;
    bool same = n == t->n_anchors;
    for (int i = 0; same && i < n; i++) {
        same = strcmp(a[i].addr, t->anchors[i].addr) == 0 && a[i].pos[0] == t->anchors[i].pos[0] &&
               a[i].pos[1] == t->anchors[i].pos[1] && a[i].pos[2] == t->anchors[i].pos[2];
    }
    if (same) return;
    for (int i = 0; i < n; i++) t->anchors[i] = a[i];
    t->n_anchors = n;
    t->need_fit = true;
}

int trk_find_node(const tracker_t *t, const char *id)
{
    for (int i = 0; i < t->n_nodes; i++) {
        if (strcmp(t->nodes[i].id, id) == 0) return i;
    }
    return -1;
}

static int get_node(tracker_t *t, const char *id)
{
    int i = trk_find_node(t, id);
    if (i >= 0 || t->n_nodes >= TRK_MAX_NODES || strlen(id) != 12) return i;
    trk_node_t *n = &t->nodes[t->n_nodes];
    memset(n, 0, sizeof(*n));
    snprintf(n->id, sizeof(n->id), "%s", id);
    n->tx1m = (int)t->params.default_p0;
    for (int d = 0; d < t->n_devs; d++) {
        if (strcmp(t->devs[d].addr, id) == 0) {
            t->devs[d].node = t->n_nodes;
            t->devs[d].kind = TRK_KIND_NODE;
        }
    }
    t->need_grid = true; /* bounds may change when there are no walls */
    return t->n_nodes++;
}

const trk_device_t *trk_find_device(const tracker_t *t, const char *addr)
{
    for (int i = 0; i < t->n_devs; i++) {
        if (strcmp(t->devs[i].addr, addr) == 0) return &t->devs[i];
    }
    return NULL;
}

static trk_device_t *get_device(tracker_t *t, const char *addr)
{
    trk_device_t *d = (trk_device_t *)trk_find_device(t, addr);
    if (d) return d;
    if (t->n_devs == t->cap_devs) {
        t->cap_devs = t->cap_devs ? t->cap_devs * 2 : 64;
        t->devs = realloc(t->devs, sizeof(*t->devs) * (size_t)t->cap_devs);
    }
    d = &t->devs[t->n_devs++];
    memset(d, 0, sizeof(*d));
    snprintf(d->addr, sizeof(d->addr), "%s", addr);
    d->company = -1;
    d->p0 = (int)t->params.default_p0;
    d->batt_pct = d->batt_level = d->batt_left = d->batt_right = d->batt_case = -1;
    d->humidity = -1;
    d->node = trk_find_node(t, addr);
    if (d->node >= 0) d->kind = TRK_KIND_NODE;
    return d;
}

/* ------------------------------------------------------------------ */
/* Advertisement parsing                                               */

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void parse_adv(trk_device_t *d, const char *hex)
{
    uint8_t adv[64];
    size_t n = 0;
    for (const char *p = hex; p[0] && p[1] && n < sizeof(adv); p += 2) {
        int hi = hexval(p[0]), lo = hexval(p[1]);
        if (hi < 0 || lo < 0) return;
        adv[n++] = (uint8_t)(hi << 4 | lo);
    }
    const uint8_t *mfr = NULL;
    size_t mfr_len = 0;
    for (size_t i = 0; i + 1 < n;) {
        size_t len = adv[i];
        if (len == 0 || i + 1 + len > n) break;
        uint8_t type = adv[i + 1];
        const uint8_t *v = &adv[i + 2];
        size_t vl = len - 1;
        if ((type == 0x09 || (type == 0x08 && !d->name[0])) && vl > 0) {
            size_t c = vl < sizeof(d->name) - 1 ? vl : sizeof(d->name) - 1;
            memcpy(d->name, v, c);
            d->name[c] = '\0';
        } else if (type == 0xff && vl >= 2) {
            mfr = v;
            mfr_len = vl;
            d->company = v[0] | v[1] << 8;
            if (d->company == 0x004c && vl >= 25 && v[2] == 0x02 && v[3] == 0x15) {
                d->kind = TRK_KIND_IBEACON;
                d->p0 = (int8_t)v[24];
                d->p0_known = true;
            } else if (d->company == 0x004c) {
                apple_info_t ai;
                if (apple_decode(v + 2, vl - 2, &ai)) {
                    snprintf(d->model, sizeof(d->model), "%s", ai.model);
                    d->batt_pct = ai.batt_pct;
                    d->batt_level = ai.batt_level;
                    d->batt_left = ai.batt_left;
                    d->batt_right = ai.batt_right;
                    d->batt_case = ai.batt_case;
                    d->case_charging = ai.case_charging;
                    d->activity = ai.activity;
                    d->separated = ai.separated;
                    d->fp = ai.fingerprint;
                }
            } else if (d->company == 0xffff && vl >= 8 && v[2] == 'B' && v[3] == 'T') {
                d->kind = TRK_KIND_NODE;
                d->p0 = (int8_t)v[6];
                d->p0_known = true;
            }
        } else if (type == 0x0a && vl >= 1 && !d->p0_known) {
            d->p0 = (int8_t)v[0] - 41; /* advertised TX power; ~41 dB to 1 m */
            d->p0_known = true;
        }
        i += 1 + len;
    }
    /*
     * ThermoPro TP3xx hygrometers: no real company id, the first two bytes are
     * part of the reading. int16 LE at [1..2] = 0.1 C, [3] = %RH, [4] & 3 = battery.
     */
    if (mfr && mfr_len >= 6 && strncmp(d->name, "TP3", 3) == 0 &&
        !(mfr[1] == 0xff && mfr[2] == 0xff && mfr[3] == 0xff)) {
        d->company = -1;
        d->has_env = true;
        d->temp_c = (int16_t)(mfr[1] | mfr[2] << 8) / 10.0;
        d->humidity = mfr[3];
        d->batt_pct = (mfr[4] & 3) * 50;
        snprintf(d->model, sizeof(d->model), "ThermoPro hygrometer");
    }
    /* a device that names itself keeps the name across address changes */
    if (d->name[0] && d->company != 0x004c) {
        uint32_t h = 2166136261u;
        for (const char *p = d->name; *p; p++) {
            h ^= (uint8_t)*p;
            h *= 16777619u;
        }
        d->fp = h ? h : 1;
    }
}

const char *trk_company_name(int c)
{
    switch (c) {
    case 0x0006: return "Microsoft";
    case 0x004c: return "Apple";
    case 0x0059: return "Nordic";
    case 0x0075: return "Samsung";
    case 0x0087: return "Garmin";
    case 0x00e0: return "Google";
    case 0x0157: return "Huami";
    case 0x02e5: return "Espressif";
    case 0x038f: return "Xiaomi";
    case 0xffff: return "bletrack/test";
    default: return NULL;
    }
}

/* ------------------------------------------------------------------ */
/* Message ingest                                                      */

void trk_on_status(tracker_t *t, const char *node_id, const char *json, double now)
{
    int i = get_node(t, node_id);
    if (i < 0) return;
    trk_node_t *n = &t->nodes[i];
    cJSON *o = cJSON_Parse(json);
    if (!o) return;
    n->online = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "online"));
    const cJSON *v;
    if (cJSON_IsString(v = cJSON_GetObjectItemCaseSensitive(o, "name"))) snprintf(n->name, sizeof(n->name), "%s", v->valuestring);
    if (cJSON_IsString(v = cJSON_GetObjectItemCaseSensitive(o, "fw"))) snprintf(n->fw, sizeof(n->fw), "%s", v->valuestring);
    if (cJSON_IsString(v = cJSON_GetObjectItemCaseSensitive(o, "slot"))) snprintf(n->slot, sizeof(n->slot), "%s", v->valuestring);
    if ((v = cJSON_GetObjectItemCaseSensitive(o, "ota"))) n->ota = cJSON_IsTrue(v);
    if (cJSON_IsArray(v = cJSON_GetObjectItemCaseSensitive(o, "pos")) && cJSON_GetArraySize(v) == 3) {
        double p[3];
        for (int k = 0; k < 3; k++) {
            const cJSON *e = cJSON_GetArrayItem(v, k);
            p[k] = cJSON_IsNumber(e) ? e->valuedouble : 0;
        }
        if (memcmp(p, n->pos, sizeof(p)) != 0) {
            memcpy(n->pos, p, sizeof(p));
            t->need_fit = true;
            if (!t->n_walls) t->need_grid = true;
        }
    }
    if (cJSON_IsNumber(v = cJSON_GetObjectItemCaseSensitive(o, "tx1m"))) n->tx1m = v->valueint;
    if (cJSON_IsNumber(v = cJSON_GetObjectItemCaseSensitive(o, "rssi"))) n->rssi_wifi = v->valueint;
    if (cJSON_IsNumber(v = cJSON_GetObjectItemCaseSensitive(o, "heap"))) n->heap = v->valuedouble;
    n->last_status = now;
    cJSON_Delete(o);
}

void trk_on_report(tracker_t *t, const char *node_id, const char *json, double now)
{
    int ni = get_node(t, node_id);
    if (ni < 0) return;
    t->nodes[ni].last_report = now;
    t->nodes[ni].online = true;
    cJSON *o = cJSON_Parse(json);
    if (!o) return;
    const cJSON *e;
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(o, "d"))
    {
        const cJSON *a = cJSON_GetObjectItemCaseSensitive(e, "a");
        const cJSON *r = cJSON_GetObjectItemCaseSensitive(e, "r");
        const cJSON *cnt = cJSON_GetObjectItemCaseSensitive(e, "n");
        if (!cJSON_IsString(a) || strlen(a->valuestring) != 12 || !cJSON_IsNumber(r)) continue;
        trk_device_t *d = get_device(t, a->valuestring);
        if (d->first_seen == 0) d->first_seen = now;
        const cJSON *at = cJSON_GetObjectItemCaseSensitive(e, "at");
        if (cJSON_IsNumber(at)) d->addr_type = at->valueint;
        const cJSON *adv = cJSON_GetObjectItemCaseSensitive(e, "adv");
        if (cJSON_IsString(adv)) parse_adv(d, adv->valuestring);
        const cJSON *rsp = cJSON_GetObjectItemCaseSensitive(e, "rsp"); /* scan response */
        if (cJSON_IsString(rsp)) parse_adv(d, rsp->valuestring);

        trk_link_t *l = &d->links[ni];
        double rssi = r->valuedouble;
        if (!l->used || now - l->last_seen > t->params.link_missing) {
            l->ema = rssi; /* restart smoothing after a gap */
        } else {
            l->ema += t->params.ema_alpha * (rssi - l->ema);
        }
        l->used = true;
        l->last = rssi;
        l->last_seen = now;
        l->windows++;
        l->adv_count += cJSON_IsNumber(cnt) ? (uint32_t)cnt->valueint : 1;
        double delta = rssi - l->mean;
        l->mean += delta / l->windows;
        l->m2 += delta * (rssi - l->mean);
        d->last_seen = now;
    }
    cJSON_Delete(o);
}

bool trk_on_message(tracker_t *t, const char *prefix, const char *system, const char *topic,
                    const uint8_t *payload, size_t len, double now)
{
    size_t pl = strlen(prefix);
    if (strncmp(topic, prefix, pl) != 0 || topic[pl] != '/') return false;
    const char *p = topic + pl + 1;
    const char *slash = strchr(p, '/');
    if (!slash) return false;
    if (strcmp(system, "+") != 0 &&
        ((size_t)(slash - p) != strlen(system) || strncmp(p, system, (size_t)(slash - p)) != 0)) {
        return false;
    }
    p = slash + 1;
    if (strncmp(p, "node/", 5) != 0) return false;
    p += 5;
    char id[TRK_ADDR_LEN];
    slash = strchr(p, '/');
    if (!slash || slash - p != 12) return false;
    memcpy(id, p, 12);
    id[12] = '\0';
    const char *kind = slash + 1;
    bool status = strcmp(kind, "status") == 0, report = strcmp(kind, "report") == 0;
    if (!status && !report) return false;

    char *json = malloc(len + 1);
    memcpy(json, payload, len);
    json[len] = '\0';
    if (status) {
        if (len) trk_on_status(t, id, json, now);
    } else {
        trk_on_report(t, id, json, now);
    }
    free(json);
    return true;
}

static void reset_link_stats(trk_device_t *d)
{
    for (int k = 0; k < TRK_MAX_NODES; k++) {
        d->links[k].windows = 0;
        d->links[k].adv_count = 0;
        d->links[k].mean = d->links[k].m2 = 0;
    }
}

void trk_reset_stats(tracker_t *t)
{
    for (int i = 0; i < t->n_devs; i++) reset_link_stats(&t->devs[i]);
}

void trk_reset_device_stats(tracker_t *t, const char *addr)
{
    trk_device_t *d = (trk_device_t *)trk_find_device(t, addr);
    if (d) reset_link_stats(d);
}

double trk_node_distance(const tracker_t *t, int a, int b)
{
    const double *p = t->nodes[a].pos, *q = t->nodes[b].pos;
    double dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
    return sqrt(dx * dx + dy * dy + dz * dz);
}

/* ------------------------------------------------------------------ */
/* Geometry: what a straight path crosses                              */

static double cross2(double ax, double ay, double bx, double by)
{
    return ax * by - ay * bx;
}

static bool seg_intersect(const double p[2], const double q[2], const double a[2], const double b[2])
{
    double rx = q[0] - p[0], ry = q[1] - p[1], sx = b[0] - a[0], sy = b[1] - a[1];
    double den = cross2(rx, ry, sx, sy);
    if (fabs(den) < 1e-12) return false;
    double u = cross2(a[0] - p[0], a[1] - p[1], sx, sy) / den;
    double v = cross2(a[0] - p[0], a[1] - p[1], rx, ry) / den;
    /* ignore touching at the very ends (node or cell sitting on a wall) */
    return u > 1e-3 && u < 1 - 1e-3 && v >= 0 && v <= 1;
}

/* Does the 3D segment p -> q pass through the object (2D clip + height check)? */
static bool obj_intersect(const struct trk_obj *o, const double p[3], const double q[3])
{
    double c = cos(-o->yaw), s = sin(-o->yaw);
    double px = (p[0] - o->c[0]) * c - (p[1] - o->c[1]) * s, py = (p[0] - o->c[0]) * s + (p[1] - o->c[1]) * c;
    double qx = (q[0] - o->c[0]) * c - (q[1] - o->c[1]) * s, qy = (q[0] - o->c[0]) * s + (q[1] - o->c[1]) * c;
    double dx = qx - px, dy = qy - py, t0 = 0, t1 = 1;
    double pp[4] = { -dx, dx, -dy, dy }, qq[4] = { px + o->hx, o->hx - px, py + o->hy, o->hy - py };
    for (int i = 0; i < 4; i++) {
        if (fabs(pp[i]) < 1e-12) {
            if (qq[i] < 0) return false;
        } else {
            double r = qq[i] / pp[i];
            if (pp[i] < 0) { if (r > t1) return false; if (r > t0) t0 = r; }
            else           { if (r < t0) return false; if (r < t1) t1 = r; }
        }
    }
    double len = sqrt(dx * dx + dy * dy) * (t1 - t0);
    /* barely clipped, or an endpoint inside the object (device on a shelf,
     * node on a cabinet): the path doesn't go through it */
    if (len < 0.05 || t0 <= 1e-3 || t1 >= 1 - 1e-3) return false;
    double tm = (t0 + t1) / 2, z = p[2] + (q[2] - p[2]) * tm;
    return z < o->z1;
}

static void path_crossings(const tracker_t *t, const double p[3], const double q[3], uint8_t out[TRK_MAX_MAT])
{
    memset(out, 0, TRK_MAX_MAT);
    for (int i = 0; i < t->n_walls; i++) {
        if (seg_intersect(p, q, t->walls[i].a, t->walls[i].b) && out[t->walls[i].mat] < 255) out[t->walls[i].mat]++;
    }
    for (int i = 0; i < t->n_objs; i++) {
        if (obj_intersect(&t->objs[i], p, q) && out[t->objs[i].mat] < 255) out[t->objs[i].mat]++;
    }
}

/* ------------------------------------------------------------------ */
/* Grid                                                                */

static void cell_center(const trk_grid_t *g, int c, double *x, double *y)
{
    *x = g->x0 + (c % g->nx + 0.5) * g->cell;
    *y = g->y0 + (c / g->nx + 0.5) * g->cell;
}

static bool ray_hits_wall(const tracker_t *t, double x, double y, double dx, double dy)
{
    double p[2] = { x, y }, q[2] = { x + dx * 40, y + dy * 40 };
    for (int i = 0; i < t->n_walls; i++) {
        double rx = q[0] - p[0], ry = q[1] - p[1];
        double sx = t->walls[i].b[0] - t->walls[i].a[0], sy = t->walls[i].b[1] - t->walls[i].a[1];
        double den = cross2(rx, ry, sx, sy);
        if (fabs(den) < 1e-12) continue;
        double u = cross2(t->walls[i].a[0] - p[0], t->walls[i].a[1] - p[1], sx, sy) / den;
        double v = cross2(t->walls[i].a[0] - p[0], t->walls[i].a[1] - p[1], rx, ry) / den;
        if (u > 0 && u <= 1 && v >= 0 && v <= 1) return true;
    }
    return false;
}

static void build_grid(tracker_t *t)
{
    free_tables(t);
    free_posteriors(t);
    free(t->grid.inside);
    memset(&t->grid, 0, sizeof(t->grid));

    double mn[2] = { 1e9, 1e9 }, mx[2] = { -1e9, -1e9 };
    double margin = 0.5;
    for (int i = 0; i < t->n_walls; i++) {
        for (int k = 0; k < 2; k++) {
            mn[k] = fmin(mn[k], fmin(t->walls[i].a[k], t->walls[i].b[k]));
            mx[k] = fmax(mx[k], fmax(t->walls[i].a[k], t->walls[i].b[k]));
        }
    }
    if (!t->n_walls) {
        margin = 3;
        for (int i = 0; i < t->n_nodes; i++) {
            for (int k = 0; k < 2; k++) {
                mn[k] = fmin(mn[k], t->nodes[i].pos[k]);
                mx[k] = fmax(mx[k], t->nodes[i].pos[k]);
            }
        }
        if (mn[0] > mx[0]) { mn[0] = mn[1] = -2; mx[0] = mx[1] = 2; }
    }
    trk_grid_t *g = &t->grid;
    g->x0 = mn[0] - margin;
    g->y0 = mn[1] - margin;
    g->cell = 0.2;
    for (;;) {
        g->nx = (int)ceil((mx[0] + margin - g->x0) / g->cell);
        g->ny = (int)ceil((mx[1] + margin - g->y0) / g->cell);
        if (g->nx * g->ny <= MAX_CELLS) break;
        g->cell *= 1.25;
    }
    int nc = g->nx * g->ny;
    g->inside = calloc((size_t)nc, 1);
    static const double dirs[8][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 },
                                       { 0.7071, 0.7071 }, { -0.7071, 0.7071 }, { 0.7071, -0.7071 }, { -0.7071, -0.7071 } };
    for (int c = 0; c < nc; c++) {
        if (!t->n_walls) {
            g->inside[c] = 1;
            continue;
        }
        double x, y;
        cell_center(g, c, &x, &y);
        int hits = 0;
        for (int k = 0; k < 8; k++) hits += ray_hits_wall(t, x, y, dirs[k][0], dirs[k][1]);
        g->inside[c] = hits >= 7; /* enclosed (doorways leak one direction at most) */
    }
    t->need_grid = false;
}

static void build_node_table(tracker_t *t, int i)
{
    const trk_grid_t *g = &t->grid;
    int nc = g->nx * g->ny;
    free(t->dist[i]);
    free(t->cross[i]);
    t->dist[i] = malloc(sizeof(float) * (size_t)nc);
    t->cross[i] = calloc((size_t)nc * TRK_MAX_MAT, 1);
    if (!t->pred[i]) t->pred[i] = malloc(sizeof(float) * (size_t)nc);
    const double *np = t->nodes[i].pos;
    for (int c = 0; c < nc; c++) {
        if (!g->inside[c]) continue;
        double q[3];
        cell_center(g, c, &q[0], &q[1]);
        q[2] = t->params.device_z;
        double dx = q[0] - np[0], dy = q[1] - np[1], dz = q[2] - np[2];
        t->dist[i][c] = (float)sqrt(dx * dx + dy * dy + dz * dz);
        path_crossings(t, np, q, &t->cross[i][(size_t)c * TRK_MAX_MAT]);
    }
    memcpy(t->table_pos[i], np, sizeof(t->table_pos[i]));
    t->tables_ok[i] = true;
}

static void build_pred(tracker_t *t, int i)
{
    const trk_grid_t *g = &t->grid;
    int nc = g->nx * g->ny;
    const trk_model_t *m = &t->model;
    for (int c = 0; c < nc; c++) {
        if (!g->inside[c]) continue;
        double d = t->dist[i][c] < 0.3f ? 0.3 : t->dist[i][c];
        double v = m->grx[i] - 10.0 * m->n * log10(d);
        const uint8_t *cr = &t->cross[i][(size_t)c * TRK_MAX_MAT];
        for (int k = 0; k < t->n_mats; k++) v -= cr[k] * t->mats[k].value;
        t->pred[i][c] = (float)v;
    }
}

/* ------------------------------------------------------------------ */
/* Model fit                                                           */

typedef struct {
    double y, w;
    int    rx, tx_node, beacon;  /* indices; -1 if none */
    double logd;
    uint8_t cr[TRK_MAX_MAT];
} row_t;

/* Solve A x = b in place, also inverting A (Gauss-Jordan, A is SPD). */
static bool solve_inv(double *A, double *b, int n, double *inv)
{
    for (int i = 0; i < n; i++)
        for (int j = 0; j < n; j++) inv[i * n + j] = i == j;
    for (int c = 0; c < n; c++) {
        int piv = c;
        for (int r = c + 1; r < n; r++) if (fabs(A[r * n + c]) > fabs(A[piv * n + c])) piv = r;
        if (fabs(A[piv * n + c]) < 1e-12) return false;
        if (piv != c) {
            for (int k = 0; k < n; k++) {
                double t1 = A[c * n + k]; A[c * n + k] = A[piv * n + k]; A[piv * n + k] = t1;
                double t2 = inv[c * n + k]; inv[c * n + k] = inv[piv * n + k]; inv[piv * n + k] = t2;
            }
            double tb = b[c]; b[c] = b[piv]; b[piv] = tb;
        }
        double d = A[c * n + c];
        for (int k = 0; k < n; k++) { A[c * n + k] /= d; inv[c * n + k] /= d; }
        b[c] /= d;
        for (int r = 0; r < n; r++) {
            if (r == c) continue;
            double f = A[r * n + c];
            if (f == 0) continue;
            for (int k = 0; k < n; k++) { A[r * n + k] -= f * A[c * n + k]; inv[r * n + k] -= f * inv[c * n + k]; }
            b[r] -= f * b[c];
        }
    }
    return true;
}

static void fit_model(tracker_t *t)
{
    int N = t->n_nodes, M = t->n_mats;
    char beacons[TRK_MAX_CAL + TRK_MAX_ANCHORS][TRK_ADDR_LEN];
    int B = 0;
    row_t *rows = malloc(sizeof(row_t) *
                         (size_t)(TRK_MAX_NODES * TRK_MAX_NODES + (TRK_MAX_CAL + TRK_MAX_ANCHORS) * TRK_MAX_NODES));
    int R = 0;
    const double model_var = 3.0 * 3.0;

    /* (a) node-to-node links */
    for (int i = 0; i < t->n_devs; i++) {
        const trk_device_t *d = &t->devs[i];
        if (d->node < 0) continue;
        int tx = d->node;
        for (int rx = 0; rx < N; rx++) {
            const trk_link_t *l = &d->links[rx];
            if (rx == tx || !l->used || (int)l->windows < t->params.min_windows) continue;
            double dist = trk_node_distance(t, rx, tx);
            if (dist < 0.3) continue;
            row_t *r = &rows[R++];
            double var = l->windows > 1 ? l->m2 / (l->windows - 1) : 4;
            r->y = l->mean - t->nodes[tx].tx1m;
            r->w = 1.0 / (model_var + var / l->windows);
            r->rx = rx;
            r->tx_node = tx;
            r->beacon = -1;
            r->logd = log10(dist);
            path_crossings(t, t->nodes[tx].pos, t->nodes[rx].pos, r->cr);
        }
    }
    /* (b) calibration captures */
    for (int s = 0; s < t->n_cal; s++) {
        const trk_cal_t *c = &t->cal[s];
        int txn = trk_find_node(t, c->beacon), b = -1;
        if (txn < 0) {
            for (int k = 0; k < B; k++) if (strcmp(beacons[k], c->beacon) == 0) b = k;
            if (b < 0 && B < TRK_MAX_CAL) {
                snprintf(beacons[B], TRK_ADDR_LEN, "%s", c->beacon);
                b = B++;
            }
        }
        for (int k = 0; k < c->n; k++) {
            int rx = trk_find_node(t, c->obs[k].node);
            if (rx < 0 || c->obs[k].windows <= 0 || rx == txn) continue;
            const double *np = t->nodes[rx].pos;
            double dx = c->pos[0] - np[0], dy = c->pos[1] - np[1], dz = c->pos[2] - np[2];
            double dist = sqrt(dx * dx + dy * dy + dz * dz);
            if (dist < 0.3) dist = 0.3;
            row_t *r = &rows[R++];
            r->y = c->obs[k].mean - (txn >= 0 ? t->nodes[txn].tx1m : 0);
            r->w = 1.0 / (model_var + c->obs[k].sd * c->obs[k].sd / c->obs[k].windows);
            r->rx = rx;
            r->tx_node = txn;
            r->beacon = b;
            r->logd = log10(dist);
            path_crossings(t, c->pos, np, r->cr);
        }
    }

    /* (c) anchors: fixed devices at known positions, averaged since the last reset */
    int used_anchors = 0;
    for (int s = 0; s < t->n_anchors; s++) {
        const trk_anchor_t *an = &t->anchors[s];
        const trk_device_t *d = trk_find_device(t, an->addr);
        if (!d || d->node >= 0) continue;
        int b = -1;
        for (int rx = 0; rx < N; rx++) {
            const trk_link_t *l = &d->links[rx];
            if (!l->used || (int)l->windows < t->params.min_windows) continue;
            if (b < 0) {
                if (B >= TRK_MAX_CAL + TRK_MAX_ANCHORS) break;
                snprintf(beacons[B], TRK_ADDR_LEN, "%s", an->addr);
                b = B++;
                used_anchors++;
            }
            const double *np = t->nodes[rx].pos;
            double dx = an->pos[0] - np[0], dy = an->pos[1] - np[1], dz = an->pos[2] - np[2];
            double dist = sqrt(dx * dx + dy * dy + dz * dz);
            if (dist < 0.3) dist = 0.3;
            row_t *r = &rows[R++];
            double var = l->windows > 1 ? l->m2 / (l->windows - 1) : 4;
            r->y = l->mean;
            r->w = 1.0 / (model_var + var / l->windows);
            r->rx = rx;
            r->tx_node = -1;
            r->beacon = b;
            r->logd = log10(dist);
            path_crossings(t, an->pos, np, r->cr);
        }
    }

    /* parameters: grx[N] gtx[N] n L[M] P0[B] */
    int P = 2 * N + 1 + M + B;
    int in = 2 * N, iL = 2 * N + 1, iB = 2 * N + 1 + M;
    double *A = calloc((size_t)P * P, sizeof(double)), *bv = calloc((size_t)P, sizeof(double));
    double *inv = malloc(sizeof(double) * (size_t)P * P), *mu = malloc(sizeof(double) * (size_t)P);
    double *x = malloc(sizeof(double) * (size_t)P);

    for (int k = 0; k < P; k++) {
        double m, sd;
        if (k < 2 * N) { m = 0; sd = 4; }
        else if (k == in) { m = t->params.default_n; sd = 0.6; }
        else if (k < iB) { m = t->mats[k - iL].prior; sd = t->mats[k - iL].prior_sd; }
        else { m = t->params.default_p0; sd = 15; }
        mu[k] = m;
        A[k * P + k] += 1.0 / (sd * sd);
        bv[k] += m / (sd * sd);
    }
    for (int m = 0; m < M; m++) t->mats[m].uses = 0;
    for (int r = 0; r < R; r++) {
        row_t *rw = &rows[r];
        int idx[2 + 1 + 1 + TRK_MAX_MAT + 1];
        double coef[2 + 1 + 1 + TRK_MAX_MAT + 1];
        int k = 0;
        idx[k] = rw->rx; coef[k++] = 1;
        if (rw->tx_node >= 0) { idx[k] = N + rw->tx_node; coef[k++] = 1; }
        idx[k] = in; coef[k++] = -10 * rw->logd;
        for (int m = 0; m < M; m++) {
            if (rw->cr[m]) { idx[k] = iL + m; coef[k++] = -rw->cr[m]; t->mats[m].uses++; }
        }
        if (rw->beacon >= 0) { idx[k] = iB + rw->beacon; coef[k++] = 1; }
        for (int a = 0; a < k; a++) {
            bv[idx[a]] += rw->w * coef[a] * rw->y;
            for (int c = 0; c < k; c++) A[idx[a] * P + idx[c]] += rw->w * coef[a] * coef[c];
        }
    }
    memcpy(x, bv, sizeof(double) * (size_t)P);
    trk_model_t *mdl = &t->model;
    if (solve_inv(A, x, P, inv)) {
        for (int i = 0; i < N; i++) {
            mdl->grx[i] = x[i];
            mdl->gtx[i] = x[N + i];
            mdl->grx_sd[i] = sqrt(fmax(inv[i * P + i], 0));
            mdl->gtx_sd[i] = sqrt(fmax(inv[(N + i) * P + N + i], 0));
        }
        mdl->n = x[in];
        mdl->n_sd = sqrt(fmax(inv[in * P + in], 0));
        for (int m = 0; m < M; m++) {
            t->mats[m].value = fmax(x[iL + m], 0); /* a wall can't amplify */
            t->mats[m].sd = sqrt(fmax(inv[(iL + m) * P + iL + m], 0));
        }
        double se = 0, sw = 0;
        for (int r = 0; r < R; r++) {
            row_t *rw = &rows[r];
            double pred = mdl->grx[rw->rx] - 10 * mdl->n * rw->logd;
            if (rw->tx_node >= 0) pred += mdl->gtx[rw->tx_node];
            if (rw->beacon >= 0) pred += x[iB + rw->beacon];
            for (int m = 0; m < M; m++) pred -= rw->cr[m] * t->mats[m].value;
            se += (rw->y - pred) * (rw->y - pred);
            sw += 1;
        }
        mdl->rmse = sw > 0 ? sqrt(se / sw) : 0;
        mdl->samples = R;
        mdl->anchors = used_anchors;
        mdl->fit = R ? "fitted" : "prior";
    }
    (void)mu;
    free(A); free(bv); free(inv); free(mu); free(x); free(rows);
    t->need_fit = false;
}

double trk_link_predict(tracker_t *t, int rx, int tx)
{
    uint8_t cr[TRK_MAX_MAT];
    double d = trk_node_distance(t, rx, tx);
    if (d < 0.3) d = 0.3;
    path_crossings(t, t->nodes[tx].pos, t->nodes[rx].pos, cr);
    double v = t->nodes[tx].tx1m + t->model.gtx[tx] + t->model.grx[rx] - 10 * t->model.n * log10(d);
    for (int k = 0; k < t->n_mats; k++) v -= cr[k] * t->mats[k].value;
    return v;
}

/* ------------------------------------------------------------------ */
/* Positioning                                                         */

typedef struct {
    int    node;
    double rssi;
    double var;    /* extra variance (stale reading), dB^2 */
    bool   heard;
} obs_t;

static double log_ncdf(double z)
{
    double p = 0.5 * erfc(-z / sqrt(2.0));
    return p > 1e-13 ? log(p) : -30;
}

/* Log-likelihood per inside cell into ll[]; returns max. */
static double likelihood(const tracker_t *t, const obs_t *o, int n, double mu, double sd0, float *ll)
{
    const trk_grid_t *g = &t->grid;
    int nc = g->nx * g->ny;
    double s2 = t->params.sigma_db * t->params.sigma_db, p2 = sd0 * sd0, best = -DBL_MAX;
    double w[TRK_MAX_NODES], sw = 0;
    for (int i = 0; i < n; i++) {
        w[i] = o[i].heard ? 1.0 / (s2 + o[i].var) : 0;
        sw += w[i];
    }
    for (int c = 0; c < nc; c++) {
        if (!g->inside[c]) continue;
        double sx = 0;
        for (int i = 0; i < n; i++) if (o[i].heard) sx += w[i] * (o[i].rssi - t->pred[o[i].node][c]);
        double p0 = (sx + mu / p2) / (sw + 1 / p2);
        double v = -(p0 - mu) * (p0 - mu) / (2 * p2);
        for (int i = 0; i < n; i++) {
            if (o[i].heard) {
                double e = o[i].rssi - t->pred[o[i].node][c] - p0;
                v -= e * e * w[i] / 2;
            } else {
                double m = p0 + t->pred[o[i].node][c];
                v += log_ncdf((t->params.sensitivity - m) / t->params.sigma_db);
            }
        }
        ll[c] = (float)v;
        if (v > best) best = v;
    }
    return best;
}

static void blur(const trk_grid_t *g, float *p, double sigma_m)
{
    int r = (int)ceil(3 * sigma_m / g->cell);
    if (r < 1) return;
    if (r > 30) r = 30;
    double k[61], ks = 0;
    for (int i = -r; i <= r; i++) {
        k[i + r] = exp(-0.5 * (i * g->cell / sigma_m) * (i * g->cell / sigma_m));
        ks += k[i + r];
    }
    int nx = g->nx, ny = g->ny;
    float *tmp = malloc(sizeof(float) * (size_t)nx * ny);
    for (int y = 0; y < ny; y++)
        for (int x = 0; x < nx; x++) {
            double s = 0;
            for (int i = -r; i <= r; i++) {
                int xx = x + i;
                if (xx >= 0 && xx < nx) s += k[i + r] * p[y * nx + xx];
            }
            tmp[y * nx + x] = (float)(s / ks);
        }
    for (int y = 0; y < ny; y++)
        for (int x = 0; x < nx; x++) {
            double s = 0;
            for (int i = -r; i <= r; i++) {
                int yy = y + i;
                if (yy >= 0 && yy < ny) s += k[i + r] * tmp[yy * nx + x];
            }
            p[y * nx + x] = (float)(s / ks);
        }
    free(tmp);
}

/* Normalize over inside cells, return mean / 1-sigma radius. */
static void moments(const trk_grid_t *g, float *p, double *mx, double *my, double *err)
{
    int nc = g->nx * g->ny;
    double s = 0, sx = 0, sy = 0;
    for (int c = 0; c < nc; c++) {
        if (!g->inside[c]) { p[c] = 0; continue; }
        double x, y;
        cell_center(g, c, &x, &y);
        s += p[c];
        sx += p[c] * x;
        sy += p[c] * y;
    }
    if (s <= 0) { *mx = *my = 0; *err = 99; return; }
    *mx = sx / s;
    *my = sy / s;
    double v = 0;
    for (int c = 0; c < nc; c++) {
        if (!p[c]) continue;
        p[c] = (float)(p[c] / s);
        double x, y;
        cell_center(g, c, &x, &y);
        v += p[c] * ((x - *mx) * (x - *mx) + (y - *my) * (y - *my));
    }
    *err = sqrt(v);
}

static void p0_prior(const tracker_t *t, const trk_device_t *d, double *mu, double *sd)
{
    if (d->node >= 0) {
        *mu = t->nodes[d->node].tx1m + t->model.gtx[d->node];
        *sd = 2;
    } else if (d->p0_known) {
        *mu = d->p0;
        *sd = 4;
    } else {
        *mu = t->params.default_p0;
        *sd = 12;
    }
}

static void update_device(tracker_t *t, trk_device_t *d, double now, float *ll)
{
    obs_t o[TRK_MAX_NODES];
    int n = 0, heard = 0, missing = 0;
    for (int i = 0; i < t->n_nodes; i++) {
        if (!t->tables_ok[i] || i == d->node) continue;
        const trk_link_t *l = &d->links[i];
        double age = now - l->last_seen;
        if (l->used && age <= t->params.link_memory) {
            /* remembered readings still count, with more doubt as they age */
            double extra = age > t->params.link_fresh ? (age - t->params.link_fresh) * t->params.age_db : 0;
            o[n].node = i;
            o[n].rssi = l->ema;
            o[n].var = extra * extra;
            o[n].heard = true;
            n++;
            if (age <= t->params.link_fresh) heard++;
        } else if (t->nodes[i].online && (!l->used || age > t->params.link_missing)) {
            o[n].node = i;
            o[n].var = 0;
            o[n].heard = false;
            n++;
            missing++;
        }
    }
    d->used = heard;
    d->missing = missing;
    if (heard >= 3) d->last_full = now;
    if (!heard) return;

    const trk_grid_t *g = &t->grid;
    int nc = g->nx * g->ny;
    double mu, sd0;
    p0_prior(t, d, &mu, &sd0);
    double best = likelihood(t, o, n, mu, sd0, ll);

    if (!d->post) {
        d->post = malloc(sizeof(float) * (size_t)nc);
        for (int c = 0; c < nc; c++) d->post[c] = g->inside[c] ? 1.0f : 0.0f;
    } else {
        double dt = now - d->post_t;
        if (dt > 30) dt = 30;
        if (dt > 0) blur(g, d->post, t->params.speed * sqrt(dt) + 0.05);
    }
    /* Readings persist between packets: apply only part of the evidence per update,
     * so the same reading isn't counted as new every second. */
    double dt = d->has_pos ? now - d->post_t : 1e9;
    double lam = t->params.evidence_tau > 0 ? dt / (dt + t->params.evidence_tau) : 1;
    if (d->has_pos) {
        /* a little "could be anywhere", at the same rate as the evidence */
        int ins = 0;
        double tot = 0;
        for (int c = 0; c < nc; c++) { ins += g->inside[c]; tot += d->post[c]; }
        float floor_p = (float)(0.01 * lam * tot / (ins ? ins : 1));
        float keep = (float)(1 - 0.01 * lam);
        for (int c = 0; c < nc; c++) if (g->inside[c]) d->post[c] = d->post[c] * keep + floor_p;
    }
    for (int c = 0; c < nc; c++) {
        if (g->inside[c]) d->post[c] *= (float)exp(lam * (ll[c] - best));
    }
    moments(g, d->post, &d->pos[0], &d->pos[1], &d->err); /* also normalises post */
    if (t->params.est_power != 1) {
        /* the mean of a wide posterior drifts towards the room's middle; weight the likeliest cells more */
        float mx = 0;
        double e;
        for (int c = 0; c < nc; c++) if (d->post[c] > mx) mx = d->post[c];
        for (int c = 0; c < nc; c++) ll[c] = mx > 0 ? (float)pow(d->post[c] / mx, t->params.est_power) : 0;
        moments(g, ll, &d->pos[0], &d->pos[1], &e);
    }
    d->post_t = now;
    d->has_pos = true;
}

bool trk_locate(tracker_t *t, const trk_cal_t *cal, double p0, double p0_sd, double out[2], double *err)
{
    if (t->need_grid) build_grid(t);
    obs_t o[TRK_MAX_NODES];
    int n = 0, heard = 0;
    int skip = trk_find_node(t, cal->beacon);
    for (int k = 0; k < cal->n; k++) {
        int i = trk_find_node(t, cal->obs[k].node);
        if (i < 0 || i == skip || !t->tables_ok[i]) continue;
        o[n].node = i;
        o[n].heard = cal->obs[k].windows > 0;
        o[n].rssi = cal->obs[k].mean;
        o[n].var = 0;
        heard += o[n].heard;
        n++;
    }
    if (!heard) return false;
    int nc = t->grid.nx * t->grid.ny;
    float *ll = malloc(sizeof(float) * (size_t)nc);
    if (p0_sd < 0) { p0 = t->params.default_p0; p0_sd = 12; }
    double best = likelihood(t, o, n, p0, p0_sd, ll);
    for (int c = 0; c < nc; c++) ll[c] = t->grid.inside[c] ? (float)exp(ll[c] - best) : 0;
    moments(&t->grid, ll, &out[0], &out[1], err);
    free(ll);
    return true;
}

/* Mean |RSSI difference| over nodes that heard both (99 if none in common). */
static double rssi_distance(const tracker_t *t, const trk_device_t *a, const trk_device_t *b)
{
    double s = 0;
    int n = 0;
    for (int k = 0; k < t->n_nodes; k++) {
        if (a->links[k].used && b->links[k].used) {
            s += fabs(a->links[k].ema - b->links[k].ema);
            n++;
        }
    }
    return n ? s / n : 99;
}

/*
 * Random addresses rotate (phones every ~15 min, Find My devices too). When a
 * new address shows up with the same fingerprint as one that just went quiet,
 * and a similar signal pattern at the nodes, it's the same device: it takes
 * over the identity and the position history.
 */
static void link_identities(tracker_t *t, double now)
{
    for (int i = 0; i < t->n_devs; i++) {
        trk_device_t *d = &t->devs[i];
        if (d->identity) continue;
        if (now - d->first_seen < 3) continue; /* let the advertisement be parsed */
        if (d->node < 0 && d->addr_type == 1 && d->fp) {
            trk_device_t *best = NULL;
            double best_score = 1e9;
            for (int j = 0; j < t->n_devs; j++) {
                trk_device_t *o = &t->devs[j];
                if (o == d || !o->identity || o->merged || o->fp != d->fp || o->addr_type != 1) continue;
                double gap = d->first_seen - o->last_seen;
                if (gap < -3 || gap > 240) continue;       /* old one stopped around when new one started */
                if (now - o->last_seen < 3) continue;        /* and is really gone */
                double sim = rssi_distance(t, o, d);
                if (sim > 10) continue;
                double score = sim + fabs(gap) / 30;
                if (score < best_score) {
                    best_score = score;
                    best = o;
                }
            }
            if (best) {
                d->identity = best->identity;
                d->aliases = best->aliases + 1;
                if (!d->post && best->post) {
                    d->post = best->post;
                    best->post = NULL;
                    d->post_t = best->post_t;
                    d->has_pos = best->has_pos;
                    memcpy(d->pos, best->pos, sizeof(d->pos));
                    d->err = best->err;
                }
                best->merged = true;
                best->has_pos = false;
                continue;
            }
        }
        d->identity = ++t->next_identity;
    }
}

void trk_update(tracker_t *t, double now)
{
    /* forget stale devices (keep node beacons) */
    int j = 0;
    for (int i = 0; i < t->n_devs; i++) {
        if (now - t->devs[i].last_seen <= t->params.device_timeout || t->devs[i].node >= 0) {
            if (i != j) t->devs[j] = t->devs[i];
            j++;
        } else {
            free(t->devs[i].post);
        }
    }
    t->n_devs = j;

    for (int i = 0; i < t->n_nodes; i++) {
        trk_node_t *n = &t->nodes[i];
        if (n->online && now - n->last_report > 30 && now - n->last_status > 90) n->online = false;
    }

    if (t->need_grid) build_grid(t);
    bool tables_changed = false;
    for (int i = 0; i < t->n_nodes; i++) {
        if (!t->tables_ok[i] || memcmp(t->table_pos[i], t->nodes[i].pos, sizeof(t->table_pos[i])) != 0) {
            build_node_table(t, i);
            tables_changed = true;
        }
    }
    static double last_fit;
    if (t->need_fit || tables_changed || now - last_fit > 10) {
        fit_model(t);
        last_fit = now;
        for (int i = 0; i < t->n_nodes; i++) if (t->tables_ok[i]) build_pred(t, i);
    }

    link_identities(t, now);
    int nc = t->grid.nx * t->grid.ny;
    float *ll = malloc(sizeof(float) * (size_t)(nc ? nc : 1));
    for (int i = 0; i < t->n_devs; i++) {
        if (!t->devs[i].merged) update_device(t, &t->devs[i], now, ll);
    }
    free(ll);
}

/* ------------------------------------------------------------------ */
/* Snapshot                                                            */

static cJSON *num_round(double v, double scale)
{
    return cJSON_CreateNumber(round(v * scale) / scale);
}

cJSON *trk_state_json(const tracker_t *t, double now)
{
    cJSON *o = cJSON_CreateObject();
    cJSON *m = cJSON_AddObjectToObject(o, "model");
    cJSON_AddItemToObject(m, "n", num_round(t->model.n, 100));
    cJSON_AddNumberToObject(m, "samples", t->model.samples);
    cJSON_AddItemToObject(m, "rmse", num_round(t->model.rmse, 100));
    cJSON_AddStringToObject(m, "fit", t->model.fit);
    cJSON *mats = cJSON_AddArrayToObject(m, "losses");
    for (int i = 0; i < t->n_mats; i++) {
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "name", t->mats[i].name);
        cJSON_AddBoolToObject(e, "object", t->mats[i].object);
        cJSON_AddItemToObject(e, "db", num_round(t->mats[i].value, 10));
        cJSON_AddItemToObject(e, "sd", num_round(t->mats[i].sd, 10));
        cJSON_AddNumberToObject(e, "uses", t->mats[i].uses);
        cJSON_AddItemToArray(mats, e);
    }

    cJSON *nodes = cJSON_AddArrayToObject(o, "nodes");
    for (int i = 0; i < t->n_nodes; i++) {
        const trk_node_t *n = &t->nodes[i];
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "id", n->id);
        cJSON_AddStringToObject(e, "name", n->name);
        cJSON *p = cJSON_AddArrayToObject(e, "pos");
        for (int k = 0; k < 3; k++) cJSON_AddItemToArray(p, num_round(n->pos[k], 1000));
        cJSON_AddBoolToObject(e, "online", n->online);
        cJSON_AddNumberToObject(e, "tx1m", n->tx1m);
        cJSON_AddItemToObject(e, "grx", num_round(t->model.grx[i], 10));
        cJSON_AddItemToObject(e, "gtx", num_round(t->model.gtx[i], 10));
        cJSON_AddItemToArray(nodes, e);
    }

    cJSON *devs = cJSON_AddArrayToObject(o, "devices");
    for (int i = 0; i < t->n_devs; i++) {
        const trk_device_t *d = &t->devs[i];
        if (now - d->last_seen > t->params.device_timeout || d->merged) continue;
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "a", d->addr);
        cJSON_AddNumberToObject(e, "id", d->identity);
        if (d->model[0]) cJSON_AddStringToObject(e, "model", d->model);
        if (d->batt_pct >= 0) cJSON_AddNumberToObject(e, "battery", d->batt_pct);
        else if (d->batt_level >= 0) cJSON_AddStringToObject(e, "battery", apple_batt_level_name(d->batt_level));
        if (d->activity) cJSON_AddStringToObject(e, "activity", d->activity);
        if (d->has_env) {
            cJSON_AddNumberToObject(e, "temp", d->temp_c);
            if (d->humidity >= 0) cJSON_AddNumberToObject(e, "rh", d->humidity);
        }
        if (d->name[0]) cJSON_AddStringToObject(e, "name", d->name);
        if (d->company >= 0) cJSON_AddNumberToObject(e, "company", d->company);
        cJSON_AddStringToObject(e, "kind", d->kind == TRK_KIND_NODE ? "node" : d->kind == TRK_KIND_IBEACON ? "ibeacon" : "other");
        if (d->has_pos) {
            cJSON *p = cJSON_AddArrayToObject(e, "pos");
            cJSON_AddItemToArray(p, num_round(d->pos[0], 100));
            cJSON_AddItemToArray(p, num_round(d->pos[1], 100));
            cJSON_AddItemToObject(e, "err", num_round(d->err, 100));
        }
        cJSON_AddNumberToObject(e, "nodes", d->used);
        cJSON *rs = cJSON_AddObjectToObject(e, "rssi");
        for (int k = 0; k < t->n_nodes; k++) {
            const trk_link_t *l = &d->links[k];
            if (l->used && now - l->last_seen <= t->params.link_fresh) {
                cJSON_AddItemToObject(rs, t->nodes[k].id, num_round(l->ema, 10));
            }
        }
        cJSON_AddItemToObject(e, "age", num_round(now - d->last_seen, 10));
        cJSON_AddItemToArray(devs, e);
    }
    return o;
}
