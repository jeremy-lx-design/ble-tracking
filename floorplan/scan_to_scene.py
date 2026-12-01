#!/usr/bin/env python3
"""
scan_to_scene: turn a room scan mesh (phone LiDAR / photogrammetry, in meters)
into a clean, structured scene:

  walls    straight segments with thickness, height and door/window openings
  objects  furniture as boxes (or cylinders), yaw-aligned to the walls, with a
           guessed type to correct later in the app

Writes scene.json (3D, for the app's 3D view/editor), floorplan.json (2D, for
positioning) and an optional debug image.

    python scan_to_scene.py scan.obj --out-dir ../data/scans [--debug plan.png]
"""
import argparse
import json
import math
import os
import sys

import numpy as np
import trimesh
from scipy import ndimage
from sklearn.cluster import DBSCAN

# ---- tunables (meters / degrees) ----
MID_BAND = (1.0, 1.8)        # wall detection slice: above furniture, below cabinets
LOW_BAND = (0.15, 0.85)      # window sill test
VERTICAL_MAX_NZ = 0.25       # |normal.z| below this counts as a vertical surface
DIR_TOL = 10.0               # normal angle tolerance when assigning points to a direction
SURFACE_TOL = 0.04           # point-to-wall-plane distance
BIN = 0.05                   # along-wall occupancy bin
JOIN_GAP = 0.25              # gaps smaller than this are occlusions: join
MIN_WALL = 0.30              # shortest wall segment kept
OPENING = (0.55, 1.80)       # door/window width range
WALL_HIGH_COVER = 0.35       # fraction of a wall's length that must reach above 1.9 m
PAIR_THICK = (0.04, 0.35)    # two opposite faces this far apart are one wall
DEFAULT_THICK = 0.12         # single-sided walls
SNAP = 0.40                  # corner snapping reach


def log(*a):
    print(*a, file=sys.stderr)


# ------------------------------------------------------------------ #
# Loading and leveling                                                #

def up_basis(mesh, up):
    """Rotation (3x3, rows = new X, Y, Z in old coords) making `up` the +Z axis."""
    axes = {"x": [1, 0, 0], "y": [0, 1, 0], "z": [0, 0, 1]}
    if up == "auto":
        n, a = mesh.face_normals, mesh.area_faces
        best, u = -1, None
        for name, v in axes.items():
            for sign in (1, -1):
                area = a[(n @ (np.array(v) * sign)) > 0.9].sum()
                if area > best:
                    best, u = area, np.array(v, float) * sign
        log(f"up axis: {u} (largest upward-facing area {best:.1f} m2 = floor)")
    else:
        sign = -1 if up.startswith("-") else 1
        u = np.array(axes[up.lstrip("-+")], float) * sign
    x = np.array([1.0, 0, 0]) if abs(u[0]) < 0.9 else np.array([0, 1.0, 0])
    x = x - u * (x @ u)
    x /= np.linalg.norm(x)
    y = np.cross(u, x)
    return np.vstack([x, y, u])


def angle_mod180(nx, ny):
    return np.degrees(np.arctan2(ny, nx)) % 180.0


def ang_diff180(a, b):
    d = np.abs((a - b) % 180.0)
    return np.minimum(d, 180.0 - d)


def find_directions(nrm, weights):
    """Dominant wall normal directions (mod 180) from horizontal normals."""
    vert = np.abs(nrm[:, 2]) < VERTICAL_MAX_NZ
    ang = angle_mod180(nrm[vert, 0], nrm[vert, 1])
    h, _ = np.histogram(ang, bins=180, range=(0, 180), weights=weights[vert])
    h = ndimage.gaussian_filter1d(h.astype(float), 1.5, mode="wrap")
    peaks = []
    total = h.sum()
    for i in np.argsort(h)[::-1]:
        # a real wall direction holds a good share of all vertical surface area
        if h[i] < 0.25 * h.max() or h[max(0, i - 3):i + 4].sum() < 0.04 * total:
            break
        if all(ang_diff180(i + 0.5, p) > 8 for p in peaks):
            peaks.append(i + 0.5)
    dirs = []
    for p in peaks:  # refine with a weighted circular mean around the peak
        sel = ang_diff180(ang, p) < 3
        if sel.sum() < 10:
            continue
        a2 = np.radians(ang[sel] * 2)
        m = math.degrees(math.atan2(np.sin(a2).mean(), np.cos(a2).mean())) / 2 % 180
        dirs.append((m, float(h[int(p)])))
    dirs.sort(key=lambda d: -d[1])
    return [d[0] for d in dirs]


