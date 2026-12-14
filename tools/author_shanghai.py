#!/usr/bin/env python3
"""Author Shanghai International Circuit map data from OFFICIAL specs.

Source of truth (NOT a 3D mesh):
  - FIA Chinese GP media kit: 5.451 km, 16 turns (7L/9R), max uphill 3%,
    max downhill 8%, longest straight 1175 m (T13-T14).
  - 中汽联/央视 F1 赛道档案: 5451.24 m, width 13-15 m (一般 14 m),
    T14/T15 加宽到 20 m, T1-T3 螺线收缩 R=93.90→31.80, T6 R=18.70,
    T11-T13 螺线展宽 R=8.80→120.55, T14 R=10.07,
    赛道轴最低 +4.50 m, T2 最高 +11.24 m, 最长直道 1175 m.
  - F1 official China_Circuit map: planform ("上"字形) and turn order.

Pipeline: digitized planform -> scale to official length -> force long
straight segments to exact lines -> resample sparse control points ->
official width / runoff / elevation profiles -> CSV -> mapconv.

Usage:  & $env:MIMO_PYTHON tools/author_shanghai.py
"""
from __future__ import annotations

import math
import os
import subprocess
import sys
from dataclasses import dataclass

# ---------------------------------------------------------------------------
# Official specification (Chinese GP / FIA media kit / 中汽联档案)
# ---------------------------------------------------------------------------


@dataclass(frozen=True)
class OfficialSpec:
    lap_length: float = 5451.24  # m
    longest_straight: float = 1175.0  # m, T13-T14
    width_typical: float = 14.0  # m
    width_min: float = 13.0
    width_max: float = 20.0  # m, T14/T15
    elev_high: float = 11.24  # m, T2
    elev_low: float = 4.50  # m, 赛道轴最低点
    max_uphill: float = 0.03
    max_downhill: float = 0.08
    r_t1_t3_entry: float = 93.90  # m
    r_t1_t3_exit: float = 31.80  # m
    r_t6: float = 18.70  # m
    r_t11: float = 8.80  # m
    r_t13: float = 120.55  # m
    r_t14: float = 10.07  # m


SPEC = OfficialSpec()

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR = os.path.join(ROOT, "assets", "maps", "shanghai")
MAPCONV = os.path.join(ROOT, "build-tools", "tools", "mapconv", "mapconv.exe")

# ---------------------------------------------------------------------------
# Planform: centerline digitized from F1 official China_Circuit map.
# Pixel coords of the 1252x704 map, clockwise from the start/finish line.
# Long straights are listed with collinear samples so they stay dead straight.
# ---------------------------------------------------------------------------

# (x_px, z_px) on the official map. x right = east, z down = south.
# Long straights are defined by their two endpoints and expanded to exact
# collinear samples below — the official map lines are dead straight there.
MAP_PTS: list[tuple[float, float]] = [
    # --- S/F straight: T16 -> T1 (the long diagonal of "上") ---
    (390.0, 546.0),  # T16
    (545.0, 68.0),   # T1 entry  (straight, filled in below)
    # --- T1-T3 snail: tightening right spiral ---
    (572.0, 46.0),
    (608.0, 52.0),
    (634.0, 78.0),
    (628.0, 106.0),
    (598.0, 118.0),
    (562.0, 114.0),  # T3 exit
    # --- T3-T4-T5 ---
    (528.0, 148.0),
    (504.0, 186.0),  # T4
    (532.0, 178.0),
    (590.0, 158.0),
    (662.0, 138.0),
    (748.0, 124.0),  # T5
    # --- T5-T6 ---
    (822.0, 136.0),
    (888.0, 156.0),
    (958.0, 178.0),  # T6 hairpin entry
    (972.0, 198.0),
    (942.0, 218.0),
    # --- T6-T7-T8 long S ---
    (868.0, 258.0),
    (792.0, 292.0),
    (730.0, 316.0),  # T7
    (704.0, 356.0),
    (708.0, 398.0),
    (722.0, 428.0),  # T8
    # --- T8-T9-T10 double left ---
    (678.0, 458.0),
    (598.0, 470.0),
    (546.0, 470.0),  # T9
    (538.0, 508.0),
    (552.0, 546.0),  # T10
    # --- T10-T11 ---
    (622.0, 550.0),
    (702.0, 550.0),
    (782.0, 544.0),
    (852.0, 528.0),  # T11
    # --- T11-T13 opening spiral (right) ---
    (898.0, 500.0),
    (938.0, 458.0),  # T12
    (972.0, 472.0),
    (986.0, 506.0),
    (978.0, 528.0),  # T13
    # --- T13-T14 longest straight (west) — collinear, filled below ---
    (178.0, 598.0),  # T14 hairpin
    # --- T14-T15-T16 ---
    (188.0, 582.0),
    (232.0, 574.0),
    (278.0, 572.0),  # T15
    (332.0, 560.0),
    (390.0, 546.0),  # T16 (loop closes onto S/F straight)
]

