#!/usr/bin/env python3
"""Authoring tool for the Shanghai P0 fixture (v3 author source).

注意：本脚本产的是 **v3 作者源**（track.csv + sections.csv）。引擎从 V4-P0 起只读
v4 参数场，所以产物要先过 `mapconv --upgrade <out> <out_v4>` 才能进 `mapconv`；
`assets/maps/shanghai_p0/` 里现在是升级后的 v4 源（P3 会把本脚本改成直产参数场）。

Produces a v3 author-source directory: one closed main corridor whose first
corner is a *tightening spiral* (radius 95 -> 65 -> 45 m over the same 90°), so
the banked cross-section has something real to do. The lap closes exactly by
construction: four right-hand 90° corners turn the heading 360°, and the two
return straights are derived from the authored ones plus the measured corner
displacements — no numeric solve, no fudge factors.

A second, OPEN corridor is the pit lane (`corridors[1]`): it runs parallel to
the main straight at PIT_X, flush against a trimmed main section (`straight_pit`
cuts the left run-off/grass away over the pit's arc-length range, and the pit
section covers that same band), with a garage-side wall and a Zone{PitSpeed}.
That is the authoring pattern real pit lanes need: pit geometry is a corridor of
its own, and the main profile gives up the band it occupies.

Usage: python tools/make_shanghai_p0.py   (writes assets/maps/shanghai_p0/)
"""
import math
import os

OUT_DIR = os.path.join(os.path.dirname(__file__), "..", "assets", "maps", "shanghai_p0")

# Road + band geometry, shared by every section (meters).
HALF_ROAD = 7.5      # asphalt half width
KERB = 0.8           # kerb strip at the asphalt edge
LINE = 0.25          # white edge line, inboard of the kerb
CROWN = 0.10         # center-to-edge road crown (dh at the edge)

WALL = 0.6             # 护栏厚度（米）

STRAIGHT_STEP = 25.0   # knot spacing on straights
ARC_STEP_DEG = 7.5     # knot spacing on arcs

MAIN_STRAIGHT = 700.0
LINK_STRAIGHT = 240.0
BACK_STRAIGHT = 620.0

# Pit lane (corridors[1]). Left of the running direction on the main straight,
# which means negative x there. The main profile is trimmed to `straight_pit`
# over [PIT_FROM, PIT_TO] so the two cross-sections meet edge to edge.
PIT_X = -14.6
PIT_FROM = 60.0
PIT_TO = 600.0
TRIM_FROM = 50.0
TRIM_TO = 600.0


def pit_profile():
    """维修道断面（外→内，lateral +right 朝主赛道方向）。

    中线在维修道沥青中心（x = PIT_X）。外墙一层隔离墙，靠主赛道一侧是缓冲带，
    末端折点与主赛道裁边后的边缘同高（-0.06），两条走廊因此边对边相接。
    """
    return [
        (-15.70, -0.35, "grass"),          # x = -30.3，与主赛道外草边同位同高
        (-13.00, -0.35, "grass"),
        (-4.60, -0.35, "wall"),            # 隔离墙：这一段横跨 0.3 m，竖直挤出
        (-4.30, -0.32, "line"),
        (-3.90, -0.10, "asphalt"),         # 维修道沥青：±3.9 m
        (0.00, 0.00, "asphalt"),
        (3.90, -0.10, "line"),
        (4.50, -0.08, "asphalt_runoff"),   # 与主赛道之间的沥青缓冲带
        (6.30, -0.06, "asphalt_runoff"),   # 接 straight_pit 的左边缘
    ]

# Corner 1 is the spiral (radius tightens, bank ramps 2 -> 8 -> back down); the
# others are plain right-handers that peak at 4 deg. Every profile change is one
# 2-degree notch, because a section switch only interpolates across ONE sample.
CORNERS = [
    [("bank2", 15.0, 95.0), ("bank4", 15.0, 80.0), ("bank6", 15.0, 65.0),
     ("bank8", 15.0, 55.0), ("bank6", 15.0, 45.0), ("bank4", 15.0, 45.0)],
    [("bank2", 30.0, 85.0), ("bank4", 30.0, 85.0), ("bank2", 30.0, 85.0)],
    [("bank2", 30.0, 70.0), ("bank4", 30.0, 70.0), ("bank2", 30.0, 70.0)],
    [("bank2", 30.0, 55.0), ("bank4", 30.0, 55.0), ("bank2", 30.0, 55.0)],
]


