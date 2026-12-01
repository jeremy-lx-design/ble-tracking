/*
 * bletrack-hub: subscribes to node reports, runs the tracking engine and
 * publishes positions / model / link stats to <prefix>/<system>/hub/state.
 * Optionally records every node message to a JSONL file.
 */
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "cJSON.h"
#include "jcl_floorplan.h"
#include "jcl_mqtt.h"
#include "jcl_rftrack.h"

static volatile sig_atomic_t s_stop;

static void                  on_signal(int sig) {
    (void)sig;
    s_stop = 1;
}

static double mono_s(void) {
#ifdef _WIN32
    return (double)GetTickCount64() / 1000.0;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
#endif
}

static long long epoch_ms(void) {
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    unsigned long long t = ((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (long long)(t / 10000ULL - 11644473600000ULL);
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

static void sleep_ms(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000);
#endif
}

typedef struct {
    char   addr[TRK_ADDR_LEN];
    double pos[3];
} known_t;

typedef struct {
    const char *broker, *user, *pass, *prefix, *system, *record, *floorplan, *sensors, *replay, *calib;
    double      duration, from_s; /* from_s: local seconds of day to start the replay at, <0 = start */
    known_t     anchors[TRK_MAX_ANCHORS], evals[TRK_MAX_ANCHORS];
    int         n_anchors, n_evals;
    int         interval_ms;
    tracker_t   trk;
    FILE       *rec, *sens;
    long        messages;
} hub_t;

static void usage(void) {
    fprintf(stderr, "usage: bletrack-hub --broker mqtt://host[:port] --system <id> [options]\n"
                    "  --user U --pass P        broker credentials\n"
                    "  --prefix P               topic prefix (default bletrack)\n"
                    "  --interval MS            state publish period (default 1000)\n"
                    "  --record FILE            append every node message to FILE (JSONL)\n"
                    "  --sensors FILE           append sensor readings (temperature, ...) to FILE every minute (CSV)\n"
                    "  --floorplan FILE         floorplan.json or .scene.json (walls / objects in the model)\n"
                    "  --default-p0 DBM         RSSI at 1 m for unknown devices (default -59)\n"
                    "  --device-z M             assumed device height (default 1.0)\n"
                    "  --anchor ADDR,X,Y,Z      fixed device at a known position, used in the model fit (repeat)\n"
                    "offline evaluation:\n"
                    "  --replay FILE            run a --record file through the tracker instead of MQTT\n"
                    "  --eval ADDR,X,Y,Z        report position error for this device (repeat)\n"
                    "  --duration S             replay only the first S seconds\n"
                    "  --from HH:MM             start the replay at this local time\n"
                    "  --calibration FILE       app calibration.json: used in the fit, and tested leave-one-out\n");
}

static bool parse_known(const char *v, known_t *k) {
    char a[16];
    if (sscanf(v, "%12[0-9a-fA-F],%lf,%lf,%lf", a, &k->pos[0], &k->pos[1], &k->pos[2]) != 4) return false;
    for (char *p = a; *p; p++) *p = (char)((*p >= 'A' && *p <= 'F') ? *p + 32 : *p);
    snprintf(k->addr, sizeof(k->addr), "%s", a);
    return strlen(k->addr) == 12;
}

static trk_cal_t s_cal[TRK_MAX_CAL];
static int       s_n_cal;

static bool      load_calibration(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    static char buf[1 << 20];
    size_t      n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n]   = 0;
    cJSON *a = cJSON_Parse(buf), *c;
    cJSON_ArrayForEach(c, a) {
        if (s_n_cal >= TRK_MAX_CAL) break;
        trk_cal_t *k = &s_cal[s_n_cal];
        memset(k, 0, sizeof(*k));
        const cJSON *b   = cJSON_GetObjectItemCaseSensitive(c, "beacon"),
                    *pt  = cJSON_GetObjectItemCaseSensitive(c, "point");
        const cJSON *pos = cJSON_GetObjectItemCaseSensitive(c, "pos"), *o;
        if (!cJSON_IsString(b) || cJSON_GetArraySize(pos) != 3) continue;
        snprintf(k->beacon, sizeof(k->beacon), "%s", b->valuestring);
        if (cJSON_IsString(pt)) snprintf(k->point, sizeof(k->point), "%s", pt->valuestring);
        for (int i = 0; i < 3; i++) k->pos[i] = cJSON_GetArrayItem(pos, i)->valuedouble;
        cJSON_ArrayForEach(o, cJSON_GetObjectItemCaseSensitive(c, "obs")) {
            if (k->n >= TRK_MAX_NODES) break;
            const cJSON *nd = cJSON_GetObjectItemCaseSensitive(o, "node");
            if (!cJSON_IsString(nd)) continue;
            snprintf(k->obs[k->n].node, sizeof(k->obs[k->n].node), "%s", nd->valuestring);
            k->obs[k->n].mean    = cJSON_GetObjectItemCaseSensitive(o, "mean")->valuedouble;
            k->obs[k->n].sd      = cJSON_GetObjectItemCaseSensitive(o, "sd")->valuedouble;
            k->obs[k->n].windows = cJSON_GetObjectItemCaseSensitive(o, "windows")->valueint;
            k->n++;
        }
        s_n_cal++;
    }
    cJSON_Delete(a);
    return true;
}

/* Locate every capture with a model fitted without it (or with no captures at all). */
static void calibration_test(hub_t *h, double now) {
    static trk_cal_t others[TRK_MAX_CAL];
    double           sum_none = 0, sum_loo = 0;
    for (int pass = 0; pass < 2; pass++) {
        printf("%s\n", pass == 0 ? "locating captures, model WITHOUT any calibration:"
                                 : "locating captures, model fitted on the OTHER captures (leave-one-out):");
        for (int i = 0; i < s_n_cal; i++) {
            int n = 0;
            if (pass == 1) {
                for (int k = 0; k < s_n_cal; k++)
                    if (k != i) others[n++] = s_cal[k];
            }
            trk_set_calibration(&h->trk, others, n);
            trk_update(&h->trk, now);
            double xy[2], err;
            if (!trk_locate(&h->trk, &s_cal[i], 0, -1, xy, &err)) {
                printf("  %-32s no fix\n", s_cal[i].point);
                continue;
            }
            double e = hypot(xy[0] - s_cal[i].pos[0], xy[1] - s_cal[i].pos[1]);
            if (pass == 0) sum_none += e;
            else sum_loo += e;
            printf("  %-32s error %.2f m (located %.2f, %.2f)  model n=%.2f rms %.1f dB\n", s_cal[i].point, e, xy[0],
                   xy[1], h->trk.model.n, h->trk.model.rmse);
        }
    }
    printf("mean error: no calibration %.2f m, leave-one-out %.2f m\n", sum_none / s_n_cal, sum_loo / s_n_cal);
    trk_set_calibration(&h->trk, s_cal, s_n_cal);
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

/* Feed a recorded JSONL file through the tracker and report errors for --eval devices. */
static int replay(hub_t *h) {
    FILE *f = fopen(h->replay, "rb");
    if (!f) {
        fprintf(stderr, "can't open %s\n", h->replay);
        return 1;
    }
    static char   line[1 << 20];
    static double errs[TRK_MAX_ANCHORS][40000], steps[TRK_MAX_ANCHORS][40000];
    int           n_err[TRK_MAX_ANCHORS] = {0}, n_step[TRK_MAX_ANCHORS] = {0};
    double        last_xy[TRK_MAX_ANCHORS][2];
    bool          have_last[TRK_MAX_ANCHORS] = {0};
    double        t0 = -1, next_update = 0;
    long          lines = 0;
    while (fgets(line, sizeof(line), f)) {
        cJSON *o = cJSON_Parse(line);
        if (!o) continue;
        const cJSON *jt = cJSON_GetObjectItemCaseSensitive(o, "t");
        const cJSON *tp = cJSON_GetObjectItemCaseSensitive(o, "topic");
        const cJSON *pl = cJSON_GetObjectItemCaseSensitive(o, "payload");
        if (cJSON_IsNumber(jt) && cJSON_IsString(tp) && pl) {
            double t = jt->valuedouble / 1000.0;
            if (h->from_s >= 0) {
                time_t     tt = (time_t)t;
                struct tm *lt = localtime(&tt);
                if (lt->tm_hour * 3600 + lt->tm_min * 60 + lt->tm_sec < h->from_s) {
                    cJSON_Delete(o);
                    continue;
                }
            }
            if (t0 < 0) t0 = next_update = t;
            if (h->duration > 0 && t - t0 > h->duration) {
                cJSON_Delete(o);
                break;
            }
            while (t >= next_update) {
                trk_update(&h->trk, next_update);
                if (next_update - t0 > 300) { /* let the fit settle */
                    for (int e = 0; e < h->n_evals; e++) {
                        const trk_device_t *d = trk_find_device(&h->trk, h->evals[e].addr);
                        if (d && d->has_pos && n_err[e] < 40000) {
                            errs[e][n_err[e]++] = hypot(d->pos[0] - h->evals[e].pos[0], d->pos[1] - h->evals[e].pos[1]);
                            if (have_last[e])
                                steps[e][n_step[e]++] = hypot(d->pos[0] - last_xy[e][0], d->pos[1] - last_xy[e][1]);
                            last_xy[e][0] = d->pos[0];
                            last_xy[e][1] = d->pos[1];
                            have_last[e]  = true;
                        }
                    }
                }
                next_update += 1.0;
            }
            char *txt = cJSON_PrintUnformatted(pl);
            if (txt) {
                trk_on_message(&h->trk, h->prefix, "+", tp->valuestring, (const uint8_t *)txt, strlen(txt), t);
                cJSON_free(txt);
            }
            lines++;
        }
        cJSON_Delete(o);
    }
    fclose(f);
    const trk_model_t *m = &h->trk.model;
    printf("replayed %ld messages, %.0f s\n", lines, next_update - t0);
    if (s_n_cal) calibration_test(h, next_update);
    printf("model: %s, %d samples, %d anchors, n=%.2f, rms %.2f dB\n", m->fit, m->samples, m->anchors, m->n, m->rmse);
    for (int k = 0; k < h->trk.n_mats; k++) {
        if (h->trk.mats[k].uses)
            printf("  %-14s %5.1f dB (+/-%.1f, %d uses)\n", h->trk.mats[k].name, h->trk.mats[k].value,
                   h->trk.mats[k].sd, h->trk.mats[k].uses);
    }
    for (int e = 0; e < h->n_evals; e++) {
        int n = n_err[e];
        if (!n) {
            printf("eval %s: no position\n", h->evals[e].addr);
            continue;
        }
        qsort(errs[e], (size_t)n, sizeof(double), cmp_double);
        double s = 0;
        for (int i = 0; i < n; i++) s += errs[e][i];
        int ns = n_step[e];
        qsort(steps[e], (size_t)ns, sizeof(double), cmp_double);
        double ss = 0;
        for (int i = 0; i < ns; i++) ss += steps[e][i];
        printf("eval %s: error median %.2f m, mean %.2f m, p90 %.2f m | movement per s: mean %.3f m, p99 %.2f m (%d "
               "samples)\n",
               h->evals[e].addr, errs[e][n / 2], s / n, errs[e][n * 9 / 10], ns ? ss / ns : 0,
               ns ? steps[e][ns * 99 / 100] : 0, n);
    }
    return 0;
}

static void on_msg(void *user, const char *topic, const uint8_t *payload, size_t len) {
    hub_t *h = user;
    h->messages++;
    trk_on_message(&h->trk, h->prefix, h->system, topic, payload, len, mono_s());
    if (h->rec) {
        fprintf(h->rec, "{\"t\":%lld,\"topic\":\"%s\",\"payload\":", epoch_ms(), topic);
        if (len) {
            fwrite(payload, 1, len, h->rec);
        } else {
            fputs("null", h->rec);
        }
        fputs("}\n", h->rec);
        fflush(h->rec);
    }
}

int main(int argc, char **argv) {
    static hub_t h;
    h.prefix      = "bletrack";
    h.interval_ms = 1000;
    h.from_s      = -1;
    trk_init(&h.trk);

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
#define ARG(name) (strcmp(a, name) == 0 && v && (i++, 1))
        if (ARG("--broker")) h.broker = v;
        else if (ARG("--user")) h.user = v;
        else if (ARG("--pass")) h.pass = v;
        else if (ARG("--prefix")) h.prefix = v;
        else if (ARG("--system")) h.system = v;
        else if (ARG("--record")) h.record = v;
        else if (ARG("--sensors")) h.sensors = v;
        else if (ARG("--replay")) h.replay = v;
        else if (ARG("--duration")) h.duration = atof(v);
        else if (ARG("--calibration")) h.calib = v;
        else if (ARG("--from")) {
            int hh, mm;
            if (sscanf(v, "%d:%d", &hh, &mm) != 2) {
                usage();
                return 2;
            }
            h.from_s = hh * 3600 + mm * 60;
        } else if (ARG("--anchor") || ARG("--eval")) {
            bool     anchor = strcmp(a, "--anchor") == 0;
            known_t *k      = anchor ? &h.anchors[h.n_anchors] : &h.evals[h.n_evals];
            if ((anchor ? h.n_anchors : h.n_evals) >= TRK_MAX_ANCHORS || !parse_known(v, k)) {
                usage();
                return 2;
            }
            if (anchor) h.n_anchors++;
            else h.n_evals++;
        } else if (ARG("--floorplan")) h.floorplan = v;
        else if (ARG("--interval")) h.interval_ms = atoi(v);
        else if (ARG("--default-p0")) h.trk.params.default_p0 = atof(v);
        else if (ARG("--device-z")) h.trk.params.device_z = atof(v);
        else if (ARG("--set")) { /* --set name=value: tracker parameter (replay experiments) */ char k[32];
            double                                                                                   x;
            if (sscanf(v, "%31[^=]=%lf", k, &x) != 2) {
                usage();
                return 2;
            }
            trk_params_t *pp = &h.trk.params;
            if (!strcmp(k, "speed")) pp->speed = x;
            else if (!strcmp(k, "sigma_db")) pp->sigma_db = x;
            else if (!strcmp(k, "link_fresh")) pp->link_fresh = x;
            else if (!strcmp(k, "link_memory")) pp->link_memory = x;
            else if (!strcmp(k, "age_db")) pp->age_db = x;
            else if (!strcmp(k, "link_missing")) pp->link_missing = x;
            else if (!strcmp(k, "evidence_tau")) pp->evidence_tau = x;
            else if (!strcmp(k, "ema_alpha")) pp->ema_alpha = x;
            else if (!strcmp(k, "est_power")) pp->est_power = x;
            else {
                fprintf(stderr, "unknown parameter %s\n", k);
                return 2;
            }
        } else {
            usage();
            return 2;
        }
#undef ARG
    }
    if (!h.replay && (!h.broker || !h.system || strcmp(h.system, "+") == 0 || h.interval_ms < 100)) {
        usage();
        return 2;
    }
    if (h.record) {
        h.rec = fopen(h.record, "ab");
        if (!h.rec) {
            fprintf(stderr, "can't open %s\n", h.record);
            return 1;
        }
    }
    if (h.sensors) {
        h.sens = fopen(h.sensors, "ab");
        if (!h.sens) {
            fprintf(stderr, "can't open %s\n", h.sensors);
            return 1;
        }
        if (ftell(h.sens) == 0) fputs("time,address,name,model,temp_c,humidity,battery\n", h.sens);
    }
    static jcl_floorplan_t fp;
    if (h.floorplan) {
        char err[200];
        if (!jcl_fp_load(&fp, h.floorplan, err, sizeof(err))) {
            fprintf(stderr, "floorplan: %s (%s)", err, h.floorplan);
            return 1;
        }
        trk_set_geometry(&h.trk, &fp);
        fprintf(stderr, "floorplan: %d walls, %d objects", fp.n_walls, fp.n_objects);
        fputc(10, stderr);
    }
    if (h.n_anchors) {
        trk_anchor_t an[TRK_MAX_ANCHORS];
        for (int i = 0; i < h.n_anchors; i++) {
            snprintf(an[i].addr, sizeof(an[i].addr), "%s", h.anchors[i].addr);
            memcpy(an[i].pos, h.anchors[i].pos, sizeof(an[i].pos));
        }
        trk_set_anchors(&h.trk, an, h.n_anchors);
    }
    if (h.calib) {
        if (!load_calibration(h.calib)) {
            fprintf(stderr, "can't read %s\n", h.calib);
            return 1;
        }
        trk_set_calibration(&h.trk, s_cal, s_n_cal);
        fprintf(stderr, "calibration: %d captures\n", s_n_cal);
    }
    if (h.replay) return replay(&h);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    char t_state[256], t_status[256], t_sub[256], client_id[64];
    snprintf(t_state, sizeof(t_state), "%s/%s/hub/state", h.prefix, h.system);
    snprintf(t_status, sizeof(t_status), "%s/%s/hub/status", h.prefix, h.system);
    snprintf(t_sub, sizeof(t_sub), "%s/%s/node/+/+", h.prefix, h.system);
    snprintf(client_id, sizeof(client_id), "bletrack-hub-%s", h.system);

    jcl_mqtt_t *m        = jcl_mqtt_new();
    int         backoff  = 1;
    double      next_pub = 0, next_sens = 0;
    while (!s_stop) {
        if (!jcl_mqtt_connected(m)) {
            jcl_mqtt_opts_t o = {0};
            o.uri             = h.broker;
            o.client_id       = client_id;
            o.username        = h.user;
            o.password        = h.pass;
            o.will_topic      = t_status;
            o.will_msg        = "{\"online\":false}";
            o.will_retain     = true;
            char err[160];
            if (!jcl_mqtt_connect(m, &o, err, sizeof(err))) {
                fprintf(stderr, "mqtt: %s (retry in %d s)\n", err, backoff);
                for (int i = 0; i < backoff * 10 && !s_stop; i++) sleep_ms(100);
                backoff = backoff < 30 ? backoff * 2 : 30;
                continue;
            }
            backoff = 1;
            jcl_mqtt_subscribe(m, t_sub);
            const char *online = "{\"online\":true}";
            jcl_mqtt_publish(m, t_status, online, strlen(online), true);
            fprintf(stderr, "connected to %s, system %s\n", h.broker, h.system);
        }

        if (!jcl_mqtt_loop(m, 100, on_msg, &h)) {
            fprintf(stderr, "mqtt: %s\n", jcl_mqtt_error(m));
            continue;
        }

        double now = mono_s();
        if (now >= next_pub) {
            next_pub = now + h.interval_ms / 1000.0;
            trk_update(&h.trk, now);
            cJSON *st = trk_state_json(&h.trk, now);
            cJSON_AddNumberToObject(st, "t", (double)epoch_ms());
            char *txt = cJSON_PrintUnformatted(st);
            cJSON_Delete(st);
            if (txt) {
                jcl_mqtt_publish(m, t_state, txt, strlen(txt), false);
                cJSON_free(txt);
            }
        }
        if (h.sens && now >= next_sens) {
            next_sens = now + 60;
            time_t tt = time(NULL);
            char   ts[32];
            strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", localtime(&tt));
            for (int i = 0; i < h.trk.n_devs; i++) {
                const trk_device_t *d = &h.trk.devs[i];
                if (!d->has_env || now - d->last_seen > 120) continue;
                fprintf(h.sens, "%s,%s,\"%s\",\"%s\",%.1f,", ts, d->addr, d->name, d->model, d->temp_c);
                if (d->humidity >= 0) fprintf(h.sens, "%d", d->humidity);
                fputc(',', h.sens);
                if (d->batt_pct >= 0) fprintf(h.sens, "%d", d->batt_pct);
                fputc('\n', h.sens);
            }
            fflush(h.sens);
        }
    }

    if (jcl_mqtt_connected(m)) {
        const char *off = "{\"online\":false}";
        jcl_mqtt_publish(m, t_status, off, strlen(off), true);
    }
    jcl_mqtt_free(m);
    if (h.rec) fclose(h.rec);
    if (h.sens) fclose(h.sens);
    trk_free(&h.trk);
    fprintf(stderr, "stopped (%ld messages)\n", h.messages);
    return 0;
}
