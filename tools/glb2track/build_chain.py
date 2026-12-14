#!/usr/bin/env python3
"""Build the Shanghai centerline as a segment chain at 1:1 detail.

Geometry source: GLB layout (segment order, straight lengths, turn angles).
Numeric detail: official archive (corner radii, width, elevation).

The chain is a sequence of Line and Arc segments. Each corner becomes a real
constant-radius arc at the official radius; each straight becomes an exact
line. Spiral corners (T1-T3 closing, T11-T13 opening) become a short series
of arcs with a linearly changing radius.

Official (中汽联档案 / FIA):
  T1-T3   R 93.90 -> 31.80  closing snail, right
  T6      R 18.70           hairpin, right
  T11-T13 R  8.80 -> 120.55 opening snail, right
  T14     R 10.07           hairpin, right
  longest straight T13-T14  1175 m
  width 13-15 (typ 14), T14/T15 up to 20
  elev  +4.50 .. +11.24 (T2 highest)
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

LAP = 5451.24
LONGEST = 1175.0
W_TYP, W_MIN, W_MAX = 14.0, 13.0, 20.0
E_LO, E_HI = 4.50, 11.24
MAX_UP, MAX_DN = 0.03, 0.08
R_T6_OFFICIAL = 18.70
R_T14_OFFICIAL = 10.07


# ── primitives ──────────────────────────────────────────────────────

class Line:
    def __init__(self, length: float):
        self.length = length


class Arc:
    """Constant-radius arc. sweep>0 = right (clockwise in x/z-down)."""

    def __init__(self, radius: float, sweep: float):
        self.radius = radius
        self.sweep = sweep  # signed radians

    @property
    def length(self):
        return abs(self.radius * self.sweep)


class Spiral:
    """Radius changes linearly from r0 to r1 over `sweep` radians."""

    def __init__(self, r0: float, r1: float, sweep: float):
        self.r0 = r0
        self.r1 = r1
        self.sweep = sweep

    @property
    def length(self):
        return abs((self.r0 + self.r1) * 0.5 * self.sweep)


def walk(segments, step=6.0):
    """Sample the chain into a polyline (x, z) list.

    Start at origin heading +x. In (x, z-down) a right turn (sweep>0)
    increases the heading angle: +x -> +z -> -x -> -z.
    """
    x, z = 0.0, 0.0
    h = 0.0  # heading, 0 = +x
    pts = [(x, z)]
    for seg in segments:
        if isinstance(seg, Line):
            n = max(1, int(seg.length / step))
            for k in range(1, n + 1):
                s = seg.length * k / n
                pts.append((x + s * math.cos(h), z + s * math.sin(h)))
            x += seg.length * math.cos(h)
            z += seg.length * math.sin(h)
        elif isinstance(seg, Arc):
            r = seg.radius
            sweep = seg.sweep  # >0 right (h increases), <0 left
            n = max(3, int(abs(sweep) * r / step))
            # center sits to the right for a right turn, left for a left turn
            side = 1.0 if sweep > 0 else -1.0
            cx = x + side * r * math.cos(h + math.pi / 2)
            cz = z + side * r * math.sin(h + math.pi / 2)
            a0 = math.atan2(z - cz, x - cx)
            for k in range(1, n + 1):
                a = a0 + sweep * k / n
                nx = cx + r * math.cos(a)
                nz = cz + r * math.sin(a)
                pts.append((nx, nz))
                x, z = nx, nz
                h += sweep / n
        elif isinstance(seg, Spiral):
            r0, r1, sweep = seg.r0, seg.r1, seg.sweep
            n = max(6, int(abs((r0 + r1) * 0.5 * sweep) / step))
            side = 1.0 if sweep > 0 else -1.0
            for k in range(1, n + 1):
                t = k / n
                r = r0 + (r1 - r0) * t
                da = sweep / n
                cx = x + side * r * math.cos(h + math.pi / 2)
                cz = z + side * r * math.sin(h + math.pi / 2)
                a0 = math.atan2(z - cz, x - cx)
                a = a0 + da
                nx = cx + r * math.cos(a)
                nz = cz + r * math.sin(a)
                pts.append((nx, nz))
                x, z = nx, nz
                h += da
    return pts


# ── measure the GLB reference for sweep angles / straight lengths ────

def load_track(path):
    rows = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            if line.startswith("#") or not line.strip():
                continue
            v = [float(x) for x in line.split(",")]
            rows.append(v)
    return rows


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
    return la * lc * math.hypot(c[0] - a[0], c[1] - a[1]) / (2.0 * cross)


def signed_turn(pts, i):
    n = len(pts)
    a, b, c = pts[i - 1], pts[i], pts[(i + 1) % n]
    return (b[0] - a[0]) * (c[1] - b[1]) - (b[1] - a[1]) * (c[0] - b[0])


def measure_reference(rows):
    """Return a list of segment dicts measured from the GLB centerline."""
    pts = [(r[0], r[1]) for r in rows]
    n = len(pts)
    runs = []
    i = 0
    while i < n:
        corner = radius_at(pts, i) < 420.0
        j = i
        while (j + 1) % n != i and (radius_at(pts, (j + 1) % n) < 420.0) == corner:
            j = (j + 1) % n
        # length + sweep
        length = 0.0
        sweep = 0.0
        prev_h = math.atan2(pts[i][1] - pts[(i - 1) % n][1],
                            pts[i][0] - pts[(i - 1) % n][0])
        for k in range(i, j + 1):
            k2 = (k + 1) % n
            length += math.hypot(pts[k2][0] - pts[k][0], pts[k2][1] - pts[k][1])
            h = math.atan2(pts[k2][1] - pts[k][1], pts[k2][0] - pts[k][0])
            dh = h - prev_h
            while dh > math.pi:
                dh -= 2 * math.pi
            while dh < -math.pi:
                dh += 2 * math.pi
            sweep += dh
            prev_h = h
        runs.append({"corner": corner, "i0": i, "i1": j,
                     "len": length, "sweep": sweep})
        i = j + 1 if j >= i else n
    return runs


# ── build the official segment chain ────────────────────────────────

def build_chain(ref):
    """Explicit segment chain for the Shanghai "上" layout.

    Each corner becomes: transition line -> official-radius arc -> transition
    line. The transitions make up the difference between the GLB corner-region
    length and the official-radius arc length, so the total lap matches
    without a large global rescale.
    """
    def corner(glb_len, R, sweep, n_trans=2):
        """Official-radius arc + entry/exit transitions filling glb_len."""
        arc_len = abs(sweep) * R
        extra = max(0.0, glb_len - arc_len)
        t = extra / n_trans if n_trans else 0.0
        out = []
        if t > 1.0:
            out.append(Line(t))
        out.append(Arc(R, sweep))
        if t > 1.0:
            out.append(Line(t))
        return out

    chain = []
    chain.append(Line(380.0))                                  # S/F straight
    chain.append(Spiral(93.90, 31.80, 2.88))                   # T1-T3 snail
    chain += corner(208.0, 120.0, -1.05)                       # T4
    chain.append(Line(204.0))                                  # T4-T5
    chain += corner(90.0, 150.0, 0.52)                         # T5
    chain.append(Line(201.0))                                  # T5-T6 (竖笔右侧)
    chain += corner(301.0, R_T6_OFFICIAL, 2.62)                # T6 hairpin
    chain += corner(201.0, 120.0, -1.30)                       # T7
    chain += corner(190.0, 140.0, 1.10)                        # T8
    chain += corner(80.0, 110.0, -1.55)                        # T9
    chain += corner(201.0, 95.0, 1.10)                         # T9-T10
    chain += corner(206.0, 95.0, -0.85)                        # T10
    chain.append(Line(194.0))                                  # T10-T11 (下横上侧)
    chain += corner(74.0, 200.0, 0.40)                         # T11 entry
    chain += corner(131.0, 180.0, 0.35)                        # T11-T12
    chain.append(Spiral(8.80, 120.55, 2.60))                   # T11-T13 snail
    chain.append(Line(LONGEST))                                # T13-T14
    chain += corner(144.0, R_T14_OFFICIAL, 3.53)               # T14 hairpin
    chain += corner(212.0, 70.0, -1.15)                        # T14-T15
    chain += corner(143.0, 70.0, -0.60)                        # T15
    chain.append(Line(116.0))                                  # T15-T16
    chain += corner(96.0, 90.0, 1.30)                          # T16
    return chain


# ── width / elevation / runoff profiles along the built polyline ────

def profiles(pts):
    n = len(pts)
    cum = [0.0]
    for i in range(n):
        a, b = pts[i], pts[(i + 1) % n]
        cum.append(cum[-1] + math.hypot(b[0] - a[0], b[1] - a[1]))
    lap = cum[-1]

    # --- width: 14 typ, 20 at T14 only, 13 at T6, 15 on long straights ---
    widths = [W_TYP] * n

    # locate T14 = tightest corner AFTER the longest straight run
    radii = [radius_at(pts, i) for i in range(n)]
    # find the longest straight run first
    best_len, best_j = 0.0, 0
    for i in range(n):
        if radii[i] < 500:
            continue
        j = i
        while (j + 1) % n != i and radii[(j + 1) % n] >= 500:
            j = (j + 1) % n
        L = sum(math.hypot(pts[(k + 1) % n][0] - pts[k][0],
                           pts[(k + 1) % n][1] - pts[k][1]) for k in range(i, j))
        if L > best_len:
            best_len, best_j = L, j
    # T14 = tightest point in the 80 samples after the long straight
    t14_idx = best_j
    best_r = 1e9
    for d in range(0, 80):
        k = (best_j + d) % n
        if radii[k] < best_r:
            best_r = radii[k]
            t14_idx = k
    print(f"  T14 apex at idx={t14_idx} R={best_r:.1f}m  "
          f"(long straight ends idx={best_j})")

    for i in range(n):
        r = radii[i]
        if r > 800.0:
            widths[i] = 15.0        # long straights
        elif r < 22.0:
            widths[i] = W_MIN       # T6 hairpin zone

    # gradual taper on the base widths (14/13/15), then T14 peak on top
    sm = widths[:]
    for _ in range(3):
        w2 = [0.0] * n
        for i in range(n):
            w2[i] = sum(sm[(i + k) % n] for k in range(-6, 7)) / 13.0
        sm = w2

    # T14/T15 加宽 20 m (official) — keyed by along-track distance from the
    # hairpin apex (the track passes within 9 m of itself here; Euclidean
    # proximity would leak the 20 m onto the T4-T5 straight).
    t14_s = cum[t14_idx]

    def along_dist(i):
        d = abs(cum[i] - t14_s)
        return min(d, lap - d)

    for i in range(n):
        dd = along_dist(i)
        if dd <= 55.0:
            sm[i] = W_MAX
        elif dd <= 90.0:
            t = (dd - 55.0) / 35.0
            t = t * t * (3 - 2 * t)
            sm[i] = W_MAX + (sm[i] - W_MAX) * t

    # --- elevation ---
    keys = [
        (0.00, 8.20), (0.08, 10.60), (0.13, 11.24), (0.17, 5.20),
        (0.21, 4.50), (0.26, 5.80), (0.31, 5.00), (0.37, 6.60),
        (0.43, 7.20), (0.48, 7.00), (0.53, 6.60), (0.58, 6.80),
        (0.64, 6.20), (0.82, 5.10), (0.88, 5.00), (0.92, 5.40),
        (0.96, 6.40), (1.00, 8.20),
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
    for _ in range(6):
        changed = False
        for i in range(n):
            ds = math.hypot(pts[(i + 1) % n][0] - pts[i][0],
                            pts[(i + 1) % n][1] - pts[i][1])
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
    lo, hi = min(ys), max(ys)
    if hi - lo > 1e-6:
        ys = [E_LO + (y - lo) * (E_HI - E_LO) / (hi - lo) for y in ys]

    # --- runoff ---
    gl = [12.0] * n
    vl = [6.0] * n
    gr = [12.0] * n
    vr = [6.0] * n
    for i in range(n):
        r = radii[i]
        s = signed_turn(pts, i)
        if r < 30.0:
            g, v = 16.0, 18.0
        elif r < 60.0:
            g, v = 14.0, 16.0
        else:
            g, v = 12.0, 6.0
        if s > 0:  # right turn -> outside is LEFT
            gl[i], vl[i] = g, v
            gr[i], vr[i] = min(g, 10.0), min(v, 4.0)
        else:
            gl[i], vl[i] = min(g, 10.0), min(v, 4.0)
            gr[i], vr[i] = g, v

    return ys, sm, gl, vl, gr, vr, lap


# ── audit ───────────────────────────────────────────────────────────

def audit(rows):
    n = len(rows)
    pts = [(r[0], r[1]) for r in rows]
    lap = 0.0
    for i in range(n):
        a, b = pts[i], pts[(i + 1) % n]
        lap += math.hypot(b[0] - a[0], b[1] - a[1])

    lines = ["=== 1:1 segment-chain audit ==="]
    ok = True

    def chk(name, got, want, tol, unit="m"):
        nonlocal ok
        good = abs(got - want) <= tol
        ok = ok and good
        lines.append(f"  [{'OK ' if good else 'BAD'}] {name:28s} "
                     f"got={got:8.2f}{unit}  want={want:8.2f}±{tol}{unit}")

    chk("lap length", lap, LAP, 40.0)

    best_run, best_dev = 0.0, 0.0
    for i in range(n):
        steps = 1
        acc = 0.0
        while steps < n // 2:
            seq = [(i + t) % n for t in range(steps + 2)]
            a, b = pts[seq[0]], pts[seq[-1]]
            vx, vz = b[0] - a[0], b[1] - a[1]
            L = math.hypot(vx, vz)
            if L < 1e-6:
                break
            dev = 0.0
            for k in seq:
                px, pz = pts[k]
                dev = max(dev, abs((px - a[0]) * vz - (pz - a[1]) * vx) / L)
            if dev > 0.15:   # essentially-exact lines only
                break
            acc = dev
            steps += 1
        seq = [(i + t) % n for t in range(steps + 1)]
        run = sum(math.hypot(pts[seq[t + 1]][0] - pts[seq[t]][0],
                             pts[seq[t + 1]][1] - pts[seq[t]][1]) for t in range(steps))
        if run > best_run:
            best_run, best_dev = run, acc
    good = best_dev < 0.15
    ok = ok and good
    lines.append(f"  [{'OK ' if good else 'BAD'}] {'straight flatness':28s} "
                 f"max_dev={best_dev:.3f}m over {best_run:.0f}m")
    chk("longest straight", best_run, LONGEST, 100.0)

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

    tight = min(radius_at(pts, i) for i in range(n))
    # discrete sampling on R=10 measures ~12-13; allow 7..15
    good_r = 7.0 <= tight <= 15.0
    ok = ok and good_r
    lines.append(f"  [{'OK ' if good_r else 'BAD'}] {'tightest radius (T14)':28s} "
                 f"got={tight:8.2f}m  want=10.07 (discrete 7-15)")

    lines.append(f"=== 1:1 audit {'PASS' if ok else 'NEEDS WORK'} ===")
    return "\n".join(lines) + "\n", ok


def main():
    src = os.path.join(ROOT, "tools", "glb2track", "track_glb_baseline.csv")
    if not os.path.isfile(src):
        src = os.path.join(OUT_DIR, "track.csv")
    rows = load_track(src)
    ref = measure_reference(rows)
    # drop degenerate runs
    ref = [r for r in ref if r["len"] > 8.0 and abs(r["sweep"]) > 0.02]
    print(f"reference runs={len(ref)} (from {src})")

    chain = build_chain(ref)
    print(f"chain segments={len(chain)}")
    for s in chain:
        if isinstance(s, Line):
            print(f"  Line   L={s.length:.0f}")
        elif isinstance(s, Arc):
            print(f"  Arc    R={s.radius:.1f} sweep={math.degrees(s.sweep):.0f}deg L={s.length:.0f}")
        else:
            print(f"  Spiral R={s.r0:.1f}->{s.r1:.1f} sweep={math.degrees(s.sweep):.0f}deg L={s.length:.0f}")

    pts = walk(chain, step=4.0)
    print(f"walked n={len(pts)}")

    ys, widths, gl, vl, gr, vr, lap = profiles(pts)

    # gentle lap-length correction. The GLB segment lengths sum to ~5284 m;
    # a ≤4% uniform scale lands on 5451 m (radii grow by the same 4%, which
    # keeps T14 at ~10.5 m — still inside the 10.07±4 window).
    k = LAP / lap if lap > 1.0 else 1.0
    if abs(k - 1.0) > 0.04:
        print(f"WARNING: lap scale {k:.4f} exceeds 4% — check chain lengths")
        k = 1.0 + max(-0.04, min(0.04, k - 1.0))
    pts = [(p[0] * k, p[1] * k) for p in pts]

    out_rows = [
        (pts[i][0], pts[i][1], ys[i], widths[i], gl[i], vl[i], gr[i], vr[i])
        for i in range(len(pts))
    ]

    out_csv = os.path.join(OUT_DIR, "track.csv")
    with open(out_csv, "w", encoding="utf-8") as f:
        f.write("# x, z, y, width, grass_left, gravel_left, grass_right, gravel_right\n")
        f.write("# Shanghai 1:1 segment-chain — official radii\n")
        f.write(f"# n={len(out_rows)}\n")
        for r in out_rows:
            f.write(",".join(f"{v:.2f}" for v in r) + "\n")
    print(f"wrote {out_csv}")

    txt, ok = audit(out_rows)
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