def straight_profile(runoff_l, runoff_r, grass_l=10.0, grass_r=10.0, bank_deg=0.0):
    """断面折线：左外 -> 右外。每折点的 material 是从该点向右那一段的材质。"""
    bank = math.tan(math.radians(bank_deg))
    pts = []

    def road_side(lateral):
        # Camber: crown toward the middle, plus the bank tilt (inside edge lower).
        # `+ 0.0` turns -0.0 into 0.0 so the authored column has no "-0.0000".
        return -CROWN * (abs(lateral) / HALF_ROAD) - bank * lateral + 0.0

    def add(lateral, dh, mat):
        pts.append((lateral, dh, mat))

    # 外侧草地 -> 护栏 -> 沥青缓冲 -> 路缘：护栏是"surface=wall"的剖面段，
    # 构建器竖直挤出 1.2 m，两侧都要有（只给一侧会出现"围栏不全"）。
    add(-(HALF_ROAD + KERB + runoff_l + WALL + grass_l), -CROWN - 0.35, "grass")
    add(-(HALF_ROAD + KERB + runoff_l + WALL), -CROWN - 0.30, "wall")
    add(-(HALF_ROAD + KERB + runoff_l), -CROWN - 0.10, "asphalt_runoff")
    add(-(HALF_ROAD + KERB), road_side(-HALF_ROAD) + 0.04, "kerb")
    add(-HALF_ROAD, road_side(-HALF_ROAD), "line")
    add(-(HALF_ROAD - LINE), road_side(-HALF_ROAD + LINE), "asphalt")
    add(0.0, road_side(0.0), "asphalt")
    add(HALF_ROAD - LINE, road_side(HALF_ROAD - LINE), "line")
    add(HALF_ROAD, road_side(HALF_ROAD), "kerb")
    add(HALF_ROAD + KERB, road_side(HALF_ROAD) + 0.04, "asphalt_runoff")
    add(HALF_ROAD + KERB + runoff_r, -CROWN - 0.10, "wall")
    add(HALF_ROAD + KERB + runoff_r + WALL, -CROWN - 0.30, "grass")
    add(HALF_ROAD + KERB + runoff_r + WALL + grass_r, -CROWN - 0.35, "grass")
    return pts


_straight = straight_profile(12.0, 12.0)
SECTIONS = {
    "straight": _straight,
    # 维修道区间：左侧路肩外的护栏/缓冲带/草地让给 pit 走廊，剖面从左边缘开始
    # （索引 3 = 第一个非路肩折点，见 straight_profile 的书写顺序）。
    "straight_pit": _straight[3:],
    "wide": straight_profile(20.0, 20.0),
    # 倾角按 2 度一档：剖面切换的过渡只有一个样品（4 m），一档 8 度就是一道
    # 真实斜坡（7.5 m 处高度差 1.0 m / 4 m = 26% 横坡变化），真机上像台阶。
    "bank2": straight_profile(12.0, 18.0, bank_deg=2.0),
    "bank4": straight_profile(12.0, 18.0, bank_deg=4.0),
    "bank6": straight_profile(12.0, 18.0, bank_deg=6.0),
    "bank8": straight_profile(10.0, 20.0, bank_deg=8.0),
    "pit": pit_profile(),
}


def corner_displacement(start_theta, arcs):
    """Where a corner leaves the path, given only its starting heading."""
    x = z = 0.0
    theta = start_theta
    for _profile, degrees, radius in arcs:
        n = max(1, int(round(degrees / ARC_STEP_DEG)))
        d_theta = math.radians(degrees) / n
        for _ in range(n):
            mid = theta + d_theta * 0.5
            dist = radius * abs(d_theta)
            x += math.sin(mid) * dist
            z += math.cos(mid) * dist
            theta += d_theta
    return x, z


