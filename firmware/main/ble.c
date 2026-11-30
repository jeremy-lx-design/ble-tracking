#include "ble.h"

#include <string.h>

#include "bletrack_proto.h"
#include "esp_log.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "node_config.h"
#include "scanner.h"
#include "services/gap/ble_svc_gap.h"

static const char *TAG = "ble";

static uint8_t s_own_addr_type;
static uint8_t s_beacon_flags;
static volatile bool s_synced;

static int gap_event(struct ble_gap_event *event, void *arg);

static int build_adv(uint8_t *buf, size_t cap)
{
    const node_config_t *cfg = node_config();
    size_t n = 0;

    /* Flags: LE general discoverable, BR/EDR not supported */
    buf[n++] = 2;
    buf[n++] = BLE_HS_ADV_TYPE_FLAGS;
    buf[n++] = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;

    struct bletrack_beacon b = {
        .company = BLETRACK_COMPANY_ID,
        .magic = { BLETRACK_MAGIC_0, BLETRACK_MAGIC_1 },
        .version = BLETRACK_PROTO_VERSION,
        .flags = s_beacon_flags | (cfg->adopted ? BLETRACK_FLAG_ADOPTED : 0),
        .tx_1m_dbm = cfg->beacon_tx_1m_dbm,
        .role = cfg->role,
    };
    buf[n++] = 1 + sizeof(b);
    buf[n++] = BLE_HS_ADV_TYPE_MFG_DATA;
    memcpy(&buf[n], &b, sizeof(b));
    n += sizeof(b);

    /* Name, shortened if it doesn't fit */
    size_t name_len = strlen(cfg->name);
    size_t room = cap - n - 2;
    uint8_t type = BLE_HS_ADV_TYPE_COMP_NAME;
    if (name_len > room) {
        name_len = room;
        type = BLE_HS_ADV_TYPE_INCOMP_NAME;
    }
    buf[n++] = 1 + name_len;
    buf[n++] = type;
    memcpy(&buf[n], cfg->name, name_len);
    n += name_len;
    return n;
}

static void start_advertising(void)
{
    uint8_t adv[BLE_HS_ADV_MAX_SZ];
    int len = build_adv(adv, sizeof(adv));

    if (ble_gap_adv_active()) {
        ble_gap_adv_stop();
    }
    int rc = ble_gap_adv_set_data(adv, len);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv_set_data rc=%d", rc);
        return;
    }

    uint16_t itvl = BLE_GAP_ADV_ITVL_MS(node_config()->beacon_interval_ms);
    struct ble_gap_adv_params p = {
        .conn_mode = BLE_GAP_CONN_MODE_UND,
        .disc_mode = BLE_GAP_DISC_MODE_GEN,
        .itvl_min = itvl,
        .itvl_max = itvl,
    };
    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv_start rc=%d", rc);
    }
}

static void start_scanning(void)
{
    const node_config_t *cfg = node_config();
    if (cfg->role != BLETRACK_ROLE_SCANNER || ble_gap_disc_active()) {
        return;
    }
    struct ble_gap_disc_params p = {
        .itvl = BLE_GAP_SCAN_ITVL_MS(cfg->scan_interval_ms),
        .window = BLE_GAP_SCAN_WIN_MS(cfg->scan_window_ms),
        .filter_policy = BLE_HCI_SCAN_FILT_NO_WL,
        .limited = 0,
        .passive = cfg->scan_active ? 0 : 1,
        .filter_duplicates = 0,
    };
    int rc = ble_gap_disc(s_own_addr_type, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "disc rc=%d", rc);
    }
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_DISC: {
        const struct ble_gap_disc_desc *d = &event->disc;
        bool is_rsp = d->event_type == BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP;
        scanner_on_adv(d->addr.val, d->addr.type & 1, d->rssi,
                       is_rsp ? NULL : d->data, is_rsp ? 0 : d->length_data);
        return 0;
    }
    case BLE_GAP_EVENT_DISC_COMPLETE:
        start_scanning();
        return 0;

    case BLE_GAP_EVENT_CONNECT:
        ESP_LOGI(TAG, "connect status=%d handle=%d", event->connect.status,
                 event->connect.conn_handle);
        if (event->connect.status != 0) {
            start_advertising();
        }
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnect reason=0x%x", event->disconnect.reason);
        start_advertising();
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        start_advertising();
        return 0;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "mtu=%d", event->mtu.value);
        return 0;

    default:
        return 0;
    }
}

static void on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    assert(rc == 0);
    rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    assert(rc == 0);

    uint8_t addr[6];
    ble_hs_id_copy_addr(s_own_addr_type, addr, NULL);
    ESP_LOGI(TAG, "addr %02x:%02x:%02x:%02x:%02x:%02x type=%d",
             addr[5], addr[4], addr[3], addr[2], addr[1], addr[0], s_own_addr_type);

    s_synced = true;
    start_advertising();
    start_scanning();
}

static void on_reset(int reason)
{
    s_synced = false;
    ESP_LOGW(TAG, "host reset reason=%d", reason);
}

static void host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void ble_start(void)
{
    ESP_ERROR_CHECK(nimble_port_init());

    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;

    ble_svc_gap_init();
    ble_svc_gap_device_name_set(node_config()->name);

    nimble_port_freertos_init(host_task);
}

void ble_set_beacon_flags(uint8_t flags)
{
    if (flags == s_beacon_flags) {
        return;
    }
    s_beacon_flags = flags;
    if (s_synced) {
        /* Advertising data can be updated while advertising. */
        uint8_t adv[BLE_HS_ADV_MAX_SZ];
        int len = build_adv(adv, sizeof(adv));
        ble_gap_adv_set_data(adv, len);
    }
}
