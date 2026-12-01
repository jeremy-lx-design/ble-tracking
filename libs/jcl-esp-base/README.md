# jcl-esp-base

Building blocks for fixed-footprint ESP-IDF firmware.

`jcl_no_heap.h` poisons malloc / free / dynamic task creation in your own files, so nothing allocates after init. Also a stable device id (from the Bluetooth MAC) and a delayed restart (let a response or a "restarting" screen go out first).

Part of the jcl libraries (category: ESP firmware). Used by [ble-tracking](https://github.com/jeremy-lx-design/ble-tracking).

## API

- `jcl_no_heap.h`
- `jcl_esp_base.h`

## Dependencies

None.

jcl libraries don't include their dependencies as submodules: the project
using them adds every jcl library it needs, once, side by side.

## Use

```
git submodule add https://github.com/jeremy-lx-design/jcl-esp-base libs/jcl-esp-base
```

ESP-IDF: add the folder to `EXTRA_COMPONENT_DIRS` in your project's CMakeLists.txt and
`REQUIRES jcl-esp-base` in your component.

## License

MIT, see LICENSE.
