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
