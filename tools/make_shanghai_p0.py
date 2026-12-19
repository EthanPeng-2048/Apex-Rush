#!/usr/bin/env python3
"""Authoring tool for the Shanghai P0 fixture (v4 author source).

产物是 **v4 作者源**，直接进 `mapconv`（不再有 track.csv/sections.csv，也不需要
`--upgrade`）：docs/track-v4.md §4.5。

    centerline.csv / profile.csv / bands.csv / walls.csv / markings.csv
    materials.csv / zones.csv / environment.csv / props.csv / terrain.csv

一条闭合主走廊 + 一条开放的维修道（pit）。第一个弯是**收紧螺旋**（半径 95→80→65→
55→45→45 m，同一 90° 内），倾角沿弯一路升到 8° 再降回 4°，出弯回到 0° —— 这件事
现在由 profile.csv 的关键帧表达，弯里不再有"每档一个具名断面"的台阶：bank_deg 是
u 的连续函数（相邻关键帧之间逐参数 smoothstep），所以倾角是真的斜面，而不是每换
一次断面就折一道。

倾角变化时**缓冲带顶面保持水平**（v3 就是这么写的：草地/沥青缓冲一律在 -0.20，
倾角让路缘抬起来），所以 runoff_drop_in_* 随倾角变化：drop = 0.14 + tan(bank)*7.5
（左）与 0.14 - tan(bank)*7.5（右），这也是右内侧缓冲带在倾角大时出现负落差的原因。

The lap closes exactly by construction: four right-hand 90° corners turn the
heading 360°, and the two return straights are derived from the authored ones
plus the measured corner displacements — no numeric solve, no fudge factors.

维修道是与主赛道**并排的第二条走廊**（corridors[1]）：主赛道剖面在 pit 的弧长区间
里把左外侧缓冲让出去（宽度写 0 = 那条带不存在），两条走廊因此边对边相接；pit 的
隔离墙是 walls.csv 的一行要素，不再横在剖面里。

Usage: python tools/make_shanghai_p0.py   (writes assets/maps/shanghai_p0/)
"""
import math
import os
import shutil

# Road + band geometry, shared by every section (meters).
HALF_ROAD = 7.5      # asphalt half width
KERB = 0.8           # kerb strip at the asphalt edge
LINE = 0.25          # white edge line, inboard of the kerb
CROWN = 0.10         # center-to-edge road crown (dh at the edge)
KERB_RISE = 0.04     # kerb top relative to the line's outer edge
RUNOFF_SINK = 0.10   # runoff surface below the asphalt edge

WALL = 0.6             # 护栏厚度（米）
WALL_HEIGHT = 1.2

STRAIGHT_STEP = 25.0   # knot spacing on straights
ARC_STEP_DEG = 7.5     # knot spacing on arcs

MAIN_STRAIGHT = 700.0
LINK_STRAIGHT = 240.0
BACK_STRAIGHT = 620.0

# Pit lane (corridors[1]). Left of the running direction on the main straight,
# which means negative x there. The main profile gives up its left run-off
# over [TRIM_FROM, TRIM_TO] so the two cross-sections meet edge to edge:
#   main 左沿 = -(half_width + line + kerb) = -(7.25+0.25+0.8) = -8.3
#   pit  右沿 = PIT_X + half + line + runoff_r = -14.5 + 3.9 + 0.5 + 1.8 = -8.3
# 两条沿必须同时**横向重合**且**同高**，否则入口处就是一道台阶/一条缝（门禁
# pit: pit lane meets the main track edge 盯着这两个数）。
PIT_X = -14.5
PIT_HALF = 3.9         # pit lane asphalt half width
PIT_LINE = 0.5         # pit lane edge line
PIT_RUNOFF_R = 1.8     # asphalt run-off between pit lane and main track
PIT_FROM = 60.0
PIT_TO = 600.0
TRIM_FROM = 50.0
TRIM_TO = 600.0
# 维修道与主赛道之间是**一堵墙**（pit wall）。真实赛道的维修道不是"直道旁边一条
# 平铺的车道"：直道上的车不能随手拐进去，只有**出入口**那两段是开口的。v4 里墙是
# 要素，所以"哪一段有墙"就是 walls.csv 里的一行区间：
#   main 左壁：[0, 入口] + [入口之后, 出口之前] + [出口之后, 1]
# 中间那段墙的内壁正好站在主赛道左沿（= pit 平台右沿）上，厚度 0.45 m 吃进 pit
# 那条 1.8 m 的铺装带里。
PIT_WALL_THICKNESS = 0.3     # pit 自己的外侧墙（远离主赛道那一侧）
PIT_SEPARATOR_THICKNESS = 0.45   # 出入口之间的隔离墙（挂在主赛道左壁上）
PIT_ENTRY_GAP = 90.0         # 入口开口长度（米，沿主赛道弧长）
PIT_EXIT_GAP = 60.0          # 出口开口长度（米）

