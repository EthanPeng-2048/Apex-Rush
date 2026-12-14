#!/usr/bin/env python3
"""Official-spec detail layer for the Shanghai rushmap.

Shape comes from the GLB tarmac extract (真实网格线形).
Width / elevation / runoff / straightness come from the official archives:

  - FIA Chinese GP media kit: lap 5.451 km, longest straight 1175 m (T13-T14),
    max uphill 3%, max downhill 8%, 16 turns 7L/9R.
  - 中汽联赛道档案: width 13-15 m (一般 14 m), T14/T15 加宽到 20 m,
    T1-T3 螺线 R=93.9->31.8, T6 R=18.7, T11-T13 R=8.8->120.55,
    T14 发卡 R=10.07, 赛道轴 +4.50..+11.24 m (T2 最高).

This module never invents planform geometry. It only re-parameterises an
existing centerline polyline.
"""
from __future__ import annotations

import math

# --- official constants ----------------------------------------------------

LAP_LENGTH = 5451.24
LONGEST_STRAIGHT = 1175.0
WIDTH_TYPICAL = 14.0
WIDTH_MIN = 13.0
WIDTH_MAX = 20.0
ELEV_LOW = 4.50
ELEV_HIGH = 11.24
MAX_UPHILL = 0.03
MAX_DOWNHILL = 0.08
R_T14 = 10.07
R_T6 = 18.70
R_T1_T3_ENTRY = 93.90
R_T1_T3_EXIT = 31.80


# --- helpers ---------------------------------------------------------------


def _dist(a, b):
    return math.hypot(b[0] - a[0], b[1] - a[1])


def _poly_len(pts, closed=True):
    s = 0.0
    n = len(pts)
    for i in range(n - 1):
        s += _dist(pts[i], pts[i + 1])
    if closed and n > 2:
        s += _dist(pts[-1], pts[0])
    return s


def _cum_lens(pts, closed=True):
    n = len(pts)
    c = [0.0]
    for i in range(n - 1):
        c.append(c[-1] + _dist(pts[i], pts[i + 1]))
    if closed and n > 2:
        c.append(c[-1] + _dist(pts[-1], pts[0]))
    else:
        c.append(c[-1])
    return c


def _turn_deg(pts, i, window=3, closed=True):
    n = len(pts)
    a = pts[(i - window) % n] if closed else pts[max(0, i - window)]
    b = pts[i]
    c = pts[(i + window) % n] if closed else pts[min(n - 1, i + window)]
    v1 = (b[0] - a[0], b[1] - a[1])
    v2 = (c[0] - b[0], c[1] - b[1])
    n1 = math.hypot(*v1)
    n2 = math.hypot(*v2)
    if n1 < 1e-9 or n2 < 1e-9:
        return 0.0
    dot = max(-1.0, min(1.0, (v1[0] * v2[0] + v1[1] * v2[1]) / (n1 * n2)))
    return math.degrees(math.acos(dot))


def _signed_turn(pts, i, closed=True):
    n = len(pts)
    a = pts[(i - 1) % n] if closed else pts[max(0, i - 1)]
    b = pts[i]
    c = pts[(i + 1) % n] if closed else pts[min(n - 1, i + 1)]
    return (b[0] - a[0]) * (c[1] - b[1]) - (b[1] - a[1]) * (c[0] - b[0])


def _local_radius(pts, i, closed=True):
    """Approximate turn radius at pts[i] (m)."""
    n = len(pts)
    a = pts[(i - 1) % n] if closed else pts[max(0, i - 1)]
    b = pts[i]
    c = pts[(i + 1) % n] if closed else pts[min(n - 1, i + 1)]
    ax, az = a[0] - b[0], a[1] - b[1]
    cx, cz = c[0] - b[0], c[1] - b[1]
    la = math.hypot(ax, az)
    lc = math.hypot(cx, cz)
    if la < 1e-6 or lc < 1e-6:
        return 1e9
    # circumradius of triangle a-b-c
    cross = abs(ax * cz - az * cx)
    if cross < 1e-9:
        return 1e9
    area2 = cross
    return (la * lc * _dist(a, c)) / (2.0 * area2)


# --- 1) straighten ---------------------------------------------------------


