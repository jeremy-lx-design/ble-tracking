# ble-tracking

Open-source indoor BLE device tracking with ESP32 nodes.

A set of ESP32 nodes passively scan BLE advertisements and report what they
hear over Wi-Fi. A hub combines those reports to estimate where each BLE device
is on a floorplan. Fixed calibration beacons at known positions (including the
nodes themselves) continuously correct the radio propagation model.

Nodes are set up entirely over BLE with a cross-platform desktop app
(Windows / macOS / Linux): adopt a node, give it Wi-Fi credentials, tune its
scanning, and view live positions and node stats.

Planned extra sensors per node: ambient light, temperature / humidity /
pressure, sound level, UWB ranging.

> Status: early design. Nothing usable yet.

## Hardware

- Target: ESP32-C6
- Also supported for development: ESP32-S3

## Layout

| Path          | What                                                         |
|---------------|--------------------------------------------------------------|
| `firmware/`   | Node firmware (ESP-IDF, C)                                   |
| `app/`        | Desktop config + viewer app (C)                              |
| `editor/`     | 3D scene editor: clean up a scanned floorplan, place markers |
| `hub/`        | Report ingest and positioning                                |
| `floorplan/`  | Tools to build a floorplan, e.g. from a phone LiDAR scan     |
| `data/`       | Local, untracked data (scans, floorplans, captures)          |

## Building

With `make` (wraps CMake; Windows: GNU make from Chocolatey / Git for Windows):

```
make app run                 # build and start the desktop app
make editor run-editor SCENE=data/scans/home.scene.json
make all                     # app, scene editor, hub
make firmware                # node firmware (ESP-IDF environment loaded)
make flash PORT=COM4
```

`CONFIG=Debug` builds with a console window for logs (default `Release`).
Or use CMake / ESP-IDF directly:

### Firmware

ESP-IDF 5.5:

```
cd firmware
idf.py set-target esp32c6   # or esp32s3
idf.py build flash monitor
```

### Desktop app and hub

CMake 3.20+ and a C/C++ toolchain, from the repository root. Dependencies
(cJSON, and for the app GLFW + cimgui) are fetched at configure time.

```
cmake -S . -B build
cmake --build build --config Release
```

This builds `bletrack` (the app), `bletrack-scene` (the scene editor) and
`bletrack-hub`. Use `-DBLETRACK_BUILD_APP=OFF -DBLETRACK_BUILD_EDITOR=OFF` to
build only the hub (e.g. on a server).

Windows needs Visual Studio 2022 (C++/WinRT, Windows SDK) for the app's BLE
backend. Linux (BlueZ) and macOS (CoreBluetooth) BLE backends are not written
yet; the hub builds everywhere.

## Using it

1. Flash a node. Its LED blinks blue (not adopted).
2. Open the app. The node shows up under *Nearby nodes*; click it, then
   *Adopt*. The first run of the app creates your system (id + key).
3. *Network* tab: scan, pick your Wi-Fi, enter the password and your MQTT
   broker, *Apply*. The node reboots and connects (LED dim green).
4. In the app's *Live data* section, enter the same broker and *Connect*.
5. Make a floorplan: scan your place with a phone LiDAR app, convert it with
   `floorplan/scan_to_scene.py`, clean it up in `bletrack-scene` and *Export
   plan* (or hand-write one, see `docs/examples/floorplan.json`). Load it in
   the app, then for each node:
   connect to it and use *Map > Place* to click its position (or type it in
   *General*).
6. *Map*, *Devices* and *Links* show live data. *Record* saves every node
   message to a JSONL file in the app's config folder.

Nodes only need to be in Bluetooth range for adoption. After that, *On the
network* in the app lists every node with its firmware version: *Configure*
opens the same settings over MQTT (signed with the system key), and *Update*
/ *Update all* push the firmware selected under *Firmware* over the air
(`firmware/build/bletrack-node.bin`), with automatic rollback if the new image
doesn't come up.

The app runs the tracking engine itself, so no hub is needed to see positions.
Run the hub to publish positions for other consumers:

```
bletrack-hub --broker mqtt://192.168.1.10:1883 --system sys-xxxxxx [--record log.jsonl]
```

It publishes `bletrack/<system>/hub/state` every second (model, nodes,
node-to-node links, devices with positions).

## Calibrating

Nodes hear each other's beacons; with known node positions every node pair is
a calibration sample. The *Links* tab shows each pair's mean / std RSSI, the
distance, the model prediction and the residual.

- Nodes all at the same distance (e.g. an equilateral triangle) calibrate the
  1 m reference (`b`, "offset" fit).
- Nodes at several different distances also fit the path-loss exponent `n`
  ("full" fit).

## Coordinate system

All positions are in meters in one 2D frame (`x`, `y`) with `z` up from the
floor. The floorplan, node positions and calibration points share this frame.

## License

MIT
