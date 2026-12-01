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
| `hub/`        | Report ingest and positioning                                |
| `floorplan/`  | Tools to build a floorplan, e.g. from a phone LiDAR scan     |
| `data/`       | Local, untracked data (scans, floorplans, captures)          |

## Building

### Firmware

ESP-IDF 5.5:

```
cd firmware
idf.py set-target esp32c6   # or esp32s3
idf.py build flash monitor
```

### Desktop app

CMake 3.20+ and a C/C++ toolchain. Dependencies (GLFW, cimgui, cJSON) are
fetched at configure time.

```
cd app
cmake -S . -B build
cmake --build build --config Release
```

Windows needs Visual Studio 2022 (C++/WinRT, Windows SDK). Linux (BlueZ) and
macOS (CoreBluetooth) BLE backends are not written yet.

## Using it

1. Flash a node. Its LED blinks blue (not adopted).
2. Open the app. The node shows up under *Nearby nodes*; click it, then
   *Adopt*. The first run of the app creates your system (id + key).
3. *Network* tab: scan, pick your Wi-Fi, enter the password and your MQTT
   broker, *Apply*. The node reboots and connects (LED dim green).
4. Reports appear on `bletrack/<system>/node/<node>/report`.

## Coordinate system

All positions are in meters in one 2D frame (`x`, `y`) with `z` up from the
floor. The floorplan, node positions and calibration points share this frame.

## License

MIT