def force_straights(pts, min_run_m=350.0, max_chord_dev=5.0, max_runs=4):
    """Replace long nearly-straight arcs with exact collinear samples.

    Detection is by chord deviation (not local turn angle): the GLB sparse
    centerline wobbles a few metres on the official straights, so a local
    angle test shreds them. An arc qualifies when every point sits within
    `max_chord_dev` of the chord joining its endpoints.
    """
    n = len(pts)
    if n < 6:
        return list(pts)

    def chord_dev(i, steps):
        seq = [(i + t) % n for t in range(steps + 1)]
        a, b = pts[seq[0]], pts[seq[-1]]
        vx, vz = b[0] - a[0], b[1] - a[1]
        L = math.hypot(vx, vz)
        if L < 1e-6:
            return 1e9
        dev = 0.0
        for k in seq:
            p = pts[k]
            dev = max(dev, abs((p[0] - a[0]) * vz - (p[1] - a[1]) * vx) / L)
        return dev

    def arc_len(i, steps):
        seq = [(i + t) % n for t in range(steps + 1)]
        return _poly_len([pts[k] for k in seq], closed=False)

    # Greedily take the longest qualifying arc, flatten it, repeat.
    out = list(pts)
    flattened_spans = []
    for _ in range(max_runs):
        best = None  # (run_len, i0, steps)
        for i in range(n):
            # extend as far as chord-dev stays under tolerance
            steps = 1
            while steps < n // 2:
                if chord_dev(i, steps + 1) > max_chord_dev:
                    break
                steps += 1
            if steps < 2:
                continue
            L = arc_len(i, steps)
            if L >= min_run_m and (best is None or L > best[0]):
                best = (L, i, steps)
        if best is None:
            break
        L, i0, steps = best
        seq_idx = [(i0 + t) % n for t in range(steps + 1)]
        a, b = out[seq_idx[0]], out[seq_idx[-1]]
        nsub = max(2, int(_dist(a, b) / 70.0))
        seg = []
        for t_i in range(nsub + 1):
            t = t_i / nsub
            seg.append((a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t))
        if seq_idx[-1] > seq_idx[0]:
            out[seq_idx[0] : seq_idx[-1] + 1] = seg
        else:
            tail_len = n - seq_idx[0]
            out[seq_idx[0] :] = seg[:tail_len]
            out[: seq_idx[-1] + 1] = seg[tail_len:]
        flattened_spans.append((L, i0, steps))
        # point count may have changed; recompute n
        n = len(out)
        pts = out  # keep chord_dev/arc_len consistent for the next pass

    for L, i0, steps in flattened_spans:
        print(f"  force_straights: flattened {L:.0f}m arc (idx {i0}, {steps} pts)")
    return out


# --- 2) landmark detection (on the GLB shape) ------------------------------


