#!/usr/bin/env python3
"""Authoring tool for the test circuit map data (v3 author source).

注意：本脚本产的是 **v3 作者源**（track.csv + sections.csv）。引擎从 V4-P0 起只读
v4 参数场，所以产物要先过 `mapconv --upgrade <out> <out_v4>` 才能进 `mapconv`；
`assets/maps/test_circuit/` 里现在是升级后的 v4 源（P3 会把本脚本改成直产参数场）。

track.csv stores authored waypoints; each waypoint references a named
cross-section from sections.csv. A section only changes at a knot, and the
blend between two knots spans ONE sample (4 m) — so the authored band values
are densified here (one knot every ~20 m along the centerline spline, bands
linearly interpolated) instead of jumping 20 m in 4 m. That reproduces what the
v2 per-sample width/grass/gravel fields did: smooth band transitions.

Real circuit data later plugs into the same author format via a converter
(GPS/sim polyline -> track.csv), no engine changes needed.

Usage: python tools/make_test_track.py   (writes assets/maps/test_circuit/)
"""
import math
import os

# Hand-authored centerline waypoints (closed loop). Columns:
# x, z, y, width, grass_left, gravel_left, grass_right, gravel_right
# "right" follows the running direction; big runoff sits outside fast corners.
WAYPOINTS = [
    #  x      z      y    width  gl    vl    gr    vr
    (0.0,    0.0,   0.0, 15.0, 10.0,  6.0, 10.0,  6.0),   # start line
    (0.0,  640.0,   1.0, 15.0, 10.0,  6.0, 10.0,  6.0),   # end of main straight
    (150.0, 830.0,  1.6, 13.0, 24.0, 20.0,  8.0,  0.0),   # T1 right (wide outside L)
    (430.0, 870.0,  2.0, 13.0, 12.0,  8.0, 12.0,  8.0),
    (580.0, 700.0,  2.8, 12.5, 10.0,  0.0, 20.0, 14.0),   # esse left (outside R)
    (520.0, 470.0,  3.4, 12.5, 20.0, 14.0, 10.0,  0.0),   # esse right (outside L)
    (720.0, 300.0,  4.2, 14.0, 22.0, 18.0, 10.0,  0.0),   # fast right (outside L)
    (880.0,  40.0,  5.0, 14.5, 12.0,  8.0, 12.0,  8.0),
    (840.0,-290.0,  5.2, 14.0, 12.0,  8.0, 12.0,  8.0),   # back straight end
    (620.0,-430.0,  4.4, 13.0, 22.0, 18.0, 10.0,  0.0),   # fast right 2 (outside L)
    (380.0,-490.0,  3.2, 13.0, 12.0,  8.0, 12.0,  8.0),
    (230.0,-370.0,  2.4, 12.0, 26.0, 22.0,  8.0,  0.0),   # hairpin (wide outside L)
    (310.0,-180.0,  1.6, 13.0, 10.0,  0.0, 20.0, 16.0),   # slow left (outside R)
    (170.0, -60.0,  0.8, 13.5, 12.0,  8.0, 12.0,  8.0),
    # Final corner onto the main straight: authored on a ~60 m radius arc
    # (entry heading west, exit heading north at the start line). Sparse
    # points here used to let the spline fold a 5 m hook.
    (105.0, -60.0,  0.5, 13.5, 14.0, 10.0, 12.0,  8.0),
    ( 60.0, -60.0,  0.3, 13.5, 16.0, 12.0, 12.0,  8.0),   # corner entry
    ( 18.0, -42.0,  0.1, 14.0, 20.0, 16.0, 10.0,  0.0),   # apex -> exit north
]

# 内嵌网格 props（原 buildings.csv）：proto, x, z, y, yaw_deg, scale
BUILDINGS = [
    ("grandstand", -75.0, 200.0, 0.0, -90.0, 1.0),
    ("grandstand", -75.0, 420.0, 0.0, -90.0, 1.0),
    ("house", 90.0, 120.0, 0.0, 20.0, 1.0),
    ("house", 95.0, 300.0, 0.0, -15.0, 1.0),
]

KERB = 0.8       # 路缘宽（沥青边缘向内）
LINE = 0.22      # 白线宽（路缘内侧）
WALL = 0.9       # 护栏厚（砂石带外沿向外挤出）

OUT_DIR = os.path.join(os.path.dirname(__file__), "..", "assets", "maps", "test_circuit")


