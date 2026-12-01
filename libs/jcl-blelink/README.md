# jcl-blelink

Small cross-platform BLE central API in C: scan, connect, write, notify.

Results arrive as events polled from the UI thread. Backends: WinRT (Windows). macOS (CoreBluetooth) and Linux (BlueZ) are stubs for now.

Part of the jcl libraries (category: Desktop). Used by [ble-tracking](https://github.com/jeremy-lx-design/ble-tracking).

## API

- `blelink.h`

## Dependencies

- windowsapp (Windows)

jcl libraries don't include their dependencies as submodules: the project
using them adds every jcl library it needs, once, side by side.

## Use

```
git submodule add https://github.com/jeremy-lx-design/jcl-blelink libs/jcl-blelink
```

CMake (desktop): `add_subdirectory(libs/jcl-blelink)` after its dependencies, then link `jcl_blelink`.

## License

MIT, see LICENSE.