# Straight segments as (i0, i1) index pairs into MAP_PTS — replaced by exact
# collinear samples before resampling.
STRAIGHT_SPANS = (
    (0, 1),    # S/F straight T16 -> T1
    (38, 39),  # T13 -> T14 longest straight
)

# Turn markers (map-pixel positions used to key width/elevation/runoff).
TURN_KEYS = {
    "T1": (545.0, 68.0),
    "T2": (620.0, 90.0),
    "T3": (562.0, 114.0),
    "T4": (504.0, 186.0),
    "T5": (748.0, 124.0),
    "T6": (965.0, 198.0),
    "T7": (730.0, 316.0),
    "T8": (722.0, 428.0),
    "T9": (546.0, 470.0),
    "T10": (552.0, 546.0),
    "T11": (852.0, 528.0),
    "T12": (938.0, 458.0),
    "T13": (978.0, 528.0),
    "T14": (178.0, 598.0),
    "T15": (278.0, 572.0),
    "T16": (390.0, 546.0),
    "SF": (556.0, 332.0),
}


# ---------------------------------------------------------------------------
# Geometry helpers
# ---------------------------------------------------------------------------


def dist(a, b):
    return math.hypot(b[0] - a[0], b[1] - a[1])


def polyline_length(pts):
    return sum(dist(pts[i], pts[i + 1]) for i in range(len(pts) - 1))


def closest_index(pts, key):
    return min(range(len(pts)), key=lambda i: dist(pts[i], key))


def scale_pts(pts, k):
    return [(p[0] * k, p[1] * k) for p in pts]


def resample(pts, spacing):
    """Arc-length resample of an open polyline (not closed)."""
    out = [pts[0]]
    acc = 0.0
    for i in range(len(pts) - 1):
        a, b = pts[i], pts[i + 1]
        seg = dist(a, b)
        if seg < 1e-9:
            continue
        while acc + seg >= spacing:
            t = (spacing - acc) / seg
            out.append((a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t))
            acc = 0.0
            a = out[-1]
            seg = dist(a, b)
        acc += seg
    out.append(pts[-1])
    return out


def curvature_deg(pts, i, window=3):
    """Turning angle (deg) at pts[i] using neighbours ±window."""
    a = pts[max(0, i - window)]
    b = pts[i]
    c = pts[min(len(pts) - 1, i + window)]
    v1 = (b[0] - a[0], b[1] - a[1])
    v2 = (c[0] - b[0], c[1] - b[1])
    n1 = math.hypot(*v1)
    n2 = math.hypot(*v2)
    if n1 < 1e-6 or n2 < 1e-6:
        return 0.0
    dot = (v1[0] * v2[0] + v1[1] * v2[1]) / (n1 * n2)
    dot = max(-1.0, min(1.0, dot))
    return math.degrees(math.acos(dot))