KNOT_MERGE_TOL = 5e-4   # 相邻折点参数差小于 1 mm 就是同一个断面（合成一个关键帧）

OUT_DIR = os.path.join(os.path.dirname(__file__), "..", "assets", "maps", "shanghai_p0")
BACKUP_DIR = os.path.join(os.environ.get("TEMP", "."), "apex_verify", "baseline-shanghai_p0")
MAP_AUTHOR_FILES = ("centerline.csv", "profile.csv", "bands.csv", "walls.csv", "markings.csv",
                    "zones.csv", "props.csv", "terrain.csv", "materials.csv",
                    "environment.csv")

PROFILE_FIELDS = [
    "half_width_l", "half_width_r", "line_w", "camber", "bank_deg", "kerb_w", "kerb_h",
    "runoff_in_l", "runoff_in_r", "runoff_out_l", "runoff_out_r", "runoff_drop_in_l",
    "runoff_drop_in_r", "runoff_drop_out_l", "runoff_drop_out_r", "blend",
]

# Corner 1 is the spiral (radius tightens, bank ramps 2 -> 8 -> back down); the
# others are plain right-handers that peak at 4 deg. Each entry is one arc with
# a constant bank; the profile field is now just a keyframe on the ramp.
CORNERS = [
    [(2.0, 12.0, 18.0, 15.0, 95.0), (4.0, 12.0, 18.0, 15.0, 80.0),
     (6.0, 12.0, 18.0, 15.0, 65.0), (8.0, 10.0, 20.0, 15.0, 55.0),
     (6.0, 12.0, 18.0, 15.0, 45.0), (4.0, 12.0, 18.0, 15.0, 45.0)],
    [(2.0, 12.0, 18.0, 30.0, 85.0), (4.0, 12.0, 18.0, 30.0, 85.0),
     (2.0, 12.0, 18.0, 30.0, 85.0)],
    [(2.0, 12.0, 18.0, 30.0, 70.0), (4.0, 12.0, 18.0, 30.0, 70.0),
     (2.0, 12.0, 18.0, 30.0, 70.0)],
    [(2.0, 12.0, 18.0, 30.0, 55.0), (4.0, 12.0, 18.0, 30.0, 55.0),
     (2.0, 12.0, 18.0, 30.0, 55.0)],
]


def straight_params(runoff_l=12.0, runoff_r=12.0, bank_deg=0.0, trim_left=False):
    """一条直道断面的意图参数。

    缓冲带的顶面是水平的（不跟倾角走），落差才跟着倾角变：路缘外沿在
    `+tan(bank)*HALF_ROAD`（左）/ 它的相反数（右）处，缓冲带顶面固定在
    `-(CROWN + RUNOFF_SINK)`，于是

        drop_in_l = KERB_RISE + RUNOFF_SINK + tan(bank)*HALF_ROAD
        drop_in_r = KERB_RISE + RUNOFF_SINK - tan(bank)*HALF_ROAD

    trim_left：把左外侧缓冲让给 pit 走廊（宽度 0 = 那条带不存在）。
    """
    slope = math.tan(math.radians(bank_deg))
    base = KERB_RISE + RUNOFF_SINK
    return {
        "half_width_l": HALF_ROAD - LINE,
        "half_width_r": HALF_ROAD - LINE,
        "line_w": LINE,
        "camber": CROWN,
        "bank_deg": bank_deg,
        "kerb_w": KERB,
        "kerb_h": KERB_RISE,
        "runoff_in_l": 0.0 if trim_left else runoff_l,
        "runoff_in_r": runoff_r,
        "runoff_out_l": 0.0,
        "runoff_out_r": 0.0,
        "runoff_drop_in_l": 0.0 if trim_left else base + slope * HALF_ROAD,
        "runoff_drop_in_r": base - slope * HALF_ROAD,
        "runoff_drop_out_l": 0.0,
        "runoff_drop_out_r": 0.0,
        "blend": 30.0,
    }