def section_points(width, grass_l, gravel_l, grass_r, gravel_r):
    """左外 -> 右外。material 是"从该折点向右那一段"的材质。

    段列表直接从外到内拼出来：宽度为 0 的缓冲带整段不出现，因此不会产生
    重复的 lateral（校验要求严格升序）。
    """
    half = width * 0.5
    left_outer = half + grass_l + gravel_l
    right_outer = half + grass_r + gravel_r
    asphalt_inner = half - KERB - LINE

    # (lateral 起, lateral 止, dh 起, dh 止, material)
    segs = [(-(left_outer + WALL), -left_outer, -0.26, -0.20, "wall")]
    if gravel_l > 0.01:
        segs.append((-left_outer, -(half + grass_l), -0.20, -0.10, "gravel"))
    if grass_l > 0.01:
        segs.append((-(half + grass_l), -half, -0.10, 0.02, "grass"))
    segs += [
        (-half, -(half - KERB), 0.02, -0.02, "kerb"),
        (-(half - KERB), -asphalt_inner, -0.02, -0.02, "line"),
        (-asphalt_inner, 0.0, -0.02, 0.0, "asphalt"),
        (0.0, asphalt_inner, 0.0, -0.02, "asphalt"),
        (asphalt_inner, half - KERB, -0.02, -0.02, "line"),
        (half - KERB, half, -0.02, 0.02, "kerb"),
    ]
    if grass_r > 0.01:
        segs.append((half, half + grass_r, 0.02, -0.10, "grass"))
    if gravel_r > 0.01:
        segs.append((half + grass_r, right_outer, -0.10, -0.20, "gravel"))
    segs.append((right_outer, right_outer + WALL, -0.20, -0.26, "wall"))

    pts = [(float(s[0]), s[2], s[4]) for s in segs]
    pts.append((float(segs[-1][1]), segs[-1][3], "grass"))   # 末折点材质不参与
    return pts


def hermite(p0, p1, p2, p3, u):
    """Chord-length-bounded Hermite — must match Track::Resample in the engine."""
    def sub(a, b):
        return (a[0] - b[0], a[1] - b[1], a[2] - b[2])

    def ln(a):
        return math.sqrt(a[0] ** 2 + a[1] ** 2 + a[2] ** 2)

    def nrm(a):
        l = ln(a)
        return (a[0] / l, a[1] / l, a[2] / l) if l > 1e-6 else (0.0, 0.0, 0.0)

    chord = max(ln(sub(p2, p1)), 1e-4)
    d0, d1 = sub(p2, p0), sub(p3, p1)
    m1 = [c * chord for c in nrm(d0)] if ln(d0) ** 2 > 1e-8 else [0.0, 0.0, 0.0]
    m2 = [c * chord for c in nrm(d1)] if ln(d1) ** 2 > 1e-8 else [0.0, 0.0, 0.0]
    u2, u3 = u * u, u * u * u
    return tuple(
        p1[i] * (2 * u3 - 3 * u2 + 1) + m1[i] * (u3 - 2 * u2 + u)
        + p2[i] * (-2 * u3 + 3 * u2) + m2[i] * (u3 - u2)
        for i in range(3))


def densify(waypoints, step):
    """沿中心线样条每 step 米取一个节点，带宽按段线性插值。"""
    n = len(waypoints)
    out = []          # (x, y, z, width, gl, vl, gr, vr)
    for i in range(n):
        a = waypoints[i]
        b = waypoints[(i + 1) % n]
        p0 = waypoints[(i - 1) % n]
        p1, p2 = waypoints[i], waypoints[(i + 1) % n]
        p3 = waypoints[(i + 2) % n]
        v0 = (p0[0], p0[2], p0[1])
        v1 = (p1[0], p1[2], p1[1])
        v2 = (p2[0], p2[2], p2[1])
        v3 = (p3[0], p3[2], p3[1])
        length = math.dist((a[0], a[1]), (b[0], b[1]))
        steps = max(1, int(round(length / step)))
        for k in range(steps):
            u = k / steps
            x, y, z = hermite(v0, v1, v2, v3, u)
            bands = [a[c] + (b[c] - a[c]) * u for c in (3, 4, 5, 6, 7)]
            out.append((x, z, y, *bands))
    return out