def straighten_runs(pts, min_run_m, spacing):
    """Replace low-curvature runs with an exact 2-point line.

    Guarantees physically straight driving on the two long straights.
    """
    n = len(pts)
    keep = [True] * n
    i = 0
    while i < n:
        if curvature_deg(pts, i, window=4) > 2.5:
            i += 1
            continue
        j = i
        while j + 1 < n and curvature_deg(pts, j + 1, window=4) <= 2.5:
            j += 1
        run_len = polyline_length(pts[i : j + 1])
        if run_len >= min_run_m and (j - i) >= 2:
            # Keep endpoints of the run only; interior becomes collinear samples.
            a, b = pts[i], pts[j]
            for k in range(i + 1, j):
                keep[k] = False
            i = j + 1
        else:
            i = j + 1
    sparse = [p for p, k in zip(pts, keep) if k]
    # Re-insert collinear samples on the long straight so Catmull-Rom stays flat.
    out = [sparse[0]]
    for a, b in zip(sparse, sparse[1:]):
        seg = dist(a, b)
        if seg > min_run_m * 0.6:
            nsub = max(1, int(seg / 60.0))
            for k in range(1, nsub):
                t = k / nsub
                out.append((a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t))
        out.append(b)
    return out


def force_straight_line(pts, i0, i1):
    """Overwrite pts[i0..i1] with exact collinear samples from i0 to i1."""
    a, b = pts[i0], pts[i1]
    n = i1 - i0
    for k in range(1, n):
        t = k / n
        pts[i0 + k] = (a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t)


def expand_straights(pts, spans, n_samples=16):
    """Replace each straight span with exact collinear samples."""
    out = list(pts)
    # Process from the end so earlier indices stay valid.
    for i0, i1 in sorted(spans, reverse=True):
        a, b = pts[i0], pts[i1]
        seg = [
            (a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t)
            for t in (k / n_samples for k in range(n_samples + 1))
        ]
        out[i0 : i1 + 1] = seg
    return out


# ---------------------------------------------------------------------------
# Official profiles keyed by arc-length fraction of the lap
# ---------------------------------------------------------------------------

# Elevation control (s_frac, y). Interpolated with a smoothstep so slopes
# stay inside the official 3% up / 8% down envelope.
ELEV_CTRL = [
    (0.000, 8.20),  # start/finish line (on the climb to T1)
    (0.070, 10.20),  # S/F straight
    (0.115, 11.24),  # T2 — official highest point
    (0.150, 5.20),  # T3 — after the 8% descent
    (0.185, 4.50),  # official lowest axis point
    (0.230, 5.60),  # T4-T5
    (0.285, 5.00),  # T6 (坡底)
    (0.345, 6.40),  # T7-T8
    (0.410, 7.20),  # T9
    (0.455, 7.00),  # T10
    (0.510, 6.60),  # T11
    (0.560, 6.80),  # T12-T13
    (0.620, 6.20),  # onto back straight
    (0.780, 5.10),  # mid back straight
    (0.860, 5.00),  # T14
    (0.900, 5.40),  # T15
    (0.940, 6.40),  # T16
    (1.000, 8.20),  # back to start
]

# Width control (s_frac, width, grass, gravel) — gravel only where official
# notes gravel traps (T1-T3, T6, T14/T15) and runoff on fast corners.
WIDTH_CTRL = [
    # frac, width, grass, gravel
    (0.000, 15.0, 12.0, 8.0),   # start/finish
    (0.070, 14.5, 12.0, 8.0),
    (0.115, 13.5, 10.0, 14.0),  # T2 (gravel outside)
    (0.150, 13.0, 10.0, 16.0),  # T3
    (0.185, 13.5, 12.0, 8.0),
    (0.230, 14.0, 12.0, 8.0),   # T4-T5
    (0.285, 13.0, 10.0, 18.0),  # T6 hairpin (gravel)
    (0.345, 15.0, 14.0, 10.0),  # T7-T8 fast
    (0.410, 14.0, 12.0, 10.0),  # T9
    (0.455, 14.0, 12.0, 10.0),  # T10
    (0.510, 13.0, 10.0, 14.0),  # T11
    (0.560, 14.0, 12.0, 10.0),  # T12-T13
    (0.620, 15.0, 12.0, 8.0),   # back straight
    (0.860, 20.0, 14.0, 16.0),  # T14/T15 — official max width 20 m
    (0.920, 18.0, 14.0, 12.0),
    (0.960, 15.0, 12.0, 8.0),   # T16
    (1.000, 15.0, 12.0, 8.0),
]


