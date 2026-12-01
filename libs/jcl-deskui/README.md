# jcl-deskui

Desktop UI bootstrap: Dear ImGui (cimgui) + GLFW + OpenGL 3.

A DPI-aware window, the dark style and a frame loop with init / frame / shutdown hooks.

Part of the jcl libraries (category: Desktop). Used by [ble-tracking](https://github.com/jeremy-lx-design/ble-tracking).

## API

- `jcl_deskui.h`

## Dependencies

- cimgui + Dear ImGui (GLFW and OpenGL3 backends); GLFW; OpenGL

jcl libraries don't include their dependencies as submodules: the project
using them adds every jcl library it needs, once, side by side.

## Use

```
git submodule add https://github.com/jeremy-lx-design/jcl-deskui libs/jcl-deskui
```

CMake (desktop): `add_subdirectory(libs/jcl-deskui)` after its dependencies, then link `jcl_deskui`.

## License

MIT, see LICENSE.
