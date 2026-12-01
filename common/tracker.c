#include "tracker.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Setup                                                               */

void trk_init(tracker_t *t)
{
    memset(t, 0, sizeof(*t));
    t->params.default_p0 = -59;
    t->params.default_n = 2.0;
    t->params.device_z = 1.0;
    t->params.ema_alpha = 0.3;
    t->params.pos_alpha = 0.35;
    t->params.link_timeout = 10;
    t->params.device_timeout = 60;
    t->params.min_windows = 5;
    t->model.n = t->params.default_n;
    t->model.fit = "default";
}

void trk_free(tracker_t *t)
{
    free(t->devs);
    t->devs = NULL;
    t->n_devs = t->cap_devs = 0;
}

int trk_find_node(const tracker_t *t, const char *id)
{
    for (int i = 0; i < t->n_nodes; i++) {
        if (strcmp(t->nodes[i].id, id) == 0) {
            return i;
        }
    }
    return -1;
}

static int get_node(tracker_t *t, const char *id)
{
    int i = trk_find_node(t, id);
    if (i >= 0 || t->n_nodes >= TRK_MAX_NODES || strlen(id) != 12) {
        return i;
    }
    trk_node_t *n = &t->nodes[t->n_nodes];
    memset(n, 0, sizeof(*n));
    snprintf(n->id, sizeof(n->id), "%s", id);
    n->tx1m = (int)t->params.default_p0;
    /* a device with this address is this node's beacon */
    for (int d = 0; d < t->n_devs; d++) {
        if (strcmp(t->devs[d].addr, id) == 0) {
            t->devs[d].node = t->n_nodes;
        }
    }
    return t->n_nodes++;
}

const trk_device_t *trk_find_device(const tracker_t *t, const char *addr)
{
    for (int i = 0; i < t->n_devs; i++) {
        if (strcmp(t->devs[i].addr, addr) == 0) {
            return &t->devs[i];
        }
    }
    return NULL;
}

