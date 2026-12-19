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

维修道是主赛道外侧的一条 open 走廊（corridors[1]），外形按 FIA 附录 O §7.3 做：
剖面恒定（12.4 m 平台），**中心线斜着走**——入口 260 m 从赛道边缘向外张开，
中间 180 m 平行，出口 260 m 汇回，张开斜率 4.8%（规范上限 1 m / 20 m = 5%）。
主赛道剖面在这段的弧长区间里让出左外侧缓冲（宽度写 0），并且取消路缘（真实
pit lane 的出入口是平的铺装）；平行段的隔离墙是 walls.csv 的一行要素，入口和
出口两段整个敞开——真实 pit entry 只有白线和分流岛，没有横在路边的硬墙。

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

MAIN_STRAIGHT = 900.0
LINK_STRAIGHT = 240.0
BACK_STRAIGHT = 620.0

# ---- 维修区（FIA 附录 O §7.3 的外形）------------------------------------
# 真实 pit lane 不是"直道旁边平铺一条车道、两端开个洞"：主赛道在维修区段
# **宽度不变**，pit lane 从赛道边缘以不超过 1 m / 20 m（5%）的斜率**向外张开**，
# 跑一段平行的 pit wall，再以同样的斜率汇回。俯视图上是两个细长三角形分流岛
# 夹着一条直道，而不是赛道上被掐出来的一个口子。
#
# 表达方式：pit 是 open 走廊，**中心线在主赛道外侧斜着走**，剖面宽度从 1.3 m
# 渐变到 12.4 m。俯视图上 pit 平台从赛道边缘的一个窄尖长成完整车道，两个细长
# 三角形分流岛夹着平行段——不是赛道边上被掐出来的口子。
#
#   t=0（入口顶点）：平台 -8.85 … -7.55（中心 -8.35），主赛道左沿 -7.5
#   t=1（全宽）    ：平台 -19.95 … -7.55（中心 -14.5）
#   11.1 m / 275 m = 4.0%（出口 11.1 / 250 = 4.4%）≤ FIA 的 1 m / 20 m
#
# 右沿越过主赛道左沿 5 cm（PIT_OVERLAP）：几何折点是 Hermite、剖面参数是
# smoothstep，两条曲线在折点之间差亚厘米级；5 cm 的重叠把那点抖动整个吃掉，
# 不会在人眼能看见的地方留缝。
# pit 平台比主赛道左沿低 3 cm：重叠区落在主赛道沥青下面，既不会 z-fighting，
# 也不会因为两侧同高而互相闪。
PIT_HALF_MIN = 0.55       # 入口顶点沥青半宽（顶点平台 1.3 m 宽；零宽网格会退化）
PIT_HALF_MAX = 4.95       # 平行段沥青半宽（9.9 m = fast lane + 内侧工作道）
PIT_LINE_MAX = 0.5        # 平行段边线宽
PIT_IN_R_MIN = 0.3        # 入口顶点内侧铺装带（同时吸收 3 cm 的落差值，11% 坡）
PIT_IN_R_MAX = 1.5        # 平行段内侧铺装带（pit wall 立在它上面）
PIT_PLATFORM = 2 * (PIT_HALF_MAX + PIT_LINE_MAX) + PIT_IN_R_MAX   # 12.4 m
PIT_OVERLAP = 0.05        # 右沿越过主赛道左沿的距离
PIT_DROP = 0.03           # pit 平台比主赛道左沿低 3 cm
PIT_ENTRY_Z = 100.0       # 入口顶点（25 m 网格上）
PIT_ENTRY_LEN = 275.0
PIT_PARALLEL_LEN = 175.0
PIT_EXIT_LEN = 250.0
PIT_EXIT_Z = PIT_ENTRY_Z + PIT_ENTRY_LEN + PIT_PARALLEL_LEN + PIT_EXIT_LEN   # 775
# 主赛道在维修区段把左外侧缓冲让出去（宽度 0 = 那条带不存在），pit 平台因此
# 能贴着赛道。**护栏不跟着缓冲带走**：主直道左壁的 offset 把它从平台外沿拉回
# 赛道边（-8.3）——否则 12 m 缓冲带一收窄，护栏就朝赛道里收，真机上就是"收口"。
TRIM_FROM = 100.0
TRIM_TO = 800.0
TRIM_EDGE_X = -(HALF_ROAD + KERB)   # 主赛道左沿（trim 段路缘压平，但仍在原位）
MAIN_WALL_OFFSET = -11.7            # 12 m 缓冲带 → 墙内壁落在 -8.6（贴赛道边）
PIT_KNOT_STEP = 4.0          # 维修道折点与剖面关键帧的间距
# 维修道与主赛道之间是**一堵墙**（pit wall）：只有平行段有，出入口两段整体
# 敞开（真实 pit entry 靠白线和分流岛分隔，没有横在赛道边的硬墙）。墙是要素，
# 所以"哪一段有墙"就是 walls.csv 里的一行区间：
#   main 左壁：[0, 入口顶点] + [平行段] + [出口顶点, 1]
PIT_WALL_THICKNESS = 0.3     # pit 自己的外侧墙（远离主赛道那一侧）
PIT_SEPARATOR_THICKNESS = 0.45   # 平行段的隔离墙（挂在主赛道左壁上）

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
    # T1：左缓冲在弯**内部**从 0 长到 6 m（pit 直道两侧是墙，没有缓冲带；入弯
    # 才把外侧让出来），出弯后在 LINK 直道上继续长到 12 m。6 m / 110 m =
    # 5.5%，与 FIA 的 1 m / 20 m 同一个量级。
    [(2.0, 2.0, 12.0, 15.0, 95.0), (4.0, 2.0, 12.0, 15.0, 80.0),
     (6.0, 2.0, 12.0, 15.0, 65.0), (8.0, 2.0, 12.0, 15.0, 55.0),
     (6.0, 2.0, 12.0, 15.0, 45.0), (4.0, 2.0, 12.0, 15.0, 45.0)],
    [(2.0, 12.0, 12.0, 30.0, 85.0), (4.0, 12.0, 12.0, 30.0, 85.0),
     (2.0, 12.0, 12.0, 30.0, 85.0)],
    [(1.0, 12.0, 12.0, 30.0, 70.0), (2.0, 12.0, 12.0, 30.0, 70.0),
     (1.0, 12.0, 12.0, 30.0, 70.0)],
    # T4：左缓冲在弯内从 12 m 收回到 6 m，最后一个 arc 回到 0——收尾段接到
    # pit 直道时已经没有 12->0 的突变。
    [(2.0, 8.0, 12.0, 30.0, 90.0), (4.0, 4.0, 12.0, 30.0, 90.0),
     (2.0, 0.0, 12.0, 30.0, 90.0)],
]


