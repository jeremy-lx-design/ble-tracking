# Design

Status: draft. Everything here is versioned and expected to change until v1.

## Components

```
                 BLE advertisements (anything nearby)
                               │
        ┌──────────────────────┼──────────────────────┐
        ▼                      ▼                      ▼
   ┌─────────┐            ┌─────────┐            ┌─────────┐
   │ node A  │◄──beacon──►│ node B  │◄──beacon──►│ node C  │   ESP32-C6 / S3
   └────┬────┘            └────┬────┘            └────┬────┘
        │ Wi-Fi / MQTT         │                      │
        └──────────────┬───────┴──────────────────────┘
                       ▼
                ┌─────────────┐        ┌──────────┐
                │ MQTT broker │◄──────►│   hub    │  positioning (C)
                └──────┬──────┘        └──────────┘
                       │ MQTT (live view)
                       ▼
                ┌─────────────┐  BLE (config only)
                │ desktop app │─────────────────────► nodes
                └─────────────┘
```

- **node**: ESP32 firmware. Scans BLE, aggregates, publishes over MQTT.
  Advertises its own beacon frame and a GATT config service.
- **hub**: headless C daemon. Subscribes to node reports, estimates positions,
  publishes positions back to MQTT. Runs anywhere (server, Pi, desktop).
- **app**: desktop GUI (C, cimgui). Configures nodes over BLE; shows live
  positions and node stats from MQTT.
- **broker**: any MQTT 3.1.1 broker (e.g. mosquitto). Not part of this repo.

BLE is only used for configuration. All detection data goes over Wi-Fi.

## Node firmware

ESP-IDF v5.5, C, NimBLE host. Single codebase for `esp32c6` and `esp32s3`.

### Memory

Fixed footprint: everything our code needs is allocated statically or once
during `app_main`, and never after. `no_heap.h` (included last in every source
file) poisons `malloc`/`free` and the dynamic FreeRTOS constructors, so any
runtime allocation in our code is a compile error. JSON is written with a
fixed-buffer writer and parsed with jsmn into a static token array; numbers are
integers or fixed-point (no `printf("%f")` / `strtod`, which allocate in
newlib). Settings that would require tearing down and recreating ESP-IDF
clients (Wi-Fi, MQTT, NTP) are applied by rebooting.

ESP-IDF itself (lwIP, Wi-Fi, NimBLE connections) still borrows and returns
heap internally. Free heap and its low-water mark are published in status so
drift would be visible.

### Radio

One 2.4 GHz radio is time-shared between Wi-Fi and BLE (ESP-IDF software
coexistence). Wi-Fi runs with modem sleep (`WIFI_PS_MIN_MODEM`), which coex
requires.

### Tasks

| Module        | Job                                                                 |
|---------------|---------------------------------------------------------------------|
| `node_config` | NVS-backed config struct, versioned, defaults, factory reset         |
| `ble`         | NimBLE host init, GAP: concurrent scanning + advertising             |
| `scanner`     | Advertisement callback → per-device aggregation table                |
| `config_svc`  | GATT config service (RPC over two characteristics)                   |
| `net`         | Wi-Fi station, reconnect/backoff, SNTP                               |
| `reporter`    | MQTT client; publishes report batches, status, last will             |
| `ui`          | Status LED, BOOT button (identify, factory reset)                    |

### Scanning

- Passive scan by default, duplicate filtering **off** (every advertisement
  counts). Interval/window configurable; default 100 ms / 100 ms (100 %; coex
  steals what Wi-Fi needs).
- Each advertisement updates an entry keyed by `(addr, addr_type)`:
  count, RSSI sum, RSSI min/max, last seen, and a hash of the advertisement
  payload. The raw payload is kept so it can be sent when it changes.
- Every report period (default 1 s) the table is flushed into MQTT report
  messages of at most 4 KiB each, then reset. Entries not seen for 30 s are evicted.
- `rssi_min` (default −100 dBm) drops weak advertisements at the node, to save
  bandwidth (the "sensitivity" setting).

### Node beacon

Every node advertises at a fixed interval (default 200 ms) so nodes hear each
other, at +20 dBm by default (the S3 / C6 maximum; at 0 dBm nodes a few rooms
apart barely heard each other). The same power is used for scan requests and
the config connection. Changing `beacon.tx_dbm` shifts `beacon.tx_1m_dbm` by
the same amount unless both are set. Node positions are known, so node-to-node RSSI keeps the hub's path-loss
model calibrated all the time. Dedicated calibration points are optional
(any node can be configured as beacon-only).

Legacy connectable advertisement, public address:

| AD type                  | Content                                                  |
|--------------------------|----------------------------------------------------------|
| Flags                    | `0x06`                                                   |
| Manufacturer specific    | company `0xFFFF`, magic `"BT"`, see below                |
| Complete local name      | node name (truncated to fit)                             |

Manufacturer payload (after company ID, 6 bytes):

