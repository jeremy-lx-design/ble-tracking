# jcl-fonts

Monospace bitmap fonts (Spleen 8x16, 12x24, 16x32), ASCII, as C tables.

Small enough for microcontrollers, used by jcl-esp-displays. `tools/bdf2c.py` regenerates the tables from Spleen BDF files.

Part of the jcl libraries (category: Foundations). Used by [ble-tracking](https://github.com/jeremy-lx-design/ble-tracking).

## API

- `jcl_fonts.h`

## Dependencies

- Spleen fonts (BSD-2-Clause, see third_party/spleen)

jcl libraries don't include their dependencies as submodules: the project
using them adds every jcl library it needs, once, side by side.

## Use

```
git submodule add https://github.com/jeremy-lx-design/jcl-fonts libs/jcl-fonts
```

ESP-IDF: add the folder to `EXTRA_COMPONENT_DIRS` in your project's CMakeLists.txt and
`REQUIRES jcl-fonts` in your component.

CMake (desktop): `add_subdirectory(libs/jcl-fonts)` after its dependencies, then link `jcl_fonts`.

## License

MIT, see LICENSE. Third-party parts keep their own licenses (see third_party/).
