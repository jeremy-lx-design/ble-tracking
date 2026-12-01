#include "settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#define SEP "\\"
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir((p), 0700)
#define SEP "/"
#endif

void config_path(const char *file, char *out, int cap)
{
    char dir[400];
#ifdef _WIN32
    const char *base = getenv("APPDATA");
    snprintf(dir, sizeof(dir), "%s\\bletrack", base ? base : ".");
#elif defined(__APPLE__)
    const char *home = getenv("HOME");
    snprintf(dir, sizeof(dir), "%s/Library/Application Support/bletrack", home ? home : ".");
#else
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && xdg[0]) {
        snprintf(dir, sizeof(dir), "%s/bletrack", xdg);
    } else {
        snprintf(dir, sizeof(dir), "%s/.config/bletrack", home ? home : ".");
    }
#endif
    MKDIR(dir);
    snprintf(out, cap, "%s" SEP "%s", dir, file);
}

static void get(const cJSON *o, const char *k, char *dst, size_t cap)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    if (cJSON_IsString(v)) {
        snprintf(dst, cap, "%s", v->valuestring);
    }
}

void settings_load(settings_t *s)
{
    memset(s, 0, sizeof(*s));
    snprintf(s->prefix, sizeof(s->prefix), "bletrack");
    char path[512];
    config_path("app.json", path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f) {
        return;
    }
    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    cJSON *o = cJSON_Parse(buf);
    if (!o) {
        return;
    }
    get(o, "broker", s->broker, sizeof(s->broker));
    get(o, "mqtt_user", s->mqtt_user, sizeof(s->mqtt_user));
    get(o, "mqtt_pass", s->mqtt_pass, sizeof(s->mqtt_pass));
    get(o, "prefix", s->prefix, sizeof(s->prefix));
    get(o, "floorplan", s->floorplan, sizeof(s->floorplan));
    get(o, "firmware", s->firmware, sizeof(s->firmware));
    s->autoconnect = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "autoconnect"));
    const cJSON *e;
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(o, "tracked"))
    {
        if (s->n_tracked >= MAX_TRACKED) break;
        tracked_t *t = &s->tracked[s->n_tracked];
        memset(t, 0, sizeof(*t));
        get(e, "addr", t->addr, sizeof(t->addr));
        get(e, "label", t->label, sizeof(t->label));
        const cJSON *p = cJSON_GetObjectItemCaseSensitive(e, "pos");
        t->anchor = !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(e, "anchor"));
        if (cJSON_GetArraySize(p) == 3) {
            t->has_pos = true;
            for (int k = 0; k < 3; k++) t->pos[k] = cJSON_GetArrayItem(p, k)->valuedouble;
        }
        if (strlen(t->addr) == 12) s->n_tracked++;
    }
    if (!s->prefix[0]) {
        snprintf(s->prefix, sizeof(s->prefix), "bletrack");
    }
    cJSON_Delete(o);
}

void settings_save(const settings_t *s)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "broker", s->broker);
    cJSON_AddStringToObject(o, "mqtt_user", s->mqtt_user);
    cJSON_AddStringToObject(o, "mqtt_pass", s->mqtt_pass);
    cJSON_AddStringToObject(o, "prefix", s->prefix);
    cJSON_AddStringToObject(o, "floorplan", s->floorplan);
    cJSON_AddStringToObject(o, "firmware", s->firmware);
    cJSON_AddBoolToObject(o, "autoconnect", s->autoconnect);
    cJSON *tr = cJSON_AddArrayToObject(o, "tracked");
    for (int i = 0; i < s->n_tracked; i++) {
        const tracked_t *t = &s->tracked[i];
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "addr", t->addr);
        cJSON_AddStringToObject(e, "label", t->label);
        if (t->has_pos) {
            cJSON *p = cJSON_AddArrayToObject(e, "pos");
            for (int k = 0; k < 3; k++) cJSON_AddItemToArray(p, cJSON_CreateNumber(t->pos[k]));
            cJSON_AddBoolToObject(e, "anchor", t->anchor);
        }
        cJSON_AddItemToArray(tr, e);
    }
    char *txt = cJSON_Print(o);
    cJSON_Delete(o);
    char path[512];
    config_path("app.json", path, sizeof(path));
    FILE *f = fopen(path, "wb");
    if (f) {
        fputs(txt, f);
        fclose(f);
    }
    cJSON_free(txt);
}

tracked_t *settings_tracked(settings_t *s, const char *addr)
{
    for (int i = 0; i < s->n_tracked; i++) {
        if (strcmp(s->tracked[i].addr, addr) == 0) return &s->tracked[i];
    }
    return NULL;
}

tracked_t *settings_track(settings_t *s, const char *addr)
{
    tracked_t *t = settings_tracked(s, addr);
    if (t || s->n_tracked >= MAX_TRACKED) return t;
    t = &s->tracked[s->n_tracked++];
    memset(t, 0, sizeof(*t));
    snprintf(t->addr, sizeof(t->addr), "%s", addr);
    t->anchor = true;
    return t;
}

void settings_untrack(settings_t *s, const char *addr)
{
    for (int i = 0; i < s->n_tracked; i++) {
        if (strcmp(s->tracked[i].addr, addr) == 0) {
            memmove(&s->tracked[i], &s->tracked[i + 1], sizeof(tracked_t) * (size_t)(s->n_tracked - i - 1));
            s->n_tracked--;
            return;
        }
    }
}