def straight_params(runoff_l=12.0, runoff_r=12.0, bank_deg=0.0, trim_left=False):
    """一条直道断面的意图参数。

    缓冲带的顶面是水平的（不跟倾角走），落差才跟着倾角变：路缘外沿在
    `+tan(bank)*HALF_ROAD`（左）/ 它的相反数（右）处，缓冲带顶面固定在
    `-(CROWN + RUNOFF_SINK)`，于是

        drop_in_l = KERB_RISE + RUNOFF_SINK + tan(bank)*HALF_ROAD
        drop_in_r = KERB_RISE + RUNOFF_SINK - tan(bank)*HALF_ROAD

    trim_left：把左外侧缓冲让给 pit 走廊（宽度 0 = 那条带不存在），并且把路缘
    的**高度**降到 0——真实 pit lane 的出入口是平的铺装，赛车上/下 pit 不该跨
    4 cm 的路缘台阶。路缘**宽度**保留：横向边界一旦随 s 移动，碰撞块的梯形近似
    就会在边界处留下 3 cm 的误差（实测 d=790 m lat=-7.38 差了 3.2 cm，超了
    section 门禁的 30 mm）；宽度不动、只动高度，误差回到毫米级。
    """
    slope = math.tan(math.radians(bank_deg))
    base = KERB_RISE + RUNOFF_SINK
    kerb_h = 0.0 if trim_left else KERB_RISE
    # 带宽为 0 的带不存在，它的落差也必须归零：宽度收到 0 而落差还在，两个
    # 关键帧之间的 smoothstep 就会插出一条近乎垂直的斜肩（实测主赛道左内缓冲
    # 在 pit 出口收尾处变成 0.14 m 宽 / 0.41 m 落差 = 71°，细分切到 128 片也
    # 追不上，解析曲面差 14 mm）。落差与宽度一起收到 0，横向坡就在整段里保持
    # 常数（0.33 / 4 m ≈ 8%），斜肩才是"缓"的。
    drop_in_l = 0.0 if (trim_left or runoff_l <= 1e-6) else base + slope * HALF_ROAD
    drop_in_r = 0.0 if runoff_r <= 1e-6 else base - slope * HALF_ROAD
    return {
        "half_width_l": HALF_ROAD - LINE,
        "half_width_r": HALF_ROAD - LINE,
        "line_w": LINE,
        "camber": CROWN,
        "bank_deg": bank_deg,
        "kerb_w": KERB,
        "kerb_h": kerb_h,
        "runoff_in_l": 0.0 if trim_left else runoff_l,
        "runoff_in_r": runoff_r,
        "runoff_out_l": 0.0,
        "runoff_out_r": 0.0,
        "runoff_drop_in_l": drop_in_l,
        "runoff_drop_in_r": drop_in_r,
        "runoff_drop_out_l": 0.0,
        "runoff_drop_out_r": 0.0,
        "blend": 30.0,
    }