class Turtle:
    def __init__(self):
        self.x = 0.0
        self.z = 0.0
        self.theta = 0.0
        self.knots = []

    def forward(self, length, profile, step=STRAIGHT_STEP):
        n = max(1, int(round(length / step)))
        for _ in range(n):
            self.x += math.sin(self.theta) * (length / n)
            self.z += math.cos(self.theta) * (length / n)
            self.knots.append((self.x, self.z, 0.0, profile))

    def corner(self, arcs):
        for profile, degrees, radius in arcs:
            n = max(1, int(round(degrees / ARC_STEP_DEG)))
            d_theta = math.radians(degrees) / n
            for _ in range(n):
                mid = self.theta + d_theta * 0.5
                dist = radius * abs(d_theta)
                self.x += math.sin(mid) * dist
                self.z += math.cos(mid) * dist
                self.theta += d_theta
                self.knots.append((self.x, self.z, 0.0, profile))


def build():
    # Corner displacements depend only on the heading they start from, so the
    # return straights can be derived before anything is emitted:
    #   sum_x = LINK - RETURN_X + sum(dx) = 0
    #   sum_z = MAIN - BACK   + sum(dz) = 0
    disp = [corner_displacement(math.radians(90.0 * i), CORNERS[i]) for i in range(4)]
    back = MAIN_STRAIGHT + sum(d[1] for d in disp)
    return_x = LINK_STRAIGHT + sum(d[0] for d in disp)
    assert back > 50.0 and return_x > 50.0, f"degenerate loop: {back=:.0f} {return_x=:.0f}"

    t = Turtle()
    t.knots.append((0.0, 0.0, 0.0, "straight"))   # start/finish line
    t.forward(MAIN_STRAIGHT, "straight")
    t.corner(CORNERS[0])
    t.forward(LINK_STRAIGHT, "straight")
    t.corner(CORNERS[1])
    t.forward(back, "wide")
    t.corner(CORNERS[2])
    t.forward(return_x, "straight")
    t.corner(CORNERS[3])
    # 维修道区间的主赛道剖面换成裁边版（左外侧让给 pit 走廊）。
    t.knots = [
        (x, z, y, "straight_pit")
        if profile == "straight" and abs(x) < 1e-6 and TRIM_FROM <= z <= TRIM_TO
        else (x, z, y, profile)
        for x, z, y, profile in t.knots
    ]
    # 闭合由 closed=1 表达，末点不重复写首点：两套写法引擎都吃，但只该有一种，
    # 否则"首尾相距一格"会被看成没接上（预览图里就是一道假缝）。
    if math.hypot(t.knots[-1][0] - t.knots[0][0], t.knots[-1][1] - t.knots[0][1]) < 1e-3:
        t.knots.pop()
    err = math.hypot(t.x, t.z)
    assert err < 2.0, f"closure error {err:.2f} m at ({t.x:.1f}, {t.z:.1f})"
    drift = math.degrees(t.theta) % 360.0
    assert min(drift, 360.0 - drift) < 1e-3, f"heading drift {math.degrees(t.theta)}"

    total = 0.0
    for a, b in zip(t.knots, t.knots[1:]):
        total += math.hypot(b[0] - a[0], b[1] - a[1])
    # 末点不再重复写首点，所以收尾那一段要自己加回来，否则自报圈长比引擎少一段。
    total += math.hypot(t.knots[0][0] - t.knots[-1][0], t.knots[0][1] - t.knots[-1][1])
    pit = [
        (PIT_X, PIT_FROM, 0.0, "pit"),
        (PIT_X, 0.5 * (PIT_FROM + PIT_TO), 0.0, "pit"),
        (PIT_X, PIT_TO, 0.0, "pit"),
    ]
    return t.knots, pit, total, back, return_x