def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    n = len(WAYPOINTS)
    knots = densify(WAYPOINTS, 20.0)

    # One profile per densified knot: adjacent knots differ by < 1 m of band
    # width, so the 4 m blend between them stays a well-formed quad.
    sections = {}
    for i, w in enumerate(knots):
        sections[f"k{i:03d}"] = section_points(w[3], w[4], w[5], w[6], w[7])

    with open(os.path.join(OUT_DIR, "sections.csv"), "w", encoding="utf-8") as f:
        f.write("# profile_name, lateral, dh, material\n")
        f.write("# 每个折点生成一个剖面；相邻剖面按归一化横向参数过渡\n")
        for name, pts in sections.items():
            for lateral, dh, mat in pts:
                f.write(f"{name},{lateral:.3f},{dh:.3f},{mat}\n")

    with open(os.path.join(OUT_DIR, "track.csv"), "w", encoding="utf-8") as f:
        f.write("# x, z, y, profile[, corridor[, closed]]\n")
        f.write("# sparse authored waypoints; engine smooths with chord-bounded Hermite\n")
        for i, w in enumerate(knots):
            f.write(f"{w[0]:.2f},{w[1]:.2f},{w[2]:.2f},k{i:03d}\n")

    # Terrain height posts around the loop (deterministic authored undulation).
    xs = [w[0] for w in WAYPOINTS]
    zs = [w[1] for w in WAYPOINTS]
    min_x, max_x = min(xs) - 150.0, max(xs) + 150.0
    min_z, max_z = min(zs) - 150.0, max(zs) + 150.0
    with open(os.path.join(OUT_DIR, "terrain.csv"), "w", encoding="utf-8") as f:
        f.write("# x, z, y   (height posts, interpolated by the engine)\n")
        step = 70.0
        gx = min_x
        while gx <= max_x:
            gz = min_z
            while gz <= max_z:
                y = (1.8 * math.sin(gx / 160.0) * math.cos(gz / 200.0)
                     + 2.4 * math.sin((gx + gz) / 280.0))
                f.write(f"{gx:.1f},{gz:.1f},{y:.2f}\n")
                gz += step
            gx += step

    # Props: trees outside the runoff bands (procedural builtin), plus the
    # authored embedded-mesh buildings under props/<proto>.obj.
    with open(os.path.join(OUT_DIR, "props.csv"), "w", encoding="utf-8") as f:
        f.write("# proto, x, z, y, yaw_deg, scale\n")
        for i in range(n):
            a, b = WAYPOINTS[i], WAYPOINTS[(i + 1) % n]
            dx, dz = b[0] - a[0], b[1] - a[1]
            seg = math.hypot(dx, dz)
            ux, uz = dx / max(1e-9, seg), dz / max(1e-9, seg)
            rx, rz = uz, -ux
            steps = max(1, int(seg / 14.0))
            for k in range(steps):
                t = (k + 0.5) / steps
                px, pz = a[0] + dx * t, a[1] + dz * t
                side = 1.0 if (k + i) % 2 == 0 else -1.0
                w = a[3] + (b[3] - a[3]) * t
                gl = a[4] + (b[4] - a[4]) * t
                vl = a[5] + (b[5] - a[5]) * t
                gr = a[6] + (b[6] - a[6]) * t
                vr = a[7] + (b[7] - a[7]) * t
                edge = w * 0.5 + (gr + vr if side > 0 else gl + vl) + WALL
                off = edge + 16.0 + ((k + i) % 4) * 7.0
                scale = 0.9 + ((k + i) % 3) * 0.25
                f.write(f"tree,{px + rx * side * off:.1f},{pz + rz * side * off:.1f},"
                        f"0.00,0.00,{scale:.2f}\n")
        for proto, x, z, y, yaw, scale in BUILDINGS:
            f.write(f"{proto},{x:.1f},{z:.1f},{y:.2f},{yaw:.1f},{scale:.2f}\n")

    # DRS activation zones (lap-length fractions of the centerline).
    cum = [0.0]
    for i in range(n):
        a, b = WAYPOINTS[i], WAYPOINTS[(i + 1) % n]
        cum.append(cum[-1] + math.hypot(b[0] - a[0], b[1] - a[1]))
    perim = cum[-1]

    def zone_frac(i0, i1, start_margin, end_margin):
        return (cum[i0] + start_margin) / perim, (cum[i1] - end_margin) / perim

    zones = [
        zone_frac(0, 1, 25.0, 140.0),   # main straight
        zone_frac(7, 8, 110.0, 70.0),   # back straight
    ]
    with open(os.path.join(OUT_DIR, "zones.csv"), "w", encoding="utf-8") as f:
        f.write("# kind, start_frac, end_frac[, corridor]\n")
        for s, e in zones:
            f.write(f"drs,{s:.4f},{e:.4f}\n")

    with open(os.path.join(OUT_DIR, "markings.csv"), "w", encoding="utf-8") as f:
        f.write("# kind, start_frac, end_frac, param0, param1\n")
        f.write(f"start_finish,0.0000,0.0000,{WAYPOINTS[0][3]:.2f},1.20\n")

    print(f"wrote {OUT_DIR}: {n} authored waypoints -> {len(knots)} knots, "
          f"{len(sections)} sections, lap ~{perim:.0f} m")


if __name__ == "__main__":
    main()
