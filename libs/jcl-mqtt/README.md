# jcl-mqtt

Minimal blocking MQTT 3.1.1 client for desktop apps and services.

Connect (with last will), subscribe, publish (QoS 0), and a loop call that dispatches incoming messages. Plain sockets, Windows / macOS / Linux. On ESP-IDF use esp-mqtt instead (see jcl-esp-connect).

Part of the jcl libraries (category: Foundations). Used by [ble-tracking](https://github.com/jeremy-lx-design/ble-tracking).

## API

- `jcl_mqtt.h`

## Dependencies

None.

jcl libraries don't include their dependencies as submodules: the project
using them adds every jcl library it needs, once, side by side.

## Use

```
git submodule add https://github.com/jeremy-lx-design/jcl-mqtt libs/jcl-mqtt
```

CMake (desktop): `add_subdirectory(libs/jcl-mqtt)` after its dependencies, then link `jcl_mqtt`.

## License

MIT, see LICENSE.