def main_edge_dh():
    """trim 段主赛道左沿的高度（相对中线），与 EvaluateProfile 同一套公式。

    这一段没有路缘，左沿就是沥青边线外沿：沥青边 -(CROWN) → 边线再按平台坡度
    走一格 -(CROWN/half_asphalt)*LINE。
    """
    half_asphalt = HALF_ROAD - LINE
    return -(CROWN + CROWN / half_asphalt * LINE)


def pit_widths(t):
    """维修道在张开进度 t（0 = 入口顶点，1 = 全宽）处的横向尺寸。"""
    return {
        "half": PIT_HALF_MIN + (PIT_HALF_MAX - PIT_HALF_MIN) * t,
        "line": PIT_LINE_MAX * t,
        "in_r": PIT_IN_R_MIN + (PIT_IN_R_MAX - PIT_IN_R_MIN) * t,
    }


def pit_center(t):
    """维修道中心线：**右沿恒在 TRIM_EDGE_X - PIT_OVERLAP**，平台宽度随 t 长。

    右沿固定，所以楔形是从主赛道边缘长出来的；中心线跟着收放，而不是平台
    整体平移。t=0 时平台 1.3 m 宽贴着主赛道，t=1 时 12.4 m。
    """
    w = pit_widths(t)
    return TRIM_EDGE_X + PIT_OVERLAP - (w["half"] + w["line"] + w["in_r"])