# ------------------------------------------------------------------ #
# Walls                                                               #

def runs(occ, max_gap_bins):
    """Runs of True in a boolean array, joining gaps <= max_gap_bins."""
    idx = np.flatnonzero(occ)
    if len(idx) == 0:
        return []
    out, start, prev = [], idx[0], idx[0]
    for i in idx[1:]:
        if i - prev - 1 > max_gap_bins:
            out.append((start, prev + 1))
            start = i
        prev = i
    out.append((start, prev + 1))
    return out


def coverage(t_pts, t0, t1, need):
    """Fraction of BIN-sized bins in [t0, t1) holding >= need points."""
    if t1 - t0 < BIN:
        return 0.0
    nb = int(math.ceil((t1 - t0) / BIN))
    c, _ = np.histogram(t_pts, bins=nb, range=(t0, t0 + nb * BIN))
    return float((c >= need).mean())


def detect_surfaces(P, N, dirs, density, ceiling):
    """Planar vertical surfaces (one side of a wall) as dicts with segments + openings."""
    surfaces = []
    vert = np.abs(N[:, 2]) < VERTICAL_MAX_NZ
    ang = angle_mod180(N[:, 0], N[:, 1])
    z = P[:, 2]
    band_h = MID_BAND[1] - MID_BAND[0]
    bin_need = max(3, int(density * BIN * band_h * 0.15))
    high_lo, high_hi = 1.9, ceiling - 0.15
    head_lo = 2.08 if ceiling > 2.35 else ceiling - 0.25  # above door heads

    for phi in dirs:
        r = math.radians(phi)
        n_hat = np.array([math.cos(r), math.sin(r)])
        e_hat = np.array([-math.sin(r), math.cos(r)])
        on_dir = vert & (ang_diff180(ang, phi) < DIR_TOL)
        s_all = P[:, :2] @ n_hat
        t_all = P[:, :2] @ e_hat
        mid = on_dir & (z > MID_BAND[0]) & (z < MID_BAND[1])
        if mid.sum() < 50:
            continue
        s = s_all[mid]
        lo, hi = s.min() - 0.1, s.max() + 0.1
        nb = int((hi - lo) / 0.01) + 1
        hist, _ = np.histogram(s, bins=nb, range=(lo, lo + nb * 0.01))
        hist = ndimage.gaussian_filter1d(hist.astype(float), 1.5)
        min_support = density * MIN_WALL * band_h * 0.25
        order = np.argsort(hist)[::-1]
        taken = np.zeros(nb, bool)
        for i in order:
            if hist[i] * 3 < min_support / 3 or taken[i]:
                continue
            s0 = lo + (i + 0.5) * 0.01
            near = mid & (np.abs(s_all - s0) < SURFACE_TOL)
            if near.sum() < min_support:
                taken[max(0, i - 3):i + 4] = True
                continue
            taken[max(0, i - 4):i + 5] = True
            s0 = float(np.median(s_all[near]))
            sign = 1.0 if (N[near, :2] @ n_hat).mean() > 0 else -1.0

            t = t_all[near]
            t0, t1 = t.min(), t.max()
            nbt = int(math.ceil((t1 - t0) / BIN)) + 1
            c, _ = np.histogram(t, bins=nbt, range=(t0, t0 + nbt * BIN))
            segs = [(t0 + a * BIN, t0 + b * BIN) for a, b in runs(c >= bin_need, int(JOIN_GAP / BIN))]

            plane = on_dir & (np.abs(s_all - s0) < SURFACE_TOL + 0.02)
            t_high = t_all[plane & (z > high_lo) & (z < high_hi)]
            t_head = t_all[plane & (z > head_lo) & (z < high_hi)]
            t_low = t_all[plane & (z > LOW_BAND[0]) & (z < LOW_BAND[1])]

            # join segments across door/window gaps (wall continues above the gap)
            merged = []
            for a, b in segs:
                if merged:
                    pa, pb, ops = merged[-1]
                    gap = a - pb
                    if OPENING[0] <= gap <= OPENING[1] and coverage(t_head, pb, a, 1) > 0.3:
                        kind = "window" if coverage(t_low, pb, a, 2) > 0.5 else "door"
                        merged[-1] = (pa, b, ops + [{"type": kind, "t0": pb, "t1": a}])
                        continue
                merged.append((a, b, []))

            for a, b, ops in merged:
                if b - a < MIN_WALL:
                    continue
                high = coverage(t_high, a, b, 2)
                surfaces.append({
                    "phi": phi, "s": s0, "sign": sign, "t0": a, "t1": b,
                    "openings": ops, "high": high,
                })
    return surfaces