def main_edge_dh():
    """主赛道让出左缓冲之后的左沿高度（相对中线），与 EvaluateProfile 同一套公式。

    左沿落在路缘外沿：沥青边 -(CROWN) → 边线外沿再按平台坡度走一格
    -(CROWN/HALF_ASPHALT)*LINE → 路缘顶 +KERB_RISE。
    """
    half_asphalt = HALF_ROAD - LINE
    return -(CROWN + CROWN / half_asphalt * LINE) + KERB_RISE


def pit_edge_dh():
    """维修道右沿（贴主赛道那一侧）的高度，同样按 EvaluateProfile 的公式。"""
    return -(CROWN + CROWN / PIT_HALF * PIT_LINE)


def pit_params():
    """维修道断面：一条走廊自己的参数场。

    v3 的 pit 折线里那条 0.4 m 宽的"线"其实是斜坡肩、两侧边线宽还不一样
    （左 0.4 / 右 0.6），v4 的 line_w 只有一条，取 0.5（已知欠账，见
    docs/track-v4.md §11）。

    右侧那条 1.8 m 的沥青缓冲带不是水平的：它要把 pit 右沿从 -0.113 抬到主赛道
    左沿的 -0.063，所以是一段 ~5 cm 的**上坡**（落差为负 = 往外走往上抬）。差
    这 5 cm 在 200 km/h 下就是入口处一下"咯噔"。
    """
    return {
        "half_width_l": PIT_HALF,
        "half_width_r": PIT_HALF,
        "line_w": PIT_LINE,
        "camber": CROWN,
        "bank_deg": 0.0,
        "kerb_w": 0.0,
        "kerb_h": 0.0,
        "runoff_in_l": 0.0,
        "runoff_in_r": PIT_RUNOFF_R,
        "runoff_out_l": 0.0,
        "runoff_out_r": 0.0,
        "runoff_drop_in_l": 0.0,
        "runoff_drop_in_r": pit_edge_dh() - main_edge_dh(),
        "runoff_drop_out_l": 0.0,
        "runoff_drop_out_r": 0.0,
        "blend": 30.0,
    }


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


def knot_fractions(points, closed=True):
    """折点弧长比例（与引擎 KnotFractions 同一个算法：每段 24 份弦长累加）。"""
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


def corner_displacement(start_theta, arcs):
    """Where a corner leaves the path, given only its starting heading."""
    x = z = 0.0
    theta = start_theta
    for _bank, _rl, _rr, degrees, radius in arcs:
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
        self.knots = []   # (x, z, y, params)

    def forward(self, length, params, step=STRAIGHT_STEP):
        n = max(1, int(round(length / step)))
        for _ in range(n):
            self.x += math.sin(self.theta) * (length / n)
            self.z += math.cos(self.theta) * (length / n)
            self.knots.append((self.x, self.z, 0.0, params))

    def corner(self, arcs):
        for bank, runoff_l, runoff_r, degrees, radius in arcs:
            params = straight_params(runoff_l, runoff_r, bank)
            n = max(1, int(round(degrees / ARC_STEP_DEG)))
            d_theta = math.radians(degrees) / n
            for _ in range(n):
                mid = self.theta + d_theta * 0.5
                dist = radius * abs(d_theta)
                self.x += math.sin(mid) * dist
                self.z += math.cos(mid) * dist
                self.theta += d_theta
                self.knots.append((self.x, self.z, 0.0, params))


