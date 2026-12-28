#!/usr/bin/env python3
"""Authoring tool for the test circuit map data (v4 author source).

产物是 **v4 作者源**，直接进 `mapconv`（不再有 track.csv/sections.csv，也不需要
`--upgrade`）：docs/track-v4.md §4.5。

    centerline.csv   x, z, y, corridor, closed, terrain_blend[, lap_line_m]
    profile.csv      corridor, u, key=value ...   （剖面参数场的关键帧）
    bands.csv        role, material               （9 条，顺序即契约）
    walls.csv        corridor, u0, u1, side, offset, height, thickness, material
    markings.csv     corridor, u0, u1, kind, lateral0, lateral1, material[, material2]
    zones.csv / props.csv / terrain.csv

剖面怎么来：折点上的**意图**是一组干净的参数（半宽、倾角、各带宽度与落差），
不是拟合出来的数字。每 20 m 一个控制点、带值沿作者段线性插值，所以关键帧也
落在控制点上；相邻折点参数完全相同时合成一帧（和升级器的"连续相同断面合并"
同一条规则），倾角、宽度这类连续变化的量因此是**渐变**，不是阶跃。

Usage: python tools/make_test_track.py   (writes assets/maps/test_circuit/)
"""
import math
import os
import shutil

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

# 断面意图（米）。width 是"中线到路缘石外沿"的半宽，沥青半宽要减掉边线 + 路缘。
KERB = 0.8       # 路缘宽（沥青边缘向外）
LINE = 0.22      # 白线宽（沥青边缘向外，路缘内侧）
CROWN = 0.02     # 路拱：中线到沥青边的高差
KERB_RISE = 0.04  # 路缘石相对边线外沿的抬高
RUNOFF_IN_DROP = 0.12   # 内侧缓冲（草地）从路缘外沿下沉
RUNOFF_OUT_DROP = 0.10  # 外侧缓冲（砂石）从草地外沿下沉
WALL = 0.9       # 护栏厚（平台外沿向外）
WALL_HEIGHT = 1.2
KNOT_STEP = 20.0

# 相邻折点参数差小于这个值时合成一个关键帧（1 mm 以下是 float 噪声，不是几何）。
KEY_MERGE_TOL = 5e-4

OUT_DIR = os.path.join(os.path.dirname(__file__), "..", "assets", "maps", "test_circuit")
BACKUP_DIR = os.path.join(os.environ.get("TEMP", "."), "apex_verify", "baseline-test_circuit")
MAP_AUTHOR_FILES = ("centerline.csv", "profile.csv", "bands.csv", "walls.csv", "markings.csv",
                    "zones.csv", "props.csv", "terrain.csv", "materials.csv",
                    "environment.csv")

PROFILE_FIELDS = [
    "half_width_l", "half_width_r", "line_w", "camber", "bank_deg", "kerb_w", "kerb_h",
    "runoff_in_l", "runoff_in_r", "runoff_out_l", "runoff_out_r", "runoff_drop_in_l",
    "runoff_drop_in_r", "runoff_drop_out_l", "runoff_drop_out_r", "blend",
]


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
    out = []          # (x, z, y, width, gl, vl, gr, vr)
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


def knot_fractions(points, closed=True):
    """折点弧长比例（与引擎 KnotFractions 同一个算法：每段 24 份弦长累加）。

    关键帧的 u 必须与引擎认为"这个折点在哪"有同一个答案，否则渐变会落在错的位置。
    """
    n = len(points)
    segments = n if closed else n - 1
    per_knot = [0.0] * n

    def knot(k):
        if closed:
            return points[k % n]
        return points[min(max(k, 0), n - 1)]

    k_sample = 24
    acc = 0.0
    for s in range(segments):
        prev = knot(s)
        for k in range(1, k_sample + 1):
            t = k / k_sample
            cur = hermite(knot(s - 1), knot(s), knot(s + 1), knot(s + 2), t)
            acc += math.dist(cur, prev)
            prev = cur
        if s + 1 < n:
            per_knot[s + 1] = acc
    if acc < 1e-3:
        return [0.0] * n, 0.0
    return [p / acc for p in per_knot], acc