| Offset | Size | Field                                                       |
|--------|------|-------------------------------------------------------------|
| 0      | 2    | magic `0x42 0x54` ("BT")                                    |
| 2      | 1    | protocol version (`1`)                                      |
| 3      | 1    | flags: bit0 adopted, bit1 wifi connected, bit2 mqtt connected |
| 4      | 1    | measured TX power at 1 m (int8 dBm)                         |
| 5      | 1    | role: 0 scanner+beacon, 1 beacon only                       |

`0xFFFF` is the Bluetooth SIG "no company / testing" ID.

The scan response contains the 128-bit config service UUID.

## Config service (GATT)

Base UUID `0c42xxxx-b856-4883-b4ea-73cd84d48ed6`.

| UUID (xxxx) | Name | Props           | Purpose                               |
|-------------|------|-----------------|---------------------------------------|
| `0001`      | svc  | primary service |                                       |
| `0002`      | rx   | write           | app → node request frames             |
| `0003`      | tx   | notify          | node → app response / event frames    |

### Framing

Messages are UTF-8 JSON, split into frames that fit the negotiated ATT MTU:

```
byte 0: bit7 = final frame, bits0-6 = frame sequence (wraps)
byte 1..: payload chunk
```

A message ends at a frame with bit7 set. Max request 1 KiB, max response 2 KiB.

### RPC

Request: `{"id": 7, "m": "wifi.set", "p": {...}}`
Response: `{"id": 7, "r": {...}}` or `{"id": 7, "e": {"code": 3, "msg": "..."}}`
Event (unsolicited): `{"ev": "wifi.scan", "p": {...}}`

| Method           | Auth | Params / result                                             |
|------------------|------|-------------------------------------------------------------|
| `info`           | no   | → fw version, chip, MAC, name, adopted, system id, nonce    |
| `adopt`          | no*  | `{system_id, key}` (only when unadopted)                    |
| `auth`           | no   | `{mac}` = HMAC-SHA256(key, nonce)                           |
| `identify`       | no   | blink LED for N seconds                                     |
| `config.get`     | yes  | → full config (secrets omitted)                             |
| `config.set`     | yes  | partial config object; applied and persisted                |
| `wifi.scan`      | yes  | → list of SSIDs with RSSI / auth mode                       |
| `stats`          | yes  | → uptime, heap, wifi rssi, mqtt state, adv/s, devices seen  |
| `reboot`         | yes  |                                                             |
| `factory_reset`  | yes  |                                                             |

`adopt` and `config.set` return `{"reboot": bool}`. Changing any `wifi.*`,
`mqtt.*` or `ntp.server` key reboots the node about 0.5 s after the response.
Other keys apply immediately.

Config keys: `name`, `pos` (`[x,y,z]` m, mm resolution), `role`, `led`, `wifi.ssid`, `wifi.pass`,
`mqtt.uri`, `mqtt.user`, `mqtt.pass`, `mqtt.prefix`, `scan.interval_ms`,
`scan.window_ms`, `scan.active`, `scan.rssi_min`, `report.period_ms`,
`beacon.interval_ms`, `beacon.tx_dbm`, `ntp.server`.

The node stores its own position, so the hub learns where nodes are from the
node's status messages. No separate registry is needed.

### Security

- **Adoption.** The app generates a random 32-byte system key and a system ID
  the first time it runs. A node that hasn't been adopted accepts `adopt` from
  anyone who can connect (the owner is expected to be holding it). After
  adoption, every method marked "auth" requires an `auth` call on that
  connection first.
- **Auth.** Challenge-response: HMAC-SHA256 over a nonce chosen per
  connection, so the key never goes over the air after adoption.
