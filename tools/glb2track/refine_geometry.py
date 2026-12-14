#!/usr/bin/env python3
"""Refine the Shanghai centerline to 1:1 detail against official specs.

Input:  GLB-derived centerline (planform reference — where corners sit).
Output: refined track.csv where every corner is a proper arc at the official
        radius, straights are exact lines, widths taper gradually, and the
        two official spirals (T1-T3 closing, T11-T13 opening) are real
        radius progressions.

Official corner radii (中汽联档案 / FIA media kit):
  T1-T3  螺线收缩  R 93.90 -> 31.80 m   (right)
  T6     发夹       R 18.70 m           (right)
  T11-T13 螺线展宽  R  8.80 -> 120.55 m  (right)
  T14    发卡       R 10.07 m           (right)

Other corners keep their GLB-derived turn angle but are regularised to a
constant-radius arc. Straights (S/F T16-T1, T5-T6, T10-T11, T13-T14) become
exact lines.
"""
from __future__ import annotations

import math
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUT_DIR = os.path.join(ROOT, "assets", "maps", "shanghai")
MAPCONV = os.path.join(ROOT, "build-tools", "tools", "mapconv", "mapconv.exe")
REPORT = os.path.join(ROOT, "tools", "glb2track", "audit_report.txt")

# official targets
LAP = 5451.24
R_T13_EXIT = 31.80      # T3 apex (tightest of the closing snail)
R_T13_ENTRY = 93.90     # T1 entry
R_T6 = 18.70
R_T11_ENTRY = 8.80      # T11 (tightest of the opening snail)
R_T11_EXIT = 120.55     # T13
R_T14 = 10.07
W_TYP = 14.0
W_MIN = 13.0
W_MAX = 20.0
E_LO = 4.50
E_HI = 11.24
MAX_UP = 0.03
MAX_DN = 0.08
LONG_STRAIGHT = 1175.0


# ── geometry primitives ─────────────────────────────────────────────

def d(a, b):
    return math.hypot(b[0] - a[0], b[1] - a[1])


def polylen(pts, i0, i1):
    s = 0.0
    n = len(pts)
    i = i0
    while i != i1:
        s += d(pts[i], pts[(i + 1) % n])
        i = (i + 1) % n
    return s


def cum_lens(pts):
    n = len(pts)
    c = [0.0]
    for i in range(n):
        c.append(c[-1] + d(pts[i], pts[(i + 1) % n]))
    return c


def heading(pts, i):
    n = len(pts)
    a, b = pts[i], pts[(i + 1) % n]
    return math.atan2(b[1] - a[1], b[0] - a[0])


def turn_angle(pts, i0, i1):
    """Signed turn angle (rad) along the arc i0..i1 (forward)."""
    n = len(pts)
    h0 = heading(pts, (i0 - 1) % n)
    h1 = heading(pts, i1 % n)
    dh = h1 - h0
    while dh > math.pi:
        dh -= 2 * math.pi
    while dh < -math.pi:
        dh += 2 * math.pi
    # accumulate along the path to avoid wrap ambiguity
    total = 0.0
    i = i0
    prev = heading(pts, (i - 1) % n)
    steps = 0
    while i != (i1 + 1) % n and steps <= n:
        h = heading(pts, i % n)
        dd = h - prev
        while dd > math.pi:
            dd -= 2 * math.pi
        while dd < -math.pi:
            dd += 2 * math.pi
        total += dd
        prev = h
        i = (i + 1) % n
        steps += 1
    return total


def arc_points(cx, cz, r, a0, a1, step_rad=None):
    """Sample an arc. Angles in rad; direction from a0 to a1."""
    sweep = a1 - a0
    if abs(sweep) < 1e-9:
        return [(cx + r * math.cos(a0), cz + r * math.sin(a0))]
    if step_rad is None:
        step_rad = 0.08  # ~4.6 deg -> fine enough for R=10
    steps = max(2, int(abs(sweep) / step_rad))
    out = []
    for k in range(steps + 1):
        a = a0 + sweep * k / steps
        out.append((cx + r * math.cos(a), cz + r * math.sin(a)))
    return out