def knot_points(knots):
    """densify 的 (x, z, y, …) → 引擎 Vec3 顺序 (x, y, z)（y 是高度）。"""
    return [(k[0], k[2], k[1]) for k in knots]


def profile_params(width, grass_l, gravel_l, grass_r, gravel_r):
    """折点的意图参数（左 -> 右）。宽度为 0 的带写 0 = 这条带不存在。"""
    half = width * 0.5 - KERB - LINE
    gravel_l = gravel_l if gravel_l > 0.01 else 0.0
    gravel_r = gravel_r if gravel_r > 0.01 else 0.0
    return {
        "half_width_l": half,
        "half_width_r": half,
        "line_w": LINE,
        "camber": CROWN,
        "bank_deg": 0.0,
        "kerb_w": KERB,
        "kerb_h": KERB_RISE,
        "runoff_in_l": grass_l,
        "runoff_in_r": grass_r,
        "runoff_out_l": gravel_l,
        "runoff_out_r": gravel_r,
        # 内侧缓冲从路缘外沿起下沉。右侧在外侧缓冲缺席时由草地独自承担两层降幅
        # （v3 的断面生成就是这样写的：没有砂石的那几处草坡一直降到 -0.20）；
        # 左侧 v3 在那几处留了一道零宽竖直台阶给护栏基座，参数场表达不了，所以
        # 平台外沿按草地本身的 -0.10 收尾、护栏从那里立起。
        #
        # 带宽为 0 的带不存在，落差也必须归零：宽度一路收到 0 而落差不变，两个
        # 关键帧之间就会插出一条近乎垂直的斜肩（斜率 = drop / 剩余宽度 → ∞）。
        "runoff_drop_in_l": RUNOFF_IN_DROP if grass_l > 0.01 else 0.0,
        "runoff_drop_in_r":
            (RUNOFF_IN_DROP + (0.0 if gravel_r else RUNOFF_OUT_DROP)) if grass_r > 0.01 else 0.0,
        "runoff_drop_out_l": RUNOFF_OUT_DROP if gravel_l else 0.0,
        "runoff_drop_out_r": RUNOFF_OUT_DROP if gravel_r else 0.0,
        "blend": 30.0,
    }


def fmt(value):
    """作者源里的数字：最多 4 位小数，去掉多余的 0（6.48 而不是 6.48000002）。"""
    text = f"{value:.4f}".rstrip("0").rstrip(".")
    return "0" if text in ("", "-0") else text


def profile_keys(knots, fracs):
    """折点意图 → 关键帧（连续相同参数合并成一帧）。"""
    keys = []
    prev = None
    for i, k in enumerate(knots):
        params = profile_params(k[3], k[4], k[5], k[6], k[7])
        if prev is not None and all(
                abs(params[f] - prev[f]) <= KEY_MERGE_TOL for f in PROFILE_FIELDS):
            continue
        keys.append((fracs[i], params))
        prev = params
    return keys


def write_profile(rows):
    path = os.path.join(OUT_DIR, "profile.csv")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# corridor, u, key=value ...   未写的参数继承上一关键帧（docs/track-v4.md 4.5）\n")
        f.write("# 半宽 = 中线到沥青边；落差都从上一层的外沿起算，宽度为 0 的带不存在\n")
        prev = None
        for u, params in rows:
            fields = [f"{name}={fmt(params[name])}" for name in PROFILE_FIELDS
                      if prev is None or abs(params[name] - prev[name]) > KEY_MERGE_TOL]
            f.write(f"main,{u:.9g}" + "".join("," + x for x in fields) + "\n")
            prev = params
    return len(rows)


def write_bands():
    path = os.path.join(OUT_DIR, "bands.csv")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# role, material   (顺序即契约；宽度为 0 的带等于不存在)\n")
        f.write("runoff_l_outer,gravel\n")
        f.write("runoff_l_inner,grass\n")
        f.write("kerb_l,kerb\n")
        f.write("line_l,line\n")
        f.write("asphalt,asphalt\n")
        f.write("line_r,line\n")
        f.write("kerb_r,kerb\n")
        f.write("runoff_r_inner,grass\n")
        f.write("runoff_r_outer,gravel\n")


