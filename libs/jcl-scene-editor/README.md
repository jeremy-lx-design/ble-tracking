# jcl-scene-editor

3D scene editor for jcl-scene files.

Draw and edit walls with doors and windows, typed objects (boxes, cylinders) and markers over an optional reference mesh (OBJ), then save the scene and export the floorplan. An application: builds the `jcl-scene-editor` executable.

Part of the jcl libraries (category: Scene). Used by [ble-tracking](https://github.com/jeremy-lx-design/ble-tracking).

## Dependencies

- [jcl-scene](https://github.com/jeremy-lx-design/jcl-scene)
- cimgui + GLFW + OpenGL 3

jcl libraries don't include their dependencies as submodules: the project
using them adds every jcl library it needs, once, side by side.

## Use

```
git submodule add https://github.com/jeremy-lx-design/jcl-scene-editor libs/jcl-scene-editor
```

CMake (desktop): `add_subdirectory(libs/jcl-scene-editor)` after its dependencies, then link `jcl-scene-editor`.

## License

MIT, see LICENSE.