def smoothstep(t):
    return t * t * (3.0 - 2.0 * t)


def sample_profile(ctrl, s_frac):
    """Piecewise smoothstep interpolation over (frac, *values) control points."""
    if s_frac <= ctrl[0][0]:
        return ctrl[0][1:]
    if s_frac >= ctrl[-1][0]:
        return ctrl[-1][1:]
    for i in range(len(ctrl) - 1):
        a, b = ctrl[i], ctrl[i + 1]
        if a[0] <= s_frac <= b[0]:
            t = 0.0 if b[0] == a[0] else (s_frac - a[0]) / (b[0] - a[0])
            t = smoothstep(t)
            return tuple(a[k] + (b[k] - a[k]) * t for k in range(1, len(a)))
    return ctrl[-1][1:]


def sample_elevation(s_frac):
    y = sample_profile(ELEV_CTRL, s_frac)[0]
    return y


def sample_width(s_frac):
    w, g, v = sample_profile(WIDTH_CTRL, s_frac)
    return w, g, v


# ---------------------------------------------------------------------------
# Build
# ---------------------------------------------------------------------------


def arc_len_between(pts, i0, i1):
    """Arc length along pts from index i0 to i1 (forward, wrapping)."""
    n = len(pts)
    s = 0.0
    i = i0
    steps = 0
    while i != i1 and steps <= n:
        s += dist(pts[i], pts[(i + 1) % n])
        i = (i + 1) % n
        steps += 1
    return s


def expand_straights(pts, spans, n_samples=16):
    """Replace each straight span with exact collinear samples."""
    out = list(pts)
    # Process from the end so earlier indices stay valid.
    for i0, i1 in sorted(spans, reverse=True):
        a, b = pts[i0], pts[i1]
        seg = [
            (a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t)
            for t in (k / n_samples for k in range(n_samples + 1))
        ]
        out[i0 : i1 + 1] = seg
    return out


def build_waypoints():
    """Return sparse authored waypoints (x, z, y, width, gl, vl, gr, vr)."""
    # 1) Expand straight spans into collinear samples (in map-pixel space).
    pts = expand_straights(list(MAP_PTS), STRAIGHT_SPANS, n_samples=16)

    # 2) Scale so the T13-T14 straight equals the official 1175 m.
    #    After expansion, T13 is still the sample nearest TURN_KEYS["T13"].
    i13 = closest_index(pts, TURN_KEYS["T13"])
    i14 = closest_index(pts, TURN_KEYS["T14"])
    straight_px = arc_len_between(pts, i13, i14)
    k = SPEC.longest_straight / max(straight_px, 1e-6)
    pts = scale_pts(pts, k)

    # 3) Resample to sparse control points (~45 m). Collinear straight samples
    #    stay collinear under resampling.
    dense = resample(pts + [pts[0]], 45.0)
    if dist(dense[0], dense[-1]) < 1.0:
        dense = dense[:-1]

    # 4) Fine scale so the closed lap matches official 5451.24 m.
    total = polyline_length(dense + [dense[0]])
    k2 = SPEC.lap_length / max(total, 1e-6)
    dense = scale_pts(dense, k2)

    # 5) Re-straighten long low-curvature runs (they survive uniform scale).
    dense = straighten_runs(dense, min_run_m=280.0, spacing=45.0)

    # 6) Hard-lock the two official long straights onto exact lines.
    #    Find each straight's endpoints by proximity to the scaled turn keys.
    def scaled_key(px_key):
        return (px_key[0] * k * k2, px_key[1] * k * k2)

    def lock_straight(key_a, key_b):
        i0 = closest_index(dense, scaled_key(key_a))
        i1 = closest_index(dense, scaled_key(key_b))
        if i1 < i0:
            i0, i1 = i1, i0
        if i1 - i0 < 2:
            return
        a, b = dense[i0], dense[i1]
        for j in range(i0 + 1, i1):
            t = (j - i0) / (i1 - i0)
            dense[j] = (a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t)

    lock_straight(TURN_KEYS["T13"], TURN_KEYS["T14"])
    lock_straight(TURN_KEYS["T16"], TURN_KEYS["T1"])

    # Cumulative distance for profiles.
    n = len(dense)
    cum = [0.0]
    for i in range(n):
        cum.append(cum[-1] + dist(dense[i], dense[(i + 1) % n]))
    lap = cum[-1]

    waypoints = []
    for i, (x, z) in enumerate(dense):
        s = cum[i] / lap
        y = sample_elevation(s)
        w, g, v = sample_width(s)
        # Right/left runoff: mirror gravel to the outside of the local turn.
        turn = curvature_deg(dense, i, window=2)
        # Positive curvature = left turn in (x, z-down) screen space?
        # Use cross product to get signed turn.
        a = dense[i - 1] if i > 0 else dense[-1]
        b = dense[i]
        c = dense[(i + 1) % n]
        cross = (b[0] - a[0]) * (c[1] - b[1]) - (b[1] - a[1]) * (c[0] - b[0])
        # In (x right, z down): cross > 0 means turning toward +z (down/right
        # of travel when heading +x) — i.e. a right-hand turn for the driver.
        # Outside of a right turn is the driver's LEFT.
        if cross > 0.0:
            gl, vl, gr, vr = g + 4.0, v, g * 0.6, 0.0
        elif cross < 0.0:
            gl, vl, gr, vr = g * 0.6, 0.0, g + 4.0, v
        else:
            gl, vl, gr, vr = g, v * 0.5, g, v * 0.5
        waypoints.append((x, z, y, w, gl, vl, gr, vr))

    return waypoints, lap


