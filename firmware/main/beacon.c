/*
 * What the node advertises (bletrack beacon + name, config service UUID in
 * the scan response) and the BLE host callbacks wiring jcl-ble-observer to
 * the scanner table and jcl-devrpc.
 */
#include <string.h>

#include "app.h"
#include "bletrack_proto.h"
#include "host/ble_hs.h"
#include "jcl_ble.h"
#include "jcl_mqtt_session.h"
#include "jcl_rpc.h"
#include "jcl_scanner.h"
#include "jcl_wifi.h"
#include "node_config.h"
#include "jcl_no_heap.h"

static uint8_t s_beacon_flags; /* status low byte last advertised */

static int     build_adv(uint8_t *buf, size_t cap) {
    const node_config_t *cfg = node_config();
    size_t               n   = 0;

    /* Flags: LE general discoverable, BR/EDR not supported */
    buf[n++]                 = 2;
    buf[n++]                 = BLE_HS_ADV_TYPE_FLAGS;
    buf[n++]                 = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;

    struct bletrack_beacon b = {
            .company   = BLETRACK_COMPANY_ID,
            .magic     = {BLETRACK_MAGIC_0, BLETRACK_MAGIC_1},
            .version   = BLETRACK_PROTO_VERSION,
            .flags     = s_beacon_flags,
            .tx_1m_dbm = cfg->beacon_tx_1m_dbm,
            .role      = cfg->role,
    };
    buf[n++] = 1 + sizeof(b);
    buf[n++] = BLE_HS_ADV_TYPE_MFG_DATA;
    memcpy(&buf[n], &b, sizeof(b));
    n += sizeof(b);

    /* Name, shortened if it doesn't fit */
    size_t  name_len = strlen(cfg->name);
    size_t  room     = cap - n - 2;
    uint8_t type     = BLE_HS_ADV_TYPE_COMP_NAME;
    if (name_len > room) {
        name_len = room;
        type     = BLE_HS_ADV_TYPE_INCOMP_NAME;
    }
    buf[n++] = 1 + name_len;
    buf[n++] = type;
    memcpy(&buf[n], cfg->name, name_len);
    n += name_len;
    return n;
}

/* Scan response: the config service UUID, so the app can filter on it. */
static int build_scan_rsp(uint8_t *buf, size_t cap) {
    static const uint8_t uuid[16] = {BLETRACK_UUID128(BLETRACK_SVC)};
    buf[0]                        = 17;
    buf[1]                        = BLE_HS_ADV_TYPE_COMP_UUIDS128;
    memcpy(&buf[2], uuid, 16);
    return 18;
}

/* The beacon carries the low byte of the status register; refresh it when that changes. */
void beacon_update_flags(void) {
    uint8_t flags = (uint8_t)(jcl_status() & JCL_ST_BEACON_MASK);
    if (flags == s_beacon_flags) {
        return;
    }
    s_beacon_flags = flags;
    jcl_ble_refresh_adv();
}

static const char *name(void) { return node_config()->name; }

static int         adv_interval_ms(void) { return node_config()->beacon_interval_ms; }

static int         tx_dbm(void) { return node_config()->beacon_tx_dbm; }

static void        scan(jcl_ble_scan_t *p) {
    const node_config_t *c = node_config();
    app_status_from_config();
    p->enabled     = c->role == BLETRACK_ROLE_SCANNER;
    p->interval_ms = c->scan_interval_ms;
    p->window_ms   = c->scan_window_ms;
    p->active      = c->flags & NODE_F_SCAN_ACTIVE;
}

const jcl_ble_cfg_t g_ble_cfg = {
    .name            = name,
    .build_adv       = build_adv,
    .build_scan_rsp  = build_scan_rsp,
    .adv_interval_ms = adv_interval_ms,
    .tx_dbm          = tx_dbm,
    .scan            = scan,
    .on_adv          = jcl_scanner_on_adv,
    .register_gatt   = jcl_rpc_gatt_register,
    .on_connect      = jcl_rpc_on_connect,
    .on_disconnect   = jcl_rpc_on_disconnect,
};
