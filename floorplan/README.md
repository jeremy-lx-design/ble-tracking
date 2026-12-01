# floorplan

Tools to build the floorplan / 3D scene the app and positioning use.

## scan_to_scene.py

Turns a room scan mesh (OBJ / PLY / GLB, in meters, e.g. from a phone LiDAR
app) into a clean, structured scene instead of a mushy mesh:

- **walls**: straight segments with thickness and height, snapped to the
  room's dominant directions (not just 90°), joined at corners
- **openings**: doors (gap with wall above) and windows (wall above and below)
- **objects**: furniture as wall-aligned boxes (L-shapes split into several)
  or cylinders, with a guessed type to correct in the app

```
pip install -r requirements.txt
python scan_to_scene.py ../data/scans/home.obj --debug ../data/scans/home.png
```

Outputs, next to the mesh (or `--out-dir`):

| File                  | What                                                   |
|-----------------------|--------------------------------------------------------|
| `<name>.scene.json`   | 3D scene: walls, openings, objects, markers, and the transform from mesh to scene coordinates |
| `<name>.floorplan.json` | 2D plan for the app's map and positioning (walls split at doors, windows as glass) |
| `--debug <png>`       | scan slice vs. extraction, and the clean result        |

Options: `--up auto|x|y|z|-x|-y|-z` (auto picks the axis with the most
upward-facing area, i.e. the floor), `--ceiling M`, `--no-align` (keep the
scan's orientation instead of aligning the main walls to x).

### How it works

1. Level: floor = most common height of upward-facing surfaces → z = 0.
2. Directions: histogram of horizontal surface normals → dominant wall angles.
3. Walls: in the 1.0–1.8 m slice, planar surfaces per direction; a surface is a
   wall only if it also reaches above 1.9 m (furniture fronts don't). Two
   opposite faces 4–35 cm apart become one wall with that thickness; pieces of
   a wavy wall are merged; ends are snapped to neighbouring walls.
4. Openings: gaps of 0.55–1.8 m in a wall with wall above them.
5. Objects: what's left above the floor, clustered (DBSCAN on 3 cm voxels),
   footprint rasterised and decomposed into rectangles; round clusters become
   cylinders. Type is guessed from size and height.

Then open `<name>.scene.json` in `bletrack-scene` (drag the file onto the
window, or pass it on the command line) to fix labels, walls and openings, add
calibration / node markers, and *Export plan* to regenerate the floorplan.

Scans of your own place stay in `data/` (git-ignored).
