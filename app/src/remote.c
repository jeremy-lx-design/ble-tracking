#include "remote.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sha256.h"

uint64_t epoch_ms(void)
{
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)(ts.tv_nsec / 1000000);
}

static void hex(const uint8_t *in, size_t n, char *out)
{
    static const char h[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = h[in[i] >> 4];
        out[2 * i + 1] = h[in[i] & 0xf];
    }
    out[2 * n] = '\0';
}

char *remote_envelope(const bt_system_t *sys, int id, const char *method, cJSON *params, uint64_t *last_ts)
{
    uint64_t ts = epoch_ms();
    if (ts <= *last_ts) ts = *last_ts + 1;
    *last_ts = ts;

    cJSON *req = cJSON_CreateObject();
    cJSON_AddNumberToObject(req, "id", id);
    cJSON_AddStringToObject(req, "m", method);
    cJSON_AddItemToObject(req, "p", params ? params : cJSON_CreateObject());
    cJSON_AddNumberToObject(req, "ts", (double)ts);
    char *msg = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);

    uint8_t mac[32];
    char mac_hex[65];
    hmac_sha256(sys->key, SYSTEM_KEY_LEN, (const uint8_t *)msg, strlen(msg), mac);
    hex(mac, 32, mac_hex);

    cJSON *env = cJSON_CreateObject();
    cJSON_AddStringToObject(env, "msg", msg);
    cJSON_AddStringToObject(env, "mac", mac_hex);
    char *out = cJSON_PrintUnformatted(env);
    cJSON_Delete(env);
    cJSON_free(msg);
    return out;
}

void fwimage_free(fwimage_t *img)
{
    free(img->data);
    memset(img, 0, sizeof(*img));
}

bool fwimage_load(fwimage_t *img, const char *path, char *err, int cap)
{
    fwimage_free(img);
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(err, cap, "can't open %s", path);
        return false;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 1024 || n > 8 * 1024 * 1024) {
        fclose(f);
        snprintf(err, cap, "not a firmware image (size %ld)", n);
        return false;
    }
    img->data = malloc((size_t)n);
    img->size = fread(img->data, 1, (size_t)n, f);
    fclose(f);

    /* ESP-IDF app image: 0xE9 header; esp_app_desc_t right after the first
     * segment header (offset 0x20), magic 0xABCD5432, version at +16. */
    const uint8_t *d = img->data;
    uint32_t magic = d[0x20] | d[0x21] << 8 | d[0x22] << 16 | (uint32_t)d[0x23] << 24;
    if (d[0] != 0xE9 || magic != 0xABCD5432u) {
        fwimage_free(img);
        snprintf(err, cap, "%s is not an ESP-IDF app image", path);
        return false;
    }
    memcpy(img->version, d + 0x30, 32);
    img->version[32] = '\0';
    memcpy(img->project, d + 0x50, 32);
    img->project[32] = '\0';

    sha256_ctx c;
    uint8_t sum[32];
    sha256_init(&c);
    sha256_update(&c, img->data, img->size);
    sha256_final(&c, sum);
    hex(sum, 32, img->sha256);
    snprintf(img->path, sizeof(img->path), "%s", path);
    return true;
}
