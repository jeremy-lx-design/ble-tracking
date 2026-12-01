# jcl-json

Allocation-free JSON writer and a reader over jsmn tokens.

Writes into a caller-provided buffer (overflow is flagged, never written past), numbers as integers or fixed point (no floats, so no allocating dtoa). The reader is a thin layer over jsmn tokens in a caller-provided array. Made for firmware that must not allocate after init.

Part of the jcl libraries (category: Foundations). Used by [ble-tracking](https://github.com/jeremy-lx-design/ble-tracking).

## API

- `jcl_json.h`
- `jsmn.h`

## Dependencies

- jsmn (MIT, vendored)

jcl libraries don't include their dependencies as submodules: the project
using them adds every jcl library it needs, once, side by side.

## Use

```
git submodule add https://github.com/jeremy-lx-design/jcl-json libs/jcl-json
```

ESP-IDF: add the folder to `EXTRA_COMPONENT_DIRS` in your project's CMakeLists.txt and
`REQUIRES jcl-json` in your component.

CMake (desktop): `add_subdirectory(libs/jcl-json)` after its dependencies, then link `jcl_json`.

## License

MIT, see LICENSE. Third-party parts keep their own licenses (see third_party/).
