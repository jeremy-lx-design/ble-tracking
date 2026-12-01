/*
 * blelink: minimal cross-platform BLE central for the bletrack desktop app.
 *
 * Scope is intentionally small: scan advertisements, connect to a device,
 * open a "pipe" (one write characteristic + one notify characteristic of a
 * service), write to it, receive notifications, disconnect.
 *
 * Threading: all functions are non-blocking and may be called from one thread
 * (the UI thread). Results arrive as events, fetched with blelink_poll().
 *
 * Backends: Windows (WinRT), Linux (BlueZ D-Bus, TODO), macOS (CoreBluetooth, TODO).
 */
#ifndef BLELINK_H
#define BLELINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BLELINK_NAME_MAX  32
#define BLELINK_MFG_MAX   31
#define BLELINK_DATA_MAX  512
#define BLELINK_MSG_MAX   128

typedef struct blelink blelink_t;

typedef enum {
    BLELINK_EV_ADV = 1,         /* advertisement received (while scanning) */
    BLELINK_EV_CONNECTED,       /* pipe open: conn, mtu */
    BLELINK_EV_CONNECT_FAILED,  /* conn, msg */
    BLELINK_EV_DISCONNECTED,    /* conn */
    BLELINK_EV_NOTIFY,          /* conn, data/len */
    BLELINK_EV_WRITE_FAILED,    /* conn, msg */
    BLELINK_EV_ERROR,           /* msg (adapter / scan problems) */
    BLELINK_EV_MTU,             /* conn, mtu (negotiated MTU changed) */
} blelink_event_type_t;

typedef struct {
    blelink_event_type_t type;
    int       conn;                     /* connection id from blelink_connect() */

    /* BLELINK_EV_ADV */
    uint64_t  addr;                     /* 48-bit address, MSB first when printed */
    int8_t    rssi;
    char      name[BLELINK_NAME_MAX];   /* empty if not advertised */
    bool      has_mfg;
    uint16_t  mfg_company;
    uint8_t   mfg[BLELINK_MFG_MAX];     /* manufacturer payload after the company id */
    uint8_t   mfg_len;

    /* BLELINK_EV_CONNECTED */
    uint16_t  mtu;                      /* ATT MTU */

    /* BLELINK_EV_NOTIFY */
    uint8_t   data[BLELINK_DATA_MAX];
    size_t    len;

    char      msg[BLELINK_MSG_MAX];
} blelink_event_t;

/* NULL if no usable Bluetooth adapter. */
blelink_t *blelink_open(void);
void blelink_close(blelink_t *b);

int  blelink_scan_start(blelink_t *b);
void blelink_scan_stop(blelink_t *b);

/*
 * Connect and open a pipe. UUIDs are strings ("0c420001-..."). Returns a
 * connection id (> 0) immediately; BLELINK_EV_CONNECTED or
 * BLELINK_EV_CONNECT_FAILED follows.
 */
int  blelink_connect(blelink_t *b, uint64_t addr, const char *svc_uuid,
                     const char *write_uuid, const char *notify_uuid);

/* Queue a write (with response). Writes on a connection are sent in order. */
int  blelink_write(blelink_t *b, int conn, const uint8_t *data, size_t len);

void blelink_disconnect(blelink_t *b, int conn);

/* Fetch the next event. Returns false when the queue is empty. */
bool blelink_poll(blelink_t *b, blelink_event_t *ev);

/* "cc:ba:97:0b:ba:be" into buf (>= 18 bytes). */
void blelink_addr_str(uint64_t addr, char *buf);

#ifdef __cplusplus
}
#endif

#endif /* BLELINK_H */