def write_walls():
    path = os.path.join(OUT_DIR, "walls.csv")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# corridor, u0, u1, side, offset, height, thickness, material\n")
        f.write(f"main,0,1,left,0,{WALL_HEIGHT},{fmt(WALL)},wall\n")
        f.write(f"main,0,1,right,0,{WALL_HEIGHT},{fmt(WALL)},wall\n")


def write_markings(lap_length):
    """起跑格：跨整个平台宽度（±width/2）、沿弧长 1.2 m 的横向交替格。"""
    u1 = 1.2 / lap_length if lap_length > 0 else 0.0
    half = WAYPOINTS[0][3] * 0.5
    path = os.path.join(OUT_DIR, "markings.csv")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# corridor, u0, u1, kind, lateral0, lateral1, material[, material2]   "
                "(v4 P2 要素表)\n")
        f.write("# checker = 起跑格：横向按约 0.55 m 一格交替两个材质；"
                f"1.2 m 深 / {2 * half:g} m 宽\n")
        f.write(f"main,0.0000,{u1:.4f},checker,{-half:g},{half:g},marking,marking_dark\n")
    return u1


def backup_existing():
    """把**上一次的产物**备份到一个固定的临时目录，方便回退。

    已经存在的备份不覆盖：连跑两次时，回退点必须还是当初那份真基线，否则"回退"
    只会回到自己上一次的输出。
    """
    os.makedirs(BACKUP_DIR, exist_ok=True)
    saved = 0
    for name in MAP_AUTHOR_FILES:
        src = os.path.join(OUT_DIR, name)
        dst = os.path.join(BACKUP_DIR, name)
        if os.path.isfile(src) and not os.path.exists(dst):
            shutil.copy2(src, dst)
            saved += 1
    return saved


def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    saved = backup_existing()
    n = len(WAYPOINTS)
    knots = densify(WAYPOINTS, KNOT_STEP)
    fracs, lap = knot_fractions(knot_points(knots))

    # ---- centerline.csv（控制点与 v3 作者源一致：同样的样条密度与取位）----
    with open(os.path.join(OUT_DIR, "centerline.csv"), "w", encoding="utf-8",
              newline="\n") as f:
        f.write("# x, z, y, corridor, closed, terrain_blend   (v4 author source)\n")
        for k in knots:
            f.write(f"{k[0]:.4f},{k[1]:.4f},{k[2]:.4f},main,1,1\n")

    keys = profile_keys(knots, fracs)
    keyframes = write_profile(keys)
    write_bands()
    write_walls()
    mark_u1 = write_markings(lap)

    # Terrain height posts around the loop (deterministic authored undulation).
    xs = [w[0] for w in WAYPOINTS]
    zs = [w[1] for w in WAYPOINTS]
    min_x, max_x = min(xs) - 150.0, max(xs) + 150.0
    min_z, max_z = min(zs) - 150.0, max(zs) + 150.0
    with open(os.path.join(OUT_DIR, "terrain.csv"), "w", encoding="utf-8", newline="\n") as f:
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
    with open(os.path.join(OUT_DIR, "props.csv"), "w", encoding="utf-8", newline="\n") as f:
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
    with open(os.path.join(OUT_DIR, "zones.csv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("# kind, start_frac, end_frac[, corridor]\n")
        for s, e in zones:
            f.write(f"drs,{s:.4f},{e:.4f}\n")

    print(f"wrote {os.path.normpath(OUT_DIR)}: {n} authored waypoints -> {len(knots)} "
          f"control points, {keyframes} profile keyframes, lap ~{lap:.0f} m, "
          f"start/finish checker u=[0,{mark_u1:.5f}]；"
          f"已备份 {saved} 个旧文件到 {os.path.normpath(BACKUP_DIR)}")


if __name__ == "__main__":
    main()