def check_no_self_crossing(knots, min_gap=45.0):
    """Cheap sanity gate: distant parts of the loop must not overlap."""
    n = len(knots)
    worst = 1e30
    for i in range(n):
        for j in range(i + 1, n):
            wraps = (j - i) < 40 or (n - (j - i)) < 40
            if wraps:  # neighbours along the loop are legitimately close
                continue
            a, b = knots[i], knots[j]
            worst = min(worst, math.hypot(b[0] - a[0], b[1] - a[1]))
    assert worst > min_gap, f"loop overlaps itself ({worst:.1f} m apart)"
    return worst


def main():
    knots, pit, total, back, return_x = build()
    gap = check_no_self_crossing(knots)
    # pit 与主赛道必须真的并排：任何折点离主赛道太近就是两套几何打架。
    pit_gap = min(
        math.hypot(px - mx, pz - mz) for px, pz, _y, _p in pit for mx, mz, _my, _mp in knots
    )
    assert pit_gap > 8.0, f"pit lane overlaps the main corridor ({pit_gap:.1f} m)"
    os.makedirs(OUT_DIR, exist_ok=True)
    write_track(knots, pit)
    write_sections()
    write_materials()
    write_zones(total, pit)
    write_markings()
    write_environment()
    write_props(knots)
    posts = write_terrain(knots)
    print(f"wrote {os.path.normpath(OUT_DIR)}: {len(knots)} + {len(pit)} knots, "
          f"lap ~{total:.0f} m (back straight {back:.0f} m, return {return_x:.0f} m, "
          f"clearance {gap:.0f} m, pit clearance {pit_gap:.0f} m, {posts} terrain posts)")


def write_track(knots, pit):
    path = os.path.join(OUT_DIR, "track.csv")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# x, z, y, profile[, corridor[, closed]]   (v3 author source)\n")
        f.write("# corridors[0] is the closed main lap; y is a centerline height offset\n")
        for x, z, y, profile in knots:
            f.write(f"{x:.3f},{z:.3f},{y:.3f},{profile}\n")
        f.write("# pit lane: open corridor, parallel to the main straight\n")
        for x, z, y, profile in pit:
            f.write(f"{x:.3f},{z:.3f},{y:.3f},{profile},pit,0\n")


def write_sections():
    path = os.path.join(OUT_DIR, "sections.csv")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# profile_name, lateral, dh, material\n")
        f.write("# lateral is +right of the running direction. material names the\n")
        f.write("# segment that STARTS at that point; the last row's id is unused.\n")
        for name, pts in SECTIONS.items():
            for lateral, dh, mat in pts:
                f.write(f"{name},{lateral:.3f},{dh:.4f},{mat}\n")


def write_materials():
    # Same ids as the builtin table, written out explicitly: a real author will
    # start from this and tweak, and the merge-by-id path stays exercised.
    rows = [
        ("asphalt", 0.95, 0.00, 0.23, 0.24, 0.27, 1.0, 0.0, 0.23, 0.24, 0.27, 1.0, "road"),
        ("line", 0.95, 0.00, 0.88, 0.88, 0.90, 1.0, 0.0, 0.88, 0.88, 0.90, 1.0, "road"),
        ("kerb", 0.85, 0.00, 0.82, 0.22, 0.18, 1.0, 2.0, 0.92, 0.92, 0.92, 1.0, "road"),
        ("asphalt_runoff", 0.72, 0.00, 0.30, 0.36, 0.52, 1.0, 12.0, 0.86, 0.88, 0.92, 1.0, "road"),
        ("grass", 0.70, 0.00, 0.24, 0.48, 0.22, 1.0, 0.0, 0.24, 0.48, 0.22, 1.0, "grass"),
        ("gravel", 0.50, 0.00, 0.58, 0.50, 0.36, 1.0, 0.0, 0.58, 0.50, 0.36, 1.0, "gravel"),
        ("wall", 0.55, 0.12, 0.75, 0.76, 0.78, 1.0, 0.0, 0.75, 0.76, 0.78, 1.0, "wall"),
    ]
    path = os.path.join(OUT_DIR, "materials.csv")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# id, friction, restitution, r, g, b, a, alt_period, alt_r, alt_g, "
                "alt_b, alt_a, surface\n")
        f.write("# alt_period > 0 alternates the second colour along the arc length\n")
        for row in rows:
            f.write(",".join(f"{v:g}" if isinstance(v, float) else str(v) for v in row) + "\n")