def write_maps(waypoints, lap):
    os.makedirs(OUT_DIR, exist_ok=True)

    with open(os.path.join(OUT_DIR, "track.csv"), "w", encoding="utf-8") as f:
        f.write("# x, z, y, width, grass_left, gravel_left, grass_right, gravel_right\n")
        f.write("# Shanghai International Circuit — authored from official specs\n")
        f.write(f"# lap={lap:.1f}m target={SPEC.lap_length}m "
                f"width={SPEC.width_typical}m elev={SPEC.elev_low}-{SPEC.elev_high}m\n")
        for w in waypoints:
            f.write(",".join(f"{v:.2f}" for v in w) + "\n")

    # Terrain: gentle posts under the official elevation range, a bit higher
    # off-track so the circuit sits in a shallow bowl (matches 上赛 embankments).
    xs = [w[0] for w in waypoints]
    zs = [w[1] for w in waypoints]
    min_x, max_x = min(xs) - 220.0, max(xs) + 220.0
    min_z, max_z = min(zs) - 220.0, max(zs) + 220.0
    with open(os.path.join(OUT_DIR, "terrain.csv"), "w", encoding="utf-8") as f:
        f.write("# x, z, y   (height posts)\n")
        step = 80.0
        gx = min_x
        while gx <= max_x:
            gz = min_z
            while gz <= max_z:
                # Mild marshland undulation, well inside official slopes.
                y = 2.2 * math.sin(gx / 240.0) * math.cos(gz / 300.0) + 1.4
                f.write(f"{gx:.1f},{gz:.1f},{y:.2f}\n")
                gz += step
            gx += step

    # Decor: trees outside the runoff bands.
    with open(os.path.join(OUT_DIR, "decor.csv"), "w", encoding="utf-8") as f:
        f.write("# type, x, z, y, scale\n")
        n = len(waypoints)
        for i in range(n):
            a, b = waypoints[i], waypoints[(i + 1) % n]
            dx, dz = b[0] - a[0], b[1] - a[1]
            seg = math.hypot(dx, dz)
            if seg < 1e-6:
                continue
            ux, uz = dx / seg, dz / seg
            rx, rz = uz, -ux
            steps = max(1, int(seg / 28.0))
            for kk in range(steps):
                t = (kk + 0.5) / steps
                px, pz = a[0] + dx * t, a[1] + dz * t
                side = 1.0 if (kk + i) % 2 == 0 else -1.0
                w = a[3] + (b[3] - a[3]) * t
                gl = a[4] + (b[4] - a[4]) * t
                vl = a[5] + (b[5] - a[5]) * t
                gr = a[6] + (b[6] - a[6]) * t
                vr = a[7] + (b[7] - a[7]) * t
                edge = w * 0.5 + (gr + vr if side > 0 else gl + vl)
                off = edge + 18.0 + ((kk + i) % 3) * 12.0
                scale = 1.0 + ((kk + i) % 3) * 0.2
                f.write(f"tree,{px + rx * side * off:.1f},{pz + rz * side * off:.1f},"
                        f"0.00,{scale:.2f}\n")

    # DRS zones: official two zones — back straight (T13-T14) and S/F straight.
    n = len(waypoints)
    cum = [0.0]
    for i in range(n):
        a, b = waypoints[i], waypoints[(i + 1) % n]
        cum.append(cum[-1] + math.hypot(b[0] - a[0], b[1] - a[1]))
    total = cum[-1]

    def frac_at_xy(xy, margin_start, margin_end):
        i = min(range(n), key=lambda j: math.hypot(waypoints[j][0] - xy[0],
                                                   waypoints[j][1] - xy[1]))
        s = (cum[i] + margin_start) / total
        e = (cum[i] + margin_end) / total
        return s % 1.0, e % 1.0

    # S/F straight: from just after T16 toward T1 (skip the T1 braking zone).
    sf_s, sf_e = frac_at_xy(TURN_KEYS["SF"], 40.0, 280.0)
    # Back straight: from just after T13 toward T14 (skip T14 braking).
    bk_s, bk_e = frac_at_xy(TURN_KEYS["T13"], 60.0, SPEC.longest_straight - 220.0)

    with open(os.path.join(OUT_DIR, "zones.csv"), "w", encoding="utf-8") as f:
        f.write("# type, start_frac, end_frac  (fractions of centerline length)\n")
        f.write("# Official 2 DRS zones: back straight T13-T14, start/finish straight\n")
        f.write(f"drs,{bk_s:.4f},{bk_e:.4f}\n")
        f.write(f"drs,{sf_s:.4f},{sf_e:.4f}\n")

    print(f"wrote {OUT_DIR}")
    print(f"  waypoints={n}  lap={total:.1f}m (official {SPEC.lap_length}m)")