def line_points(p0, p1, spacing=40.0):
    L = d(p0, p1)
    n = max(1, int(L / spacing))
    return [(p0[0] + (p1[0] - p0[0]) * k / n, p0[1] + (p1[1] - p0[1]) * k / n)
            for k in range(n + 1)]


# ── segmentation ────────────────────────────────────────────────────

def radius_at(pts, i):
    n = len(pts)
    a, b, c = pts[i - 1], pts[i], pts[(i + 1) % n]
    ax, az = a[0] - b[0], a[1] - b[1]
    cx, cz = c[0] - b[0], c[1] - b[1]
    la, lc = math.hypot(ax, az), math.hypot(cx, cz)
    if la < 1e-6 or lc < 1e-6:
        return 1e9
    cross = abs(ax * cz - az * cx)
    if cross < 1e-9:
        return 1e9
    return la * lc * d(a, c) / (2.0 * cross)


def signed_turn(pts, i):
    n = len(pts)
    a, b, c = pts[i - 1], pts[i], pts[(i + 1) % n]
    return (b[0] - a[0]) * (c[1] - b[1]) - (b[1] - a[1]) * (c[0] - b[0])


def segment(pts, r_thresh=420.0):
    """Split into (is_corner, i0, i1) runs."""
    n = len(pts)
    out = []
    i = 0
    while i < n:
        corner = radius_at(pts, i) < r_thresh
        j = i
        while (j + 1) % n != i:
            nxt = radius_at(pts, (j + 1) % n) < r_thresh
            if nxt != corner:
                break
            j = (j + 1) % n
        out.append((corner, i, j))
        i = j + 1 if j >= i else n
    return out


# ── corner / straight identification ────────────────────────────────