def build():
    # Corner displacements depend only on the heading they start from, so the
    # return straights can be derived before anything is emitted:
    #   sum_x = LINK - RETURN_X + sum(dx) = 0
    #   sum_z = MAIN - BACK   + sum(dz) = 0
    disp = [corner_displacement(math.radians(90.0 * i), CORNERS[i]) for i in range(4)]
    back = MAIN_STRAIGHT + sum(d[1] for d in disp)
    return_x = LINK_STRAIGHT + sum(d[0] for d in disp)
    assert back > 50.0 and return_x > 50.0, f"degenerate loop: {back=:.0f} {return_x=:.0f}"

    straight = straight_params()
    wide = straight_params(20.0, 20.0)
    t = Turtle()
    t.knots.append((0.0, 0.0, 0.0, straight))   # start/finish line
    t.forward(MAIN_STRAIGHT, straight)
    t.corner(CORNERS[0])
    t.forward(LINK_STRAIGHT, straight)
    t.corner(CORNERS[1])
    t.forward(back, wide)
    t.corner(CORNERS[2])
    t.forward(return_x, straight)
    t.corner(CORNERS[3])
    # 维修道区间的主赛道剖面让出左外侧缓冲（宽度 0，不是换一个具名断面）。
    trimmed = straight_params(trim_left=True)
    t.knots = [
        (x, z, y, trimmed)
        if params is straight and abs(x) < 1e-6 and TRIM_FROM <= z <= TRIM_TO
        else (x, z, y, params)
        for x, z, y, params in t.knots
    ]
    # 闭合由 closed=1 表达，末点不重复写首点：两套写法引擎都吃，但只该有一种，
    # 否则"首尾相距一格"会被看成没接上（预览图里就是一道假缝）。
    if math.hypot(t.knots[-1][0] - t.knots[0][0], t.knots[-1][1] - t.knots[0][1]) < 1e-3:
        t.knots.pop()
    err = math.hypot(t.x, t.z)
    assert err < 2.0, f"closure error {err:.2f} m at ({t.x:.1f}, {t.z:.1f})"
    drift = math.degrees(t.theta) % 360.0
    assert min(drift, 360.0 - drift) < 1e-3, f"heading drift {math.degrees(t.theta)}"

    pit = [
        (PIT_X, PIT_FROM, 0.0, pit_params()),
        (PIT_X, 0.5 * (PIT_FROM + PIT_TO), 0.0, pit_params()),
        (PIT_X, PIT_TO, 0.0, pit_params()),
    ]
    return t.knots, pit, back, return_x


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


def fmt(value):
    """作者源里的数字：最多 4 位小数，去掉多余的 0。"""
    text = f"{value:.4f}".rstrip("0").rstrip(".")
    return "0" if text in ("", "-0") else text


def same_params(a, b):
    return all(abs(a[f] - b[f]) <= KNOT_MERGE_TOL for f in PROFILE_FIELDS)


def profile_rows(knots, fracs, force=()):
    """折点意图 → 关键帧：只在**意图变化处**落帧（连续相同的折点合成一帧）。

    倾角的渐变因此横跨整个弯（2°→4°→6°→8°→6°→4°→0°），而不是每 11 m 折一道。

    force 里的下标**强制**落帧：引擎在相邻关键帧之间做 smoothstep，所以一段常值
    只会维持到下一个关键帧为止。作者要让某段真的是常数（"主赛道在整个 pit 段让出
    左缓冲"），就得在这一段的末尾也落一帧——否则 "0 → 12" 会被拉成横跨 570 m 的
    缓坡（实测 pit 中点的左沿从 -8.3 撑回 -14.5，把维修道右半边埋了）。
    反过来也**不能**见变化就落帧：那会把 T1 入口 6 m 的缓冲带变化压进 7 m 里，
    细分当场炸到 128 片（门禁 tessellate 会红）。
    """
    rows = []
    prev = None
    for i, k in enumerate(knots):
        params = k[3]
        if prev is not None and same_params(prev, params) and i not in force:
            continue
        rows.append((fracs[i], params))
        prev = params
    return rows


