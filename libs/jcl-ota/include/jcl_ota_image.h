/*
 * Board descriptor embedded in every firmware image (shared by devices and
 * hosts). It sits right after esp_app_desc_t, at image offset 0x20 + 256:
 * OTA refuses images built for another board, and updaters can read it to
 * pick or check firmware.
 */
#ifndef JCL_OTA_IMAGE_H
#define JCL_OTA_IMAGE_H

#include <stdint.h>

#define JCL_OTA_IMAGE_BOARD_OFFSET 0x120
#define JCL_OTA_IMAGE_BOARD_MAGIC  0x424c5442u /* "BTLB" */
/* Images without a descriptor (built before it existed) count as this board. */
#define JCL_OTA_IMAGE_BOARD_LEGACY "devkit"

typedef struct {
    uint32_t magic;
    char     board[28];
} jcl_ota_image_board_t;

#endif