def pair_walls(surfaces, ceiling):
    walls = []
    used = [False] * len(surfaces)
    for i, A in enumerate(surfaces):
        if used[i]:
            continue
        best, best_j = None, -1
        for j, B in enumerate(surfaces):
            if j == i or used[j] or abs(A["phi"] - B["phi"]) > 1e-6 or A["sign"] == B["sign"]:
                continue
            gap = abs(A["s"] - B["s"])
            if not (PAIR_THICK[0] <= gap <= PAIR_THICK[1]):
                continue
            # the faces must look away from each other (room on both sides)
            if (B["s"] - A["s"]) * A["sign"] > 0:
                continue
            ov = min(A["t1"], B["t1"]) - max(A["t0"], B["t0"])
            if ov < 0.5 * min(A["t1"] - A["t0"], B["t1"] - B["t0"]):
                continue
            if best is None or gap < best:
                best, best_j = gap, j
        if best_j >= 0:
            B = surfaces[best_j]
            used[i] = used[best_j] = True
            walls.append({
                "phi": A["phi"], "s": (A["s"] + B["s"]) / 2, "thickness": abs(A["s"] - B["s"]),
                "t0": min(A["t0"], B["t0"]), "t1": max(A["t1"], B["t1"]),
                "openings": A["openings"] + [o for o in B["openings"]
                                             if not any(abs(o["t0"] - p["t0"]) < 0.3 for p in A["openings"])],
                "sides": 2, "high": max(A["high"], B["high"]),
            })
        else:
            used[i] = True
            walls.append({
                "phi": A["phi"], "s": A["s"] - A["sign"] * DEFAULT_THICK / 2, "thickness": DEFAULT_THICK,
                "t0": A["t0"], "t1": A["t1"], "openings": A["openings"], "sides": 1, "high": A["high"],
            })
    return walls


def merge_collinear(walls):
    """Join pieces of the same (slightly wavy) wall: same direction, close offsets."""
    walls = sorted(walls, key=lambda w: (w["phi"], w["s"], w["t0"]))
    changed = True
    while changed:
        changed = False
        for i in range(len(walls)):
            for j in range(i + 1, len(walls)):
                A, B = walls[i], walls[j]
                if abs(A["phi"] - B["phi"]) > 1e-6 or abs(A["s"] - B["s"]) > 0.12:
                    continue
                gap = max(A["t0"], B["t0"]) - min(A["t1"], B["t1"])
                if gap > 0.6:
                    continue
                la, lb = A["t1"] - A["t0"], B["t1"] - B["t0"]
                ops = A["openings"] + B["openings"]
                if gap > JOIN_GAP:  # a doorway without detected lintel stays a gap
                    continue
                walls[i] = {
                    "phi": A["phi"], "s": (A["s"] * la + B["s"] * lb) / (la + lb),
                    "thickness": max(A["thickness"], B["thickness"]),
                    "t0": min(A["t0"], B["t0"]), "t1": max(A["t1"], B["t1"]),
                    "openings": ops, "sides": max(A["sides"], B["sides"]), "high": max(A["high"], B["high"]),
                }
                del walls[j]
                changed = True
                break
            if changed:
                break
    return [w for w in walls if w["t1"] - w["t0"] >= 0.4]


def wall_endpoints(w):
    r = math.radians(w["phi"])
    n_hat = np.array([math.cos(r), math.sin(r)])
    e_hat = np.array([-math.sin(r), math.cos(r)])
    return n_hat * w["s"] + e_hat * w["t0"], n_hat * w["s"] + e_hat * w["t1"], e_hat


