# jcl-ota

Pull-based firmware updates over any message transport, with SHA-256 verification, a board check and bootloader rollback.

Device side (ESP-IDF): the device asks for 4 KB chunks through a transport you provide, verifies the SHA-256, refuses images built for another board (a descriptor embedded in every image right after esp_app_desc_t), and rolls back if the new image doesn't confirm itself in time. Registers an `ota.start` method with jcl-devrpc. Host side: load an ESP-IDF image (version, project, board, SHA-256) and answer chunk requests.

Part of the jcl libraries (category: Device management). Used by [ble-tracking](https://github.com/jeremy-lx-design/ble-tracking).

## API

- `jcl_ota.h (device)`
- `jcl_ota_host.h (host)`
- `jcl_ota_image.h (both)`

## Dependencies

- [jcl-devrpc](https://github.com/jeremy-lx-design/jcl-devrpc), [jcl-esp-base](https://github.com/jeremy-lx-design/jcl-esp-base) (device)
- ESP-IDF app_update / esp_partition / mbedtls (device)

jcl libraries don't include their dependencies as submodules: the project
using them adds every jcl library it needs, once, side by side.

## Use

```
git submodule add https://github.com/jeremy-lx-design/jcl-ota libs/jcl-ota
```

ESP-IDF: add the folder to `EXTRA_COMPONENT_DIRS` in your project's CMakeLists.txt and
`REQUIRES jcl-ota` in your component.

CMake (desktop): `add_subdirectory(libs/jcl-ota)` after its dependencies, then link `jcl_ota_host`.

## License

MIT, see LICENSE.