def find_landmarks(pts):
    """Locate the two official straights and the T14 hairpin on the polyline.

    Returns dict:
      back_straight: (i0, i1)   longest straight  (T13-T14)
      sf_straight:   (i0, i1)   second longest     (T16-T1)
      t14_idx:       int        tightest corner after the back straight
      t6_idx:        int        second tightest corner
    """
    n = len(pts)
    # Find nearly-straight runs by chord deviation (robust to spline wobble).
    runs = []
    j = 0
    while j < n:
        if _turn_deg(pts, j, window=3, closed=True) > 3.0:
            j += 1
            continue
        k = j
        while (k + 1) % n != j and _turn_deg(pts, (k + 1) % n, window=3, closed=True) <= 3.0:
            k = (k + 1) % n
            if k < j:
                break
        if k > j and (k - j) >= 2:
            a, b = pts[j], pts[k]
            vx, vz = b[0] - a[0], b[1] - a[1]
            L = math.hypot(vx, vz)
            if L > 1.0:
                dev = 0.0
                for m in range(j, k + 1):
                    p = pts[m]
                    dev = max(dev, abs((p[0] - a[0]) * vz - (p[1] - a[1]) * vx) / L)
                run = _poly_len(pts[j : k + 1], closed=False)
                if run >= 150.0 and dev <= 4.0:
                    runs.append((run, j, k))
        j = k + 1 if k >= j else n
    runs.sort(reverse=True)

    back = (runs[0][1], runs[0][2]) if runs else (0, n // 2)
    sf = (runs[1][1], runs[1][2]) if len(runs) > 1 else (n // 2, n - 1)

    # T14 hairpin: tightest corner in the 80 m after the back straight.
    best_r, best_i = 1e9, back[1]
    for d in range(0, min(40, n)):
        i = (back[1] + d) % n
        r = _local_radius(pts, i, closed=True)
        if r < best_r:
            best_r, best_i = r, i
    t14 = best_i

    # T6: second tightest that is NOT adjacent to the back straight.
    radii = [(_local_radius(pts, i, closed=True), i) for i in range(n)]
    radii.sort()
    t6 = radii[0][1]
    for r, i in radii:
        along = min(abs(i - t14), n - abs(i - t14))
        if along > n // 6:
            t6 = i
            break

    return {
        "back_straight": back,
        "sf_straight": sf,
        "t14_idx": t14,
        "t6_idx": t6,
        "back_len": runs[0][0] if runs else 0.0,
        "sf_len": runs[1][0] if len(runs) > 1 else 0.0,
    }


# --- 3) official widths ----------------------------------------------------


def official_widths(pts, landmarks):
    """14 m typical, 20 m at T14/T15, 13 m at the tightest corners, 15 m on
    the two long straights — per 中汽联档案."""
    n = len(pts)
    t14 = landmarks["t14_idx"]
    t6 = landmarks["t6_idx"]
    back0, back1 = landmarks["back_straight"]
    sf0, sf1 = landmarks["sf_straight"]

    widths = [WIDTH_TYPICAL] * n

    def mark_circle(center_idx, radius_m, width):
        for i in range(n):
            if _dist(pts[center_idx], pts[i]) <= radius_m:
                widths[i] = width

    # T6 发夹 13 m
    mark_circle(t6, 60.0, WIDTH_MIN)
    # Two long straights 15 m
    for i in range(n):
        for (a, b) in ((back0, back1), (sf0, sf1)):
            if a <= b and a <= i <= b:
                widths[i] = 15.0

    # Smooth so width changes are gradual.
    sm = widths[:]
    for i in range(n):
        w = 0.0
        for k in range(-3, 4):
            w += widths[(i + k) % n]
        sm[i] = w / 7.0

    # T14/T15 加宽 20 m (官方明确) — apply AFTER smoothing so the peak survives.
    for i in range(n):
        if _dist(pts[t14], pts[i]) <= 80.0:
            sm[i] = WIDTH_MAX
        elif _dist(pts[t14], pts[i]) <= 110.0:
            t = (_dist(pts[t14], pts[i]) - 80.0) / 30.0
            sm[i] = WIDTH_MAX + (sm[i] - WIDTH_MAX) * t
    return sm


# --- 4) official elevation -------------------------------------------------


def official_elevation(ys_mesh, pts, landmarks):
    """Reshape the GLB mesh elevation profile onto the official axis envelope.

    The mesh tells us WHERE the track is high/low (T2 ridge, T3 valley).
    The archive tells us the exact axis range +4.50 .. +11.24 m and the
    slope caps (3% up / 8% down).
    """
    ys = list(ys_mesh)
    if not ys:
        return [ELEV_LOW + (ELEV_HIGH - ELEV_LOW) * 0.5] * len(pts)

    lo, hi = min(ys), max(ys)
    if hi - lo < 1e-6:
        ys = [ELEV_LOW] * len(ys)
    else:
        # Affine map mesh range onto official range — preserves hill shape.
        k = (ELEV_HIGH - ELEV_LOW) / (hi - lo)
        ys = [ELEV_LOW + (y - lo) * k for y in ys]

    # Enforce slope caps by local averaging where the grade is too steep.
    n = len(ys)
    for _ in range(8):
        changed = False
        for i in range(n):
            a, b = pts[i], pts[(i + 1) % n]
            ds = _dist(a, b)
            if ds < 1.0:
                continue
            g = (ys[(i + 1) % n] - ys[i]) / ds
            if g > MAX_UPHILL or g < -MAX_DOWNHILL:
                mid = 0.5 * (ys[i] + ys[(i + 1) % n])
                ys[i] = 0.5 * (ys[i] + mid)
                ys[(i + 1) % n] = 0.5 * (ys[(i + 1) % n] + mid)
                changed = True
        if not changed:
            break

    # Keep the envelope exact after smoothing.
    lo, hi = min(ys), max(ys)
    if hi - lo > 1e-6:
        k = (ELEV_HIGH - ELEV_LOW) / (hi - lo)
        ys = [ELEV_LOW + (y - lo) * k for y in ys]
    return ys


# --- 5) official runoff ----------------------------------------------------


def official_runoff(pts, widths, landmarks):
    """Gravel traps at the official gravel corners, grass elsewhere.

    中汽联档案 points out gravel at T1-T3 (螺线), T6 (发夹), T14/T15 (发卡加宽).
    Outside of a right turn is the driver's LEFT band.
    """
    n = len(pts)
    t14 = landmarks["t14_idx"]
    t6 = landmarks["t6_idx"]

    # Default: grass 12, small gravel 6 on both sides.
    gl = [12.0] * n
    vl = [6.0] * n
    gr = [12.0] * n
    vr = [6.0] * n

    def blob(center_idx, radius_m, g, v):
        for i in range(n):
            if _dist(pts[center_idx], pts[i]) <= radius_m:
                gl[i] = g
                vl[i] = v
                gr[i] = g
                vr[i] = v

    blob(t14, 100.0, 16.0, 18.0)   # T14 发卡：外侧大碎石
    blob(t6, 70.0, 14.0, 16.0)     # T6 发夹
    # T1-T3 螺线：找 S/F 直道另一端附近的连续高曲率区
    sf0, sf1 = landmarks["sf_straight"]
    snail = (sf1 + 2) % n
    blob(snail, 120.0, 14.0, 14.0)

    # Push gravel to the OUTSIDE of each turn.
    out_gl, out_vl, out_gr, out_vr = gl[:], vl[:], gr[:], vr[:]
    for i in range(n):
        sgn = _signed_turn(pts, i, closed=True)
        # In (x right, z down): cross > 0 = right-hand turn for the driver.
        # Outside of a right turn is the LEFT band.
        if sgn > 0:
            out_gl[i], out_vl[i] = gl[i], vl[i]
            out_gr[i], out_vr[i] = min(gr[i], 10.0), min(vr[i], 4.0)
        elif sgn < 0:
            out_gl[i], out_vl[i] = min(gl[i], 10.0), min(vl[i], 4.0)
            out_gr[i], out_vr[i] = gr[i], vr[i]
    return out_gl, out_vl, out_gr, out_vr


# --- 6) start/finish placement --------------------------------------------


def pick_start(pts, landmarks):
    """Start line on the S/F straight (T16-T1), not the back straight.

    Official checkered flag sits on the main straight roughly 40 % of the way
    from T16 toward T1. Returns the index to rotate the loop to.
    """
    n = len(pts)
    a, b = landmarks["sf_straight"]
    if b <= a:
        a, b = 0, n // 2
    return a + int(0.40 * (b - a))


# --- 7) scale to official lap length --------------------------------------


def scale_to_lap_length(pts, target=LAP_LENGTH):
    lap = _poly_len(pts, closed=True)
    if lap < 1.0:
        return pts
    k = target / lap
    cx = sum(p[0] for p in pts) / len(pts)
    cz = sum(p[1] for p in pts) / len(pts)
    return [((p[0] - cx) * k + cx, (p[1] - cz) * k + cz) for p in pts]


def _resample_values(pts_old, vals, pts_new):
    """Arc-length interpolate per-point values from pts_old onto pts_new."""
    n_old = len(pts_old)
    if n_old == 0:
        return [0.0] * len(pts_new)
    c = _cum_lens(pts_old, closed=True)
    total = c[-1] if c[-1] > 0 else 1.0

    def at(s):
        s = s % total
        lo, hi = 0, n_old
        while lo < hi:
            mid = (lo + hi) // 2
            if c[mid] < s:
                lo = mid + 1
            else:
                hi = mid
        i = max(0, min(n_old - 1, lo - 1))
        j = (i + 1) % n_old
        seg = c[i + 1] - c[i] if c[i + 1] > c[i] else 1e-9
        t = (s - c[i]) / seg
        return vals[i] * (1.0 - t) + vals[j] * t

    c2 = _cum_lens(pts_new, closed=True)
    return [at(s) for s in c2[:-1]]


# --- driver ----------------------------------------------------------------


def apply_official(pts_xy, ys_mesh):
    """Full official-spec pass. Returns (pts_xy, ys, widths, gl, vl, gr, vr, info)."""
    pts = [tuple(p) for p in pts_xy]
    n = len(pts)
    if n < 4:
        raise ValueError("centerline too short")

    # 1) straighten first so landmark detection sees clean straights.
    #    Point count may change — resample the mesh elevation shape onto the
    #    new polyline before re-parameterising it.
    pts_straight = force_straights(pts)
    ys_shape = _resample_values(pts, list(ys_mesh), pts_straight)

    # 2) scale to official lap length (uniform; keeps straightness)
    pts = scale_to_lap_length(pts_straight)

    landmarks = find_landmarks(pts)
    widths = official_widths(pts, landmarks)
    ys = official_elevation(ys_shape, pts, landmarks)
    gl, vl, gr, vr = official_runoff(pts, widths, landmarks)

    # 3) rotate so start sits on the S/F straight
    i0 = pick_start(pts, landmarks)
    pts = pts[i0:] + pts[:i0]
    widths = widths[i0:] + widths[:i0]
    ys = ys[i0:] + ys[:i0]
    gl = gl[i0:] + gl[:i0]
    vl = vl[i0:] + vl[:i0]
    gr = gr[i0:] + gr[:i0]
    vr = vr[i0:] + vr[:i0]

    info = {
        "lap": _poly_len(pts, closed=True),
        "back_straight_len": landmarks["back_len"],
        "sf_straight_len": landmarks["sf_len"],
        "width_min": min(widths),
        "width_max": max(widths),
        "elev_min": min(ys),
        "elev_max": max(ys),
    }
    return pts, ys, widths, gl, vl, gr, vr, info