def snap_corners(walls):
    """Extend/trim wall ends to meet neighbouring walls."""
    for _ in range(2):
        for w in walls:
            a, b, e = wall_endpoints(w)
            for end in ("t0", "t1"):
                p = a if end == "t0" else b
                best = None
                for v in walls:
                    if v is w or ang_diff180(v["phi"], w["phi"]) < 20:
                        continue
                    va, vb, ve = wall_endpoints(v)
                    # intersect p + e*x with va + ve*y
                    m = np.array([e, -ve]).T
                    if abs(np.linalg.det(m)) < 1e-6:
                        continue
                    x, y = np.linalg.solve(m, va - p)
                    if abs(x) > SNAP:
                        continue
                    vl = np.linalg.norm(vb - va)
                    if y < -SNAP or y > vl + SNAP:
                        continue
                    if best is None or abs(x) < abs(best):
                        best = x
                if best is not None:
                    w[end] += best
    return walls


# ------------------------------------------------------------------ #
# Objects                                                             #

def classify(w, d, h, cyl):
    area = w * d
    if cyl:
        return "round"
    if h > 1.5:
        return "appliance" if w < 0.95 and d > 0.5 else "cabinet"
    if 0.8 < h <= 1.15 and d < 0.8 and w > 0.8:
        return "counter"
    if 0.25 < h <= 0.7 and area > 2.0:
        return "bed"
    if 0.55 < h <= 1.1 and w > 1.3 and d > 0.65:
        return "sofa"
    if 0.6 < h <= 0.85 and area > 0.4:
        return "table"
    if h <= 1.15 and w < 0.75:
        return "chair"
    return "object"