def run_mapconv():
    if not os.path.isfile(MAPCONV):
        print(f"mapconv not found: {MAPCONV} — skip rushmap build")
        return False
    out = os.path.join(ROOT, "assets", "maps", "shanghai.rushmap")
    r = subprocess.run([MAPCONV, OUT_DIR, out], capture_output=True, text=True)
    print(r.stdout)
    if r.returncode != 0:
        print(r.stderr)
        return False
    print(f"rushmap -> {out}")
    return True


# ---------------------------------------------------------------------------
# Audit vs official specs
# ---------------------------------------------------------------------------


def audit(waypoints, lap):
    n = len(waypoints)
    print("\n=== audit vs official ===")
    ok = True

    def check(name, got, want, tol, unit="m"):
        nonlocal ok
        good = abs(got - want) <= tol
        ok = ok and good
        flag = "OK " if good else "BAD"
        print(f"  [{flag}] {name:28s} got={got:8.2f}{unit}  want={want:8.2f}±{tol}{unit}")

    check("lap length", lap, SPEC.lap_length, 30.0)

    widths = [w[3] for w in waypoints]
    check("width min", min(widths), SPEC.width_min, 1.5)
    check("width typical", sum(widths) / n, 14.5, 1.5)
    check("width max", max(widths), SPEC.width_max, 0.5)

    ys = [w[2] for w in waypoints]
    check("elev high (T2)", max(ys), SPEC.elev_high, 0.3)
    check("elev low", min(ys), SPEC.elev_low, 0.4)

    # Slope envelope: official values are MAX limits, not targets.
    max_up = max_dn = 0.0
    for i in range(n):
        a = waypoints[i]
        b = waypoints[(i + 1) % n]
        ds = math.hypot(b[0] - a[0], b[1] - a[1])
        if ds < 1.0:
            continue
        g = (b[2] - a[2]) / ds
        max_up = max(max_up, g)
        max_dn = min(max_dn, g)
    good_up = max_up <= SPEC.max_uphill + 1e-6
    good_dn = -max_dn <= SPEC.max_downhill + 1e-6
    ok = ok and good_up and good_dn
    print(f"  [{'OK ' if good_up else 'BAD'}] {'max uphill grade':28s} "
          f"got={max_up:8.4f}    limit={SPEC.max_uphill}")
    print(f"  [{'OK ' if good_dn else 'BAD'}] {'max downhill grade':28s} "
          f"got={-max_dn:8.4f}    limit={SPEC.max_downhill}")

    # Straightness of the two official long straights: max lateral deviation.
    def max_dev_on(key_a, key_b):
        i0 = closest_index(waypoints, key_a)
        i1 = closest_index(waypoints, key_b)
        if i1 < i0:
            i0, i1 = i1, i0
        a, b = waypoints[i0], waypoints[i1]
        vx, vz = b[0] - a[0], b[1] - a[1]
        L = math.hypot(vx, vz)
        best = 0.0
        for j in range(i0, i1 + 1):
            p = waypoints[j]
            if L < 1e-6:
                continue
            d = abs((p[0] - a[0]) * vz - (p[1] - a[1]) * vx) / L
            best = max(best, d)
        return best, L

    # NOTE: waypoints are in scaled game metres; TURN_KEYS are map pixels.
    # Measure flatness on the dense list we actually wrote, by walking from
    # the known straight endpoints found via the longest collinear run.
    def longest_true_straight():
        best = (0.0, 0.0)
        n2 = len(waypoints)
        for i in range(n2):
            a = waypoints[i]
            j = i
            while (j + 1) % n2 != i:
                b = waypoints[(j + 1) % n2]
                c = waypoints[(j + 2) % n2]
                v1 = (b[0] - a[0], b[1] - a[1])
                v2 = (c[0] - b[0], c[1] - b[1])
                n1 = math.hypot(*v1)
                n2b = math.hypot(*v2)
                if n1 < 1e-6 or n2b < 1e-6:
                    break
                if (v1[0] * v2[0] + v1[1] * v2[1]) / (n1 * n2b) < 0.99996:  # ~0.5 deg
                    break
                j = (j + 1) % n2
            run = arc_len_between(waypoints, i, j)
            if run > best[0]:
                # deviation from chord
                a, b = waypoints[i], waypoints[j]
                vx, vz = b[0] - a[0], b[1] - a[1]
                L = math.hypot(vx, vz)
                dev = 0.0
                m = i
                steps = 0
                while m != j and steps <= n2:
                    p = waypoints[m]
                    if L > 1e-6:
                        dev = max(dev, abs((p[0] - a[0]) * vz - (p[1] - a[1]) * vx) / L)
                    m = (m + 1) % n2
                    steps += 1
                best = (run, dev)
        return best

    run, dev = longest_true_straight()
    good_flat = dev < 0.5
    ok = ok and good_flat
    good_len = abs(run - SPEC.longest_straight) <= 60.0
    ok = ok and good_len
    print(f"  [{'OK ' if good_flat else 'BAD'}] {'straight flatness':28s} "
          f"max_dev={dev:.3f}m over {run:.0f}m")
    print(f"  [{'OK ' if good_len else 'BAD'}] {'longest straight (strict)':28s} "
          f"got={run:8.2f}m  want={SPEC.longest_straight:8.2f}±60.0m")

    print("=== audit", "PASS" if ok else "NEEDS WORK", "===")
    return ok


def main():
    waypoints, lap = build_waypoints()
    write_maps(waypoints, lap)
    ok = audit(waypoints, lap)
    run_mapconv()
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
