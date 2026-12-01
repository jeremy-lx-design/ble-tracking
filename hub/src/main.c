/*
 * bletrack-hub: subscribes to node reports, runs the tracking engine and
 * publishes positions / model / link stats to <prefix>/<system>/hub/state.
 * Optionally records every node message to a JSONL file.
 */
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
#include "floorplan.h"
#include "mqtt.h"
#include "tracker.h"

static volatile sig_atomic_t s_stop;

static void on_signal(int sig)
{
    (void)sig;
    s_stop = 1;
}

static double mono_s(void)
{
#ifdef _WIN32
    return (double)GetTickCount64() / 1000.0;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
#endif
}

static long long epoch_ms(void)
{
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

static void sleep_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000);
#endif
}

typedef struct {
    const char *broker, *user, *pass, *prefix, *system, *record, *floorplan, *sensors;
    int         interval_ms;
    tracker_t   trk;
    FILE       *rec, *sens;
    long        messages;
} hub_t;

static void usage(void)
{
    fprintf(stderr,
            "usage: bletrack-hub --broker mqtt://host[:port] --system <id> [options]\n"
            "  --user U --pass P        broker credentials\n"
            "  --prefix P               topic prefix (default bletrack)\n"
            "  --interval MS            state publish period (default 1000)\n"
            "  --record FILE            append every node message to FILE (JSONL)\n"
            "  --sensors FILE           append sensor readings (temperature, ...) to FILE every minute (CSV)\n"
            "  --floorplan FILE         floorplan.json or .scene.json (walls / objects in the model)\n"
            "  --default-p0 DBM         RSSI at 1 m for unknown devices (default -59)\n"
            "  --device-z M             assumed device height (default 1.0)\n");
}

static void on_msg(void *user, const char *topic, const uint8_t *payload, size_t len)
{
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

int main(int argc, char **argv)
{
    static hub_t h;
    h.prefix = "bletrack";
    h.interval_ms = 1000;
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
        else if (ARG("--floorplan")) h.floorplan = v;
        else if (ARG("--interval")) h.interval_ms = atoi(v);
        else if (ARG("--default-p0")) h.trk.params.default_p0 = atof(v);
        else if (ARG("--device-z")) h.trk.params.device_z = atof(v);
        else {
            usage();
            return 2;
        }
#undef ARG
    }
    if (!h.broker || !h.system || strcmp(h.system, "+") == 0 || h.interval_ms < 100) {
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
    static floorplan_t fp;
    if (h.floorplan) {
        char err[200];
        if (!fp_load(&fp, h.floorplan, err, sizeof(err))) {
            fprintf(stderr, "floorplan: %s (%s)", err, h.floorplan);
            return 1;
        }
        trk_set_geometry(&h.trk, &fp);
        fprintf(stderr, "floorplan: %d walls, %d objects", fp.n_walls, fp.n_objects);
        fputc(10, stderr);
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    char t_state[256], t_status[256], t_sub[256], client_id[64];
    snprintf(t_state, sizeof(t_state), "%s/%s/hub/state", h.prefix, h.system);
    snprintf(t_status, sizeof(t_status), "%s/%s/hub/status", h.prefix, h.system);
    snprintf(t_sub, sizeof(t_sub), "%s/%s/node/+/+", h.prefix, h.system);
    snprintf(client_id, sizeof(client_id), "bletrack-hub-%s", h.system);

    mqtt_t *m = mqtt_new();
    int backoff = 1;
    double next_pub = 0, next_sens = 0;
    while (!s_stop) {
        if (!mqtt_connected(m)) {
            mqtt_opts_t o = { 0 };
            o.uri = h.broker;
            o.client_id = client_id;
            o.username = h.user;
            o.password = h.pass;
            o.will_topic = t_status;
            o.will_msg = "{\"online\":false}";
            o.will_retain = true;
            char err[160];
            if (!mqtt_connect(m, &o, err, sizeof(err))) {
                fprintf(stderr, "mqtt: %s (retry in %d s)\n", err, backoff);
                for (int i = 0; i < backoff * 10 && !s_stop; i++) sleep_ms(100);
                backoff = backoff < 30 ? backoff * 2 : 30;
                continue;
            }
            backoff = 1;
            mqtt_subscribe(m, t_sub);
            const char *online = "{\"online\":true}";
            mqtt_publish(m, t_status, online, strlen(online), true);
            fprintf(stderr, "connected to %s, system %s\n", h.broker, h.system);
        }

        if (!mqtt_loop(m, 100, on_msg, &h)) {
            fprintf(stderr, "mqtt: %s\n", mqtt_error(m));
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
                mqtt_publish(m, t_state, txt, strlen(txt), false);
                cJSON_free(txt);
            }
        }
        if (h.sens && now >= next_sens) {
            next_sens = now + 60;
            time_t tt = time(NULL);
            char ts[32];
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

    if (mqtt_connected(m)) {
        const char *off = "{\"online\":false}";
        mqtt_publish(m, t_status, off, strlen(off), true);
    }
    mqtt_free(m);
    if (h.rec) fclose(h.rec);
    if (h.sens) fclose(h.sens);
    trk_free(&h.trk);
    fprintf(stderr, "stopped (%ld messages)\n", h.messages);
    return 0;
}