def fit_circle(xy):
    A = np.c_[2 * xy, np.ones(len(xy))]
    b = (xy ** 2).sum(1)
    c, *_ = np.linalg.lstsq(A, b, rcond=None)
    cx, cy = c[0], c[1]
    r = math.sqrt(max(c[2] + cx * cx + cy * cy, 1e-9))
    res = np.abs(np.hypot(xy[:, 0] - cx, xy[:, 1] - cy) - r)
    ang = np.degrees(np.arctan2(xy[:, 1] - cy, xy[:, 0] - cx))
    spread = len(np.unique((ang // 30).astype(int))) / 12
    return cx, cy, r, float(np.median(res)), spread


def detect_objects(P, N, surfaces, dirs, ceiling):
    floorish = (P[:, 2] < 0.12) | ((N[:, 2] > 0.85) & (P[:, 2] < 0.3))  # floor, rugs, bumps
    keep = ~floorish & (P[:, 2] < ceiling - 0.2)
    for sf in surfaces:
        if sf["high"] < WALL_HIGH_COVER:
            continue  # not a wall: its points belong to an object
        r = math.radians(sf["phi"])
        n_hat = np.array([math.cos(r), math.sin(r)])
        e_hat = np.array([-math.sin(r), math.cos(r)])
        s = P[:, :2] @ n_hat
        t = P[:, :2] @ e_hat
        keep &= ~((np.abs(s - sf["s"]) < 0.07) & (t > sf["t0"] - 0.05) & (t < sf["t1"] + 0.05))
    Q = P[keep]
    if len(Q) == 0:
        return []
    vox = np.unique(np.floor(Q / 0.03).astype(np.int32), axis=0)
    Q = (vox + 0.5) * 0.03
    labels = DBSCAN(eps=0.062, min_samples=8).fit_predict(Q)
    objs = []
    for lab in set(labels) - {-1}:
        C = Q[labels == lab]
        if len(C) < 40:
            continue
        zb, zt = np.percentile(C[:, 2], 1), np.percentile(C[:, 2], 99)
        xy = C[:, :2]
        if np.ptp(xy[:, 0]) < 0.15 and np.ptp(xy[:, 1]) < 0.15:
            continue
        if zt < 0.2:
            continue  # rugs, floor noise
        best = None
        for phi in dirs or [0.0]:
            r = math.radians(phi)
            R = np.array([[math.cos(r), math.sin(r)], [-math.sin(r), math.cos(r)]])
            u = xy @ R.T
            lo, hi = np.percentile(u, 2, axis=0), np.percentile(u, 98, axis=0)
            area = np.prod(hi - lo)
            if best is None or area < best[0]:
                best = (area, phi, lo, hi, R)
        _, phi, lo, hi, R = best
        size = hi - lo
        if size.max() < 0.2:
            continue
        cx, cy, rad, res, spread = fit_circle(xy)
        if rad < 0.8 and res < 0.12 * rad + 0.02 and spread > 0.6 and abs(size[0] - size[1]) < 0.25 * size.max():
            objs.append({
                "type": "round", "shape": "cylinder",
                "center": [round(float(cx), 3), round(float(cy), 3), round(float((zb + zt) / 2), 3)],
                "size": [round(2 * rad, 3), round(2 * rad, 3), round(float(zt - zb), 3)],
                "yaw": 0.0, "points": int(len(C)),
            })
            continue
        for box in decompose(C, phi, R):
            objs.append(box)
    objs.sort(key=lambda o: -o["size"][0] * o["size"][1])
    return objs


def largest_rectangle(grid):
    """Largest all-True axis-aligned rectangle: (area, r0, r1, c0, c1), rows/cols half-open."""
    rows, cols = grid.shape
    heights = np.zeros(cols, int)
    best = (0, 0, 0, 0, 0)
    for r in range(rows):
        heights = np.where(grid[r], heights + 1, 0)
        stack = []
        for c in range(cols + 1):
            h = heights[c] if c < cols else 0
            start = c
            while stack and stack[-1][1] >= h:
                start, sh = stack.pop()
                area = sh * (c - start)
                if area > best[0]:
                    best = (area, r - sh + 1, r + 1, start, c)
            stack.append((start, h))
    return best


def decompose(C, phi, R, cell=0.05, min_area=0.08):
    """Split one cluster's footprint into boxes (L-shaped desks, sofa + table...)."""
    u = C[:, :2] @ R.T
    lo = u.min(0)
    ij = np.floor((u - lo) / cell).astype(int)
    shape = ij.max(0) + 1
    occ = np.zeros(shape, int)
    top = np.full(shape, -1.0)
    np.add.at(occ, (ij[:, 0], ij[:, 1]), 1)
    np.maximum.at(top, (ij[:, 0], ij[:, 1]), C[:, 2])
    filled = ndimage.binary_closing(occ >= 1, iterations=2) | (occ >= 1)
    filled = ndimage.binary_fill_holes(filled)
    top = ndimage.grey_dilation(top, size=3) * filled  # tops for closed-in cells
    total = filled.sum()
    boxes = []
    while filled.sum() > 0.1 * total:
        area, r0, r1, c0, c1 = largest_rectangle(filled)
        if area * cell * cell < min_area:
            break
        filled[r0:r1, c0:c1] = False
        if min(r1 - r0, c1 - c0) * cell < 0.15:
            continue
        t = top[r0:r1, c0:c1]
        t = t[t > 0]
        if len(t) == 0:
            continue
        h_max = float(np.percentile(t, 98))
        h_typ = float(np.median(t))
        sx, sy = (r1 - r0) * cell, (c1 - c0) * cell
        cu = lo + np.array([(r0 + r1) / 2, (c0 + c1) / 2]) * cell
        center = R.T @ cu
        w, d = max(sx, sy), min(sx, sy)
        yaw = phi if sx >= sy else phi + 90
        boxes.append({
            "type": classify(w, d, h_typ, False) if h_max - h_typ < 0.35 else classify(w, d, h_max, False),
            "shape": "box",
            "center": [round(float(center[0]), 3), round(float(center[1]), 3), round(h_max / 2, 3)],
            "size": [round(w, 3), round(d, 3), round(h_max, 3)],
            "yaw": round(float(yaw % 180), 2),
            "points": int(len(C)),
        })
    return boxes


# ------------------------------------------------------------------ #
# Output                                                              #

def r3(v):
    return [round(float(x), 3) for x in v]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("mesh")
    ap.add_argument("--out-dir", default=None, help="default: next to the mesh")
    ap.add_argument("--name", default=None, help="output basename (default: mesh name)")
    ap.add_argument("--up", default="auto", help="auto, x, y, z, -x, -y, -z")
    ap.add_argument("--ceiling", type=float, default=None, help="override ceiling height (m)")
    ap.add_argument("--no-align", action="store_true", help="keep the scan's horizontal orientation")
    ap.add_argument("--debug", default=None, help="write a debug plan image (png)")
    ap.add_argument("--samples", type=int, default=0, help="surface samples (default: from area)")
    args = ap.parse_args()

    mesh = trimesh.load(args.mesh, force="mesh", process=False)
    log(f"{args.mesh}: {len(mesh.vertices)} vertices, {len(mesh.faces)} faces, {mesh.area:.1f} m2")

    R = up_basis(mesh, args.up)
    n_samples = args.samples or int(np.clip(mesh.area * 4000, 2e5, 1.5e6))
    pts, fi = trimesh.sample.sample_surface(mesh, n_samples, seed=1)
    P = pts @ R.T
    N = mesh.face_normals[fi] @ R.T
    density = n_samples / mesh.area

    # floor at z = 0
    upf = N[:, 2] > 0.9
    hist, edges = np.histogram(P[upf, 2], bins=400)
    floor = edges[hist.argmax()] + (edges[1] - edges[0]) / 2
    P[:, 2] -= floor
    dn = N[:, 2] < -0.9
    if args.ceiling:
        ceiling = args.ceiling
    elif dn.sum() > 200:
        hz = P[dn, 2]
        hz = hz[hz > 2.0]
        ceiling = float(np.percentile(hz, 50)) if len(hz) > 100 else float(np.percentile(P[:, 2], 99.5))
    else:
        ceiling = float(np.percentile(P[:, 2], 99.5))
    log(f"floor at {floor:.3f} (scan units), ceiling {ceiling:.2f} m")

    dirs = find_directions(N, np.ones(len(N)))
    rot = 0.0
    if dirs and not args.no_align:
        rot = dirs[0]  # main wall normal -> +x
        c, s = math.cos(math.radians(-rot)), math.sin(math.radians(-rot))
        Rz = np.array([[c, -s, 0], [s, c, 0], [0, 0, 1]])
        P = P @ Rz.T
        N = N @ Rz.T
        R = Rz @ R
        dirs = [(d - rot) % 180 for d in dirs]
    # translate so the plan starts near the origin
    off = np.array([np.percentile(P[:, 0], 0.5), np.percentile(P[:, 1], 0.5), 0.0])
    P -= off
    log("wall directions (normal, deg):", [round(d, 1) for d in dirs])

    surfaces = detect_surfaces(P, N, dirs, density, ceiling)
    wall_surfs = [s for s in surfaces if s["high"] >= WALL_HIGH_COVER]
    log(f"{len(surfaces)} vertical surfaces, {len(wall_surfs)} reach above 1.9 m (walls)")
    walls = snap_corners(merge_collinear(pair_walls(wall_surfs, ceiling)))
    objects = detect_objects(P, N, surfaces, dirs, ceiling)
    log(f"{len(walls)} walls, {sum(len(w['openings']) for w in walls)} openings, {len(objects)} objects")

    # 4x4 transform: original mesh coords -> scene coords
    T = np.eye(4)
    T[:3, :3] = R
    T[:3, 3] = -(np.array([0, 0, floor]) @ np.eye(3)) - off
    T[2, 3] = -floor
    T[0, 3], T[1, 3] = -off[0], -off[1]

    scene = {
        "version": 1, "units": "m",
        "source": {"mesh": os.path.basename(args.mesh), "transform": [r3(row) for row in T]},
        "ceiling": round(ceiling, 3),
        "walls": [], "objects": [], "markers": [],
    }
    fp = {"units": "m", "walls": [], "rooms": [], "calibration_points": []}
    for i, w in enumerate(walls):
        a, b, e = wall_endpoints(w)
        mat = "concrete" if w["sides"] == 1 else "drywall"
        ops = []
        for o in sorted(w["openings"], key=lambda o: o["t0"]):
            ops.append({"type": o["type"], "from": round(o["t0"] - w["t0"], 3), "to": round(o["t1"] - w["t0"], 3),
                        "bottom": 0.0 if o["type"] == "door" else 0.9,
                        "top": 2.05 if o["type"] == "door" else 2.1})
        scene["walls"].append({
            "id": f"w{i + 1}", "a": r3(a), "b": r3(b), "thickness": round(w["thickness"], 3),
            "height": round(ceiling, 3), "material": mat, "sides": w["sides"], "openings": ops,
        })
        # 2D: split walls at doors, windows become glass segments
        cur = 0.0
        L = w["t1"] - w["t0"]
        for o in ops:
            if o["from"] > cur + 0.02:
                fp["walls"].append({"a": r3(a + e * cur), "b": r3(a + e * o["from"]), "material": mat})
            if o["type"] == "window":
                fp["walls"].append({"a": r3(a + e * o["from"]), "b": r3(a + e * o["to"]), "material": "glass"})
            cur = o["to"]
        if L > cur + 0.02:
            fp["walls"].append({"a": r3(a + e * cur), "b": r3(b), "material": mat})
    for i, o in enumerate(objects):
        o = dict(o)
        o.pop("points", None)
        scene["objects"].append({"id": f"o{i + 1}", **o})

    out_dir = args.out_dir or os.path.dirname(os.path.abspath(args.mesh))
    name = args.name or os.path.splitext(os.path.basename(args.mesh))[0]
    os.makedirs(out_dir, exist_ok=True)
    sp = os.path.join(out_dir, f"{name}.scene.json")
    fpp = os.path.join(out_dir, f"{name}.floorplan.json")
    with open(sp, "w") as f:
        json.dump(scene, f, indent=1)
    with open(fpp, "w") as f:
        json.dump(fp, f, indent=1)
    log("wrote", sp)
    log("wrote", fpp)

    if args.debug:
        draw_debug(args.debug, P, scene)


def draw_debug(path, P, scene):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from matplotlib.patches import Circle, Polygon

    fig, ax = plt.subplots(1, 2, figsize=(22, 11))
    band = (P[:, 2] > MID_BAND[0]) & (P[:, 2] < MID_BAND[1])
    low = (P[:, 2] > 0.1) & (P[:, 2] < 1.0)
    ax[0].scatter(P[band, 0], P[band, 1], s=0.15, c="0.75")
    ax[0].scatter(P[low, 0], P[low, 1], s=0.05, c="tab:orange", alpha=0.15)
    ax[0].set_title("scan (slice gray, furniture orange) + extraction")
    ax[1].set_title("clean scene")
    colors = {"bed": "#7aa6d8", "sofa": "#d89a7a", "table": "#c8b06a", "chair": "#9ac87a", "cabinet": "#a08ac8",
              "counter": "#8ac8c0", "appliance": "#c88aa8", "round": "#d8d07a", "object": "#aaaaaa"}
    for k, a in enumerate(ax):
        for w in scene["walls"]:
            A, B = np.array(w["a"][:2]), np.array(w["b"][:2])
            e = (B - A) / max(np.linalg.norm(B - A), 1e-9)
            n = np.array([-e[1], e[0]]) * w["thickness"] / 2
            poly = [A + n, B + n, B - n, A - n]
            a.add_patch(Polygon(poly, closed=True, fc="#333" if k else "none", ec="red" if not k else "#333", lw=1.2))
            for o in w["openings"]:
                p0, p1 = A + e * o["from"], A + e * o["to"]
                c = "tab:green" if o["type"] == "door" else "tab:cyan"
                a.plot([p0[0], p1[0]], [p0[1], p1[1]], color=c, lw=4 if k else 2.5, solid_capstyle="butt")
        for o in scene["objects"]:
            c = colors.get(o["type"], "#aaa")
            cx, cy = o["center"][:2]
            if o["shape"] == "cylinder":
                a.add_patch(Circle((cx, cy), o["size"][0] / 2, fc=c if k else "none", ec="k" if k else c, lw=1))
            else:
                r = math.radians(o["yaw"])
                ex, ey = np.array([math.cos(r), math.sin(r)]), np.array([-math.sin(r), math.cos(r)])
                hw, hd = o["size"][0] / 2, o["size"][1] / 2
                C = np.array([cx, cy])
                poly = [C + ex * hw + ey * hd, C - ex * hw + ey * hd, C - ex * hw - ey * hd, C + ex * hw - ey * hd]
                a.add_patch(Polygon(poly, closed=True, fc=c if k else "none", ec="k" if k else c, lw=1))
            if k:
                a.text(cx, cy, o["type"], fontsize=7, ha="center", va="center")
        a.set_aspect("equal")
        a.grid(True, alpha=0.25)
        a.autoscale()
    fig.tight_layout()
    fig.savefig(path, dpi=75)
    log("wrote", path)


if __name__ == "__main__":
    main()
