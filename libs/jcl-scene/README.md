# jcl-scene

Scene files (walls, openings, typed objects, markers) and their 2D floorplan view.

Load / save the editable 3D scene, export a floorplan, and load floorplans (walls split at doors, windows as glass, objects and markers) for positioning. `tools/scan_to_scene.py` turns a room scan mesh (e.g. phone LiDAR) into a structured scene.

Part of the jcl libraries (category: Scene). Used by [ble-tracking](https://github.com/jeremy-lx-design/ble-tracking).

## API

- `jcl_scene.h`
- `jcl_floorplan.h`

## Dependencies

- cJSON; Python + trimesh etc. for the scan tool

jcl libraries don't include their dependencies as submodules: the project
using them adds every jcl library it needs, once, side by side.

## Use

```
git submodule add https://github.com/jeremy-lx-design/jcl-scene libs/jcl-scene
```

CMake (desktop): `add_subdirectory(libs/jcl-scene)` after its dependencies, then link `jcl_scene`.

## License

MIT, see LICENSE.