- **Factory reset.** Hold BOOT for 10 s. This wipes the config and the key.
- **Planned (before v1).** Encrypt the RPC payload with a session key from an
  X25519 key exchange (the node's key published at adoption), so the Wi-Fi
  password and system key can't be sniffed during adoption. Until then, adopt
  and set Wi-Fi in a trusted RF environment.

## MQTT

Prefix default `bletrack`. `<sys>` = system ID, `<node>` = node MAC (12 hex).

| Topic                              | Dir      | Retain | Payload                       |
|------------------------------------|----------|--------|-------------------------------|
| `<p>/<sys>/node/<node>/status`     | node→    | yes    | status JSON (QoS 0, every 30 s); LWT `{"online":false}` |
| `<p>/<sys>/node/<node>/report`     | node→    | no     | report JSON (below)           |
| `<p>/<sys>/node/<node>/cmd`        | →node    | no     | signed RPC request (below)    |
| `<p>/<sys>/node/<node>/rsp`        | node→    | no     | RPC response                  |
| `<p>/<sys>/node/<node>/ota`        | node→    | no     | update progress `{"state","pct","msg"}` |
| `<p>/<sys>/node/<node>/ota/req`    | node→    | no     | chunk request `{"off","len"}` |
| `<p>/<sys>/node/<node>/ota/data`   | →node    | no     | chunk: 4-byte LE offset + data |
| `<p>/<sys>/hub/state`              | hub→     | no     | model, nodes, links, devices (1 Hz) |
| `<p>/<sys>/hub/status`             | hub→     | yes    | `{"online":bool}` (LWT)       |

Report (v1, JSON). A window with many devices is split into several parts with
the same `t`; the last part carries `"end": true`.

```json
{
  "v": 1,
  "t": 1764500000123,          // ms since epoch, window end (SNTP time)
  "w": 1000,                   // window length ms
  "p": 0,                      // part index within the window
  "end": true,                 // only on the last part
  "d": [
    {
      "a": "c0ffee123456",     // address
      "at": 1,                 // 0 public, 1 random
      "n": 9,                  // advertisement count in window
      "r": -67.4,              // mean RSSI dBm
      "rmax": -61,
      "adv": "0201061aff4c00...", // raw adv payload hex, when changed (and every 30 s)
      "rsp": "0d09..."            // scan response hex (active scanning), same rule
    }
  ]
}
```

JSON for v1 so it's easy to debug with `mosquitto_sub`. A compact binary
encoding can be added as `v: 2` if bandwidth turns out to matter.

## Remote management and updates

Adopted nodes are managed over MQTT, so a node only has to be within Bluetooth
range of a computer once, for adoption.

**Signed RPC.** The same methods as the BLE config service, sent on
`.../cmd` as

```json
{"msg": "{\"id\":7,\"m\":\"config.set\",\"p\":{...},\"ts\":1764500000123}",
 "mac": "<hex HMAC-SHA256(system key, msg)>"}
```

The node drops anything with a bad signature, and anything whose `ts` (epoch
ms) isn't strictly greater than the last accepted one or is more than 5
minutes from its SNTP clock (replay protection). Responses go to `.../rsp`.
MQTT itself is unencrypted: run the broker on a trusted network (TLS is
planned).

**OTA.** Two app slots (`partitions.csv`, 2 x 1.9 MB) with bootloader
rollback:

1. `ota.start {"size", "sha256"}` (signed).
2. The node erases the inactive slot and pulls the image in 4 KB chunks:
   request on `.../ota/req`, data on `.../ota/data`. Whoever started the
   update (the app) serves the chunks; no HTTP server or firewall rule needed.
3. SHA-256 must match the signed value; the node switches slots and reboots.
4. The new image has 5 minutes to reach the broker; then it marks itself valid.
   Otherwise the bootloader returns to the previous image.

The flash layout (bootloader + partition table) can only be changed over USB,
so nodes flashed before OTA support need one last USB flash.

## Positioning

jcl-rftrack (`libs/jcl-rftrack`), shared by the app and the hub.

**Propagation model** (dB):

    rssi = P0_tx + gtx_tx + grx_rx - 10 n log10(d) - sum_m L_m * crossings_m

- `P0_tx`: transmitter's RSSI at 1 m: node `tx1m`, iBeacon measured power,
  advertised TX power - 41 dB; unknown for most devices (estimated per cell).
- `gtx` / `grx`: per-node TX / RX gain offsets (boards differ by a few dB).
- `L_m`: loss per crossing, per wall material and per object type, from the
  floorplan / scene (a path crosses an object if its 2D footprint is cut and
  the path is below the object's top at that point).
- Fitted by ridge regression around physical priors (e.g. drywall 3 +/- 2 dB,
  concrete 10 +/- 4, appliance 8 +/- 4) from node-to-node links and
  calibration captures. Unknown calibration beacons get their own P0 term.

**Grid filter.** 20 cm cells over the floorplan (cells outside the walls are
excluded). Per update and device:

- prior = previous posterior, Gaussian-blurred by `speed * sqrt(dt)` (walking
  speed) plus a small uniform floor
- likelihood per cell: Gaussian residuals (sigma 5 dB) for nodes that heard
  the device, with its P0 estimated in closed form per cell (with a prior);
  for online nodes that did *not* hear it, P(predicted RSSI < sensitivity)
- position = posterior mean, error = 1-sigma radius

Nodes are positioned too (from the other nodes), as a live accuracy check.

**Calibration.** Captures of a beacon at known points (app: Calibrate tab)
are stored in `calibration.json` and added to the fit; the app reports the
localisation error at each captured point.

Next: fingerprinting from calibration captures, linking rotating random
addresses, per-room probabilities.

## Desktop app

- C, cimgui (Dear ImGui) with the GLFW + OpenGL3 backend, built with CMake.
- `blelink`: a thin BLE client layer with a C API, one native backend per OS:
  - Linux: BlueZ over D-Bus (C)
  - macOS: CoreBluetooth (Objective-C, one file)
  - Windows: WinRT `Windows.Devices.Bluetooth` (C++/WinRT, one file)
- Live view over MQTT with jcl-mqtt (minimal MQTT 3.1.1, QoS 0, no TLS
  yet).
- Screens: node list (nearby over BLE plus known over MQTT), adopt and
  configure, node stats, live map with floorplan, nodes and devices.

## Repo layout

```
proto/       shared C header: UUIDs, constants, beacon layout
firmware/    ESP-IDF project
app/         desktop app
  blelink/   cross-platform BLE client layer
hub/         positioning daemon
libs/        jcl-* libraries (git submodules)
docs/
```
