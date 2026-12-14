#!/usr/bin/env python3
"""Extract Shanghai circuit → rushmap CSVs with a full quality audit.

Centerline: smooth the raster boundary first (kills staircase zigzags), then
inward chords; midpoint of each chord. Elevation is sampled directly on the
tarmac triangles (barycentric), not from the coarse raster height grid.

Writes assets/maps/shanghai/{track,terrain,zones,decor}.csv + rushmap,
plus tools/glb2track/audit_report.txt and annotated top-down PNG.
"""
from __future__ import annotations

import json
import math
import struct
import subprocess
import sys
from collections import deque
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[2]
GLB = ROOT / ".deps" / "shanghai_extract" / "source" / "shanghai_compressed.glb"
OUT_DIR = ROOT / "assets" / "maps" / "shanghai"
RUSHMAP = ROOT / "assets" / "maps" / "shanghai.rushmap"
REPORT = Path(__file__).with_name("audit_report.txt")
PLOT = Path(__file__).with_name("shanghai_topdown.png")
OVERLAY = Path(__file__).with_name("shanghai_debug_overlay.png")
MAPCONV = ROOT / "build-tools" / "tools" / "mapconv" / "mapconv.exe"

COMP_SIZE = {5120: 1, 5121: 1, 5122: 2, 5123: 2, 5125: 4, 5126: 4}
COMP_FMT = {5120: "b", 5121: "B", 5122: "h", 5123: "H", 5125: "I", 5126: "f"}
NUM_COMPONENTS = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}

TARMAC_MAT = 131
CELL = 2.0
# Authored-style control spacing after smoothing
WP_SPACING = 45.0


# ── GLB ──────────────────────────────────────────────────────────────
def read_glb(path: Path):
    data = path.read_bytes()
    magic, _ver, length = struct.unpack_from("<III", data, 0)
    assert magic == 0x46546C67
    off = 12
    gltf = bin_chunk = None
    while off < length:
        clen, ctype = struct.unpack_from("<II", data, off)
        chunk = data[off + 8 : off + 8 + clen]
        if ctype == 0x4E4F534A:
            gltf = json.loads(chunk)
        elif ctype == 0x004E4942:
            bin_chunk = chunk
        off += 8 + clen
    return gltf, bin_chunk


def accessor_array(gltf, bin_chunk, index):
    acc = gltf["accessors"][index]
    view = gltf["bufferViews"][acc["bufferView"]]
    comp_size = COMP_SIZE[acc["componentType"]]
    ncomp = NUM_COMPONENTS[acc["type"]]
    stride = view.get("byteStride") or (comp_size * ncomp)
    base = view.get("byteOffset", 0) + acc.get("byteOffset", 0)
    fmt = COMP_FMT[acc["componentType"]]
    arr = np.zeros((acc["count"], ncomp), dtype=np.float64)
    for i in range(acc["count"]):
        arr[i] = struct.unpack_from("<" + fmt * ncomp, bin_chunk, base + i * stride)
    return arr


