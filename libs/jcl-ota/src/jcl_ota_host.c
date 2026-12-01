#include "jcl_ota_host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jcl_rpc_host.h"
#include "jcl_sha256.h"

void jcl_fw_image_free(jcl_fw_image_t *img)
{
    free(img->data);
    memset(img, 0, sizeof(*img));
}

bool jcl_fw_image_load(jcl_fw_image_t *img, const char *path, char *err, int cap)
{
    jcl_fw_image_free(img);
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
        jcl_fw_image_free(img);
        snprintf(err, cap, "%s is not an ESP-IDF app image", path);
        return false;
    }
    memcpy(img->version, d + 0x30, 32);
    img->version[32] = '\0';
    memcpy(img->project, d + 0x50, 32);
    img->project[32] = '\0';

    jcl_ota_image_board_t ib;
    memcpy(&ib, d + JCL_OTA_IMAGE_BOARD_OFFSET, sizeof(ib));
    ib.board[sizeof(ib.board) - 1] = '\0';
    snprintf(img->board, sizeof(img->board), "%s",
             ib.magic == JCL_OTA_IMAGE_BOARD_MAGIC ? ib.board : JCL_OTA_IMAGE_BOARD_LEGACY);

    jcl_sha256_ctx c;
    uint8_t sum[32];
    jcl_sha256_init(&c);
    jcl_sha256_update(&c, img->data, img->size);
    jcl_sha256_final(&c, sum);
    jcl_hex(sum, 32, img->sha256);
    snprintf(img->path, sizeof(img->path), "%s", path);
    return true;
}

size_t jcl_ota_chunk(const jcl_fw_image_t *img, size_t off, size_t len, uint8_t *out)
{
    if (!img->data || off >= img->size) return 0;
    if (len > JCL_OTA_HOST_CHUNK_MAX - 4) len = JCL_OTA_HOST_CHUNK_MAX - 4;
    if (off + len > img->size) len = img->size - off;
    out[0] = (uint8_t)off;
    out[1] = (uint8_t)(off >> 8);
    out[2] = (uint8_t)(off >> 16);
    out[3] = (uint8_t)(off >> 24);
    memcpy(out + 4, img->data + off, len);
    return 4 + len;
}