def write_centerline(knots, pit):
    path = os.path.join(OUT_DIR, "centerline.csv")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# x, z, y, corridor, closed, terrain_blend   (v4 author source)\n")
        f.write("# corridors[0] is the closed main lap; y is a centerline height offset\n")
        for x, z, y, _params in knots:
            f.write(f"{x:.3f},{z:.3f},{y:.3f},main,1,1\n")
        f.write("# pit lane: open corridor, parallel to the main straight\n")
        for x, z, y, _params in pit:
            f.write(f"{x:.3f},{z:.3f},{y:.3f},pit,0,1\n")


def write_profile(rows, pit_rows):
    path = os.path.join(OUT_DIR, "profile.csv")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# corridor, u, key=value ...   未写的参数继承上一关键帧（docs/track-v4.md 4.5）\n")
        f.write("# 缓冲带顶面水平：runoff_drop_in_* 随倾角变化（左 +、右 -），"
                "所以右内侧缓冲在大倾角处是负落差\n")
        for corridor, keys in (("main", rows), ("pit", pit_rows)):
            prev = None
            for u, params in keys:
                fields = [f"{name}={fmt(params[name])}" for name in PROFILE_FIELDS
                          if prev is None or abs(params[name] - prev[name]) > KNOT_MERGE_TOL]
                f.write(f"{corridor},{u:.9g}" + "".join("," + x for x in fields) + "\n")
                prev = params
    return len(rows) + len(pit_rows)


def write_bands():
    path = os.path.join(OUT_DIR, "bands.csv")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# role, material   (顺序即契约；宽度为 0 的带等于不存在)\n")
        f.write("runoff_l_outer,gravel\n")
        f.write("runoff_l_inner,asphalt_runoff\n")
        f.write("kerb_l,kerb\n")
        f.write("line_l,line\n")
        f.write("asphalt,asphalt\n")
        f.write("line_r,line\n")
        f.write("kerb_r,kerb\n")
        f.write("runoff_r_inner,asphalt_runoff\n")
        f.write("runoff_r_outer,gravel\n")


def write_walls(knots, fracs, lap):
    """护栏要素。

    主赛道两侧整圈；**维修道这一段不是"没有墙"，而是"换成隔离墙 + 出入口开口"**：
      · 入口开口 PIT_ENTRY_GAP 米：主赛道左壁断开，车从这里斜着拐进 pit；
      · 中间：主赛道左壁继续存在，它就是 pit wall，把维修道与赛道隔开；
      · 出口开口 PIT_EXIT_GAP 米：再断开一次，出 pit 归队。
    pit 自己还有一道外侧墙（远离赛道那一侧），全程。
    """
    path = os.path.join(OUT_DIR, "walls.csv")
    trim = [i for i, k in enumerate(knots) if k[3]["runoff_in_l"] == 0.0]
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# corridor, u0, u1, side, offset, height, thickness, material\n")
        f.write("# 闭环上不跨收尾段：被 pit 打断的左壁写成多行（u0 < u1）\n")
        if trim and lap > 1.0:
            first, last = trim[0], trim[-1]
            u_in = fracs[first]                                   # pit 段开始
            u_out = fracs[last + 1] if last + 1 < len(fracs) else 1.0   # pit 段结束
            gap_in = PIT_ENTRY_GAP / lap
            gap_out = PIT_EXIT_GAP / lap
            wall_from = min(u_in + gap_in, u_out)
            wall_to = max(u_out - gap_out, wall_from)
            if u_in > 1e-6:
                f.write(f"main,0,{u_in:.9g},left,0,{WALL_HEIGHT},{fmt(WALL)},wall\n")
            # 隔离墙：入口与出口之间
            if wall_to - wall_from > 1e-6:
                f.write(f"main,{wall_from:.9g},{wall_to:.9g},left,0,{WALL_HEIGHT},"
                        f"{fmt(PIT_SEPARATOR_THICKNESS)},wall\n")
            if u_out < 1.0 - 1e-6:
                f.write(f"main,{u_out:.9g},1,left,0,{WALL_HEIGHT},{fmt(WALL)},wall\n")
        else:
            f.write(f"main,0,1,left,0,{WALL_HEIGHT},{fmt(WALL)},wall\n")
        f.write(f"main,0,1,right,0,{WALL_HEIGHT},{fmt(WALL)},wall\n")
        f.write(f"pit,0,1,left,0,{WALL_HEIGHT},{fmt(PIT_WALL_THICKNESS)},wall\n")
    return len(trim)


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
        ("wall", 0.55, 0.12, 0.75, 0.76, 0.78, 1.0, 8.0, 0.63, 0.64, 0.67, 1.0, "wall"),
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