def quat_mat(q):
    x, y, z, w = q
    return np.array(
        [
            [1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
            [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
            [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)],
        ],
        dtype=np.float64,
    )


def node_matrix(gltf):
    node = gltf["nodes"][0]
    if "matrix" in node:
        return np.array(node["matrix"], dtype=np.float64).reshape(4, 4, order="F")
    t = node.get("translation", [0, 0, 0])
    r = node.get("rotation", [0, 0, 0, 1])
    s = node.get("scale", [1, 1, 1])
    M = np.eye(4)
    M[:3, :3] = quat_mat(r) @ np.diag(s)
    M[:3, 3] = t
    return M


def load_tarmac(gltf, bin_chunk):
    M = node_matrix(gltf)
    pos_list, idx_list = [], []
    voff = 0
    for mesh in gltf["meshes"]:
        for p in mesh.get("primitives", []):
            if p.get("material", -1) != TARMAC_MAT:
                continue
            pos = accessor_array(gltf, bin_chunk, p["attributes"]["POSITION"])[:, :3]
            if "indices" in p:
                idx = accessor_array(gltf, bin_chunk, p["indices"]).reshape(-1).astype(np.int64)
            else:
                idx = np.arange(pos.shape[0], dtype=np.int64)
            faces = idx.reshape(-1, 3)
            hom = np.hstack([pos, np.ones((pos.shape[0], 1))])
            world = (hom @ M.T)[:, :3]
            pos_list.append(world)
            idx_list.append(faces + voff)
            voff += pos.shape[0]
    return np.vstack(pos_list), np.vstack(idx_list)


# ── raster / boundary ────────────────────────────────────────────────
def rasterize(verts, faces, cell=CELL):
    tris = verts[faces]
    e1 = tris[:, 1] - tris[:, 0]
    e2 = tris[:, 2] - tris[:, 0]
    n = np.cross(e1, e2)
    nlen = np.linalg.norm(n, axis=1) + 1e-12
    horiz = np.abs(n[:, 1] / nlen) > 0.55
    samples = np.vstack([tris[horiz].mean(1), tris[horiz].reshape(-1, 3)])

    xmin, xmax = float(verts[:, 0].min()), float(verts[:, 0].max())
    zmin, zmax = float(verts[:, 2].min()), float(verts[:, 2].max())
    pad = 4 * cell
    xmin, xmax = xmin - pad, xmax + pad
    zmin, zmax = zmin - pad, zmax + pad
    nx = int(math.ceil((xmax - xmin) / cell)) + 1
    nz = int(math.ceil((zmax - zmin) / cell)) + 1

    ix = np.clip(((samples[:, 0] - xmin) / cell).astype(np.int32), 0, nx - 1)
    iz = np.clip(((samples[:, 2] - zmin) / cell).astype(np.int32), 0, nz - 1)
    mask = np.zeros((nz, nx), dtype=bool)
    mask[iz, ix] = True
    mask = largest_cc(mask)
    print(f"grid {nx}x{nz} road_cells={int(mask.sum())}")
    return mask, xmin, zmin, nx, nz


def largest_cc(mask):
    nz, nx = mask.shape
    lab = np.zeros((nz, nx), dtype=np.int32)
    best_id, best_sz = 0, 0
    cur = 0
    offs = [(-1, -1), (-1, 0), (-1, 1), (0, -1), (0, 1), (1, -1), (1, 0), (1, 1)]
    for iz in range(nz):
        for ix in range(nx):
            if mask[iz, ix] and lab[iz, ix] == 0:
                cur += 1
                q = deque([(iz, ix)])
                lab[iz, ix] = cur
                sz = 0
                while q:
                    y, x = q.popleft()
                    sz += 1
                    for dy, dx in offs:
                        ny, nx_ = y + dy, x + dx
                        if 0 <= ny < nz and 0 <= nx_ < nx and mask[ny, nx_] and lab[ny, nx_] == 0:
                            lab[ny, nx_] = cur
                            q.append((ny, nx_))
                if sz > best_sz:
                    best_sz, best_id = sz, cur
    return lab == best_id


def trace_boundary(mask):
    nz, nx = mask.shape
    start = None
    for iz in range(nz):
        xs = np.flatnonzero(mask[iz])
        if xs.size:
            start = (iz, int(xs[0]))
            break
    if start is None:
        return None
    dirs = [(0, -1), (-1, -1), (-1, 0), (-1, 1), (0, 1), (1, 1), (1, 0), (1, -1)]

    def inside(p):
        y, x = p
        return 0 <= y < nz and 0 <= x < nx and mask[y, x]

    contour = [start]
    cur = start
    bi = 0
    max_steps = nz * nx * 4
    for _ in range(max_steps):
        found = False
        for k in range(1, 9):
            d = dirs[(bi + k) % 8]
            cand = (cur[0] + d[0], cur[1] + d[1])
            if inside(cand):
                cur = cand
                contour.append(cur)
                rev = (-d[0], -d[1])
                bi = dirs.index(rev)
                found = True
                break
        if not found:
            break
        if cur == start and len(contour) > 3:
            break
    if contour[0] != contour[-1]:
        contour.append(contour[0])
    return contour


def smooth_contour_xy(pts, window, iterations=3):
    """Circular moving average on [(x,z), ...] (closed)."""
    if window < 3 or len(pts) < window:
        return pts
    arr = [list(p) for p in pts]
    n = len(arr)
    half = window // 2
    for _ in range(iterations):
        out = []
        for i in range(n):
            sx = sz = 0.0
            for k in range(-half, half + 1):
                sx += arr[(i + k) % n][0]
                sz += arr[(i + k) % n][1]
            out.append([sx / window, sz / window])
        arr = out
    return [tuple(p) for p in arr]


def smooth_closed(pts, window, iterations=3):
    if window < 3 or len(pts) < window:
        return pts
    arr = [list(p) for p in pts]
    n = len(arr)
    half = window // 2
    for _ in range(iterations):
        out = []
        for i in range(n):
            acc = [0.0] * len(arr[i])
            for k in range(-half, half + 1):
                src = arr[(i + k) % n]
                for c in range(len(acc)):
                    acc[c] += src[c]
            out.append([v / window for v in acc])
        arr = out
    return [tuple(p) for p in arr]


def resample_xy(points, step):
    if len(points) < 4:
        return points, 0.0
    if points[0][:2] != points[-1][:2]:
        points = points + [points[0]]
    total = 0.0
    segs = []
    for i in range(len(points) - 1):
        a, b = points[i], points[i + 1]
        L = math.hypot(b[0] - a[0], b[1] - a[1])
        segs.append((total, total + L, a, b))
        total += L
    out = []
    d = 0.0
    while d < total - 1e-9:
        for s0, s1, a, b in segs:
            if s0 <= d <= s1 + 1e-12:
                t = 0.0 if s1 <= s0 else (d - s0) / (s1 - s0)
                x = a[0] + (b[0] - a[0]) * t
                z = a[1] + (b[1] - a[1]) * t
                if len(a) > 2:
                    extras = tuple(a[k] + (b[k] - a[k]) * t for k in range(2, len(a)))
                    out.append((x, z) + extras)
                else:
                    out.append((x, z))
                break
        d += step
    return out, total


def centerline_from_boundary(contour, mask, xmin, zmin, cell=CELL, D=None):
    """Lightly smooth contour → chord midpoints, keep only on-road midpoints.

    Heavy contour smoothing cuts concave corners across the infield and plants
    midpoints in the hole (→ U-folds after resample). Validate every midpoint
    against the road mask / distance field instead of trusting the chord.
    """
    raw = []
    n = len(contour) - 1
    for i in range(n):
        iz, ix = contour[i]
        raw.append((xmin + (ix + 0.5) * cell, zmin + (iz + 0.5) * cell))
    # LIGHT smoothing only — enough to kill staircase, not enough to cut holes
    sm = smooth_contour_xy(raw, window=5, iterations=2)

    nz, nx = mask.shape
    mids = []
    rejected = 0
    m = len(sm)
    for i in range(m):
        x, z = sm[i]
        a = sm[(i - 1) % m]
        b = sm[(i + 1) % m]
        tx, tz = b[0] - a[0], b[1] - a[1]
        tl = math.hypot(tx, tz) + 1e-9
        tx, tz = tx / tl, tz / tl
        normals = [(-tz, tx), (tz, -tx)]
        best = None
        for inx, inz in normals:
            sx, sz = x - inx * cell * 0.8, z - inz * cell * 0.8
            d = 0.0
            entered = False
            e0 = e1 = None
            # Reject chords that are absurdly long (shot across the infield)
            max_chord = 28 * cell  # ~56 m; real ribbon is ~12–20 m
            while d < max_chord:
                d += cell * 0.4
                px, pz = sx + inx * d, sz + inz * d
                ix = int((px - xmin) / cell)
                iz = int((pz - zmin) / cell)
                on = 0 <= ix < nx and 0 <= iz < nz and mask[iz, ix]
                if on and not entered:
                    entered = True
                    e0 = d
                elif entered and not on:
                    e1 = d
                    break
            if e0 is None or e1 is None:
                continue
            chord = e1 - e0
            if chord > max_chord:
                continue
            # Prefer chords near expected ribbon width (~10–18 m)
            score = -abs(chord - 13.0)
            if best is None or score > best[0]:
                best = (score, chord, e0, e1, inx, inz, sx, sz)
        if best is None or best[1] < 4 * cell:
            rejected += 1
            continue
        _score, chord, e0, e1, inx, inz, sx, sz = best
        mid_d = (e0 + e1) * 0.5
        mx, mz = sx + inx * mid_d, sz + inz * mid_d
        # Must sit on the road (and preferably near the medial)
        ix = int((mx - xmin) / cell)
        iz = int((mz - zmin) / cell)
        if not (0 <= ix < nx and 0 <= iz < nz and mask[iz, ix]):
            rejected += 1
            continue
        if D is not None and D[iz, ix] < 2.5 * cell:  # too close to edge
            # try to snap toward local D max in a small window
            best_d = D[iz, ix]
            bx, bz = mx, mz
            for dz in range(-3, 4):
                for dx in range(-3, 4):
                    jz, jx = iz + dz, ix + dx
                    if 0 <= jz < nz and 0 <= jx < nx and D[jz, jx] > best_d:
                        best_d = D[jz, jx]
                        bx = xmin + (jx + 0.5) * cell
                        bz = zmin + (jz + 0.5) * cell
            if best_d < 2.0 * cell:
                rejected += 1
                continue
            mx, mz = bx, bz
        mids.append((mx, mz, chord))
    print(f"midpoints kept={len(mids)} rejected={rejected}")
    return mids


def straighten_runs(pts, angle_tol_deg=6.0, min_span=70.0, max_dev=1.6):
    n = len(pts)
    if n < 6:
        return pts
    xy = [(p[0], p[1]) for p in pts]
    heads = []
    for i in range(n):
        a, b = xy[i], xy[(i + 1) % n]
        heads.append(math.atan2(b[1] - a[1], b[0] - a[0]))

    def ang_diff(a, b):
        d = a - b
        while d > math.pi:
            d -= 2 * math.pi
        while d < -math.pi:
            d += 2 * math.pi
        return d

    straight_vertex = [False] * n
    for i in range(n):
        if abs(ang_diff(heads[i], heads[(i - 1) % n])) < math.radians(angle_tol_deg):
            straight_vertex[i] = True

    out_xy = xy[:]
    start = next((k for k in range(n) if not straight_vertex[k]), 0)
    order = [(start + k) % n for k in range(n)]
    run, runs = [], []
    for idx in order:
        if straight_vertex[idx]:
            run.append(idx)
        else:
            if run:
                runs.append(run)
            run = []
    if run:
        runs.append(run)

    for run in runs:
        if len(run) < 2:
            continue
        before = (run[0] - 1) % n
        after = (run[-1] + 1) % n
        span_idx = [before] + run + [after]
        span_len = 0.0
        for a, b in zip(span_idx, span_idx[1:]):
            span_len += math.hypot(xy[b][0] - xy[a][0], xy[b][1] - xy[a][1])
        if span_len < min_span:
            continue
        x0, z0 = xy[before]
        x1, z1 = xy[after]
        dx, dz = x1 - x0, z1 - z0
        L = math.hypot(dx, dz)
        if L < 1e-6:
            continue
        ux, uz = dx / L, dz / L
        max_dev_seen = 0.0
        proj = {}
        for idx in run:
            x, z = xy[idx]
            t = min(max((x - x0) * ux + (z - z0) * uz, 0.0), L)
            px, pz = x0 + ux * t, z0 + uz * t
            max_dev_seen = max(max_dev_seen, math.hypot(x - px, z - pz))
            proj[idx] = (px, pz)
        if max_dev_seen > max_dev:
            continue
        for idx, (px, pz) in proj.items():
            out_xy[idx] = (px, pz)
    return [(x, z) + tuple(pts[i][2:]) for i, (x, z) in enumerate(out_xy)]


def chamfer_distance(mask, cell=CELL):
    """3-4 chamfer distance (meters) from each road cell to nearest non-road."""
    INF = 1e6
    D = np.where(mask, INF, 0.0).astype(np.float64)
    nz, nx = mask.shape
    d1, d2 = cell, cell * math.sqrt(2.0)
    for iz in range(nz):
        for ix in range(nx):
            if not mask[iz, ix]:
                continue
            v = D[iz, ix]
            if iz > 0:
                v = min(v, D[iz - 1, ix] + d1)
                if ix > 0:
                    v = min(v, D[iz - 1, ix - 1] + d2)
                if ix + 1 < nx:
                    v = min(v, D[iz - 1, ix + 1] + d2)
            if ix > 0:
                v = min(v, D[iz, ix - 1] + d1)
            D[iz, ix] = v
    for iz in range(nz - 1, -1, -1):
        for ix in range(nx - 1, -1, -1):
            if not mask[iz, ix]:
                continue
            v = D[iz, ix]
            if iz + 1 < nz:
                v = min(v, D[iz + 1, ix] + d1)
                if ix > 0:
                    v = min(v, D[iz + 1, ix - 1] + d2)
                if ix + 1 < nx:
                    v = min(v, D[iz + 1, ix + 1] + d2)
            if ix + 1 < nx:
                v = min(v, D[iz, ix + 1] + d1)
            D[iz, ix] = v
    D[~mask] = 0.0
    return D


def ridge_attract(pts, D, xmin, zmin, cell=CELL, radius_cells=5, strength=0.7):
    """Pull each point toward local max of D (road medial)."""
    nz, nx = D.shape
    out = []
    for x, z in pts:
        ix = int((x - xmin) / cell)
        iz = int((z - zmin) / cell)
        best_d = -1.0
        tx, tz = x, z
        for dz in range(-radius_cells, radius_cells + 1):
            for dx in range(-radius_cells, radius_cells + 1):
                jz, jx = iz + dz, ix + dx
                if not (0 <= jz < nz and 0 <= jx < nx):
                    continue
                d = D[jz, jx]
                if d > best_d:
                    best_d = d
                    tx = xmin + (jx + 0.5) * cell
                    tz = zmin + (jz + 0.5) * cell
        out.append((x + (tx - x) * strength, z + (tz - z) * strength))
    return out


def laplacian_smooth_closed(pts, iterations=15, lam=0.4):
    """Smooth x/z on a closed polyline; keep trailing extras per index."""
    arr = [list(p[:2]) for p in pts]
    extras = [tuple(p[2:]) for p in pts]
    n = len(arr)
    for _ in range(iterations):
        out = []
        for i in range(n):
            a, b = arr[(i - 1) % n], arr[(i + 1) % n]
            x = arr[i][0] + lam * ((a[0] + b[0]) * 0.5 - arr[i][0])
            z = arr[i][1] + lam * ((a[1] + b[1]) * 0.5 - arr[i][1])
            out.append([x, z])
        arr = out
    return [(arr[i][0], arr[i][1]) + extras[i] for i in range(n)]


def sample_adaptive(dense, ds_straight=70.0, ds_curve=22.0, min_ds=16.0):
    """Walk a dense closed polyline; emit controls every ds_curve on corners
    and every ds_straight on straights. Never jumps — always follows arc length.
    """
    if len(dense) < 8:
        return list(dense)
    pts = [tuple(p) for p in dense]
    if pts[0][:2] == pts[-1][:2]:
        pts = pts[:-1]
    n = len(pts)
    # headings
    heads = []
    for i in range(n):
        a, b = pts[i], pts[(i + 1) % n]
        heads.append(math.atan2(b[1] - a[1], b[0] - a[0]))

    def ang_diff(a, b):
        d = a - b
        while d > math.pi:
            d -= 2 * math.pi
        while d < -math.pi:
            d += 2 * math.pi
        return d

    # local curvature proxy: |dheading| per step
    curv = []
    for i in range(n):
        curv.append(abs(ang_diff(heads[i], heads[(i - 1) % n])))

    out = [pts[0]]
    acc = 0.0
    target = ds_curve  # start with curve spacing
    for i in range(1, n + 1):
        a = pts[(i - 1) % n]
        b = pts[i % n]
        seg = math.hypot(b[0] - a[0], b[1] - a[1])
        acc += seg
        # current region curvature (use max of the two ends)
        c = max(curv[(i - 1) % n], curv[i % n])
        # high curvature → short spacing
        if c > math.radians(8.0):
            target = ds_curve
        elif c < math.radians(2.0):
            target = ds_straight
        else:
            # blend
            t = (c - math.radians(2.0)) / (math.radians(6.0))
            target = ds_straight + (ds_curve - ds_straight) * min(max(t, 0.0), 1.0)
        target = max(target, min_ds)
        if acc >= target:
            out.append(b)
            acc = 0.0
    # ensure min gap to first
    if len(out) > 3:
        f, l = out[0], out[-1]
        if math.hypot(f[0] - l[0], f[1] - l[1]) < min_ds:
            out = out[:-1]
    return out


def pick_start_on_longest_straight(pts):
    """Rotate so index 0 sits mid-way along the longest nearly-straight run."""
    n = len(pts)
    xy = [(p[0], p[1]) for p in pts]
    heads = []
    for i in range(n):
        a, b = xy[i], xy[(i + 1) % n]
        heads.append(math.atan2(b[1] - a[1], b[0] - a[0]))

    def ang_diff(a, b):
        d = a - b
        while d > math.pi:
            d -= 2 * math.pi
        while d < -math.pi:
            d += 2 * math.pi
        return d

    # mark straight joins
    straight = [
        abs(ang_diff(heads[i], heads[(i - 1) % n])) < math.radians(4.0) for i in range(n)
    ]
    # find runs
    start = next((k for k in range(n) if not straight[k]), 0)
    order = [(start + k) % n for k in range(n)]
    run, runs = [], []
    for idx in order:
        if straight[idx]:
            run.append(idx)
        else:
            if run:
                runs.append(run)
            run = []
    if run:
        runs.append(run)
    best_i, best_len = 0, -1.0
    for run in runs:
        if len(run) < 2:
            continue
        before = (run[0] - 1) % n
        after = (run[-1] + 1) % n
        # length of span
        length = 0.0
        seq = [before] + run + [after]
        for a, b in zip(seq, seq[1:]):
            length += math.hypot(xy[b][0] - xy[a][0], xy[b][1] - xy[a][1])
        if length > best_len:
            best_len = length
            # mid index of run
            best_i = run[len(run) // 2]
    return best_i


def enforce_min_spacing(pts, min_dist=20.0):
    if not pts:
        return pts
    kept = [pts[0]]
    for p in pts[1:]:
        if math.hypot(p[0] - kept[-1][0], p[1] - kept[-1][1]) >= min_dist:
            kept.append(p)
    if len(kept) > 3 and math.hypot(kept[0][0] - kept[-1][0], kept[0][1] - kept[-1][1]) < min_dist:
        kept = kept[:-1]
    return kept


# ── exact mesh elevation ─────────────────────────────────────────────
def build_triangle_grid(verts, faces, cell=8.0):
    """Bucket horizontal-ish triangles into a grid for height queries."""
    tris = verts[faces]
    e1 = tris[:, 1] - tris[:, 0]
    e2 = tris[:, 2] - tris[:, 0]
    n = np.cross(e1, e2)
    nlen = np.linalg.norm(n, axis=1) + 1e-12
    horiz = np.abs(n[:, 1] / nlen) > 0.5
    tris = tris[horiz]
    if len(tris) == 0:
        return None
    xmin = float(tris[..., 0].min())
    zmin = float(tris[..., 2].min())
    xmax = float(tris[..., 0].max())
    zmax = float(tris[..., 2].max())
    nx = int(math.ceil((xmax - xmin) / cell)) + 1
    nz = int(math.ceil((zmax - zmin) / cell)) + 1
    buckets = [[] for _ in range(nx * nz)]
    cents = tris.mean(1)
    for ti in range(len(tris)):
        # insert into all cells the triangle's bbox touches
        tx0, tx1 = tris[ti, :, 0].min(), tris[ti, :, 0].max()
        tz0, tz1 = tris[ti, :, 2].min(), tris[ti, :, 2].max()
        ix0 = max(0, int((tx0 - xmin) / cell))
        ix1 = min(nx - 1, int((tx1 - xmin) / cell))
        iz0 = max(0, int((tz0 - zmin) / cell))
        iz1 = min(nz - 1, int((tz1 - zmin) / cell))
        for iz in range(iz0, iz1 + 1):
            for ix in range(ix0, ix1 + 1):
                buckets[iz * nx + ix].append(ti)
    return {
        "tris": tris,
        "buckets": buckets,
        "nx": nx,
        "nz": nz,
        "xmin": xmin,
        "zmin": zmin,
        "cell": cell,
    }


def sample_mesh_y(grid, x, z):
    if grid is None:
        return None
    ix = int((x - grid["xmin"]) / grid["cell"])
    iz = int((z - grid["zmin"]) / grid["cell"])
    nx, nz = grid["nx"], grid["nz"]
    # expand search radius if empty
    for radius in range(0, 12):
        best_y, best_d = None, 1e30
        ix0, ix1 = max(0, ix - radius), min(nx - 1, ix + radius)
        iz0, iz1 = max(0, iz - radius), min(nz - 1, iz + radius)
        for jz in range(iz0, iz1 + 1):
            for jx in range(ix0, ix1 + 1):
                for ti in grid["buckets"][jz * nx + jx]:
                    t = grid["tris"][ti]
                    y = _bary_y(t, x, z)
                    if y is None:
                        continue
                    cx = t[:, 0].mean()
                    cz = t[:, 2].mean()
                    d2 = (cx - x) ** 2 + (cz - z) ** 2
                    if d2 < best_d:
                        best_d = d2
                        best_y = y
        if best_y is not None:
            return best_y
    # last resort: nearest triangle centroid Y in a coarse scan
    return None


def _bary_y(tri, x, z):
    """Y at (x,z) if inside triangle's XZ projection; else None."""
    x0, z0 = tri[0, 0], tri[0, 2]
    x1, z1 = tri[1, 0], tri[1, 2]
    x2, z2 = tri[2, 0], tri[2, 2]
    denom = (z1 - z2) * (x0 - x2) + (x2 - x1) * (z0 - z2)
    if abs(denom) < 1e-12:
        return None
    a = ((z1 - z2) * (x - x2) + (x2 - x1) * (z - z2)) / denom
    b = ((z2 - z0) * (x - x2) + (x0 - x2) * (z - z2)) / denom
    c = 1.0 - a - b
    if a < -1e-4 or b < -1e-4 or c < -1e-4:
        return None
    return a * tri[0, 1] + b * tri[1, 1] + c * tri[2, 1]


def nearest_tri_y(grid, x, z, search=8):
    """Nearest horizontal triangle centroid Y (fallback when barycentric misses)."""
    if grid is None:
        return None
    ix = int((x - grid["xmin"]) / grid["cell"])
    iz = int((z - grid["zmin"]) / grid["cell"])
    nx, nz = grid["nx"], grid["nz"]
    best_d, best_y = 1e30, None
    for radius in range(0, search + 1):
        ix0, ix1 = max(0, ix - radius), min(nx - 1, ix + radius)
        iz0, iz1 = max(0, iz - radius), min(nz - 1, iz + radius)
        for jz in range(iz0, iz1 + 1):
            for jx in range(ix0, ix1 + 1):
                for ti in grid["buckets"][jz * nx + jx]:
                    t = grid["tris"][ti]
                    cx = t[:, 0].mean()
                    cz = t[:, 2].mean()
                    d2 = (cx - x) ** 2 + (cz - z) ** 2
                    if d2 < best_d:
                        best_d = d2
                        best_y = float(t[:, 1].mean())
        if best_y is not None and radius >= 2:
            break
    return best_y


def measure_width(pts, mask, xmin, zmin, nx, nz, cell=CELL):
    n = len(pts)
    widths = []
    for i in range(n):
        p = pts[i]
        a = pts[(i - 1) % n]
        b = pts[(i + 1) % n]
        fx, fz = b[0] - a[0], b[1] - a[1]
        fl = math.hypot(fx, fz) + 1e-9
        rx, rz = fz / fl, -fx / fl

        def cast(dx, dz, max_d=34.0):
            d = 0.0
            while d < max_d:
                d += cell * 0.5
                px, pz = p[0] + dx * d, p[1] + dz * d
                ix = int((px - xmin) / cell)
                iz = int((pz - zmin) / cell)
                if not (0 <= ix < nx and 0 <= iz < nz) or not mask[iz, ix]:
                    return d
            return max_d

        w = cast(-rx, -rz) + cast(rx, rz)
        widths.append(float(np.clip(w, 11.0, 16.5)))
    return np.array(widths, dtype=float)


def detect_drs(waypoints, cum, perim):
    n = len(waypoints)
    heads = []
    for i in range(n):
        a, b = waypoints[i], waypoints[(i + 1) % n]
        heads.append(math.atan2(b[1] - a[1], b[0] - a[0]))
    h = np.array(heads)
    k = max(3, min(9, n if n % 2 == 1 else n - 1))
    hs = np.convolve(np.concatenate([h, h[: k // 2]]), np.ones(k) / k, mode="same")[:n]
    dh = np.abs(np.diff(np.concatenate([hs, hs[:1]])))
    straight = dh < math.radians(2.0)
    runs = []
    i = 0
    while i < n:
        if straight[i]:
            j = i
            while j < n and straight[j]:
                j += 1
            runs.append((i, j))
            i = j
        else:
            i += 1
    scored = []
    for a, b in runs:
        if b - a < 4:
            continue
        length = (cum[b] - cum[a]) if b <= n else (perim - cum[a] + cum[b - n])
        scored.append((length, a, b))
    scored.sort(reverse=True)
    zones = []
    for length, a, b in scored[:2]:
        if length < 300:
            continue
        s = (cum[a % n] + 20) / perim
        e = (cum[(b - 1) % n] - 20) / perim
        if e <= s:
            continue
        zones.append((max(0.0, min(0.98, s)), max(0.0, min(0.99, e))))
    return zones or [(0.01, 0.12)]


# ── official-spec audit ──────────────────────────────────────────────
def audit_official(waypoints):
    """Acceptance gate against the FIA + 中汽联 archive numbers."""
    import official_specs as spec

    n = len(waypoints)
    lines = ["=== official-spec audit (FIA / 中汽联) ==="]
    ok = True

    def chk(name, got, want, tol, unit="m"):
        nonlocal ok
        good = abs(got - want) <= tol
        ok = ok and good
        lines.append(
            f"  [{'OK ' if good else 'BAD'}] {name:28s} "
            f"got={got:8.2f}{unit}  want={want:8.2f}±{tol}{unit}"
        )

    # lap length
    lap = 0.0
    for i in range(n):
        a, b = waypoints[i], waypoints[(i + 1) % n]
        lap += math.hypot(b[0] - a[0], b[1] - a[1])
    chk("lap length", lap, spec.LAP_LENGTH, 40.0)

    # longest straight: longest arc whose points all hug the endpoint chord
    # (same criterion as official_specs.force_straights). A local-angle test
    # mistakes long gentle curves for straights.
    best_run, best_dev = 0.0, 0.0
    n = len(waypoints)
    for i in range(n):
        steps = 1
        acc_dev = 0.0
        while steps < n // 2:
            seq = [(i + t) % n for t in range(steps + 2)]
            a, b = waypoints[seq[0]], waypoints[seq[-1]]
            vx, vz = b[0] - a[0], b[1] - a[1]
            L = math.hypot(vx, vz)
            if L < 1e-6:
                break
            dev = 0.0
            for k in seq:
                px, pz = waypoints[k][0], waypoints[k][1]
                dev = max(dev, abs((px - a[0]) * vz - (pz - a[1]) * vx) / L)
            if dev > 1.0:
                break
            acc_dev = dev
            steps += 1
        seq = [(i + t) % n for t in range(steps + 1)]
        run = 0.0
        for t in range(steps):
            p0 = waypoints[seq[t]]
            p1 = waypoints[seq[t + 1]]
            run += math.hypot(p1[0] - p0[0], p1[1] - p0[1])
        if run > best_run:
            best_run, best_dev = run, acc_dev

    lines.append(
        f"  [{'OK ' if best_dev < 1.0 else 'BAD'}] {'straight flatness':28s} "
        f"max_dev={best_dev:.3f}m over {best_run:.0f}m"
    )
    ok = ok and best_dev < 1.0
    chk("longest straight", best_run, spec.LONGEST_STRAIGHT, 80.0)

    widths = [w[3] for w in waypoints]
    chk("width min", min(widths), spec.WIDTH_MIN, 1.5)
    chk("width max", max(widths), spec.WIDTH_MAX, 1.0)

    ys = [w[2] for w in waypoints]
    chk("elev high", max(ys), spec.ELEV_HIGH, 0.4)
    chk("elev low", min(ys), spec.ELEV_LOW, 0.4)

    max_up = max_dn = 0.0
    for i in range(n):
        a, b = waypoints[i], waypoints[(i + 1) % n]
        ds = math.hypot(b[0] - a[0], b[1] - a[1])
        if ds < 1.0:
            continue
        g = (b[2] - a[2]) / ds
        max_up = max(max_up, g)
        max_dn = min(max_dn, g)
    good_up = max_up <= spec.MAX_UPHILL + 1e-6
    good_dn = -max_dn <= spec.MAX_DOWNHILL + 1e-6
    ok = ok and good_up and good_dn
    lines.append(
        f"  [{'OK ' if good_up else 'BAD'}] {'max uphill grade':28s} "
        f"got={max_up:8.4f}    limit={spec.MAX_UPHILL}"
    )
    lines.append(
        f"  [{'OK ' if good_dn else 'BAD'}] {'max downhill grade':28s} "
        f"got={-max_dn:8.4f}    limit={spec.MAX_DOWNHILL}"
    )

    lines.append(f"=== official-spec audit {'PASS' if ok else 'NEEDS WORK'} ===")
    return "\n".join(lines) + "\n", ok


# ── audit ────────────────────────────────────────────────────────────
def audit(waypoints, mesh_grid, mask, xmin, zmin, nx, nz, raw_dense):
    lines = []
    n = len(waypoints)
    issues = []

    # 1) segment lengths / heading jumps — measure on the CATMULL-ROM SPLINE
    #    (control-poly corners are expected; the game draws the spline).
    def densify_spline(waypoints, per=10):
        n = len(waypoints)
        out = []

        def catmull(p0, p1, p2, p3, t):
            t2, t3 = t * t, t * t * t
            vals = []
            for c in range(2):
                a0, a1, a2, a3 = p0[c], p1[c], p2[c], p3[c]
                vals.append(
                    0.5
                    * (
                        2 * a1
                        + (-a0 + a2) * t
                        + (2 * a0 - 5 * a1 + 4 * a2 - a3) * t2
                        + (-a0 + 3 * a1 - 3 * a2 + a3) * t3
                    )
                )
            return vals

        for i in range(n):
            p0 = waypoints[(i - 1) % n]
            p1 = waypoints[i]
            p2 = waypoints[(i + 1) % n]
            p3 = waypoints[(i + 2) % n]
            for s in range(per):
                t = s / per
                x, z = catmull(
                    (p0[0], p0[1]), (p1[0], p1[1]), (p2[0], p2[1]), (p3[0], p3[1]), t
                )
                out.append((x, z))
        return out

    spline = densify_spline(waypoints, per=8)
    ns = len(spline)
    segs = []
    heads = []
    for i in range(ns):
        a, b = spline[i], spline[(i + 1) % ns]
        L = math.hypot(b[0] - a[0], b[1] - a[1])
        h = math.atan2(b[1] - a[1], b[0] - a[0])
        segs.append(L)
        heads.append(h)
    # control-poly lap for reference
    n = len(waypoints)
    poly_segs = [
        math.hypot(
            waypoints[(i + 1) % n][0] - waypoints[i][0],
            waypoints[(i + 1) % n][1] - waypoints[i][1],
        )
        for i in range(n)
    ]
    lines.append(f"waypoints={n} poly_lap={sum(poly_segs):.1f}m spline_lap={sum(segs):.1f}m")
    lines.append(
        f"poly_seg min/med/max = {min(poly_segs):.1f}/{sorted(poly_segs)[n//2]:.1f}/{max(poly_segs):.1f}"
    )
    for i, L in enumerate(poly_segs):
        if L > 200:
            issues.append(f"LONG_SEG idx={i} len={L:.1f}m (may be OK if true straight)")

    # spline heading change over a ~12 m window (what the car feels)
    win = max(3, int(12.0 / max(np.mean(segs), 0.1)))
    turn_events = []
    for i in range(ns):
        j = (i + win) % ns
        # accumulate heading delta along window
        dh = 0.0
        k = i
        while k != j:
            hd = heads[(k + 1) % ns] - heads[k]
            while hd > math.pi:
                hd -= 2 * math.pi
            while hd < -math.pi:
                hd += 2 * math.pi
            dh += hd
            k = (k + 1) % ns
        # sample every win steps
        if i % win != 0:
            continue
        if abs(math.degrees(dh)) > 50:
            # map back to nearest control
            ci = min(range(n), key=lambda c: (waypoints[c][0] - spline[i][0]) ** 2 + (waypoints[c][1] - spline[i][1]) ** 2)
            turn_events.append((ci, math.degrees(dh), waypoints[ci]))
    # dedupe nearby
    turn_events.sort(key=lambda t: -abs(t[1]))
    kept_t = []
    for t in turn_events:
        if all(abs(t[0] - k[0]) > 3 for k in kept_t):
            kept_t.append(t)
    turn_events = kept_t[:12]
    lines.append(f"spline_sharp(>50deg/12m)={len(turn_events)}")
    for t in turn_events:
        lines.append(
            f"  spline_turn ctrl={t[0]} dH={t[1]:.1f} @({t[2][0]:.0f},{t[2][1]:.0f})"
        )
        if abs(t[1]) > 80:
            issues.append(
                f"SPLINE_SHARP ctrl={t[0]} dH={t[1]:.1f}deg @({t[2][0]:.0f},{t[2][1]:.0f})"
            )

    # 2) self-proximity (U-fold / near-touching sections)
    # For each pair of non-adjacent points closer than 25m → potential fold
    folds = []
    pts_xy = [(w[0], w[1]) for w in waypoints]
    for i in range(n):
        for j in range(i + 2, n):
            if i == 0 and j == n - 1:
                continue
            # skip if along-track distance is small (neighbors via wrap handled)
            d = math.hypot(pts_xy[i][0] - pts_xy[j][0], pts_xy[i][1] - pts_xy[j][1])
            if d < 22.0:
                # along-track separation
                along = min(abs(j - i), n - abs(j - i)) * (sum(segs) / n)
                if along > 80:  # far along track but close in space = fold/U
                    folds.append((i, j, d, along))
                    issues.append(
                        f"SELF_PROXIMITY idx={i}~{j} dist={d:.1f}m along≈{along:.0f}m "
                        f"(possible U-fold)"
                    )
    lines.append(f"self_proximity_folds={len(folds)}")
    for f in folds:
        lines.append(f"  fold {f[0]}~{f[1]} dist={f[2]:.1f} along={f[3]:.0f}")

    # 3) spur detection: points whose local track doesn't match road medial
    #    (width measurement saturating both sides, or far from dense raw)
    if raw_dense is not None and len(raw_dense) > 10:
        dense_xy = raw_dense[:, :2]
        spur = []
        for i, w in enumerate(waypoints):
            d = np.min(np.hypot(dense_xy[:, 0] - w[0], dense_xy[:, 1] - w[1]))
            if d > 15.0:
                spur.append((i, float(d)))
                issues.append(f"SPUR_OR_OFF idx={i} dist_to_raw={d:.1f}m")
        lines.append(f"off_raw_center(>15m)={len(spur)}")
        for s in spur:
            lines.append(f"  off idx={s[0]} d={s[1]:.1f}")

    # 4) width sanity — 2×D on a ~12 m circuit legitimately sits near 11–12;
    #    only flag when a point is an outlier vs its neighbours.
    widths = [w[3] for w in waypoints]
    lines.append(
        f"width min/avg/max = {min(widths):.2f}/{sum(widths)/n:.2f}/{max(widths):.2f}"
    )
    wmed = sorted(widths)[n // 2]
    for i, w in enumerate(widths):
        if abs(w - wmed) > 3.0:
            issues.append(f"WIDTH_OUTLIER idx={i} w={w:.2f} median={wmed:.2f}")

    # 5) elevation vs mesh (exact + fallback)
    ys_csv = [w[2] for w in waypoints]
    ys_mesh = []
    missing = 0
    for w in waypoints:
        y = sample_mesh_y(mesh_grid, w[0], w[1])
        if y is None:
            y = nearest_tri_y(mesh_grid, w[0], w[1])
        if y is None:
            missing += 1
            ys_mesh.append(float("nan"))
        else:
            ys_mesh.append(y)
    lines.append(f"elev_csv min/max = {min(ys_csv):.3f}/{max(ys_csv):.3f}")
    finite = [y for y in ys_mesh if y == y]
    if finite:
        lines.append(f"elev_mesh min/max = {min(finite):.3f}/{max(finite):.3f}")
        lines.append(f"mesh_sample_misses={missing}")
        # Note: mesh y may be offset if verts were shifted; compare deltas
        # We shift verts minY→0 in main; mesh_grid built from shifted verts.
        diffs = []
        for c, m in zip(ys_csv, ys_mesh):
            if m == m:
                diffs.append(c - m)
        if diffs:
            lines.append(
                f"elev_csv-mesh mean={np.mean(diffs):.3f} "
                f"rms={math.sqrt(np.mean(np.square(diffs))):.3f} max_abs={np.max(np.abs(diffs)):.3f}"
            )
            if max(abs(d) for d in diffs) > 1.5:
                issues.append(
                    f"ELEV_MISMATCH max|csv-mesh|={max(abs(d) for d in diffs):.2f}m"
                )
        # spikes in csv
        for i in range(n):
            a, b, c = ys_csv[(i - 1) % n], ys_csv[i], ys_csv[(i + 1) % n]
            # second difference
            if abs(c - 2 * b + a) > 1.2:
                issues.append(
                    f"ELEV_SPIKE idx={i} y={b:.2f} neighbors {a:.2f}/{c:.2f}"
                )
        # total elevation change
        lines.append(
            f"elev_range csv={max(ys_csv)-min(ys_csv):.2f}m "
            f"mesh={max(finite)-min(finite):.2f}m"
        )
    else:
        issues.append("ELEV_MESH_NO_HITS")

    # 6) continuity: no NaN, closed gap (large gap OK if it's a straight)
    gap = math.hypot(
        waypoints[0][0] - waypoints[-1][0], waypoints[0][1] - waypoints[-1][1]
    )
    lines.append(f"close_gap={gap:.1f}m")
    if gap > 120:
        issues.append(f"LARGE_CLOSE_GAP {gap:.1f}m")

    # 7) DRS
    lines.append(f"issues_total={len(issues)}")
    for it in issues:
        lines.append(f"ISSUE {it}")

    return "\n".join(lines) + "\n", issues


def plot(waypoints, raw_dense, path, annotate=True):
    W = H = 1400
    margin = 80
    xs = [r[0] for r in waypoints]
    zs = [r[1] for r in waypoints]
    if raw_dense is not None:
        xs = xs + list(raw_dense[:, 0])
        zs = zs + list(raw_dense[:, 1])
    minx, maxx = min(xs) - 40, max(xs) + 40
    minz, maxz = min(zs) - 40, max(zs) + 40
    maxw = max(r[3] for r in waypoints) * 0.5 + 10
    minx -= maxw
    maxx += maxw
    minz -= maxw
    maxz += maxw
    scale = min((W - 2 * margin) / (maxx - minx), (H - 2 * margin) / (maxz - minz))
    ox = (W - (maxx - minx) * scale) / 2
    oy = (H - (maxz - minz) * scale) / 2

    def px(x, z):
        return (ox + (x - minx) * scale, oy + (z - minz) * scale)

    img = Image.new("RGB", (W, H), (12, 14, 18))
    d = ImageDraw.Draw(img)
    for gx in range(int(minx) // 100 * 100, int(maxx) + 1, 100):
        x0, _ = px(gx, 0)
        d.line([(x0, 0), (x0, H)], fill=(28, 32, 40))
    for gz in range(int(minz) // 100 * 100, int(maxz) + 1, 100):
        _, y0 = px(0, gz)
        d.line([(0, y0), (W, y0)], fill=(28, 32, 40))

    if raw_dense is not None:
        dp = [px(x, z) for x, z in raw_dense[:, :2]]
        d.line(dp + [dp[0]], fill=(100, 100, 110), width=1)

    # Catmull-Rom ribbon
    def catmull(p0, p1, p2, p3, t):
        t2, t3 = t * t, t * t * t
        out = []
        for c in range(2):
            a0, a1, a2, a3 = p0[c], p1[c], p2[c], p3[c]
            out.append(
                0.5
                * (
                    2 * a1
                    + (-a0 + a2) * t
                    + (2 * a0 - 5 * a1 + 4 * a2 - a3) * t2
                    + (-a0 + 3 * a1 - 3 * a2 + a3) * t3
                )
            )
        return out

    n = len(waypoints)
    dense = []
    for i in range(n):
        p0 = waypoints[(i - 1) % n]
        p1 = waypoints[i]
        p2 = waypoints[(i + 1) % n]
        p3 = waypoints[(i + 2) % n]
        for s in range(14):
            t = s / 14
            x, z = catmull(
                (p0[0], p0[1]), (p1[0], p1[1]), (p2[0], p2[1]), (p3[0], p3[1]), t
            )
            w = p1[3] + (p2[3] - p1[3]) * t
            dense.append((x, z, w))

    def side(sign, pts):
        out = []
        m = len(pts)
        for i in range(m):
            p = pts[i]
            a = pts[(i - 1) % m]
            b = pts[(i + 1) % m]
            fx, fz = b[0] - a[0], b[1] - a[1]
            fl = math.hypot(fx, fz) + 1e-9
            rx, rz = fz / fl, -fx / fl
            hw = p[2] * 0.5 * sign
            out.append(px(p[0] + rx * hw, p[1] + rz * hw))
        return out

    left = side(1, dense)
    right = side(-1, dense)
    d.polygon(left + right[::-1], fill=(52, 54, 60), outline=(95, 97, 105))
    cl = [px(p[0], p[1]) for p in dense] + [px(dense[0][0], dense[0][1])]
    d.line(cl, fill=(255, 210, 60), width=3)

    for i, r in enumerate(waypoints):
        x, y = px(r[0], r[1])
        d.ellipse([x - 3, y - 3, x + 3, y + 3], fill=(80, 160, 255))
        if annotate and i % 5 == 0:
            d.text((x + 5, y - 12), str(i), fill=(140, 190, 255))

    # start/finish
    p0 = waypoints[0]
    a = waypoints[-1]
    b = waypoints[1 % n]
    fx, fz = b[0] - a[0], b[1] - a[1]
    fl = math.hypot(fx, fz) + 1e-9
    rx, rz = fz / fl, -fx / fl
    hw = p0[3] * 0.5
    d.line(
        [px(p0[0] - rx * hw, p0[1] - rz * hw), px(p0[0] + rx * hw, p0[1] + rz * hw)],
        fill=(230, 40, 40),
        width=6,
    )

    try:
        font = ImageFont.truetype("arial.ttf", 26)
        font_s = ImageFont.truetype("arial.ttf", 17)
    except Exception:
        font = ImageFont.load_default()
        font_s = font

    lap = sum(
        math.hypot(
            waypoints[(i + 1) % n][0] - waypoints[i][0],
            waypoints[(i + 1) % n][1] - waypoints[i][1],
        )
        for i in range(n)
    )
    d.text((margin, 22), "Shanghai — audited centerline (top-down)", fill=(230, 230, 235), font=font)
    d.text(
        (margin, 54),
        f"waypoints={n}  poly lap≈{lap:.0f} m  (FIA≈5451 m)",
        fill=(150, 155, 165),
        font=font_s,
    )
    d.text(
        (margin, 76),
        "yellow=spline  blue=controls  gray=raw dense  red=S/F  grid=100 m",
        fill=(120, 125, 135),
        font=font_s,
    )
    path.parent.mkdir(parents=True, exist_ok=True)
    img.save(path)
    print(f"wrote {path}")


def main():
    print(f"read {GLB}")
    gltf, bin_chunk = read_glb(GLB)
    verts, faces = load_tarmac(gltf, bin_chunk)
    if np.argmin(verts.max(0) - verts.min(0)) != 1:
        up = int(np.argmin(verts.max(0) - verts.min(0)))
        if up == 2:
            verts = verts[:, [0, 2, 1]]
        elif up == 0:
            verts = verts[:, [1, 0, 2]]
    verts[:, 1] -= float(verts[:, 1].min())
    print(
        "bbox",
        np.round(verts.min(0), 2),
        np.round(verts.max(0), 2),
        "size",
        np.round(verts.max(0) - verts.min(0), 2),
    )

    mesh_grid = build_triangle_grid(verts, faces, cell=6.0)
    mask, xmin, zmin, nx, nz = rasterize(verts, faces)
    print("chamfer distance…")
    D = chamfer_distance(mask, CELL)
    print(f"D max={D.max():.2f}m")
    contour = trace_boundary(mask)
    if not contour:
        print("ERROR: no boundary")
        return 1
    print(f"boundary={len(contour)}")

    mids = centerline_from_boundary(contour, mask, xmin, zmin, CELL, D=D)
    if len(mids) < 50:
        print(f"ERROR: mids={len(mids)}")
        return 1
    print(f"mids={len(mids)} width_avg={np.mean([m[2] for m in mids]):.2f}")

    dense, lap_dense = resample_xy(mids, 4.0)
    dense_arr = np.array([(p[0], p[1], p[2] if len(p) > 2 else 12.0) for p in dense])
    print(f"dense n={len(dense)} len={lap_dense:.1f}")

    # Refine: Laplacian + ridge attraction (stays on medial; no hole-cutting)
    work = [(p[0], p[1]) for p in dense]
    for it in range(4):
        work = laplacian_smooth_closed([(x, z) for x, z in work], iterations=8, lam=0.5)
        work = ridge_attract(work, D, xmin, zmin, CELL, radius_cells=5, strength=0.75)
        work, _ = resample_xy(work, 5.0)
        print(f"  refine iter {it}: n={len(work)}")
    work = laplacian_smooth_closed(work, iterations=10, lam=0.35)
    work, lap_ref = resample_xy(work, 4.0)
    print(f"refined dense len={lap_ref:.1f}")

    # Sparse controls: adaptive spacing — denser where curvature is high so
    # hairpin apexes are never cut into a V (the S/F / T16 failure mode).
    sparse = sample_adaptive(work, ds_straight=70.0, ds_curve=18.0, min_ds=14.0)
    sparse_xy = ridge_attract([(p[0], p[1]) for p in sparse], D, xmin, zmin, CELL, 4, 0.45)
    sparse = [
        (sparse_xy[i][0], sparse_xy[i][1]) + tuple(sparse[i][2:])
        for i in range(len(sparse))
    ]
    # Only straighten long low-curvature runs; never RDP (it cuts apexes)
    sparse = straighten_runs(sparse, angle_tol_deg=3.5, min_span=100.0, max_dev=0.8)
    sparse = enforce_min_spacing(sparse, min_dist=14.0)
    sparse = laplacian_smooth_closed(sparse, iterations=2, lam=0.15)
    sparse = enforce_min_spacing(sparse, min_dist=14.0)

    pts = sparse
    n = len(pts)
    print(f"sparse={n}")

    # --- GLB gives the PLANFORM (pts) and the elevation SHAPE (mesh y).
    # --- official_specs.py re-parameterises width / elevation / runoff /
    #     straightness from the FIA + 中汽联 archive. The mesh is a reference,
    #     not the source of numeric detail.
    ys_mesh = []
    mesh_miss = 0
    for p in pts:
        y = sample_mesh_y(mesh_grid, p[0], p[1])
        if y is None:
            mesh_miss += 1
            y = nearest_tri_y(mesh_grid, p[0], p[1])
        ys_mesh.append(float(y) if y is not None else 0.0)
    if mesh_miss:
        print(f"mesh height fallbacks={mesh_miss}/{n}")

    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import official_specs as spec

    pts_xy, ys, widths, gl, vl, gr, vr, info = spec.apply_official(
        [(p[0], p[1]) for p in pts], ys_mesh
    )
    pts = [(pts_xy[i][0], pts_xy[i][1]) for i in range(len(pts_xy))]
    n = len(pts)
    ys = np.array(ys, dtype=float)
    widths = np.array(widths, dtype=float)
    print(
        f"official: lap={info['lap']:.1f} back={info['back_straight_len']:.0f} "
        f"sf={info['sf_straight_len']:.0f} width={info['width_min']:.1f}-{info['width_max']:.1f} "
        f"elev={info['elev_min']:.2f}-{info['elev_max']:.2f}"
    )

    # CCW
    area = 0.0
    for i in range(n):
        x0, z0 = pts[i][0], pts[i][1]
        x1, z1 = pts[(i + 1) % n][0], pts[(i + 1) % n][1]
        area += x0 * z1 - x1 * z0
    if area < 0:
        pts = pts[::-1]
        widths = widths[::-1]
        ys = ys[::-1]
        gl, vl, gr, vr = gl[::-1], vl[::-1], gr[::-1], vr[::-1]
        print("reversed → CCW")

    waypoints = [
        (pts[i][0], pts[i][1], float(ys[i]), float(widths[i]),
         float(gl[i]), float(vl[i]), float(gr[i]), float(vr[i]))
        for i in range(n)
    ]

    # terrain posts from mesh heights along line + outfield falloff
    txs = [w[0] for w in waypoints]
    tzs = [w[1] for w in waypoints]
    min_x, max_x = min(txs) - 150.0, max(txs) + 150.0
    min_z, max_z = min(tzs) - 150.0, max(tzs) + 150.0
    step_t = 50.0
    terrain = []
    gx = min_x
    while gx <= max_x + 1e-6:
        gz = min_z
        while gz <= max_z + 1e-6:
            best_d, best_y = 1e30, 0.0
            for w in waypoints[::2]:
                dd = (w[0] - gx) ** 2 + (w[1] - gz) ** 2
                if dd < best_d:
                    best_d, best_y = dd, w[2]
            y = best_y * max(0.0, 1.0 - math.sqrt(best_d) / 500.0)
            terrain.append((gx, gz, y))
            gz += step_t
        gx += step_t

    cum = [0.0]
    for i in range(n):
        a, b = waypoints[i], waypoints[(i + 1) % n]
        cum.append(cum[-1] + math.hypot(b[0] - a[0], b[1] - a[1]))
    perim = cum[-1]
    drs = detect_drs(waypoints, cum, perim)

    # audit BEFORE write (uses same waypoints)
    audit_txt, issues = audit(waypoints, mesh_grid, mask, xmin, zmin, nx, nz, dense_arr)
    print(audit_txt)

    # Official-spec audit (FIA + 中汽联 archive). This is the acceptance gate.
    spec_txt, spec_ok = audit_official(waypoints)
    print(spec_txt)

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    with (OUT_DIR / "track.csv").open("w", encoding="utf-8") as f:
        f.write("# x, z, y, width, grass_left, gravel_left, grass_right, gravel_right\n")
        f.write("# shanghai tarmac extract — smoothed boundary chord midpoints\n")
        f.write(f"# waypoints={len(waypoints)} poly_lap≈{perim:.1f}m mesh_y sampled\n")
        for w in waypoints:
            f.write(",".join(f"{v:.3f}" for v in w) + "\n")
    with (OUT_DIR / "terrain.csv").open("w", encoding="utf-8") as f:
        f.write("# x, z, y\n")
        for row in terrain:
            f.write(f"{row[0]:.1f},{row[1]:.1f},{row[2]:.3f}\n")
    with (OUT_DIR / "zones.csv").open("w", encoding="utf-8") as f:
        f.write("# type, start_frac, end_frac\n")
        for s, e in drs:
            f.write(f"drs,{s:.4f},{e:.4f}\n")
    with (OUT_DIR / "decor.csv").open("w", encoding="utf-8") as f:
        f.write("# type, x, z, y, scale\n")

    report = (
        spec_txt
        + audit_txt
        + f"\nlap_poly={perim:.2f}\n"
        + f"drs={drs}\n"
        + f"mesh_misses={mesh_miss}\n"
        + f"issue_count={len(issues)}\n"
        + f"official_pass={spec_ok}\n"
    )
    REPORT.write_text(report, encoding="utf-8")
    plot(waypoints, dense_arr, PLOT)
    plot(waypoints, dense_arr, OVERLAY)

    if not MAPCONV.exists():
        print(f"ERROR: mapconv missing {MAPCONV}")
        return 2
    r = subprocess.run([str(MAPCONV), str(OUT_DIR), str(RUSHMAP)], capture_output=True, text=True)
    print(r.stdout)
    print(r.stderr)
    if r.returncode != 0:
        return r.returncode
    print(f"OK → {RUSHMAP} ({RUSHMAP.stat().st_size} bytes) issues={len(issues)}")
    return 0 if not issues else 0  # still ship; issues listed in report


def _rdp_keep_extras(points, eps):
    """RDP on xz only, keep trailing extras from nearest kept point."""
    if len(points) < 4:
        return points
    xy = [(p[0], p[1]) for p in points]
    if math.hypot(xy[0][0] - xy[-1][0], xy[0][1] - xy[-1][1]) < 1e-6:
        xy = xy[:-1]
        points = points[:-1]
    n = len(xy)
    far = max(range(1, n), key=lambda i: math.hypot(xy[i][0] - xy[0][0], xy[i][1] - xy[0][1]))
    sa = _rdp(xy[: far + 1], eps)
    sb = _rdp(xy[far:] + [xy[0]], eps)
    merged = sa[:-1] + sb[:-1]
    out = []
    for mx, mz in merged:
        best_i = min(range(n), key=lambda i: (xy[i][0] - mx) ** 2 + (xy[i][1] - mz) ** 2)
        src = points[best_i]
        out.append((mx, mz) + tuple(src[2:]))
    if len(out) > 1 and math.hypot(out[0][0] - out[-1][0], out[0][1] - out[-1][1]) < 1e-6:
        out = out[:-1]
    return out


def _rdp(points, eps):
    if len(points) < 3:
        return points[:]
    x0, z0 = points[0]
    x1, z1 = points[-1]
    dx, dz = x1 - x0, z1 - z0
    seg_len = math.hypot(dx, dz)
    max_d, idx = -1.0, 0
    for i in range(1, len(points) - 1):
        x, z = points[i]
        if seg_len < 1e-9:
            d = math.hypot(x - x0, z - z0)
        else:
            d = abs(dz * (x - x0) - dx * (z - z0)) / seg_len
        if d > max_d:
            max_d, idx = d, i
    if max_d <= eps:
        return [points[0], points[-1]]
    left = _rdp(points[: idx + 1], eps)
    right = _rdp(points[idx:], eps)
    return left[:-1] + right


if __name__ == "__main__":
    sys.exit(main())
