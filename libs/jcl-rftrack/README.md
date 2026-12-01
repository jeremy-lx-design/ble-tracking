# jcl-rftrack

Indoor RF positioning from RSSI.

Per-link statistics, a propagation model fitted around physical priors (walls by material, objects by type, per-node gains) from node-to-node links, anchors and calibration captures, a Bayesian grid filter with link memory and evidence weighting, and identity linking across rotating random addresses.

Part of the jcl libraries (category: Tracking). Used by [ble-tracking](https://github.com/jeremy-lx-design/ble-tracking).

## API

- `jcl_rftrack.h`

## Dependencies

- [jcl-scene](https://github.com/jeremy-lx-design/jcl-scene), [jcl-ble-decode](https://github.com/jeremy-lx-design/jcl-ble-decode)
- cJSON

jcl libraries don't include their dependencies as submodules: the project
using them adds every jcl library it needs, once, side by side.

## Use

```
git submodule add https://github.com/jeremy-lx-design/jcl-rftrack libs/jcl-rftrack
```

CMake (desktop): `add_subdirectory(libs/jcl-rftrack)` after its dependencies, then link `jcl_rftrack`.

## License

MIT, see LICENSE.
