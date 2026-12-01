# jcl-ble-decode

Decoders for what BLE devices broadcast.

Apple Continuity and Find My: device type and model (AirTag, AirPods, iPhone / iPad / Mac, ...), battery levels, activity, separated-from-owner, and a fingerprint to follow devices across rotating addresses.

Part of the jcl libraries (category: Tracking). Used by [ble-tracking](https://github.com/jeremy-lx-design/ble-tracking).

## API

- `jcl_apple.h`

## Dependencies

None.

jcl libraries don't include their dependencies as submodules: the project
using them adds every jcl library it needs, once, side by side.

## Use

```
git submodule add https://github.com/jeremy-lx-design/jcl-ble-decode libs/jcl-ble-decode
```

ESP-IDF: add the folder to `EXTRA_COMPONENT_DIRS` in your project's CMakeLists.txt and
`REQUIRES jcl-ble-decode` in your component.

CMake (desktop): `add_subdirectory(libs/jcl-ble-decode)` after its dependencies, then link `jcl_ble_decode`.

## License

MIT, see LICENSE.
