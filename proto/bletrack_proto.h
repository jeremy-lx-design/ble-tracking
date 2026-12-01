/*
 * Shared protocol constants for ble-tracking.
 * Used by the node firmware, the desktop app and the hub.
 * See docs/design.md.
 */
#ifndef BLETRACK_PROTO_H
#define BLETRACK_PROTO_H

#include <stdint.h>

#define BLETRACK_PROTO_VERSION 1

/*
 * Firmware images carry the board they were built for, right after
 * esp_app_desc_t (image offset 0x20 + 256). OTA refuses other boards'
 * images; the desktop app reads it to pick / check firmware.
 */
#define BLETRACK_IMAGE_BOARD_OFFSET 0x120
#define BLETRACK_IMAGE_BOARD_MAGIC  0x424c5442u /* "BTLB" */
typedef struct {
    uint32_t magic;
    char     board[28];
} bletrack_image_board_t;

/* ---- Node beacon (manufacturer specific advertising data) ---- */

#define BLETRACK_COMPANY_ID     0xFFFF /* SIG "no company / testing" */
#define BLETRACK_MAGIC_0        0x42   /* 'B' */
#define BLETRACK_MAGIC_1        0x54   /* 'T' */

#define BLETRACK_FLAG_ADOPTED   (1u << 0)
#define BLETRACK_FLAG_WIFI      (1u << 1)
#define BLETRACK_FLAG_MQTT      (1u << 2)

enum bletrack_role {
    BLETRACK_ROLE_SCANNER = 0, /* scan + beacon */
    BLETRACK_ROLE_BEACON = 1,  /* beacon only (calibration point) */
};

#if defined(_MSC_VER)
#define BLETRACK_PACK_BEGIN __pragma(pack(push, 1))
#define BLETRACK_PACK_END   __pragma(pack(pop))
#define BLETRACK_PACKED
#else
#define BLETRACK_PACK_BEGIN
#define BLETRACK_PACK_END
#define BLETRACK_PACKED     __attribute__((packed))
#endif

/* Manufacturer data payload, little endian, packed (8 bytes incl. company). */
BLETRACK_PACK_BEGIN
struct BLETRACK_PACKED bletrack_beacon {
    uint16_t company;   /* BLETRACK_COMPANY_ID */
    uint8_t magic[2];   /* BLETRACK_MAGIC_0, BLETRACK_MAGIC_1 */
    uint8_t version;    /* BLETRACK_PROTO_VERSION */
    uint8_t flags;      /* BLETRACK_FLAG_* */
    int8_t tx_1m_dbm;   /* measured RSSI at 1 m */
    uint8_t role;       /* enum bletrack_role */
};
BLETRACK_PACK_END

/* ---- Config GATT service ----
 * Base UUID 0c42xxxx-b856-4883-b4ea-73cd84d48ed6.
 * BLETRACK_UUID128() expands to the 16 bytes (no braces) in little-endian
 * order, the reverse of the string form.
 */
#define BLETRACK_UUID128(x16)                                              \
    0xd6, 0x8e, 0xd4, 0x84, 0xcd, 0x73, 0xea, 0xb4,                        \
    0x83, 0x48, 0x56, 0xb8, (uint8_t)((x16) & 0xff),                       \
    (uint8_t)((x16) >> 8), 0x42, 0x0c

#define BLETRACK_UUID_SVC_STR "0c420001-b856-4883-b4ea-73cd84d48ed6"
#define BLETRACK_UUID_RX_STR  "0c420002-b856-4883-b4ea-73cd84d48ed6"
#define BLETRACK_UUID_TX_STR  "0c420003-b856-4883-b4ea-73cd84d48ed6"

#define BLETRACK_SVC  0x0001
#define BLETRACK_RX   0x0002 /* write: app -> node */
#define BLETRACK_TX   0x0003 /* notify: node -> app */

/* RPC framing: byte 0 = [final:1][seq:7], then payload chunk. */
#define BLETRACK_FRAME_FINAL     0x80
#define BLETRACK_FRAME_SEQ_MASK  0x7f
/* An attribute value is at most 512 bytes (Core spec), whatever the MTU. */
#define BLETRACK_FRAME_MAX       512
/* Frame size (header + payload) for a negotiated ATT MTU. */
#define BLETRACK_FRAME_SIZE(mtu) ((mtu) - 3 < BLETRACK_FRAME_MAX ? (mtu) - 3 : BLETRACK_FRAME_MAX)
#define BLETRACK_RPC_MAX_REQ     1536   /* app -> node message (incl. MQTT envelope) */
#define BLETRACK_RPC_MAX_RESP    2048   /* node -> app message */

/* ---- MQTT ---- */

#define BLETRACK_MQTT_DEFAULT_PREFIX "bletrack"
#define BLETRACK_REPORT_VERSION      1

#endif /* BLETRACK_PROTO_H */
