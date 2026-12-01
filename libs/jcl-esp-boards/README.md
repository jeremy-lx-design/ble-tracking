# jcl-esp-boards

Board profiles: pins, capabilities and probing for optional parts.

A Kconfig board choice (Espressif DevKitC with RGB LED, Waveshare ESP32-S3-AMOLED-1.91), the board's pins, capabilities found at boot (LED, button, screen, touch), the shared I2C bus and touch input. `boards/<id>.defaults` holds each board's sdkconfig fragment (flash size, PSRAM): add it to SDKCONFIG_DEFAULTS.

Part of the jcl libraries (category: ESP firmware). Used by [ble-tracking](https://github.com/jeremy-lx-design/ble-tracking).

## API

- `jcl_board.h`

## Dependencies

- [jcl-esp-base](https://github.com/jeremy-lx-design/jcl-esp-base)
- ESP-IDF gpio / i2c drivers

jcl libraries don't include their dependencies as submodules: the project
using them adds every jcl library it needs, once, side by side.

## Use

```
git submodule add https://github.com/jeremy-lx-design/jcl-esp-boards libs/jcl-esp-boards
```

ESP-IDF: add the folder to `EXTRA_COMPONENT_DIRS` in your project's CMakeLists.txt and
`REQUIRES jcl-esp-boards` in your component.

## License

MIT, see LICENSE.