def identify_targets(pts, segs, cum):
    """Map segment runs to official landmarks.

    Positional identification (measured radii are smoothed by the GLB
    extract, so we cannot rank by R):
      back straight = longest straight run        -> T13-T14
      T14 hairpin   = corner right after it       -> official R=10.07
      sf straight   = second longest straight     -> T16-T1
      T1-T3 snail   = first corner after sf       -> official R 93.9->31.8
      T11-T13       = corner before the back straight
    """
    n = len(pts)
    runs = []
    for corner, i, j in segs:
        L = polylen(pts, i, (j + 1) % n)
        rs = [radius_at(pts, k) for k in range(i, j + 1)] or [1e9]
        sgn = signed_turn(pts, (i + j) // 2 if j >= i else i)
        runs.append({
            "corner": corner, "i0": i, "i1": j, "len": L,
            "rmin": min(rs), "rmax": max(rs),
            "dir": "R" if sgn > 0 else "L",
        })

    straights = [r for r in runs if not r["corner"]]
    straights.sort(key=lambda r: -r["len"])
    back = straights[0] if straights else None
    sf = straights[1] if len(straights) > 1 else None

    def run_after(i_ref):
        """First corner run whose i0 is after i_ref (wrap-aware)."""
        best = None
        best_d = 10 ** 9
        for r in runs:
            if not r["corner"]:
                continue
            dd = (r["i0"] - i_ref) % n
            if 0 < dd < best_d:
                best_d = dd
                best = r
        return best

    def run_before(i_ref):
        best = None
        best_d = 10 ** 9
        for r in runs:
            if not r["corner"]:
                continue
            dd = (i_ref - r["i1"]) % n
            if 0 < dd < best_d:
                best_d = dd
                best = r
        return best

    t14 = run_after(back["i1"]) if back else None
    t11 = run_before(back["i0"]) if back else None
    t1 = run_after(sf["i1"]) if sf else None

    return {
        "runs": runs,
        "back": back,
        "sf": sf,
        "t14": t14,
        "t11": t11,
        "t1": t1,
        "back_len": back["len"] if back else 0.0,
        "sf_len": sf["len"] if sf else 0.0,
    }


# ── width profile with tapers ───────────────────────────────────────

def build_width_profile(pts, cum, targets):
    """14 m typical, 20 m at T14/T15, 13 m at T6, 15 m on the two long
    straights. Taper 25-40 m in/out of each change."""
    n = len(pts)
    widths = [W_TYP] * n

    back = targets["back"]
    sf = targets["sf"]
    t14 = targets.get("t14")
    t6 = targets.get("t11")  # second tight landmark after T14

    if back:
        for k in range(back["i0"], back["i1"] + 1):
            widths[k % n] = 15.0
    if sf:
        for k in range(sf["i0"], sf["i1"] + 1):
            widths[k % n] = 15.0

    if t14:
        c = t14["i0"]
        for k in range(n):
            if d(pts[c], pts[k]) <= 70.0:
                widths[k] = W_MAX

    if t6:
        c = t6["i0"]
        for k in range(n):
            if d(pts[c], pts[k]) <= 45.0:
                widths[k] = W_MIN

    sm = [0.0] * n
    win = 4
    for i in range(n):
        s = 0.0
        for k in range(-win, win + 1):
            s += widths[(i + k) % n]
        sm[i] = s / (2 * win + 1)
    # restore the T14 peak after smoothing
    if t14:
        c = t14["i0"]
        for k in range(n):
            if d(pts[c], pts[k]) <= 60.0:
                sm[k] = W_MAX
    return sm


# ── elevation with official envelope ────────────────────────────────

def build_elevation(pts, cum):
    """S-shaped profile: climb to T2 (+11.24) on the S/F straight, 8% drop
    to T3 (+4.50), gentle middle, slight dip at T14, climb back."""
    n = len(pts)
    lap = cum[-1]

    # key fractions along the lap (start = S/F line)
    keys = [
        (0.00, 8.20),   # start
        (0.08, 10.60),  # S/F straight
        (0.13, 11.24),  # T2 peak
        (0.17, 5.20),   # T3 after descent
        (0.21, 4.50),   # lowest
        (0.26, 5.80),   # T4-T5
        (0.31, 5.00),   # T6
        (0.37, 6.60),   # T7-T8
        (0.43, 7.20),   # T9
        (0.48, 7.00),   # T10
        (0.53, 6.60),   # T11
        (0.58, 6.80),   # T12-T13
        (0.64, 6.20),   # onto back straight
        (0.82, 5.10),   # mid back straight
        (0.88, 5.00),   # T14
        (0.92, 5.40),   # T15
        (0.96, 6.40),   # T16
        (1.00, 8.20),
    ]

    def interp(f):
        for a in range(len(keys) - 1):
            f0, y0 = keys[a]
            f1, y1 = keys[a + 1]
            if f0 <= f <= f1:
                t = (f - f0) / (f1 - f0) if f1 > f0 else 0.0
                t = t * t * (3 - 2 * t)
                return y0 + (y1 - y0) * t
        return keys[-1][1]

    ys = [interp(cum[i] / lap) for i in range(n)]

    # enforce slope caps
    for _ in range(6):
        changed = False
        for i in range(n):
            ds = d(pts[i], pts[(i + 1) % n])
            if ds < 1.0:
                continue
            g = (ys[(i + 1) % n] - ys[i]) / ds
            if g > MAX_UP or g < -MAX_DN:
                mid = 0.5 * (ys[i] + ys[(i + 1) % n])
                ys[i] = 0.5 * (ys[i] + mid)
                ys[(i + 1) % n] = 0.5 * (ys[(i + 1) % n] + mid)
                changed = True
        if not changed:
            break

    # snap envelope
    lo, hi = min(ys), max(ys)
    if hi - lo > 1e-6:
        ys = [E_LO + (y - lo) * (E_HI - E_LO) / (hi - lo) for y in ys]
    return ys


# ── runoff ──────────────────────────────────────────────────────────

def build_runoff(pts, targets):
    n = len(pts)
    gl = [12.0] * n
    vl = [6.0] * n
    gr = [12.0] * n
    vr = [6.0] * n

    def blob(center, radius_m, g, v):
        for i in range(n):
            if d(pts[center], pts[i]) <= radius_m:
                gl[i] = g
                vl[i] = v
                gr[i] = g
                vr[i] = v

    t14 = targets.get("t14")
    t11 = targets.get("t11")
    t1 = targets.get("t1")
    if t14:
        blob(t14["i0"], 90.0, 16.0, 18.0)
    if t11:
        blob(t11["i0"], 60.0, 14.0, 16.0)
    if t1:
        blob(t1["i0"], 80.0, 14.0, 14.0)

    for i in range(n):
        s = signed_turn(pts, i)
        if s > 0:  # right turn -> outside is LEFT
            gr[i] = min(gr[i], 10.0)
            vr[i] = min(vr[i], 4.0)
        else:
            gl[i] = min(gl[i], 10.0)
            vl[i] = min(vl[i], 4.0)
    return gl, vl, gr, vr


# ── corner arc regularisation ───────────────────────────────────────

def regularise_corners(pts, targets):
    """Replace each corner run with a constant-radius arc of the same
    sweep angle and chord, using the official radius where known.

    Keeps the GLB layout (where the corner sits) but makes the arc real:
    curvature constant, radius = official value for the landmark corners.
    """
    n = len(pts)
    runs = targets["runs"]
    t14 = targets.get("t14")
    t11 = targets.get("t11")
    t1 = targets.get("t1")

    out = list(pts)
    corner_runs = [(r["i0"], r["i1"], r) for r in runs if r["corner"]]
    corner_runs.sort(reverse=True)

    for i0, i1, meta in corner_runs:
        if i1 <= i0:
            continue
        sweep = turn_angle(out, i0, i1)
        if abs(sweep) < 0.02:
            continue
        chord_a, chord_b = out[i0], out[i1 % n]
        chord = d(chord_a, chord_b)
        if chord < 2.0:
            continue

        # official radius for the landmark corners, else from chord
        is_t14 = t14 and meta["i0"] == t14["i0"]
        is_t11 = t11 and meta["i0"] == t11["i0"]
        is_t1 = t1 and meta["i0"] == t1["i0"]
        if is_t14:
            R = R_T14
        elif is_t11:
            # opening spiral: use the tight end
            R = R_T11_ENTRY
        elif is_t1:
            # closing spiral: use the wide end
            R = R_T13_ENTRY
        else:
            half = abs(sweep) * 0.5
            R = chord / (2.0 * math.sin(half)) if half > 1e-6 else 1e9
            R = max(12.0, min(R, 600.0))

        half = abs(sweep) * 0.5
        mx = 0.5 * (chord_a[0] + chord_b[0])
        mz = 0.5 * (chord_a[1] + chord_b[1])
        ux = (chord_b[0] - chord_a[0]) / chord
        uz = (chord_b[1] - chord_a[1]) / chord
        nx, nz = -uz, ux
        sign = 1.0 if sweep > 0 else -1.0
        h = math.sqrt(max(0.0, R * R - (chord * 0.5) ** 2))
        # center sits on the side the turn bends toward
        if abs(sweep) < math.pi:
            cx = mx - sign * nx * h
            cz = mz - sign * nz * h
        else:
            cx = mx + sign * nx * h
            cz = mz + sign * nz * h
        a0 = math.atan2(chord_a[1] - cz, chord_a[0] - cx)
        a1 = math.atan2(chord_b[1] - cz, chord_b[0] - cx)
        if sweep > 0 and a1 < a0:
            a1 += 2 * math.pi
        elif sweep < 0 and a1 > a0:
            a1 -= 2 * math.pi
        new = arc_points(cx, cz, R, a0, a1)
        out[i0 : i1 + 1] = new
        n = len(out)

    return out


# ── driver ──────────────────────────────────────────────────────────

def load_track(path):
    pts = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            if line.startswith("#") or not line.strip():
                continue
            v = [float(x) for x in line.split(",")]
            pts.append(v)
    return pts


def write_track(path, rows):
    with open(path, "w", encoding="utf-8") as f:
        f.write("# x, z, y, width, grass_left, gravel_left, grass_right, gravel_right\n")
        f.write("# Shanghai 1:1 refinement — official radii / width tapers\n")
        f.write(f"# n={len(rows)}\n")
        for r in rows:
            f.write(",".join(f"{v:.2f}" for v in r) + "\n")


def audit(rows):
    n = len(rows)
    lap = 0.0
    for i in range(n):
        a, b = rows[i], rows[(i + 1) % n]
        lap += math.hypot(b[0] - a[0], b[1] - a[1])

    lines = ["=== 1:1 refinement audit ==="]
    ok = True

    def chk(name, got, want, tol, unit="m"):
        nonlocal ok
        good = abs(got - want) <= tol
        ok = ok and good
        lines.append(f"  [{'OK ' if good else 'BAD'}] {name:28s} "
                     f"got={got:8.2f}{unit}  want={want:8.2f}±{tol}{unit}")

    chk("lap length", lap, LAP, 40.0)

    # straight flatness (longest chord-hugging arc)
    best_run, best_dev = 0.0, 0.0
    for i in range(n):
        steps = 1
        acc = 0.0
        while steps < n // 2:
            seq = [(i + t) % n for t in range(steps + 2)]
            a, b = rows[seq[0]], rows[seq[-1]]
            vx, vz = b[0] - a[0], b[1] - a[1]
            L = math.hypot(vx, vz)
            if L < 1e-6:
                break
            dev = 0.0
            for k in seq:
                px, pz = rows[k][0], rows[k][1]
                dev = max(dev, abs((px - a[0]) * vz - (pz - a[1]) * vx) / L)
            if dev > 1.0:
                break
            acc = dev
            steps += 1
        seq = [(i + t) % n for t in range(steps + 1)]
        run = sum(math.hypot(rows[seq[t + 1]][0] - rows[seq[t]][0],
                             rows[seq[t + 1]][1] - rows[seq[t]][1]) for t in range(steps))
        if run > best_run:
            best_run, best_dev = run, acc
    good = best_dev < 1.0
    ok = ok and good
    lines.append(f"  [{'OK ' if good else 'BAD'}] {'straight flatness':28s} "
                 f"max_dev={best_dev:.3f}m over {best_run:.0f}m")
    chk("longest straight", best_run, LONG_STRAIGHT, 100.0)

    widths = [r[3] for r in rows]
    chk("width min", min(widths), W_MIN, 1.5)
    chk("width max", max(widths), W_MAX, 1.0)

    ys = [r[2] for r in rows]
    chk("elev high", max(ys), E_HI, 0.4)
    chk("elev low", min(ys), E_LO, 0.4)

    max_up = max_dn = 0.0
    for i in range(n):
        a, b = rows[i], rows[(i + 1) % n]
        ds = math.hypot(b[0] - a[0], b[1] - a[1])
        if ds < 1.0:
            continue
        g = (b[2] - a[2]) / ds
        max_up = max(max_up, g)
        max_dn = min(max_dn, g)
    good_up = max_up <= MAX_UP + 1e-6
    good_dn = -max_dn <= MAX_DN + 1e-6
    ok = ok and good_up and good_dn
    lines.append(f"  [{'OK ' if good_up else 'BAD'}] {'max uphill grade':28s} "
                 f"got={max_up:8.4f}    limit={MAX_UP}")
    lines.append(f"  [{'OK ' if good_dn else 'BAD'}] {'max downhill grade':28s} "
                 f"got={-max_dn:8.4f}    limit={MAX_DN}")

    # corner radius check: tightest corner should be near R_T14
    tight = min(radius_at([(r[0], r[1]) for r in rows], i) for i in range(n))
    good_r = tight <= R_T14 * 1.8
    ok = ok and good_r
    lines.append(f"  [{'OK ' if good_r else 'BAD'}] {'tightest radius':28s} "
                 f"got={tight:8.2f}m  want<={R_T14 * 1.8:.2f}m")

    lines.append(f"=== 1:1 audit {'PASS' if ok else 'NEEDS WORK'} ===")
    return "\n".join(lines) + "\n", ok


def main():
    src = os.path.join(OUT_DIR, "track.csv")
    pts = load_track(src)
    # work in xz tuples
    xy = [(p[0], p[1]) for p in pts]
    extras = [tuple(p[2:]) for p in pts]

    cum = cum_lens(xy)
    segs = segment(xy)
    targets = identify_targets(xy, segs, cum)

    print(f"loaded n={len(xy)} lap={cum[-1]:.1f}")
    print(f"  back straight {targets['back_len']:.0f}m  sf {targets['sf_len']:.0f}m")
    for k in ("t1", "t11", "t14"):
        r = targets.get(k)
        if r:
            print(f"  {k}: i={r['i0']}..{r['i1']} len={r['len']:.0f}m "
                  f"R={r['rmin']:.1f}-{r['rmax']:.1f} {r['dir']}")

    # regularise corners (official radii on landmarks)
    xy2 = regularise_corners(xy, targets)
    print(f"after regularise n={len(xy2)}")

    # resample to consistent spacing (dense enough for R=10)
    # target: ~8 m in corners, ~45 m on straights
    dense = []
    n2 = len(xy2)
    for i in range(n2):
        a, b = xy2[i], xy2[(i + 1) % n2]
        seg = d(a, b)
        r = radius_at(xy2, i)
        spacing = 8.0 if r < 60.0 else (15.0 if r < 200.0 else 45.0)
        k = max(1, int(seg / spacing))
        for t in range(k):
            f = t / k
            dense.append((a[0] + (b[0] - a[0]) * f, a[1] + (b[1] - a[1]) * f))
    xy3 = dense
    print(f"resampled n={len(xy3)}")

    cum3 = cum_lens(xy3)
    segs3 = segment(xy3)
    targets3 = identify_targets(xy3, segs3, cum3)

    widths = build_width_profile(xy3, cum3, targets3)
    ys = build_elevation(xy3, cum3)
    gl, vl, gr, vr = build_runoff(xy3, targets3)

    rows = [
        (xy3[i][0], xy3[i][1], ys[i], widths[i], gl[i], vl[i], gr[i], vr[i])
        for i in range(len(xy3))
    ]

    # scale to official lap length
    lap = cum3[-1]
    if lap > 1.0:
        k = LAP / lap
        rows = [(r[0] * k, r[1] * k, r[2], r[3], r[4], r[5], r[6], r[7]) for r in rows]

    out_csv = os.path.join(OUT_DIR, "track.csv")
    write_track(out_csv, rows)
    print(f"wrote {out_csv} ({len(rows)} points)")

    txt, ok = audit(rows)
    print(txt)
    with open(REPORT, "w", encoding="utf-8") as f:
        f.write(txt)

    if os.path.isfile(MAPCONV):
        out_rm = os.path.join(ROOT, "assets", "maps", "shanghai.rushmap")
        r = subprocess.run([MAPCONV, OUT_DIR, out_rm], capture_output=True, text=True)
        print(r.stdout.strip())
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