def write_markings(lap_length):
    """起跑格：跨整个沥青宽度的横向交替格，沿弧长 1.2 m（v4 标线要素表）。"""
    u1 = 1.2 / lap_length if lap_length > 0 else 0.0
    path = os.path.join(OUT_DIR, "markings.csv")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# corridor, u0, u1, kind, lateral0, lateral1, material[, material2]   "
                "(v4 P2 要素表)\n")
        f.write("# checker = 起跑格：横向按约 0.55 m 一格交替两个材质；"
                f"1.2 m 深 / {2 * HALF_ROAD:g} m 宽\n")
        f.write(f"main,0.0000,{u1:.4f},checker,{-HALF_ROAD:g},{HALF_ROAD:g},"
                f"marking,marking_dark\n")
    return u1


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
    knots, pit, back, return_x = build()
    gap = check_no_self_crossing(knots)
    # pit 与主赛道必须真的并排：任何折点离主赛道太近就是两套几何打架。
    pit_gap = min(
        math.hypot(px - mx, pz - mz)
        for px, pz, _y, _p in pit for mx, mz, _my, _mp in knots
    )
    assert pit_gap > 8.0, f"pit lane overlaps the main corridor ({pit_gap:.1f} m)"
    os.makedirs(OUT_DIR, exist_ok=True)
    saved = backup_existing()

    # 关键帧的 u 必须与引擎对"折点在哪"有同一个答案 → 用同一套弧长比例。
    fracs, lap = knot_fractions([(k[0], k[2], k[1]) for k in knots])
    pit_fracs, _pit_lap = knot_fractions([(k[0], k[2], k[1]) for k in pit], closed=False)
    # 让出左缓冲的那一段必须以"常数"存在：在 trim 的**最后一个折点**强制落帧，
    # 否则 0 会被一路插值回 12（pit 中点的左沿撑到 -14.5，维修道被埋掉一半）。
    trimmed_idx = [i for i, k in enumerate(knots) if k[3]["runoff_in_l"] == 0.0]
    force = {trimmed_idx[-1]} if trimmed_idx else set()
    rows = profile_rows(knots, fracs, force)
    pit_rows = profile_rows(pit, pit_fracs)

    write_centerline(knots, pit)
    keyframes = write_profile(rows, pit_rows)
    write_bands()
    trimmed = write_walls(knots, fracs, lap)
    write_materials()
    write_zones(lap, pit)
    mark_u1 = write_markings(lap)
    write_environment()
    write_props(knots)
    posts = write_terrain(knots)
    print(f"wrote {os.path.normpath(OUT_DIR)}: {len(knots)} + {len(pit)} control points, "
          f"{keyframes} profile keyframes, lap ~{lap:.0f} m "
          f"(back straight {back:.0f} m, return {return_x:.0f} m, clearance {gap:.0f} m, "
          f"pit clearance {pit_gap:.0f} m, {posts} terrain posts, "
          f"pit trim {trimmed} knots, start/finish checker u=[0,{mark_u1:.5f}])；"
          f"已备份 {saved} 个旧文件到 {os.path.normpath(BACKUP_DIR)}")


if __name__ == "__main__":
    main()