def write_zones(lap, pit):
    del pit
    path = os.path.join(OUT_DIR, "zones.csv")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# kind, start_frac, end_frac[, corridor]  (fractions of corridor length)\n")
        f.write("# two DRS straights; fractions are approximate by nature (% of the lap)\n")
        f.write("drs,0.0200,0.1300\n")
        f.write("drs,0.6000,0.7100\n")
        f.write("# pit speed limit applies to the pit corridor, not to the main lap\n")
        f.write("pit_speed,0.0200,0.9800,pit\n")
        f.write(f"# lap length ~{lap:.0f} m\n")


def write_markings():
    path = os.path.join(OUT_DIR, "markings.csv")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# kind, start_frac, end_frac, param0, param1\n")
        # Start/finish checker band: full road width, 1.2 m long.
        f.write(f"start_finish,0.0000,0.0000,{2 * HALF_ROAD:.2f},1.20\n")


def write_environment():
    path = os.path.join(OUT_DIR, "environment.csv")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# key, value[, value, value]\n")
        f.write("sky_top,0.35,0.55,0.82\n")
        f.write("sky_bottom,0.80,0.87,0.93\n")
        f.write("fog,0.78,0.83,0.88\n")
        f.write("fog_density,0.0012\n")
        f.write("sun_dir,0.42,0.78,0.22\n")
        f.write("sun_intensity,1.00\n")
        f.write("ambient,0.32,0.34,0.38\n")


def write_terrain(knots, step=50.0, margin=200.0):
    """高度柱网格：赛道之外要有地面，否则回头看出赛道就是虚空。

    高度取一条平缓起伏（±0.25 m 叠在 -0.7 m 上），底噪比路面外沿（-0.35）低，
    走廊附近的实际高度由 Track::TerrainHeightAt 贴着剖面算，这里只给远景。
    """
    xs = [k[0] for k in knots]
    zs = [k[1] for k in knots]
    x0 = math.floor((min(xs) - margin) / step) * step
    x1 = math.ceil((max(xs) + margin) / step) * step
    z0 = math.floor((min(zs) - margin) / step) * step
    z1 = math.ceil((max(zs) + margin) / step) * step
    path = os.path.join(OUT_DIR, "terrain.csv")
    posts = 0
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# x, z, y  (height posts; Track blends the corridor profile into these)\n")
        gx = x0
        while gx <= x1 + 1e-6:
            gz = z0
            while gz <= z1 + 1e-6:
                y = -0.70 + 0.25 * math.sin(gx / 180.0) * math.cos(gz / 220.0)
                f.write(f"{gx:.1f},{gz:.1f},{y:.3f}\n")
                posts += 1
                gz += step
            gx += step
    return posts


def write_props(knots):
    """Trees on the outside of the road (procedural builtin prop)."""
    path = os.path.join(OUT_DIR, "props.csv")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# proto, x, z, y, yaw_deg, scale\n")
        step = 12
        for i in range(0, len(knots) - 1, step):
            x, z = knots[i][0], knots[i][1]
            nx, nz = knots[i + 1][0], knots[i + 1][1]
            dx, dz = nx - x, nz - z
            seg = math.hypot(dx, dz)
            if seg < 1e-6:
                continue
            rx, rz = dz / seg, -dx / seg
            side = 1.0 if (i // step) % 2 == 0 else -1.0
            for k in range(2):
                off = 40.0 + k * 18.0
                scale = 0.95 + ((i + k) % 3) * 0.2
                f.write(f"tree,{x + rx * side * off:.2f},{z + rz * side * off:.2f},"
                        f"0.00,0.00,{scale:.2f}\n")


if __name__ == "__main__":
    main()