static trk_device_t *get_device(tracker_t *t, const char *addr)
{
    trk_device_t *d = (trk_device_t *)trk_find_device(t, addr);
    if (d) {
        return d;
    }
    if (t->n_devs == t->cap_devs) {
        t->cap_devs = t->cap_devs ? t->cap_devs * 2 : 64;
        t->devs = realloc(t->devs, sizeof(*t->devs) * t->cap_devs);
    }
    d = &t->devs[t->n_devs++];
    memset(d, 0, sizeof(*d));
    snprintf(d->addr, sizeof(d->addr), "%s", addr);
    d->company = -1;
    d->p0 = (int)t->params.default_p0;
    d->node = trk_find_node(t, addr);
    if (d->node >= 0) {
        d->kind = TRK_KIND_NODE;
    }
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

static void parse_adv(tracker_t *t, trk_device_t *d, const char *hex)
{
    uint8_t adv[64];
    size_t n = 0;
    for (const char *p = hex; p[0] && p[1] && n < sizeof(adv); p += 2) {
        int hi = hexval(p[0]), lo = hexval(p[1]);
        if (hi < 0 || lo < 0) return;
        adv[n++] = (uint8_t)(hi << 4 | lo);
    }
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
            d->company = v[0] | v[1] << 8;
            if (d->company == 0x004c && vl >= 25 && v[2] == 0x02 && v[3] == 0x15) {
                d->kind = TRK_KIND_IBEACON;
                d->p0 = (int8_t)v[24];
                d->p0_known = true;
            } else if (d->company == 0xffff && vl >= 8 && v[2] == 'B' && v[3] == 'T') {
                d->kind = TRK_KIND_NODE;
                d->p0 = (int8_t)v[6];
                d->p0_known = true;
            }
        } else if (type == 0x0a && vl >= 1 && !d->p0_known) {
            /* advertised TX power; typical loss to 1 m is ~41 dB */
            d->p0 = (int8_t)v[0] - 41;
            d->p0_known = true;
        }
        i += 1 + len;
    }
    (void)t;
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
    if (cJSON_IsString(v = cJSON_GetObjectItemCaseSensitive(o, "name"))) {
        snprintf(n->name, sizeof(n->name), "%s", v->valuestring);
    }
    if (cJSON_IsString(v = cJSON_GetObjectItemCaseSensitive(o, "fw"))) {
        snprintf(n->fw, sizeof(n->fw), "%s", v->valuestring);
    }
    if (cJSON_IsString(v = cJSON_GetObjectItemCaseSensitive(o, "slot"))) {
        snprintf(n->slot, sizeof(n->slot), "%s", v->valuestring);
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(o, "ota"))) {
        n->ota = cJSON_IsTrue(v);
    }
    if (cJSON_IsArray(v = cJSON_GetObjectItemCaseSensitive(o, "pos")) && cJSON_GetArraySize(v) == 3) {
        for (int k = 0; k < 3; k++) {
            const cJSON *e = cJSON_GetArrayItem(v, k);
            if (cJSON_IsNumber(e)) n->pos[k] = e->valuedouble;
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
        const cJSON *at = cJSON_GetObjectItemCaseSensitive(e, "at");
        if (cJSON_IsNumber(at)) d->addr_type = at->valueint;
        const cJSON *adv = cJSON_GetObjectItemCaseSensitive(e, "adv");
        if (cJSON_IsString(adv)) parse_adv(t, d, adv->valuestring);

        trk_link_t *l = &d->links[ni];
        double rssi = r->valuedouble;
        if (!l->used || now - l->last_seen > t->params.link_timeout) {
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

    char *json = malloc(len + 1);
    memcpy(json, payload, len);
    json[len] = '\0';
    bool ok = true;
    if (strcmp(kind, "status") == 0) {
        if (len) trk_on_status(t, id, json, now);
    } else if (strcmp(kind, "report") == 0) {
        trk_on_report(t, id, json, now);
    } else {
        ok = false;
    }
    free(json);
    return ok;
}

void trk_reset_stats(tracker_t *t)
{
    for (int i = 0; i < t->n_devs; i++) {
        for (int k = 0; k < TRK_MAX_NODES; k++) {
            trk_link_t *l = &t->devs[i].links[k];
            l->windows = 0;
            l->adv_count = 0;
            l->mean = l->m2 = 0;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Model                                                               */

double trk_node_distance(const tracker_t *t, int a, int b)
{
    const double *p = t->nodes[a].pos, *q = t->nodes[b].pos;
    double dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
    return sqrt(dx * dx + dy * dy + dz * dz);
}

double trk_predict(const tracker_t *t, double p0, double d)
{
    if (d < 0.05) d = 0.05;
    return p0 + t->model.b - 10.0 * t->model.n * log10(d);
}

static void fit_model(tracker_t *t)
{
    /* Samples: node-to-node links with known distance. */
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    int k = 0;
    double xs[TRK_MAX_NODES * TRK_MAX_NODES], ys[TRK_MAX_NODES * TRK_MAX_NODES];
    for (int i = 0; i < t->n_devs; i++) {
        const trk_device_t *d = &t->devs[i];
        if (d->node < 0) continue;
        int tx = d->node;
        for (int rx = 0; rx < t->n_nodes; rx++) {
            const trk_link_t *l = &d->links[rx];
            if (rx == tx || !l->used || (int)l->windows < t->params.min_windows) continue;
            double dist = trk_node_distance(t, rx, tx);
            if (dist < 0.3) continue; /* positions unset or co-located */
            double x = log10(dist);
            double y = l->mean - t->nodes[tx].tx1m;
            xs[k] = x;
            ys[k] = y;
            sx += x; sy += y; sxx += x * x; sxy += x * y;
            k++;
        }
    }
    trk_model_t *m = &t->model;
    m->samples = k;
    if (k == 0) {
        m->n = t->params.default_n;
        m->b = 0;
        m->fit = "default";
        m->rmse = 0;
        return;
    }
    double var_x = sxx / k - (sx / k) * (sx / k);
    if (k >= 3 && var_x > 0.005) {
        /* y = b + slope * x */
        double slope = (k * sxy - sx * sy) / (k * sxx - sx * sx);
        double b = (sy - slope * sx) / k;
        double n = -slope / 10.0;
        if (n < 1.2) n = 1.2;
        if (n > 5.0) n = 5.0;
        m->n = n;
        m->b = (sy + 10.0 * n * sx) / k; /* refit offset with the clamped n */
        (void)b;
        m->fit = "full";
    } else {
        /* All links at about the same distance: only the offset is observable. */
        m->n = t->params.default_n;
        m->b = (sy + 10.0 * m->n * sx) / k;
        m->fit = "offset";
    }
    double se = 0;
    for (int i = 0; i < k; i++) {
        double r = ys[i] - (m->b - 10.0 * m->n * xs[i]);
        se += r * r;
    }
    m->rmse = sqrt(se / k);
}

/* ------------------------------------------------------------------ */
/* Positioning                                                         */

static double rssi_to_dist(const tracker_t *t, double p0, double rssi)
{
    double d = pow(10.0, (p0 + t->model.b - rssi) / (10.0 * t->model.n));
    if (d < 0.1) d = 0.1;
    if (d > 50) d = 50;
    return d;
}

static void solve(tracker_t *t, trk_device_t *d, double now)
{
    double px[TRK_MAX_NODES], py[TRK_MAX_NODES], r[TRK_MAX_NODES], w[TRK_MAX_NODES];
    int k = 0;
    double p0 = d->node >= 0 ? t->nodes[d->node].tx1m : d->p0;
    for (int i = 0; i < t->n_nodes; i++) {
        const trk_link_t *l = &d->links[i];
        if (!l->used || now - l->last_seen > t->params.link_timeout || i == d->node) continue;
        const trk_node_t *n = &t->nodes[i];
        double dist = rssi_to_dist(t, p0, l->ema);
        double dz = n->pos[2] - (d->node >= 0 ? t->nodes[d->node].pos[2] : t->params.device_z);
        double h2 = dist * dist - dz * dz;
        px[k] = n->pos[0];
        py[k] = n->pos[1];
        r[k] = h2 > 0.01 ? sqrt(h2) : 0.1;
        double ww = r[k] < 0.5 ? 0.5 : r[k];
        w[k] = 1.0 / (ww * ww);
        k++;
    }
    d->used = k;
    if (k == 0) {
        d->has_pos = false;
        return;
    }

    double x, y, err;
    if (k == 1) {
        x = px[0];
        y = py[0];
        err = r[0];
    } else if (k == 2) {
        double f = r[0] / (r[0] + r[1]);
        x = px[0] + f * (px[1] - px[0]);
        y = py[0] + f * (py[1] - py[0]);
        double base = hypot(px[1] - px[0], py[1] - py[0]);
        err = fabs(r[0] + r[1] - base) / 2 + 0.5;
    } else {
        /* Weighted Gauss-Newton on sum w_i (|p - n_i| - r_i)^2 from the weighted centroid. */
        double sw = 0;
        x = y = 0;
        for (int i = 0; i < k; i++) {
            x += w[i] * px[i];
            y += w[i] * py[i];
            sw += w[i];
        }
        x /= sw;
        y /= sw;
        for (int it = 0; it < 20; it++) {
            double a11 = 0, a12 = 0, a22 = 0, g1 = 0, g2 = 0;
            for (int i = 0; i < k; i++) {
                double dx = x - px[i], dy = y - py[i];
                double dist = sqrt(dx * dx + dy * dy);
                if (dist < 1e-6) dist = 1e-6;
                double jx = dx / dist, jy = dy / dist, res = dist - r[i];
                a11 += w[i] * jx * jx;
                a12 += w[i] * jx * jy;
                a22 += w[i] * jy * jy;
                g1 += w[i] * jx * res;
                g2 += w[i] * jy * res;
            }
            double det = a11 * a22 - a12 * a12;
            if (fabs(det) < 1e-12) break;
            double sx = (a22 * g1 - a12 * g2) / det;
            double sy = (a11 * g2 - a12 * g1) / det;
            x -= sx;
            y -= sy;
            if (sx * sx + sy * sy < 1e-6) break;
        }
        double se = 0;
        for (int i = 0; i < k; i++) {
            double res = hypot(x - px[i], y - py[i]) - r[i];
            se += w[i] * res * res;
        }
        err = sqrt(se / sw);
    }

    if (d->has_pos) {
        d->pos[0] += t->params.pos_alpha * (x - d->pos[0]);
        d->pos[1] += t->params.pos_alpha * (y - d->pos[1]);
        d->err += t->params.pos_alpha * (err - d->err);
    } else {
        d->pos[0] = x;
        d->pos[1] = y;
        d->err = err;
        d->has_pos = true;
    }
}

void trk_update(tracker_t *t, double now)
{
    /* forget stale devices */
    int j = 0;
    for (int i = 0; i < t->n_devs; i++) {
        if (now - t->devs[i].last_seen <= t->params.device_timeout || t->devs[i].node >= 0) {
            if (i != j) t->devs[j] = t->devs[i];
            j++;
        }
    }
    t->n_devs = j;

    for (int i = 0; i < t->n_nodes; i++) {
        trk_node_t *n = &t->nodes[i];
        if (n->online && now - n->last_report > 30 && now - n->last_status > 90) {
            n->online = false;
        }
    }

    fit_model(t);
    for (int i = 0; i < t->n_devs; i++) {
        solve(t, &t->devs[i], now);
    }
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
    cJSON_AddItemToObject(m, "b", num_round(t->model.b, 100));
    cJSON_AddNumberToObject(m, "samples", t->model.samples);
    cJSON_AddItemToObject(m, "rmse", num_round(t->model.rmse, 100));
    cJSON_AddStringToObject(m, "fit", t->model.fit);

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
        cJSON_AddItemToArray(nodes, e);
    }

    cJSON *links = cJSON_AddArrayToObject(o, "links");
    cJSON *devs = cJSON_AddArrayToObject(o, "devices");
    for (int i = 0; i < t->n_devs; i++) {
        const trk_device_t *d = &t->devs[i];
        if (now - d->last_seen > t->params.device_timeout) continue;

        if (d->node >= 0) {
            for (int rx = 0; rx < t->n_nodes; rx++) {
                const trk_link_t *l = &d->links[rx];
                if (!l->used || rx == d->node) continue;
                cJSON *e = cJSON_CreateObject();
                cJSON_AddStringToObject(e, "rx", t->nodes[rx].id);
                cJSON_AddStringToObject(e, "tx", t->nodes[d->node].id);
                cJSON_AddItemToObject(e, "rssi", num_round(l->ema, 10));
                cJSON_AddItemToObject(e, "mean", num_round(l->mean, 10));
                cJSON_AddItemToObject(e, "std", num_round(l->windows > 1 ? sqrt(l->m2 / (l->windows - 1)) : 0, 10));
                cJSON_AddNumberToObject(e, "windows", l->windows);
                double dist = trk_node_distance(t, rx, d->node);
                cJSON_AddItemToObject(e, "d", num_round(dist, 1000));
                cJSON_AddItemToObject(e, "pred", num_round(trk_predict(t, t->nodes[d->node].tx1m, dist), 10));
                cJSON_AddItemToArray(links, e);
            }
        }

        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "a", d->addr);
        if (d->name[0]) cJSON_AddStringToObject(e, "name", d->name);
        if (d->company >= 0) cJSON_AddNumberToObject(e, "company", d->company);
        cJSON_AddStringToObject(e, "kind", d->kind == TRK_KIND_NODE ? "node" : d->kind == TRK_KIND_IBEACON ? "ibeacon" : "other");
        if (d->has_pos) {
            cJSON *p = cJSON_AddArrayToObject(e, "pos");
            cJSON_AddItemToArray(p, num_round(d->pos[0], 100));
            cJSON_AddItemToArray(p, num_round(d->pos[1], 100));
            cJSON_AddItemToObject(e, "err", num_round(d->err, 100));
        }
        cJSON *rs = cJSON_AddObjectToObject(e, "rssi");
        for (int k = 0; k < t->n_nodes; k++) {
            const trk_link_t *l = &d->links[k];
            if (l->used && now - l->last_seen <= t->params.link_timeout) {
                cJSON_AddItemToObject(rs, t->nodes[k].id, num_round(l->ema, 10));
            }
        }
        cJSON_AddItemToObject(e, "age", num_round(now - d->last_seen, 10));
        cJSON_AddItemToArray(devs, e);
    }
    return o;
}