def pit_params(t):
    """维修道断面：宽度随 t 渐变，右沿高度恒等于主赛道左沿低 PIT_DROP。

    宽度的渐变让"几何折点（Hermite）"和"剖面参数（smoothstep）"成为两条各自
    插值的曲线，右沿会有亚厘米级抖动；PIT_OVERLAP 就是给它留的余量，那点
    重叠永远落在主赛道沥青下面。
    """
    w = pit_widths(t)
    right_dh = -CROWN + (-CROWN / w["half"]) * w["line"]
    target = main_edge_dh() - PIT_DROP
    return {
        "half_width_l": w["half"],
        "half_width_r": w["half"],
        "line_w": w["line"],
        "camber": CROWN,
        "bank_deg": 0.0,
        "kerb_w": 0.0,
        "kerb_h": 0.0,
        "runoff_in_l": 0.0,
        "runoff_in_r": w["in_r"],
        "runoff_out_l": 0.0,
        "runoff_out_r": 0.0,
        "runoff_drop_in_l": 0.0,
        "runoff_drop_in_r": right_dh - target,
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


def lerp_params(a, b, t):
    return {k: a[k] + (b[k] - a[k]) * t for k in PROFILE_FIELDS}


class Turtle:
    def __init__(self):
        self.x = 0.0
        self.z = 0.0
        self.theta = 0.0
        self.knots = []   # (x, z, y, params)

    def forward(self, length, params, step=STRAIGHT_STEP, params_end=None):
        """params_end 给出时逐折点线性过渡（缓冲带在直道上长出来用）。"""
        n = max(1, int(round(length / step)))
        for i in range(n):
            self.x += math.sin(self.theta) * (length / n)
            self.z += math.cos(self.theta) * (length / n)
            p = params if params_end is None else lerp_params(params, params_end, (i + 1) / n)
            self.knots.append((self.x, self.z, 0.0, p))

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


def pit_knots():
    """维修道折点：入口斜线 → 平行段 → 出口斜线。

    折点同时是剖面关键帧的落点（一一对应），所以引擎在相邻关键帧之间做
    smoothstep 时，作者给的是**逐断面**的宽度，不会出现"起止两帧把一段
    常值拉成几百米缓坡"那种事。
    """
    z_in = PIT_ENTRY_Z
    z_par0 = z_in + PIT_ENTRY_LEN
    z_par1 = z_par0 + PIT_PARALLEL_LEN
    z_out = z_par1 + PIT_EXIT_LEN

    def run(z0, z1, t0, t1, count):
        for k in range(count):
            s = k / count
            t = t0 + (t1 - t0) * s
            knots.append((pit_center(t), z0 + (z1 - z0) * s, 0.0, pit_params(t)))

    knots = []
    run(z_in, z_par0, 0.0, 1.0, max(1, int(round(PIT_ENTRY_LEN / PIT_KNOT_STEP))))
    run(z_par0, z_par1, 1.0, 1.0, max(1, int(round(PIT_PARALLEL_LEN / PIT_KNOT_STEP))))
    run(z_par1, z_out, 1.0, 0.0, max(1, int(round(PIT_EXIT_LEN / PIT_KNOT_STEP))))
    knots.append((pit_center(0.0), z_out, 0.0, pit_params(0.0)))
    return knots


def build():
    # Corner displacements depend only on the heading they start from, so the
    # return straights can be derived before anything is emitted:
    #   sum_x = LINK - RETURN_X + sum(dx) = 0
    #   sum_z = MAIN - BACK   + sum(dz) = 0
    disp = [corner_displacement(math.radians(90.0 * i), CORNERS[i]) for i in range(4)]
    back = MAIN_STRAIGHT + sum(d[1] for d in disp)
    return_x = LINK_STRAIGHT + sum(d[0] for d in disp)
    assert back > 50.0 and return_x > 50.0, f"degenerate loop: {back=:.0f} {return_x=:.0f}"

    # pit 直道两侧是墙贴着赛道（真实维修区没有 12 m 缓冲带），所以主直道全程
    # runoff_l = 0、路缘压平；缓冲带在 T1 弯里才长出来（0 -> 6 m），出弯后在
    # LINK 直道上继续长到 12 m。这样「护栏在 pit 入口前朝内收」在结构上不存在：
    # 直道的平台外沿本来就是 -8.3。
    straight = straight_params(trim_left=True)
    wide = straight_params(12.0, 12.0)
    t = Turtle()
    t.knots.append((0.0, 0.0, 0.0, straight))   # start/finish line
    t.forward(MAIN_STRAIGHT, straight)
    t.corner(CORNERS[0])
    t.forward(LINK_STRAIGHT, straight_params(2.0, 12.0),
              params_end=straight_params(12.0, 12.0))
    t.corner(CORNERS[1])
    t.forward(back, wide)
    t.corner(CORNERS[2])
    t.forward(return_x - 120.0, straight_params(12.0, 12.0))
    t.forward(120.0, straight_params(12.0, 12.0), params_end=straight_params(8.0, 12.0))
    t.corner(CORNERS[3])
    # 闭合由 closed=1 表达，末点不重复写首点：两套写法引擎都吃，但只该有一种，
    # 否则"首尾相距一格"会被看成没接上（预览图里就是一道假缝）。
    if math.hypot(t.knots[-1][0] - t.knots[0][0], t.knots[-1][1] - t.knots[0][1]) < 1e-3:
        t.knots.pop()
    err = math.hypot(t.x, t.z)
    assert err < 2.0, f"closure error {err:.2f} m at ({t.x:.1f}, {t.z:.1f})"
    drift = math.degrees(t.theta) % 360.0
    assert min(drift, 360.0 - drift) < 1e-3, f"heading drift {math.degrees(t.theta)}"

    # pit 中心线：入口斜线 → 平行段 → 出口斜线，折点每 PIT_KNOT_STEP 米一个。
    # 折点与剖面关键帧一一对应，所以几何中心线和参数中心线在折点处精确重合。
    pit = pit_knots()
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
    """折点意图 → 关键帧：只在**意图变化处**落帧，外加每个常值段的**两端**。

    倾角的渐变因此横跨整个弯（2°→4°→6°→8°→6°→4°→0°），而不是每 11 m 折一道。

    常值段必须两头都落帧：引擎在相邻关键帧之间做 smoothstep，只在段首落一帧
    的话，"常值"会被一路斜坡拉进下一段。实测 pit 平行段的 12.4 m 平台被出口段
    的回收拽回了 12.0 m，右沿跟主赛道左沿之间漏出 5 cm 的缝。
    反过来也**不能**见变化就落帧：那会把 T1 入口 6 m 的缓冲带变化压进 7 m 里，
    细分当场炸到 128 片（门禁 tessellate 会红）。

    force 里的下标仍然强制落帧，留给作者显式指定。
    """
    rows = []
    prev = None
    for i, k in enumerate(knots):
        params = k[3]
        if prev is not None and same_params(prev, params) and i not in force:
            nxt = knots[i + 1][3] if i + 1 < len(knots) else None
            if nxt is not None and same_params(params, nxt):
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
        f.write("# pit lane: open corridor, tapered entry / parallel / tapered exit\n")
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


def frac_at_z(knots, fracs, z):
    """主赛道折点里第一个 z ≥ 目标值的那个断面的弧长比例。"""
    for i, k in enumerate(knots):
        if k[1] >= z - 1e-6:
            return fracs[i]
    return 1.0


def write_walls(knots, fracs, lap):
    """护栏要素。

    主赛道两侧整圈，但维修区段按真实拓扑拆开：
      · 入口段（PIT_ENTRY_LEN 米）：主赛道左壁**不存在**——pit 平台从赛道边缘
        斜向外张开，车在这一段斜切进 pit（真实 pit entry 只有白线和分流岛，
        没有横在路边的硬墙）；
      · 平行段：主赛道左壁就是 **pit wall**，把维修道和赛道隔开；
      · 出口段：左壁再缺席一次，出 pit 汇回赛道。
    pit 自己那道外侧墙贴着平台左沿全程跟着中心线走——俯视图上它是一条从赛道
    边缘张开、平行、再收回的连续曲线，这才是维修区的外轮廓。
    """
    path = os.path.join(OUT_DIR, "walls.csv")
    par0 = PIT_ENTRY_Z + PIT_ENTRY_LEN
    par1 = par0 + PIT_PARALLEL_LEN
    trim = [i for i, k in enumerate(knots) if k[3]["runoff_in_l"] == 0.0]
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# corridor, u0, u1, side, offset, height, thickness, material\n")
        f.write("# 闭环上不跨收尾段：被维修区打断的左壁写成多行（u0 < u1）\n")
        if trim and lap > 1.0:
            u_in = frac_at_z(knots, fracs, PIT_ENTRY_Z)
            u_par0 = frac_at_z(knots, fracs, par0)
            u_par1 = frac_at_z(knots, fracs, par1)
            u_out = frac_at_z(knots, fracs, PIT_EXIT_Z)

            def wall(u0, u1, thickness):
                if u1 - u0 <= 1e-6:
                    return
                f.write(f"main,{u0:.9g},{u1:.9g},left,0,{WALL_HEIGHT},"
                        f"{fmt(thickness)},wall\n")

            # 主赛道左壁全程 offset 0 = 贴着平台外沿。pit 直道的平台外沿本来
            # 就是 -8.3（runoff_l = 0），所以这一段护栏是一条直线，入弯后跟着
            # 缓冲带一起向外让开——不存在"跟着缓冲带走 = 收口"的问题。
            wall(0.0, u_in, WALL)
            # 平行段：墙立在赛道边沿，这就是 pit wall。
            wall(u_par0, u_par1, PIT_SEPARATOR_THICKNESS)
            wall(u_out, 1.0, WALL)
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
    # pit 走廊在入口段是"压在主赛道下面"的（楔形尖头），所以不能再用"两条中心线
    # 距离"判重；该判的是平台**外沿**不越界，以及张开的斜率不超 FIA 的 5%。
    # pit 走廊在入口段是窄楔形（1.3 m），和主赛道只在边线区重叠 5 cm；判的是
    # 平台右沿确实咬住主赛道左沿、左沿确实在主赛道外侧，以及张开斜率不超 FIA 的 5%。
    pit_left = max(px - k["half_width_l"] - k["line_w"] for px, _pz, _y, k in pit)
    pit_right = max(px + k["half_width_r"] + k["line_w"] + k["runoff_in_r"]
                    for px, _pz, _y, k in pit)
    assert pit_left <= TRIM_EDGE_X - 0.5, f"pit 平台左沿伸进主赛道（{pit_left:.2f} m）"
    assert TRIM_EDGE_X + 0.02 <= pit_right <= TRIM_EDGE_X + 0.10, \
        f"pit 平台右沿没有咬住主赛道左沿（{pit_right:.2f} m）"
    for name, length in (("入口", PIT_ENTRY_LEN), ("出口", PIT_EXIT_LEN)):
        rate = (PIT_PLATFORM - (2 * PIT_HALF_MIN + PIT_IN_R_MIN)) / length
        assert rate <= 0.05 + 1e-9, f"pit {name}张开斜率 {rate:.2%} 超过 1 m / 20 m"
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
          f"pit {PIT_ENTRY_LEN:.0f}+{PIT_PARALLEL_LEN:.0f}+{PIT_EXIT_LEN:.0f} m, "
          f"platform {PIT_PLATFORM:.1f} m, taper "
          f"{max(PIT_PLATFORM / PIT_ENTRY_LEN, PIT_PLATFORM / PIT_EXIT_LEN):.2%}, "          f"{posts} terrain posts, "
          f"pit trim {trimmed} knots, start/finish checker u=[0,{mark_u1:.5f}])；"
          f"已备份 {saved} 个旧文件到 {os.path.normpath(BACKUP_DIR)}")


if __name__ == "__main__":
    main()
