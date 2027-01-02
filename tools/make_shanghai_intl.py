#!/usr/bin/env python3
"""Authoring tool for the real Shanghai International Circuit (v4 author source).

产物是 **v4 作者源**，直接进 `mapconv`（docs/track-v4.md §4.5）。

数据来源与构造规则见 docs/v3-plan.md §3：

- 形状：OpenStreetMap way 156328670（ODbL 1.0）→ centripetal Catmull-Rom 0.5 m
  样条 → 整体缩放到官方 **5451.24 m**。OSM 在紧弯处点距 2–8 m，发夹弯是真实存在的。
- 官方锚点：16 弯 / 7 左 9 右 / 最长直道 1175 m（T13–T14）/ T1 93.90 → T3 31.8 /
  T11 8.80 → T13 120.55 / T6 18.70 / T14 10.07 / 高程 4.50…11.24（最高在 T2）/
  上坡 ≤3%、下坡 ≤8% / 宽度 13–15 m（T14-T15 最宽 20 m）。
- 高程：官方只给锚点与坡度上限，OSM 没有高程 → **坡度段积分**构造，逐 1 m 门禁卡坡度。
- 起点：原点在终点线，朝向 +Z（与 make_shanghai_p0.py 一致）。
- 维修区：独立走廊，依据 OSM 107371147 / 107371138 定位，车库在负横向一侧。

Usage:
    python tools/make_shanghai_intl.py --check            # 只打印门禁指标
    python tools/make_shanghai_intl.py                    # 写作者源
    python tools/make_shanghai_intl.py --out <dir>        # 写到别的目录（切换前预演，
                                                          # 不动 assets/maps 下的现行地图）
"""
import json
import math
import os
import shutil
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC_GEOJSON = os.path.join(REPO, "tools", "data", "sic_centerline.geojson")
DEFAULT_OUT_DIR = os.path.join(REPO, "assets", "maps", "shanghai_intl")
SITE_GEOJSON = os.path.join(REPO, "tools", "data", "sic_surroundings.geojson")
OUT_DIR = DEFAULT_OUT_DIR          # `--out <dir>` 会改写它
BACKUP_DIR = os.path.join(os.environ.get("TEMP", "."), "apex_verify", "baseline-shanghai_intl")

R_EARTH = 6371000.0

# 5451.24 是官方圈长量级的锚点。dense 折点落盘后引擎建出的圈长与源折线弧长
# 差 ~0.1%（样条弧长 ≠ 折线弧长），按 L' = L_target × 5451.24 / L_built 迭代
# 校准到 |L_built − 5451.24| ≤ 0.5（docs/continue-platform-fold.md 步骤 A）。
LAP_TARGET = 5444.90
# 引擎 TotalLength()（apex-rush --lap-sim 第一行 length=）。源折线弧长（LAP_TARGET）
# 与引擎样条弧长不是同一把尺：markings 的 u 按 LAP_TARGET 归一、引擎却乘
# TotalLength，lap_line 若按源弧长直写，棋盘格中点会偏 lap_line·(total/LAP−1)
# （实测 6.34 m，门禁 3 m）。lap_line 落盘前乘 total/LAP 换成引擎米制。
# 置 None 表示尚未校准（lap_line 按源弧长写，与旧行为一致）。
ENGINE_TOTAL = 5450.78
OFFICIAL_MIN_Y = 4.50
OFFICIAL_MAX_Y = 11.24
MAX_UP_GRADE = 0.03
MAX_DOWN_GRADE = 0.08
OFFICIAL_BACK_STRAIGHT = 1175.0

HALF_W_NORMAL = 7.00
HALF_W_WIDE = 10.00
LINE_W = 0.25
CAMBER = 0.100
KERB_W = 1.20
KERB_H = 0.035
# 缓冲带宽（内段贴路缘 / 外段接地形）。
#
# **硬约束：弯内侧的平台半宽必须留在该处曲率半径以内。** 横向坐标 = 中线沿 +right
# 偏移，偏移量一旦超过曲率半径，那条带就**穿过曲率中心翻面**：世界坐标里它跑到
# 圆心另一侧、自交，网格与解析剖面彻底失配（上一版 15/20 的直道基准 + 弯外
# 30/40，在 R=8.6 m 的 T14 上做出 46.5 m 的内侧半平台 ⇒ 内侧半径 −38 m；门禁
# 量到的是 4.0 m 的台阶、157° 的折角、975 个带边界洞）。见 `params()` 里的
# INNER_RADIUS_MARGIN 校验。
#
# 数值取真实 SIC 的量级：直道两侧各 5.5 m，弯外侧 16 m 沥青缓冲（SIC 的大片
# 沥青缓冲区），弯内侧 1 m（真实发夹弯内侧只有路缘）。
RUNOFF_IN = 1.5
RUNOFF_OUT = 4.0
RUNOFF_IN_MID = 5.0        # 弯外侧内段
RUNOFF_OUT_MID = 11.0      # 弯外侧外段
RUNOFF_IN_APEX = 0.30      # 弯内侧内段
RUNOFF_OUT_APEX = 0.50     # 弯内侧外段
RUNOFF_DROP_IN = 0.10
RUNOFF_DROP_OUT = 0.10
# 缓冲带的**横坡**（落差 = 横坡 × 该带宽度）。定值落差在带宽被压到几毫米时会做出
# 84° 的侧坡：那条带只剩 9 mm 宽、却仍有 100 mm 落差，法线几乎躺平，相邻段之间
# 就折出 39°。按坡度给落差，窄带的坡度与宽带一致。
RUNOFF_SLOPE = 0.012
# 平台外沿之外，解析外延交给作者地形的 blend 距离（引擎 t=(signedEdge−10)/blend）。
# 30 → 10：交接完成于外沿外 10+10=20 m。上赛内场有一条"两段赛道等距"的脊
# （实测最小等距 e=21.15 @ (−220.9,170.2)，两段 y=10.78 / 6.78 相差 4 m），
# 30 的交接半径 40 m 让两层外延在脊上同时还有 70% 权重，winner 一翻脸地面就跳
# 2.6 m —— 2 m 网格追不上，`ground: follows` 量到 0.73 m（terrain.csv 注释里的
# 同类坑：网格侧已改成距离加权平均，外延侧只能靠把交接提前到脊之前）。
# apron 门禁在 e=1 m 处读数（s=0），不受影响；10 m 之外比以前更贴作者地形。
BLEND = 10.0
# 内侧平台必须离曲率中心至少这么远（米）：内侧半宽 ≤ 曲率半径 − 这个余量。
INNER_RADIUS_CLEARANCE = 1.2
# 路缘石同样要留的余量（比缓冲带小：路缘窄、又是赛道本体的一部分）。
KERB_CLEARANCE = 0.9
# 门禁 fold 的 shear 半径 / 本生成器 Hermite shear 复现 的实测比值。
# T14 fold-worst 现场：门禁 R=6.4、复现 R≈8.2 → 6.4/8.2≈0.78。
# 差距来自引擎自适应样品的不等距 ds（实测 ds=0.998、toPrev/toNext 不对称）
# 与 CSV 三位小数取整；复现的是理想 0.2 m 等距 central difference。
# 改这个数必须同步改 fold-worst 实测记录，不许当限幅器随手调（AP-11）。
FOLD_R_DERATE = 0.78
# 翻面收宽的权重坡（米）。比 WINDOW_RAMP=85 更长：T11/T12 交叠区外沿
# ext−room ≈ 14 m，坡太短时半宽变化率 = 14×1.5/85 ≈ 0.25 m/m（键间），
# 引擎 smoothstep 再 ×1.5 → 门禁 0.33 > 0.30。140 m 给 14×1.5/140 ≈ 0.15。
FOLD_RAMP = 98.0
# 维修道接入侧的边线、维修墙和围场在主赛道负横向。
PIT_SIDE = -1
PIT_SIDE_KEY = "l" if PIT_SIDE < 0 else "r"
# CSV readers translate the legacy side names to the driver's viewpoint.
PIT_WALL_SIDE = "left" if PIT_SIDE < 0 else "right"
OPPOSITE_WALL_SIDE = "right" if PIT_SIDE < 0 else "left"
WALL_HEIGHT = 1.20
WALL_THICK = 0.40
PIT_WALL_THICK = 0.45
PIT_EDGE_DH = -(CAMBER + CAMBER / HALF_W_NORMAL * LINE_W)
PIT_DROP = 0.028
PIT_KNOT_STEP = 4.0
PIT_PAVED_HALF = 4.25
PIT_JOIN_HALF = 2.8
# 主赛道弧长：入口与出口的交汇、维修楼前方的直线段。
PIT_ENTRY = 4830.0
PIT_EXIT = 102.0
PIT_MAIN_WALL_START = 4900.0
PIT_MAIN_WALL_END = 49.0
GARAGE_WIDTH = 331.76
GARAGE_BAYS = 26
GARAGE_STATION_FROM_ZERO = -148.0
TEAM_ACCENTS = ("red", "blue", "gold", "teal", "white", "lime", "orange", "silver", "violet", "cyan", "navy")

# 远景地形网格（terrain.csv）的步长、距离权重长度、地面比外沿低多少。
#
# 这张网是远景地形的唯一数据源：引擎 `GridHeightAt` 对它做**双线性**插值，10 m 的地
# 面网格顶点也全部读它。所以它必须处处光滑 —— 任何一道折痕，10 m 的三角形都会在那
# 里差出弦高（`ground: follows the analytic terrain` 上限 5 cm）。
TERRAIN_STEP = 15.0
TERRAIN_FALLOFF = 45.0
TERRAIN_DROP = 0.12
TERRAIN_FAR_FALLOFF = 500.0
TERRAIN_FAR_WEIGHT = 1e-4
# 带宽的下限：低于这个值的带直接归零（"要么恰好 0，要么 ≥5 cm"，
# docs/shanghai-intl-status.md §8.9）。
MIN_BAND_WIDTH = 0.05
# 弯窗权重在窗外两侧各用多长的 smoothstep 落回 0（缓冲带宽 / 路缘宽各一个）。
WINDOW_RAMP = 85.0
KERB_RAMP = 28.0

DENSE_STEP = 0.5
SMOOTH_PASSES = 16
SMOOTH_HALF = 4
SMOOTH_LAMBDA = 0.5
KNOT_MERGE_TOL = 5e-4

PROFILE_FIELDS = [
    "half_width_l", "half_width_r", "line_w", "camber", "bank_deg", "kerb_w", "kerb_h",
    "runoff_in_l", "runoff_in_r", "runoff_out_l", "runoff_out_r", "runoff_drop_in_l",
    "runoff_drop_in_r", "runoff_drop_out_l", "runoff_drop_out_r", "blend",
]

BASE = dict(half_width_l=HALF_W_NORMAL, half_width_r=HALF_W_NORMAL, line_w=LINE_W,
            camber=CAMBER, bank_deg=0.0, kerb_w=0.0, kerb_h=0.0,
            runoff_in_l=RUNOFF_IN, runoff_in_r=RUNOFF_IN,
            runoff_out_l=RUNOFF_OUT, runoff_out_r=RUNOFF_OUT,
            runoff_drop_in_l=RUNOFF_DROP_IN, runoff_drop_in_r=RUNOFF_DROP_IN,
            runoff_drop_out_l=RUNOFF_DROP_OUT, runoff_drop_out_r=RUNOFF_DROP_OUT,
            blend=BLEND)

PUBLISHED_RADII = {1: 93.90, 3: 31.80, 6: 18.70, 11: 8.80, 13: 120.55, 14: 10.07}

# 16 弯的编号表（官方描述 + 实测几何对齐）：(编号, 起点 d, 长度 m, 官方半径或 None)
# 起点按 0.5 m 样条实测的弯道区域给出；官方只公布了 6 个半径。
CORNER_TABLE = [
    (1, 173.5, 250.0, 93.90),     # 螺线收缩弯起点（T1）
    (2, 300.0, 120.0, None),      # 螺线中段
    (3, 420.0, 100.0, 31.80),     # 螺线最紧处（T3）
    (4, 523.0, 214.0, None),      # 收缩弯后的左向回弯
    (5, 1007.5, 36.0, None),      # 出弯小折角
    (6, 1247.0, 68.0, 18.70),     # 低速右弯
    (7, 1594.5, 274.0, None),     # 高速左弯（T7-T8 组合）
    (8, 1947.0, 185.5, None),
    (9, 2204.0, 65.0, None),
    (10, 2323.5, 50.0, None),
    (11, 2806.5, 59.5, 8.80),     # 全场最紧的左弯（展宽螺线起点）
    (12, 2867.0, 271.0, None),    # 展宽段
    (13, 3145.0, 106.5, 120.55),  # 展宽段终点，接大直道
    (14, 4461.5, 50.5, 10.07),    # 大直道尽头的发夹弯
    (15, 4562.5, 23.0, None),
    (16, 4844.5, 29.5, None),
]

# 高程锚点：官方只给 4.50 / 11.24（T2）与坡度上限。"T1–T3 从坡顶冲下坡"按官方描述摆放。
ELEV_KEYS = [
    (0.0, 8.60), (350.0, 11.24), (560.0, 10.00), (800.0, 6.80), (1100.0, 5.60),
    (1500.0, 5.20), (2000.0, 4.80), (2600.0, 4.50), (3200.0, 4.70), (3600.0, 4.90),
    (4700.0, 5.00), (5000.0, 5.40), (5250.0, 6.20), (5451.24, 8.60),
]

# 建筑摆放（proto, d, lateral, yaw_extra_deg, scale, y_offset）。
#
# `d` 是主环弧长（负数 = 起终点线之前），`lateral` 是相对中线的侧向米数。
# `yaw` **不再手写**：由生成器按该处赛道切线推出来（见下方放置循环），因为 2026-12 这批
# 外包原型换了交付约定（局部 +X 长轴、正面 −Z），手写角度必然漂。第 4 列只留相对切线的
# 额外补偿，多数是 0。
# `y` 是**地形之上的偏移**（引擎：position.y + TerrainHeightAt），不是绝对标高——填绝对
# 标高会让整栋楼浮起 5–11 m（docs/buildings-shanghai.md 抓到）。
#
# **起点线专属件**：它们画的就是那条线，所以 d 不写死，一律贴在计时线上
# （`lap_line`）。线一改它们必须跟着走 —— 否则线在 5139 m、灯架还杵在 312 m 外。
LINE_BOUND_PROPS = ("start_gantry",)

# 本地图的**主直道跨 d=0**（走廊参数原点就落在主直道上），所以摆在那条直道上的
# 楼用负数 d（等价于 +lap）。第一版把 Expo 看台摆到维修区旁就是这个坑。
# 起终点线不在这里：它在 lap_line（≈5139 m），落在维修道区间（4900 → 149，跨 d=0）
# 里面 —— 也就是说"u=0 是 S/F"这个旧假设既错、又被这批负数 d 掩盖了 312 m。
#
# d 沿主赛道弧长。主直道建筑以 OSM 屋顶及车库轮廓为锚；后直道看台独立定侧。
PROPS = [
    # ---- 维修区簇（−lat；沿主直道，d 用负号 = 起终点线之前）----
    # 维修楼：对应 OSM `building=garages`（d 5297、|lat| 44.2、321×32 m）。
    ("pit_building", GARAGE_STATION_FROM_ZERO, -44.7, 0.0, 1.0, 0.0),
    # 主看台朝向维修区，按图中维修道所在侧确定手性。
    ("main_grandstand", -157.0, 52.0, 0.0, 1.0, 0.0),
    # 围场 / 媒体中心：维修楼背后一条带（前缘 117 m）。
    ("paddock_complex", -353.0, -112.0, 0.0, 1.0, 0.0),
    # 主直道两端的媒体桥，横跨赛道。布置为示意。
    ("skybridge", -395.0, 0.0, 0.0, 1.0, 0.0),
    ("skybridge", 84.0, 0.0, 0.0, 1.0, 0.0),
    # 赛事控制塔 / 玻璃塔 / 通讯塔：主看台南端（真实 SIC 的控制塔就在看台端头）。
    ("race_control", -425.0, -62.0, 0.0, 1.0, 0.0),
    ("glasstower", -455.0, -100.0, 0.0, 1.0, 0.0),
    ("comms_tower", -265.0, -130.0, 0.0, 1.0, 0.0),
    # 第二座玻璃塔：主看台北端之外（d ≥ 38 m 才出得来看台的 d 区间）。
    ("glasstower", -515.0, -115.0, 0.0, 1.0, 0.0),
    # ---- 主直道外侧看台（真实 B1 在出维修道之后，d≈176）----
    ("grandstand_group_a", 175.3, 43.7, 0.0, 1.0, 0.0),
    # ---- 后直道（+lat 是外侧，最长直线的看台都在这一侧）----
    # H 看台：OSM `H看台` d 4324、|lat| 27.7；本原型 39 m 进深 → 前缘 12 m。
    ("umbrella_stand_a", 4324.0, 31.5, 0.0, 1.0, 0.0),
    # K 看台：OSM `K看台` d 4624、|lat| 43.0。
    ("umbrella_stand_b", 4624.0, 40.0, 0.0, 1.0, 0.0),
    # 后直道一串看台组（d 互不重叠：3236-3365 / 3390-3651 / 3781-4019）
    ("grandstand_group_d", 3300.0, 58.0, 0.0, 1.0, 0.0),
    ("grandstand_group_c", 3520.0, 60.0, 0.0, 1.0, 0.0),
    ("grandstand_group_b", 3900.0, 70.0, 0.0, 1.0, 0.0),
    # 大看台综合体：西段最长的直道旁（d 2469-2731，R > 2e6 m），离赛道 55 m。
    ("expo_stand", 4180.0, 175.0, 0.0, 1.0, 0.0),
    # ---- 内场装饰 ----
    # 卡丁车中心：两条直道之间的内场。离**它自己那道弯** 69 m，但内场另一条赛道
    # 最近只到 15.9 m（`.verify/place2.py` 量的是到任一走廊中线的最小距离）。
    ("kart_center", 2400.0, -80.0, 0.0, 1.0, 0.0),
    # ---- 自建小件（未随外包包交付，仍由 make_sic_buildings.py 生成）----
    ("start_gantry", 0.0, 0.0, 0.0, 1.0, 0.0),   # d 被 LINE_BOUND_PROPS 覆盖
    ("billboard", 330.0, 46.0, 0.0, 1.0, 0.0),
    ("billboard", 1000.0, -22.0, 0.0, 1.0, 0.0),
    ("tyre_wall", 2050.0, 42.0, 0.0, 1.0, 0.0),
]


# =======================================================================
# 几何
# =======================================================================
def load_geojson():
    d = json.load(open(SRC_GEOJSON, encoding="utf-8"))
    return [(c[1], c[0]) for c in d["features"][0]["geometry"]["coordinates"]]


def local_projection(latlon):
    lat0 = sum(p[0] for p in latlon) / len(latlon)
    lon0 = sum(p[1] for p in latlon) / len(latlon)
    k = R_EARTH * math.cos(math.radians(lat0))

    def convert(lat, lon):
        return math.radians(lon - lon0) * k, -math.radians(lat - lat0) * R_EARTH

    return convert


def project(latlon):
    """经纬度 → 引擎世界坐标 = (**东**, **−北**)。

    为什么 z 取 −north：引擎 up = +y，而右手代数里 x×y=z。真实世界是
    东×北 = 上；把 east→x、north→z 代进去就得到 x×z = −y，也就是**一次反射** ——
    整张地图成了真实赛道的镜像。上赛因此被跑成逆时针、T1 变左手弯（2026-12
    玩家报的"赛道做反了"就是这个）。取 z = −north 后 east×north ↦ x×(−z) = +y，
    嵌入保定向，赛道就是真实的那个手性。

    门禁 `world: the first corner after the line is right-handed (T1)` 守这一条：
    真上赛是顺时针，起终点直道尽头是右手"蜗牛"弯（外部事实，不是从数据里量的）。
    反射一个世界轴会把所有左右翻过来 ⇒ 那条门必红；整圈旋转 180° 不改变左右 ⇒
    门正确地不受影响。
    """
    convert = local_projection(latlon)
    return [convert(lat, lon) for lat, lon in latlon]


def centripetal_cr_closed(pts, step):
    n = len(pts)
    alpha = 0.5
    out = []
    for i in range(n):
        p0, p1, p2, p3 = pts[(i - 1) % n], pts[i], pts[(i + 1) % n], pts[(i + 2) % n]
        t0 = 0.0
        t1 = t0 + max(1e-6, math.dist(p0, p1)) ** alpha
        t2 = t1 + max(1e-6, math.dist(p1, p2)) ** alpha
        t3 = t2 + max(1e-6, math.dist(p2, p3)) ** alpha
        m = max(1, int(round(math.dist(p1, p2) / step)))
        for j in range(m):
            t = t1 + (t2 - t1) * (j / m)

            def lerp(a, b, ta, tb):
                w = (t - ta) / (tb - ta)
                return (a[0] + (b[0] - a[0]) * w, a[1] + (b[1] - a[1]) * w)

            out.append(lerp(lerp(lerp(p0, p1, t0, t1), lerp(p1, p2, t1, t2), t0, t2),
                            lerp(lerp(p1, p2, t1, t2), lerp(p2, p3, t2, t3), t1, t3), t1, t2))
    return out


def arc_lengths(pts):
    n = len(pts)
    seg = [math.dist(pts[i], pts[(i + 1) % n]) for i in range(n)]
    s = [0.0]
    for v in seg[:-1]:
        s.append(s[-1] + v)
    return s, seg, sum(seg)


def curvature_closed(pts, step, half_m):
    n = len(pts)
    half = max(1, int(round(half_m / step)))
    k = []
    for i in range(n):
        a, b = pts[(i - half) % n], pts[(i + half) % n]
        h1 = math.atan2(b[1] - pts[i][1], b[0] - pts[i][0])
        h0 = math.atan2(pts[i][1] - a[1], pts[i][0] - a[0])
        d = h1 - h0
        while d > math.pi:
            d -= 2 * math.pi
        while d < -math.pi:
            d += 2 * math.pi
        k.append(d / (2 * half * step))
    return k


def rotate_to_origin(pts, d_sf, step):
    i0 = int(round(d_sf / step)) % len(pts)
    pts = pts[i0:] + pts[:i0]
    # 把切线方向转到 +Z：R(phi) * (fx, fz) = (0, 1) => phi = atan2(fx, fz)
    phi = math.atan2(pts[1][0] - pts[0][0], pts[1][1] - pts[0][1])
    ca, sa = math.cos(phi), math.sin(phi)
    ox, oz = pts[0]
    return [((x - ox) * ca - (z - oz) * sa, (x - ox) * sa + (z - oz) * ca) for x, z in pts], i0


def smooth_closed(pts, passes, half, lam):
    """低通平滑：OSM 折线的每个顶点都是一个小折角（1–5°），引擎的自适应采样
    会把它当曲率尖峰，结果单个格要切 128 片、`tessellate:` 三条门禁全红。
    这里用 ±half 点的邻域平均做几遍（支撑 ~6 m），形状改动在厘米级。
    """
    n = len(pts)
    cur = list(pts)
    for _ in range(passes):
        nxt = []
        for i in range(n):
            ax = az = 0.0
            for j in range(-half, half + 1):
                a = cur[(i + j) % n]
                ax += a[0]
                az += a[1]
            k = 2 * half + 1
            ax /= k
            az /= k
            nxt.append((cur[i][0] + (ax - cur[i][0]) * lam, cur[i][1] + (az - cur[i][1]) * lam))
        cur = nxt
    return cur


def build_geometry():
    latlon = load_geojson()
    convert = local_projection(latlon)
    xy = [convert(lat, lon) for lat, lon in latlon]
    dense = centripetal_cr_closed(xy, DENSE_STEP)
    dense = smooth_closed(dense, SMOOTH_PASSES, SMOOTH_HALF, SMOOTH_LAMBDA)
    _, _, raw_total = arc_lengths(dense)
    scale = LAP_TARGET / raw_total
    dense = [(x * scale, z * scale) for x, z in dense]
    shift = 312.0 * scale
    origin_index = round(shift / DENSE_STEP) % len(dense)
    ox, oz = dense[origin_index]
    nx, nz = dense[(origin_index + 1) % len(dense)]
    phi = math.atan2(nx - ox, nz - oz)
    ca, sa = math.cos(phi), math.sin(phi)

    def world_from_lonlat(lon, lat):
        x, z = convert(lat, lon)
        x, z = x * scale - ox, z * scale - oz
        return x * ca - z * sa, x * sa + z * ca

    dense, i0 = rotate_to_origin(dense, shift, DENSE_STEP)
    # 计时线（S/F）**就是 OSM 折线的起点** —— 旋转前 index 0 那个点，也是上面
    # `312.0` 把世界挪开之前的原点。旋转后它落在 index n−i0 上，所以它的弧长
    # 直接从那根弧长表读出来，**不写常数**：rotate_to_origin 把切点四舍五入到
    # 采样点上，真实切点并不是整 312.0 m（差几十厘米，正是 docs/lap-sim-trace.md
    # §2.1 里 312.0 与 312.1 那 0.1 m 的来源）。
    s, _, _ = arc_lengths(dense)
    lap_line = 0.0 if i0 == 0 else s[len(dense) - i0]
    return dense, lap_line, world_from_lonlat


_GEOM = {}


def geom():
    if not _GEOM:
        dense, lap_line, world_from_lonlat = build_geometry()
        s, seg, total = arc_lengths(dense)
        _GEOM.update(dense=dense, s=s, total=total, lap_line=lap_line,
                     world_from_lonlat=world_from_lonlat, k=curvature_closed(dense, DENSE_STEP, 4.0))
    return _GEOM


def index_at(s, d):
    d = d % s[-1]
    lo, hi = 0, len(s)
    while lo + 1 < hi:
        mid = (lo + hi) // 2
        if s[mid] <= d:
            lo = mid
        else:
            hi = mid
    return lo


def frame_at(dense, d):
    """position, forward, right(=+lateral) at true arc length d.

    不能用 `index * DENSE_STEP`：centripetal CR 每段按 round(seg/step) 采样，
    实际点距与 0.5 m 有累积偏差（250 段累计可达几十米），把索引当弧长会把
    维修道中心线整体挪出赛道（实测偏了 158 m）。
    """
    g = geom()
    s, total = g["s"], g["total"]
    dense = g["dense"]
    d = d % total
    i = index_at(s, d)
    a, b = dense[i], dense[(i + 1) % len(dense)]
    seg = math.dist(a, b) or 1.0
    t = clamp((d - s[i]) / seg, 0.0, 1.0)
    pos = (a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t)
    fx, fz = b[0] - a[0], b[1] - a[1]
    L = math.hypot(fx, fz) or 1.0
    fx, fz = fx / L, fz / L
    return pos, (fx, fz), (fz, -fx)


# =======================================================================
# 高程
# =======================================================================
def elevation(d, lap):
    d = d % lap
    keys = ELEV_KEYS
    for (d0, h0), (d1, h1) in zip(keys, keys[1:]):
        if d0 <= d <= d1:
            t = (d - d0) / (d1 - d0)
            return h0 + (h1 - h0) * (t * t * (3 - 2 * t))
    return keys[-1][1]


def grade_report(lap):
    up = (0.0, 0.0)
    down = (0.0, 0.0)
    step = 1.0
    d = 0.0
    while d < lap:
        g = (elevation(d + step, lap) - elevation(d, lap)) / step
        if g > up[0]:
            up = (g, d)
        if g < down[0]:
            down = (g, d)
        d += step
    return up, down


# =======================================================================
# 参数场
# =======================================================================
def clamp(v, lo, hi):
    return max(lo, min(hi, v))


def smoothstep(t):
    t = clamp(t, 0.0, 1.0)
    return t * t * (3 - 2 * t)


def load_site_features():
    convert = geom()["world_from_lonlat"]
    with open(SITE_GEOJSON, encoding="utf-8") as source:
        features = json.load(source)["features"]
    for feature in features:
        geometry = feature["geometry"]
        coordinates = geometry["coordinates"]
        if geometry["type"] == "Polygon":
            coordinates = coordinates[0]
        yield feature["properties"], [convert(*point) for point in coordinates]


def build_pit(features, lap, params):
    """The OSM branch enters before T16, then comes back alongside the main straight."""
    import numpy as np
    from scipy.interpolate import CubicSpline

    ways = {tags["osm_way"]: points for tags, points in features if tags["kind"] == "pit"}
    points = ways[107371147] + ways[107371138][1:]
    # Use the shared racing surface for the ends of the merge. Retain the OSM
    # sweep, with a shift along the straight to open space for the pit-wall stands.
    points = [(x - 3.0 * smoothstep((z + 360.0) / 44.0) *
               smoothstep((82.0 - z) / 33.0), z) for x, z in points if z < 104.0]
    distance = np.r_[0.0, np.cumsum([math.dist(a, b) for a, b in zip(points, points[1:])])]
    spline = CubicSpline(distance, points, bc_type="natural")
    # Start on the shared main asphalt while the entire first cross-section
    # still fits within it. End at the OSM anchor by the merge.
    trim_entry = 10.0
    trim_exit = distance[-2]  # last OSM anchor before the return to the racing line
    sample = np.linspace(trim_entry, trim_exit, math.ceil((trim_exit - trim_entry) / PIT_KNOT_STEP) + 1)
    knots = spline(sample)
    tangents = spline(sample, 1)
    tangents /= np.linalg.norm(tangents, axis=1)[:, None]
    station = np.r_[0.0, np.cumsum(np.linalg.norm(np.diff(knots, axis=0), axis=1))]
    g = geom()
    # Project heights only onto the local T16 / main straight leg, since the
    # distant entry loop passes closer to the back straight for a few metres.
    stations = np.asarray(g["s"])
    local = (stations >= PIT_ENTRY - 35) | (stations <= PIT_EXIT + 30)
    local_stations = stations[local]
    main = np.asarray(g["dense"])[local]
    def main_edge_plane(p):
        nearest = local_stations[np.argmin(np.sum((main - p) ** 2, axis=1))]
        center, tangent, _ = frame_at(None, nearest)
        nearest = (nearest + np.dot(p - center, tangent)) % lap
        center, _, right = frame_at(None, nearest)
        lateral = float(np.dot(p - center, right))
        half = params(nearest, True)[f"half_width_{PIT_SIDE_KEY}"]
        return nearest, elevation(nearest, lap) + CAMBER * lateral / half

    result = []
    for d, (x, z), (fx, fz) in zip(station, knots, tangents):
        point = np.array((x, z))
        right = np.array((fz, -fx))
        nearest, mouth_y = main_edge_plane(point)
        _, left_y = main_edge_plane(point - right)
        _, right_y = main_edge_plane(point + right)
        half = PIT_JOIN_HALF + (PIT_PAVED_HALF - PIT_JOIN_HALF) * min(1.0, d / 65, (station[-1] - d) / 65)
        apron = 11.4 * smoothstep((z + 365.0) / 42.0) * smoothstep((45.0 - z) / 42.0)
        island = 4.3 * smoothstep((z + 361.0) / 43.0) * smoothstep((46.0 - z) / 40.0)
        blend = 1.0 - smoothstep((min(d, station[-1] - d) - 13.0) / 24.0)
        y = (elevation(nearest, lap) + PIT_EDGE_DH - PIT_DROP) * (1.0 - blend) + mouth_y * blend
        bank = -math.degrees(math.atan((right_y - left_y) * .5)) * blend
        result.append((float(d), float(x), float(z), y, half, apron, island, bank))
    return result


def corner_windows():
    return [(c[1], c[1] + c[2], c[3]) for c in CORNER_TABLE]


def heading_at(d):
    g = geom()
    _, fwd, _ = frame_at(g["dense"], d)
    return math.atan2(fwd[1], fwd[0])


def turn_deg(d0, d1):
    t = heading_at(d1) - heading_at(d0)
    while t > math.pi:
        t -= 2 * math.pi
    while t < -math.pi:
        t += 2 * math.pi
    return math.degrees(t)


def min_radius_at(d):
    """d 附近**最不利**的局部半径：六个跨度各量一次总转角，取最小。

    单一半径窗口不够：±4 m 的平滑曲率在 T14 只量到 18.3 m，而 2 m 跨度上是 8.6 m
    ——平台的横向外延只要超过后者，内侧带就翻面。
    """
    g = geom()
    total = g["total"]
    best = 1e9
    for half in (1.0, 2.0, 3.0, 4.0, 6.0, 8.0):
        t = abs(turn_deg((d - half) % total, (d + half) % total))
        if t > 1e-6:
            best = min(best, 2.0 * half / math.radians(t))
    return best


_RADIUS = {}


def radius_table(lap):
    """每 1 m 一个 min_radius_at，建一次复用（sin/cos 级别的开销在这里）。"""
    if "r" not in _RADIUS:
        n = int(lap) + 1
        _RADIUS["r"] = [min_radius_at(float(i)) for i in range(n)]
    return _RADIUS["r"]


def design_radius(d, lap, window=14.0):
    """±window 米内的**最小**半径（滑窗），下游用它算内侧平台预算。

    为什么不直接用 min_radius_at(d)：它在发夹弯顶点附近一变就是 20 m → 13.8 m，
    内侧平台预算跟着变，缓冲带外沿沿弧长来回扫，那条带就有了几十个百分点的
    **纵向**坡度。相邻两格的平面法线因此相对折 7.8°。
    取滑窗最小值以后预算在整段弯里恒定，外沿是直的。
    """
    r = radius_table(lap)
    n = len(r)
    i0 = int(math.floor(d)) - int(window)
    cnt = 2 * int(window) + 1
    best = 1e9
    for k in range(cnt):
        v = r[(i0 + k) % n]
        if v < best:
            best = v
    return best


def radius_local(d, lap, half=0.1):
    """与门禁 `profile: platform never folds` **同构**的局部半径。

    门禁量的是**引擎 Hermite 样条**（Track::Resample 第 1 步，折点间 24 细分）
    上样品 right 向量的 central difference：shear = (right₊−right₋)/ds · forward，
    R = 1/|shear|。在 dense 折线上直接量对不上 —— Hermite 在折点之间可以比弦
    更紧（T14 门禁 4.0–6.4，dense 线性插值有时量到 40）。所以先复现同一条
    Hermite，再在上面量。

    half 是 central difference 的半跨（默认 0.1 → ds=0.2，与门禁 spacing=0.1
    一致）。
    """
    curve = hermite_curve()
    pts, cum, total = curve["pts"], curve["cum"], curve["total"]
    scale = total / lap
    s = (d % lap) * scale

    def idx_at(arc):
        a, b = 0, len(cum) - 1
        while a + 1 < b:
            mid = (a + b) // 2
            if cum[mid] <= arc:
                a = mid
            else:
                b = mid
        return a

    def pos_at(arc):
        i = idx_at(arc)
        j = min(i + 1, len(pts) - 1)
        seg = (cum[j] - cum[i]) or 1.0
        t = clamp((arc - cum[i]) / seg, 0.0, 1.0)
        return (pts[i][0] + (pts[j][0] - pts[i][0]) * t,
                pts[i][1] + (pts[j][1] - pts[i][1]) * t)

    def fwd_at(arc):
        p0, p1 = pos_at(arc - half * scale), pos_at(arc + half * scale)
        fx, fz = p1[0] - p0[0], p1[1] - p0[1]
        L = math.hypot(fx, fz) or 1.0
        return (fx / L, fz / L)

    def right_of(f):
        rx, rz = f[1], -f[0]   # Cross(up, forward) 水平分量
        L = math.hypot(rx, rz) or 1.0
        return (rx / L, rz / L)

    f_prev, f_i, f_next = fwd_at(s - half * scale), fwd_at(s), fwd_at(s + half * scale)
    r_prev, r_next = right_of(f_prev), right_of(f_next)
    ds = 2.0 * half * scale
    dRx = (r_next[0] - r_prev[0]) / ds
    dRz = (r_next[1] - r_prev[1]) / ds
    shear = dRx * f_i[0] + dRz * f_i[1]
    if abs(shear) < 1e-9:
        return 1e9
    return 1.0 / abs(shear)


_HERMITE = {}


def _circ_radius(d, lap, half=0.25):
    """三点外接圆半径（dense 折线，0.5 m 跨度）。与 radius_local 的 Hermite
    shear 互补：两者各在对方失灵的点上更接近门禁（见 r_fold 注释）。"""
    g = geom()
    dense = g["dense"]
    pts = [frame_at(dense, (d + off) % lap)[0] for off in (-half, 0.0, half)]
    (x1, y1), (x2, y2), (x3, y3) = pts
    a = math.hypot(x2 - x1, y2 - y1)
    b = math.hypot(x3 - x2, y3 - y2)
    c = math.hypot(x1 - x3, y1 - y3)
    area2 = abs((x2 - x1) * (y3 - y1) - (x3 - x1) * (y2 - y1))
    if area2 < 1e-9:
        return 1e9
    return a * b * c / (2.0 * area2)


def hermite_curve():
    """引擎 Track::Resample 第 1 步的 Python 复现：折点 → HermiteCR ×24 → 弧长表。

    折点 = 写进 centerline.csv 的 dense 点（0.5 m）。缓存整条，radius_local 只查表。
    """
    if _HERMITE:
        return _HERMITE

    def hermite(p0, p1, p2, p3, u):
        def sub(a, b):
            return (a[0] - b[0], a[1] - b[1])

        def add(*vs):
            return tuple(sum(v[i] for v in vs) for i in range(2))

        def mul(v, s):
            return (v[0] * s, v[1] * s)

        def length(v):
            return math.hypot(v[0], v[1])

        def norm(v):
            L = length(v)
            return (v[0] / L, v[1] / L) if L > 1e-12 else (0.0, 0.0)

        chord = max(length(sub(p2, p1)), 1e-4)
        d0, d1 = sub(p2, p0), sub(p3, p1)
        m1 = mul(norm(d0), chord) if length(d0) ** 2 > 1e-8 else (0.0, 0.0)
        m2 = mul(norm(d1), chord) if length(d1) ** 2 > 1e-8 else (0.0, 0.0)
        u2, u3 = u * u, u * u * u
        return add(mul(p1, 2 * u3 - 3 * u2 + 1), mul(m1, u3 - 2 * u2 + u),
                   mul(p2, -2 * u3 + 3 * u2), mul(m2, u3 - u2))

    g = geom()
    knots = g["dense"]
    n = len(knots)
    pts = []
    for s in range(n):
        p0, p1 = knots[(s - 1) % n], knots[s]
        p2, p3 = knots[(s + 1) % n], knots[(s + 2) % n]
        for k in range(24):
            pts.append(hermite(p0, p1, p2, p3, k / 24.0))
    cum = [0.0]
    for i in range(1, len(pts)):
        cum.append(cum[-1] + math.hypot(pts[i][0] - pts[i - 1][0],
                                        pts[i][1] - pts[i - 1][1]))
    _HERMITE.update(pts=pts, cum=cum, total=cum[-1])
    return _HERMITE


def radius_budget(d, lap, smooth=24.0, fine=2.0):
    """设计半径预算：外接圆半径先短窗（±fine m）去单点毛刺，再 ±24 m 三角平滑，
    最后与短窗结果取小。

    为什么不直接用 design_radius：① 它是**滑窗最小值**，窗口切换处跳档，宽度
    直接取 min(需求, 预算) 时台阶会原样变成宽度台阶，门禁 half width / kerb
    continuous 就在那儿等着；② 它内部走 turn_deg + 分段常量切线，T14 量到
    7.22 m，而三点外接圆是 8.21（与源折线 1 m 跨度最小 8.21 一致）—— 偏紧 13%
    会把 7.25 m 的路面自身半宽都逼进收窄分支（WARNING）。
    为什么还要 ±2 m 短窗：外接圆在相邻样品上会掉单点毛刺（8.3 邻点中间插一个
    8.03）， raw min 会把毛刺当成真曲率；引擎门禁读的是 Hermite 重采样后的
    0.1 m 样品，看不到这种毛刺。短窗仍远小于弯道尺度（T14 弯长约 40 m）。
    """
    def _avg(center, half_w):
        k = int(round(half_w))
        if k <= 0:
            return radius_local(center, lap)
        acc = 0.0
        wsum = 0.0
        for i in range(-k, k + 1):
            w = 1.0 - abs(i) / (k + 1.0)
            acc += w * radius_local((center + i) % lap, lap)
            wsum += w
        return acc / wsum if wsum > 0.0 else radius_local(center, lap)

    fine_r = _avg(d, fine)
    k = int(round(smooth))
    acc = 0.0
    wsum = 0.0
    for i in range(-k, k + 1):
        w = 1.0 - abs(i) / (k + 1.0)
        acc += w * radius_local((d + i) % lap, lap)
        wsum += w
    smoothed = acc / wsum if wsum > 0.0 else radius_local(d, lap)
    return min(smoothed, fine_r)


def converge(base, items):
    """多条弯窗对同一侧提出的宽度要求 → 一个连续值。

    `value = base·(1−W) + (Σ wᵢ·vᵢ / Σ wᵢ)·W`，W = max wᵢ。

    为什么不能继续用 `max(base, base + (v−base)·w)`：base 是直道基准，`max`
    只会**加宽**，弯内侧"缩到 1 m"永远被 base 吞掉（实测直道基准 15 m 时，内侧
    无论窗口权重多少都留在 15 m），于是内侧平台宽得离谱、翻面。加权平均对窗口
    顺序不敏感、在 w→0 时退化成 base，两端都连续。
    """
    if not items:
        return base
    tot = sum(w for w, _ in items)
    if tot <= 1e-9:
        return base
    avg = sum(w * v for w, v in items) / tot
    wmax = max(w for w, _ in items)
    return base * (1.0 - wmax) + avg * wmax


def build_params_fn(lap):
    wins = [(d0, (d1 - d0) % lap or lap, r) for (d0, d1, r) in corner_windows()]
    ramp = WINDOW_RAMP        # 缓冲带宽度过渡
    kerb_ramp = KERB_RAMP     # 路缘宽度过渡（1.2 m / 28 m = 0.043 m/m，门禁 0.20）

    def weight(d, d0, d1, ramp):
        """窗内恒 1；窗外**两侧**各 ramp 米 smoothstep 到 0（沿弧长，环形）。

        两条都要：① 窗内的斜坡会在窗口末端与外部斜坡叠出 1.0 的跳变（实测 kerb
        做出 0.81 m/m 的台阶）；② 只写在 d1 之后那一段，窗口**起点前**就没有
        过渡——权重在 d0 处从 0 直接跳到 1（同样 0.82 m/m）。
        """
        span = (d1 - d0) % lap
        rel = (d - d0) % lap
        if rel <= span:
            return 1.0
        past = rel - span
        if past < ramp:
            return smoothstep(1.0 - past / ramp)
        before = lap - rel
        if before < ramp:
            return smoothstep(1.0 - before / ramp)
        return 0.0

    # 每个弯窗的**常量**预算：路缘可用宽度、内侧缓冲可用宽度、外侧缓冲宽度。
    # 关键点是"常量"：这些量如果按 d 逐点算（用 design_radius(d)），发夹弯顶点
    # 附近一变就是几米，缓冲带外沿沿弧长来回扫 —— 实测半宽连续门禁 0.45 m/m、
    # 路缘 0.62 m/m（上限 0.30 / 0.20）。按窗口算常量、再用窗口自己的 smoothstep
    # 权重收敛，剖面就只剩作者写下的那几个过渡段。
    win_geom = []
    for (d0, spanw, radius) in wins:
        mid = (d0 + spanw * 0.5) % lap
        R = design_radius(mid, lap)
        side_turn = turn_deg((mid - 8.0) % lap, (mid + 8.0) % lap)
        ins = "l" if side_turn > 0 else "r"
        out = "r" if ins == "l" else "l"
        hw_in = HALF_W_NORMAL
        kerb_val = clamp(R - hw_in - LINE_W - KERB_CLEARANCE, 0.0, KERB_W)
        room_in = max(0.0, R - hw_in - LINE_W - kerb_val - INNER_RADIUS_CLEARANCE)
        scale_in = clamp(room_in / (RUNOFF_IN_APEX + RUNOFF_OUT_APEX), 0.0, 1.0)
        # 弯外侧的缓冲按**实际**局部半径给：半径越小，车越慢，需要的缓冲越少。
        r_eff = min(radius if radius else 80.0, max(R, 12.0))
        wide_out = clamp(8.0 + r_eff * 0.18, RUNOFF_IN_MID, RUNOFF_IN_MID + 6.0)
        # "太紧"的弯：内侧连 1.2 m 的路缘都放不下（实测只有 T14，R=8.1）。
        # 这种弯要在整个窗口内把内侧缓冲**和**路缘都压成 0，且必须压到**恰好** 0：
        # 多个弯窗的权重在窗口边界上互相渗透，加权平均会留下 5 cm 量级的宽度，
        # 那条带就变成长宽比 1:100 的针 —— 法线被纵向坡度支配，相邻两格折出
        # 173°（实测）。所以另起一个"抑制窗"，用路缘自己的 28 m 过渡乘上去。
        tight = kerb_val < KERB_W - 1e-6
        # 翻面硬约束的**窗内常量** room（与上面 kerb_val 同一哲学：常量 + 权重，
        # 不按 d 逐点算，否则 R 的台阶原样写进宽度，半宽连续门禁 0.30 直接红）。
        # r_fold = min(Hermite shear, 三点外接圆)：两把尺子各抓一种假尖峰 ——
        # shear 在 d=2870 量到 37 而门禁 20.4，外接圆同点 21.7；T14 则相反
        # （shear 8.2 / 外接圆可到 5.6）。取小才两边都盖住。
        # 窗内采样：按 2 m 一步（长窗最多 ~140 点）。原来 span/8 对 271 m 的
        # T12 窗是 34 m 一步，正好漏掉 d=2870 的 21.7 m 尖点，fold_room 取到
        # 28.8 —— 比门禁的 L=21.43 还松，收不动。
        n_samp = max(9, int(spanw / 2.0) + 1)
        r_fold = 1e9
        for i in range(n_samp):
            dd_s = (d0 + spanw * i / (n_samp - 1)) % lap
            r_fold = min(r_fold,
                         radius_budget(dd_s, lap), _circ_radius(dd_s, lap))
        fold_room = max(0.0, r_fold * FOLD_R_DERATE - KERB_CLEARANCE)
        win_geom.append((d0, spanw, ins, out, kerb_val,
                         RUNOFF_IN_APEX * scale_in, RUNOFF_OUT_APEX * scale_in,
                         wide_out, wide_out + (RUNOFF_OUT_MID - RUNOFF_IN_MID),
                         tight, ins, fold_room))
    # T14/T15 加宽段：**外侧固定**（在窗口中心定一次）。按逐点曲率符号切换会让
    # 加宽在窗口中间从一侧跳到另一侧 —— 半宽 3 m 的跳变（连续门禁 0.30 m/m）。
    wide_side = "l" if turn_deg(4440.0 % lap, 4600.0 % lap) < 0 else "r"

    def params(d, in_pit=False):
        p = dict(BASE)
        dd = d % lap
        # 弯道：路缘 + 缓冲带。每一侧把**所有重叠窗口**的要求收集起来再收敛，
        # 于是"最宽的那个窗口说了算"与"不超过曲率半径"能同时成立。
        acc_in = {"l": [], "r": []}
        acc_out = {"l": [], "r": []}
        acc_kerb = []
        tight_mask = {"l": 0.0, "r": 0.0}
        # 翻面 room：每个弯窗一个常量，用 FOLD_RAMP（140 m）权重混进来。
        fold_rooms = []   # (weight, room, inner_side)
        for (d0, spanw, ins, out, kerb_val, rin, rout, wout_in, wout_out,
             tight, fold_side, fold_room) in win_geom:
            w = weight(dd, d0, d0 + spanw, ramp)
            w_fold = weight(dd, d0, d0 + spanw, FOLD_RAMP)
            # 缓冲带/路缘仍按 WINDOW_RAMP；翻面约束按更长的 FOLD_RAMP。
            # 不能用 w<=0 当总闸 —— 窗坡结束后 FOLD 还有残余权重，
            # 在那里把 fold_rooms 掐断会把已收的半宽整段放回。
            if w > 0:
                acc_kerb.append((weight(dd, d0, d0 + spanw, kerb_ramp), kerb_val))
                acc_in[ins].append((w, rin))
                acc_out[ins].append((w, rout))
                acc_in[out].append((w, wout_in))
                acc_out[out].append((w, wout_out))
                if tight:
                    tight_mask[ins] = max(tight_mask[ins],
                                          weight(dd, d0, d0 + spanw, kerb_ramp))
            if w_fold > 0:
                fold_rooms.append((w_fold, fold_room, fold_side))
        for side in ("l", "r"):
            p[f"runoff_in_{side}"] = converge(BASE[f"runoff_in_{side}"], acc_in[side])
            p[f"runoff_out_{side}"] = converge(BASE[f"runoff_out_{side}"], acc_out[side])
        for side in ("l", "r"):
            if tight_mask[side] > 0.0:
                keep = 1.0 - tight_mask[side]
                p[f"runoff_in_{side}"] *= keep
                p[f"runoff_out_{side}"] *= keep
        p["kerb_w"] = converge(0.0, acc_kerb) * (1.0 - max(tight_mask["l"], tight_mask["r"]))
        p["kerb_h"] = KERB_H * (p["kerb_w"] / KERB_W) if KERB_W > 0 else 0.0
        # T14/T15 宽段（官方：弯道 T14/T15 加宽到 20 m）。只加宽外侧：T14 实测
        # 半径 8.2 m（官方 10.07，OSM 折线本身更紧），20 m 对称加宽会让内侧边线
        # 的偏移 10.25 m 超过半径、整条内侧带翻面。
        w = weight(dd, 4420.0, 4620.0, 70.0)
        if w > 0:
            hw = p[f"half_width_{wide_side}"]
            p[f"half_width_{wide_side}"] = hw + (HALF_W_WIDE - hw) * w
        # Keep both approach mouths free of kerbs and runoff. The main track
        # and pit apron remain separate between the two merge openings.
        if in_pit:
            entry = weight(dd, PIT_ENTRY - 12, PIT_ENTRY + 26, 55.0)
            exit = weight(dd, 43.0, PIT_EXIT + 15.0, 46.0)
            straight = weight(dd, PIT_MAIN_WALL_START, PIT_MAIN_WALL_END, 55.0)
            keep = 1.0 - max(entry, exit, straight)
            for key in (f"runoff_in_{PIT_SIDE_KEY}", f"runoff_out_{PIT_SIDE_KEY}",
                        "kerb_w", "kerb_h"):
                p[key] *= keep
        # 硬约束：**内侧**平台的最外边界必须留在曲率半径以内 —— 偏移量达到半径时
        # 那条带穿过曲率中心翻面，那是几何事实，不是实现 bug（门禁
        # profile: platform never folds over itself，判据 = 偏移映射的雅可比 > 0）。
        #
        # 每个弯窗一个**常量** fold_room（预计算），这里只按窗口权重混进来 ——
        # 与 kerb_val / runoff 同一模式。逐点算 room 会把 R 的台阶写进宽度
        # （实测半宽连续 3.3 m/m，门禁 0.30）。
        #
        # 两个余量的区别（别混用）：
        #   KERB_CLEARANCE = 0.9   —— **硬约束**：平台外沿离曲率中心至少 0.9 m。
        #   INNER_RADIUS_CLEARANCE = 1.2 —— 设计期望，弯窗里用，这里不用。
        if fold_rooms:
            # 在**所有还有权重**的窗里取 room 最小的（最苛刻），用那个窗自己的
            # 权重做混合。不能设 0.5 硬阈值：权重滑到 0.49→0 时收宽会在半帧内
            # 整段放回（实测 5.7→7.0 + kerb 0→0.99，连续门禁 2.8 m/m）。
            # room 与 side 必须来自同一个窗。
            cands = [(w, room, side) for w, room, side in fold_rooms if w > 1e-6]
            if cands:
                best_w, room_fold, side_fold = min(
                    cands, key=lambda t: (t[1], -t[0]))
                wmax = best_w
            else:
                wmax = 0.0
                room_fold = 1e9
                side_fold = "l"
            if wmax > 0.0:
                # 目标外沿 = mix(当前外沿, fold_room, wmax)：窗外完全不动，
                # 窗内收到 fold_room，过渡由 weight() 的 smoothstep 扛。
                ext = (p[f"half_width_{side_fold}"] + LINE_W + p["kerb_w"] +
                       p[f"runoff_in_{side_fold}"] + p[f"runoff_out_{side_fold}"])
                target = ext + (min(room_fold, ext) - ext) * wmax
                over = ext - target
                # 收的顺序：缓冲带 → **半宽**。**不收 kerb_w**：它是左右共享的
                # 单值，为一侧翻面收它会把另一侧的路缘也压掉，释放时两侧一起
                # 弹回 —— 实测 kerb 连续 0.313 m/m（smoothstep 还要 ×1.5）。
                # 路缘该收多少由弯窗自己的 tight/kerb_val 管（KERB_RAMP=28 m）。
                for key in (f"runoff_out_{side_fold}", f"runoff_in_{side_fold}"):
                    if over <= 1e-9:
                        break
                    take = min(p[key], over)
                    p[key] -= take
                    over -= take
                # 缓冲带不够就收半宽。这是几何必须：d=4465.9 左侧外沿 7.25 m 而
                # 门禁在该点半径只有 6.4 m（1 − 7.25/6.4 = −0.13，翻面），不收就是红。
                # 收窄沿 FOLD_RAMP=98 m 的 smoothstep 摊开，键间变化率
                # ≈ over/98×1.5，远低于半宽连续门禁 0.30 m/m（§9.1 实测 0.095）。
                #
                # 曾有一版"到此为止不收半宽"，理由是"半宽收到 0.55 m 渲染崩"。
                # 那次 0xC0000005 的真因是**物理堆 20 MB 耗尽**（密折点下墙段
                # ~41k 个 body+box ≈ 21 MB，Allocate 返回 NULL 后 placement-new
                # 打崩），与半宽无关；堆已扩到 128 MB（rpcMemory.h 有推导）。
                # fold_room 最紧的窗（≈2.96 m）对应的行驶面半宽 ≈2.7 m，不会碰到
                # 当年 0.55 m 那种退化剖面。
                if over > 1e-9:
                    key = f"half_width_{side_fold}"
                    take = min(p[key], over)
                    p[key] -= take
                    over -= take
                    if over > 1e-9 and wmax > 0.99:
                        print(f"[taper] 提示 d={dd:.1f}: fold_room={room_fold:.2f} m "
                              f"收完缓冲带+半宽还剩 {over:.3f} m（交门禁判定）")
        # 毫米级的带不是带（docs/shanghai-intl-status.md §8.9）：宽度从 0 连续长回来
        # 时会经过 1 mm 的针（实测 kerb 在 0.0011 m，全图 120 个样品落在 (0, 5 cm)）。
        # 那条针只有 1 mm 却仍占一个带的宽度预算：细分要为它切一片、门的射线跨在它两侧
        # 打到的是同一条边、弦高与折角都被它的横向量纲支配。**要么恰好 0，要么 ≥5 cm**：
        # 5 cm 以下直接归零（同时归零它自己的落差），5 cm 以上不动。
        for side in ("l", "r"):
            for key in (f"runoff_in_{side}", f"runoff_out_{side}"):
                if p[key] < MIN_BAND_WIDTH:
                    p[key] = 0.0
        if p["kerb_w"] < MIN_BAND_WIDTH:
            p["kerb_w"] = 0.0
        p["kerb_h"] = KERB_H * (p["kerb_w"] / KERB_W) if KERB_W > 0 else 0.0
        # 落差按各自带宽的横坡给（见 RUNOFF_SLOPE）。
        for side in ("l", "r"):
            p[f"runoff_drop_in_{side}"] = RUNOFF_SLOPE * p[f"runoff_in_{side}"]
            p[f"runoff_drop_out_{side}"] = RUNOFF_SLOPE * p[f"runoff_out_{side}"]
        return p

    return params


# =======================================================================
# 写盘
# =======================================================================
def fmt(v):
    t = f"{v:.4f}".rstrip("0").rstrip(".")
    return "0" if t in ("", "-0") else t


# 逐字段的落盘容差。`runoff_drop_*` 是**由带宽推出来的**（RUNOFF_SLOPE × 宽度），
# 容差必须比宽度小一个量级，否则会出现"宽度写了、落差没写"的错配：引擎拿上一帧
# 的落差配这一帧的宽度，带宽被压到 1 mm 时那道落差还在，那条带就成了一条竖直的
# 针（实测 T14 内侧：0.001 m 宽却有 0.001 m 落差，相邻两格法线折 9°、最高 148°）。
FIELD_TOL = {k: (1e-6 if k.startswith("runoff_drop") else KNOT_MERGE_TOL)
             for k in PROFILE_FIELDS}


def same_params(a, b):
    return all(abs(a[k] - b[k]) <= KNOT_MERGE_TOL for k in PROFILE_FIELDS)


def backup_existing():
    # `--out` 到预演目录时**不许**碰 BACKUP_DIR：那是仓库现行地图的基线，写进去会
    # 把别人的对照基线换成预演产物。
    if os.path.abspath(OUT_DIR) != os.path.abspath(DEFAULT_OUT_DIR):
        return
    if os.path.isdir(OUT_DIR) and not os.path.isdir(BACKUP_DIR):
        shutil.copytree(OUT_DIR, BACKUP_DIR)


def assert_world_orientation(lap, lap_line):
    """外部事实断言：真上赛是**顺时针**赛道，起终点直道尽头是右手 T1–T2（"蜗牛"弯）。

    这不是从数据里量出来的，而是这条真赛道的属性；用它来抓"整张地图被镜像"。
    2026-12 真发生过一次：`project()` 用 east→x、north→z，而引擎的右手代数里
    x×y=z，于是"东×北=上"被映射成"x×z=−y"——一次反射。结果赛道被跑成逆时针、
    T1 变左手弯。那种状态下**几何完全自洽**：drive-test 全绿，只有玩家一眼看出
    赛道是反的。所以这条断言必须在这里（数据出锅前），而不是等门禁发现。

    判据不依赖任何"heading 变大是左还是右"的约定，只用引擎自己的代数：
    车辆几何右 = forward × up（src/tests/game_tests.cpp:404、
    src/tests/track_tests.cpp:2204）。f0 → f1 指向右侧 ⟺ Dot(Cross(f0,f1), up) < 0；
    在 (x,z) 平面上 Cross(f0,f1).y = fz0·fx1 − fx0·fz1。
    """
    d = 0.0
    while d + 12.0 < lap:
        _, f0, _ = frame_at(None, (lap_line + d) % lap)
        _, f1, _ = frame_at(None, (lap_line + d + 12.0) % lap)
        cross_y = f0[1] * f1[0] - f0[0] * f1[1]   # Dot(Cross(f0,f1), up)
        turn = math.degrees(math.asin(clamp(cross_y, -1.0, 1.0)))
        if abs(turn) > 3.0:
            if cross_y >= 0.0:
                raise SystemExit(
                    f"[FAIL] 世界朝向：计时线后 d={lap_line + d:.0f} m 的第一个弯转向 "
                    f"{turn:+.2f}°（左手），而真上赛 T1 是右手弯 —— 整张地图被镜像了。"
                    "查 project() 的 east/north 映射（必须是 z = −north）。")
            print(f"[ok] 世界朝向：计时线后第一个弯 d={lap_line + d:.0f} m 转向 "
                  f"{turn:+.2f}°（右手，与真上赛一致）")
            return
        d += 2.0
    raise SystemExit("[FAIL] 世界朝向：计时线后 12 m 内找不到弯，无法验证朝向")


# Approximate outer traps and paved escape roads by arc distance (metres).
# Source and assumptions: docs/shanghai-surfaces.md. The inner strip stays paved.
OUTER_RUNOFF = [
    ("right", 145, 445, "gravel"), ("left", 525, 724, "asphalt_runoff"),
    ("right", 1200, 1345, "gravel"), ("left", 1590, 1870, "gravel"),
    ("right", 1948, 2145, "asphalt_runoff"), ("left", 2210, 2410, "asphalt_runoff"),
    ("left", 2770, 2880, "gravel"), ("right", 2910, 3240, "gravel"),
    ("right", 4400, 4540, "asphalt_runoff"), ("left", 4815, 4890, "asphalt_runoff"),
]


def write_barriers(f, side, start, end, lap):
    # Keep the wall's collision line continuous, including at material joins.
    packs = {"right": [(276, 390), (1250, 1310), (4460, 4518)],
             "left": [(1675, 1750), (2810, 2860), (4850, 4880)]}
    def span(a, b, material):
        f.write(f"main,{a:.9g},{b:.9g},{side},0,{WALL_HEIGHT},{WALL_THICK},{material}\n")
    for a, b in packs[side]:
        a, b = max(start, a / lap), min(end, b / lap)
        if a >= b:
            continue
        if start < a:
            span(start, a, "catch_fence")
        span(a, b, "tyre_fence")
        start = b
    if start < end:
        span(start, end, "catch_fence")


def write_map(check_only=False, no_pit=False):
    g = geom()
    dense, s_dense, total = g["dense"], g["s"], g["total"]
    lap = LAP_TARGET
    # 计时线：地图显式声明（centerline.csv 第 7 列 → 引擎 Corridor::lapLine），
    # 因为 u=0 不是 S/F。谁跟线绑定（棋盘格 / 发车灯架 / 引擎的发车格）就用它。
    lap_line = g["lap_line"]
    # 出锅前先验朝向：镜像的图不许落盘（外部事实：真上赛 T1 是右手弯）。
    assert_world_orientation(lap, lap_line)
    params = build_params_fn(lap)
    features = list(load_site_features())
    pit_knots = [] if no_pit else build_pit(features, lap, params)

    # ---- 折点：整圈都是 DENSE_STEP（0.5 m）
    #
    # 引擎对折点做弦长限定 Hermite（Track::Resample）。折点间距从 10 m 跳到 1 m
    # （直道 → 弯入口）时，弯入口的切线被 10 m 那个邻居带偏，样条在弯里切出一个
    # R≈2.8 m 的尖折——源折线自己是 8.22 m。平台横向偏移在那一带是 22 m，远超
    # 半径，于是整条带翻面（docs/track-surface-rework.md §H）。
    #
    # 这里本来就有 0.5 m 的 dense 折线（centripetal CR + 16 遍低通），只是落盘时
    # 又抽稀成 1 m/10 m。直接写 dense 点：样条没有可"平滑"的余地，建出来的曲线
    # 与源折线逐点一致。代价是 centerline.csv 从 62 KB 变成 ~350 KB。
    #
    # 原 KNOT_STEP_CORNER/STRAIGHT + CORNER_KAPPA 只服务这段抽稀，已随之删除；
    # 维修区折线一直用 PIT_KNOT_STEP，不受影响。
    knots = []
    d = 0.0
    while d < lap:
        pos, _, _ = frame_at(dense, d)
        knots.append((d, pos[0], pos[1]))
        d += DENSE_STEP
    up, down = grade_report(lap)
    print(f"lap={lap:.2f}  dense={len(dense)} (true total {total:.2f} m)")
    print(f"main knots={len(knots)}  pit knots={len(pit_knots)}")
    ys = [elevation(x, lap) for x in [i * 1.0 for i in range(int(lap))]]
    print(f"elevation min={min(ys):.2f} max={max(ys):.2f}")
    print(f"grades: up {up[0] * 100:+.2f}% @ {up[1]:.0f} m, down {down[0] * 100:+.2f}% @ {down[1]:.0f} m")
    if pit_knots:
        print(f"pit length={pit_knots[-1][0]:.1f} m")

    if check_only:
        return 0

    backup_existing()
    os.makedirs(OUT_DIR, exist_ok=True)

    # centerline.csv
    # lap_line 换算到引擎米制（见 ENGINE_TOTAL 注释）；markings 的 u 仍按源弧长
    # 归一 —— 引擎把 u 乘 TotalLength 后正好落在换算后的位置上。
    lap_line_eng = (lap_line * ENGINE_TOTAL / LAP_TARGET) if ENGINE_TOTAL else lap_line
    with open(os.path.join(OUT_DIR, "centerline.csv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("# x, z, y, corridor, closed, terrain_blend[, lap_line_m]  (SIC, OSM-derived shape, ODbL)\n")
        f.write("# lap_line_m 只在走廊第一行生效：u=0 **不是**起终点线（差 312 m，"
                "docs/lap-sim-trace.md §2.4）。\n")
        for (d, x, z) in knots:
            extra = f",{lap_line_eng:.2f}" if d == knots[0][0] else ""
            f.write(f"{x:.3f},{z:.3f},{elevation(d, lap):.3f},main,1,1{extra}\n")
        for _, x, z, y, _, _, _, _ in pit_knots:
            f.write(f"{x:.5f},{z:.5f},{y:.5f},pit,0,1\n")

    # profile.csv
    with open(os.path.join(OUT_DIR, "profile.csv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("# corridor, u, key=value ...\n")
        prev = None
        for (d, _, _) in knots:
            p = params(d, not no_pit)
            if prev is None or not same_params(prev, p) or any(
                    abs(p[k] - prev[k]) > FIELD_TOL[k] for k in PROFILE_FIELDS):
                kv = ",".join(f"{key}={fmt(p[key])}" for key in PROFILE_FIELDS
                              if prev is None or abs(p[key] - prev[key]) > FIELD_TOL[key])
                if kv:
                    f.write(f"main,{(d / lap) % 1.0:.9g},{kv}\n")
                prev = p
        if pit_knots:
            for d, _, _, _, half, apron, island, bank in pit_knots:
                u = d / pit_knots[-1][0]
                f.write(f"pit,{u:.9g},half_width_l={fmt(half)},half_width_r={fmt(half)}"
                        f",camber=0,bank_deg={fmt(bank)},kerb_w=0,kerb_h=0"
                        f",runoff_in_l={fmt(apron)},runoff_in_r={fmt(island)}"
                        f",runoff_out_l=0,runoff_out_r=0,runoff_drop_in_l=0,runoff_drop_in_r=0"
                        f",blend={BLEND:g}\n")

    # bands.csv（9 条，顺序即契约）
    with open(os.path.join(OUT_DIR, "bands.csv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("# role, material\n")
        for role, mat in [("runoff_l_outer", "grass"), ("runoff_l_inner", "asphalt_runoff"),
                          ("kerb_l", "kerb"), ("line_l", "line"), ("asphalt", "asphalt"),
                          ("line_r", "line"), ("kerb_r", "kerb"),
                          ("runoff_r_inner", "asphalt_runoff"), ("runoff_r_outer", "grass")]:
            f.write(f"{role},{mat}\n")

    # walls.csv
    with open(os.path.join(OUT_DIR, "walls.csv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("# corridor, u0, u1, side, offset, height, thickness, material\n")
        def wall(corridor, start, end, side, thickness=WALL_THICK):
            f.write(f"{corridor},{start:.9g},{end:.9g},{side},0,{WALL_HEIGHT},{thickness},wall\n")

        write_barriers(f, OPPOSITE_WALL_SIDE, 0, 1, lap)
        if pit_knots:
            write_barriers(f, PIT_WALL_SIDE, 125.0 / lap, (PIT_ENTRY - 17.0) / lap, lap)
            wall("main", (PIT_ENTRY + 43.0) / lap, 1, PIT_WALL_SIDE, PIT_WALL_THICK)
            wall("main", 0, PIT_MAIN_WALL_END / lap, PIT_WALL_SIDE, PIT_WALL_THICK)
            total_pit = pit_knots[-1][0]
            wall("pit", 17.0 / total_pit, 252.0 / total_pit, PIT_WALL_SIDE)
        else:
            write_barriers(f, PIT_WALL_SIDE, 0, 1, lap)

    pit_speed_start_z, pit_speed_end_z = -527.0, 50.0
    if pit_knots:
        import numpy as np

        def at_z(z):
            return np.interp(z, [row[2] for row in pit_knots],
                             [row[0] for row in pit_knots]) / pit_knots[-1][0]

    # zones.csv
    with open(os.path.join(OUT_DIR, "zones.csv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("# kind, start_frac, end_frac[, corridor, material]\n")
        f.write(f"drs,0.002,0.075\n")           # 主直道 DRS
        f.write(f"drs,{3600 / lap:.6f},{4400 / lap:.6f}\n")   # 大直道 DRS（T13–T14）
        f.write("sector,0.0,0.3333\n")
        f.write("sector,0.3333,0.6667\n")
        f.write("sector,0.6667,0.9999\n")
        if not no_pit:
            f.write(f"pit_speed,{at_z(pit_speed_start_z):.9g},{at_z(pit_speed_end_z):.9g},pit\n")

        for side, begin, end, material in OUTER_RUNOFF:
            f.write(f"runoff_{side},{begin/lap:.9g},{end/lap:.9g},main,{material}\n")

    # markings.csv（起终点棋盘格：贴在计时线上，不是 u=0）
    with open(os.path.join(OUT_DIR, "markings.csv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("# corridor, u0, u1, kind, lateral0, lateral1, material[, material2]\n")
        f.write(f"main,{lap_line / lap:.9g},{(lap_line + 1.6) / lap:.9g},checker,"
                f"{-7.0},{7.0},marking,marking_dark\n")

        if pit_knots:
            def paint(z0, z1, lo, hi, color):
                f.write(f"pit,{at_z(z0):.9g},{at_z(z1):.9g},solid,{lo},{hi},{color}\n")

            paint(-316, 0, -4.15, -3.92, "marking")
            # Paint each stopping box on the garage-side working apron.
            for index in range(GARAGE_BAYS):
                garage_d = lap + GARAGE_STATION_FROM_ZERO - GARAGE_WIDTH / 2
                garage_d += GARAGE_WIDTH / GARAGE_BAYS * (index + 0.5)
                pos, _, _ = frame_at(dense, garage_d % lap)
                z = pos[1]
                paint(z - 3.0, z + 3.0, -8.21, -8.02, "pit_yellow")
                paint(z - 3.0, z - 2.8, -10.5, -8.02, "pit_yellow")
                paint(z + 2.8, z + 3.0, -10.5, -8.02, "pit_yellow")
            paint(pit_speed_start_z, pit_speed_start_z + .5, -2.5, 2.5, "marking")
            paint(pit_speed_end_z, pit_speed_end_z + .5, -2.5, 2.5, "marking")

    # materials.csv（与内置表同 id 显式写出）
    with open(os.path.join(OUT_DIR, "materials.csv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("# id, friction, restitution, r,g,b,a, alt_period, alt_r,alt_g,alt_b,alt_a, surface\n")
        rows = [
            # 颜色是 **0–1 浮点**（map_csv.cpp 用 stof 直接读，写 58 会被截到 1.0 → 全白；
            # 实机截图就是这样白掉一整条赛道的）。
            ("asphalt", 1.00, 0.02, 0.285, 0.29, 0.30, 1, 0, 0.285, 0.29, 0.30, 1, "road"),
            ("line", 1.00, 0.02, 0.91, 0.91, 0.89, 1, 0, 0.91, 0.91, 0.89, 1, "road"),
            ("kerb", 0.95, 0.03, 0.76, 0.12, 0.10, 1, 2.0, 0.91, 0.90, 0.85, 1, "road"),
            ("asphalt_runoff", 0.80, 0.02, 0.245, 0.255, 0.27, 1, 0, 0.245, 0.255, 0.27, 1, "road"),
            ("grass", 0.55, 0.01, 0.34, 0.395, 0.235, 1, 0, 0.34, 0.395, 0.235, 1, "grass"),
            ("gravel", 0.30, 0.02, 0.69, 0.63, 0.50, 1, 0, 0.69, 0.63, 0.50, 1, "gravel"),
            ("catch_fence", 0.40, 0.10, 0.68, 0.68, 0.66, 1, 0, 0.68, 0.68, 0.66, 1, "wall"),
            ("tyre_fence", 0.40, 0.10, 0.12, 0.29, 0.25, 1, 8, 0.15, 0.34, 0.29, 1, "wall"),
            ("wall", 0.40, 0.10, 0.69, 0.70, 0.71, 1, 8, 0.59, 0.60, 0.61, 1, "wall"),
            ("marking", 1.00, 0.02, 0.94, 0.94, 0.93, 1, 0, 0.94, 0.94, 0.93, 1, "road"),
            ("pit_yellow", 1.00, 0.02, 0.98, 0.77, 0.17, 1, 0, 0.98, 0.77, 0.17, 1, "road"),
            ("marking_dark", 1.00, 0.02, 0.16, 0.16, 0.17, 1, 0, 0.16, 0.16, 0.17, 1, "road"),
        ]
        for r in rows:
            f.write(",".join(str(v) for v in r) + "\n")

    # environment.csv
    with open(os.path.join(OUT_DIR, "environment.csv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("sky_top,0.42,0.47,0.53\n")
        f.write("sky_bottom,0.78,0.80,0.81\n")
        f.write("fog,0.78,0.80,0.81\n")
        f.write("fog_density,0.00165\n")
        # 世界坐标是 (东, −北)，所以太阳的 z 分量与地理方位角**反号**：
        # 地上影子的朝向必须跟着世界一起翻，否则"镜像"会从光照里露出来。
        f.write("sun_dir,0.42,0.62,-0.32\n")
        f.write("sun_intensity,0.47\n")
        f.write("ambient,0.57,0.60,0.64\n")

    # terrain.csv：bbox + 250 m，TERRAIN_STEP 步长。
    #
    # 这张网是远景地形的**唯一数据源**：引擎 `GridHeightAt` 对它做双线性插值，
    # `TerrainHeightAt` 在平台外沿 `blend` 米之外完全接管它，地面网格（10 m）的顶点
    # 也全部读它。所以它必须是**处处光滑**的：任何一道折痕，10 m 的三角形都会在
    # 那里差出弦高（`ground: follows the analytic terrain` 上限 5 cm）。
    #
    # 高度口径：**按距离加权的均值**的"赛道外沿高度 − TERRAIN_DROP"。
    #
    #   h(x,z) = Σ bᵢ·chᵢ / Σ bᵢ − TERRAIN_DROP,
    #   bᵢ = exp(−(dᵢ/TERRAIN_FALLOFF)²) + 1e-4·exp(−(dᵢ/500)²)
    #
    # 试过的口径，全部记下来（前三条是这条线踩过的坑）：
    #   1) `min(150 m 半径内所有路面高程) − 1.2`：逐点取最小，分片脊线把地形切成
    #      一块块斜坡，10 m 的地面渲染网格追不上 —— 加密封到 15 m 反而更糟（1.63→2.64 m）。
    #   2) `最近样品的路面高程 − 1.2`：两段赛道等距的地方最近样品会在两者之间跳，
    #      高程差多少就有多少米的悬崖（实测 3.5 m），10 m 三角形照样追不上。
    #   3) `150 m 圈内 softmin`（上一版）：圈内连续，但 `d² ≤ R²` 是**硬截断** ——
    #      样品一出圈就整块丢掉，「圈里只有高点」与「圈里还有低点」的相邻两格差
    #      4.89 m（实测 T2 高点 x=273 z=329：10.27 与 5.38，全图 47 对相邻差 >1 m）。
    #      而且圈半径 150 m 太大：圈内的**局部最低**说了算，T2/T3 坡顶旁边把 150 m
    #      外的低处样品也拉进来，网格比局部外沿低 3~4 m，解析面要在 blend 里补这
    #      3~4 m —— 那一段二阶导 10 m 网格追不上（实测残差 1.85 m）。
    #   4) `高斯距离权重 + softmin`：截断没了，但 softmin 本质仍是"取最小"，一个
    #      遥远低点只要权重不是 0 就能压倒近处高点 —— T3 坡顶（10.8）与回程腿
    #      （6.6）相距 50 m，网格照样被拉到 6.6，解析面又要补 4 m（实测残差 1.0 m）。
    #   5) **现在**：高斯距离权重的**加权平均**。近处的样品凭权重说话，两条腿之间
    #      的地形是一条 10.8 → 6.6 的连续过渡（约 50 m 走 4 m，8% 的坡，是真的地形），
    #      而不是"取较低那条腿再让解析面去补"。残差 1.85 → 0.90 m，剩下的 0.90 m
    #      出在 `TerrainHeightAt` 的"最近边外延"（见 docs/shanghai-intl-status.md §7.1），
    #      不是这张网能改的。
    #      远处那个**永不衰减**的宽核只负责让远景格有定义：只有一个核时 F 一小远景
    #      就整格下溢到 den=0（实测 F=15 直接 NaN）；也顺手把哨兵值 828.48 堵死
    #      （值恒落在 chᵢ 的值域里）。
    xs = [p[0] for p in dense]
    zs = [p[1] for p in dense]
    x0, x1 = min(xs) - 250.0, max(xs) + 250.0
    z0, z1 = min(zs) - 250.0, max(zs) + 250.0
    edge_step = 2.0
    edge_h = []
    dd = 0.0
    while dd < lap:
        pr = params(dd, False)
        drop = CAMBER + RUNOFF_SLOPE * max(pr["runoff_in_l"] + pr["runoff_out_l"],
                                           pr["runoff_in_r"] + pr["runoff_out_r"])
        edge_h.append(elevation(dd, lap) - drop)
        dd += edge_step
    coarse = [(s_dense[i], dense[i]) for i in range(0, len(dense), max(1, int(10.0 / DENSE_STEP)))]
    import numpy as np
    cx = np.array([p[0] for _, p in coarse], dtype=np.float64)
    cz = np.array([p[1] for _, p in coarse], dtype=np.float64)
    ch = np.array([edge_h[min(len(edge_h) - 1, int(sd / edge_step))] for sd, _ in coarse],
                  dtype=np.float64)
    step = TERRAIN_STEP
    nx = int((x1 - x0) / step) + 1
    nz = int((z1 - z0) / step) + 1
    gx = x0 + np.arange(nx) * step
    gz = z0 + np.arange(nz) * step
    h = np.empty((nz, nx))
    for iz in range(nz):
        d2 = (cx[None, :] - gx[:, None]) ** 2 + (cz[None, :] - gz[iz]) ** 2
        # 双尺度核：近处的高斯决定"贴着哪条赛道的哪一段"，远处那个**永不衰减到 0**
        # 的宽核只保证远景格有定义（权重恒等 → 远景收敛到全图平均高度）。
        # 只有近处那个核时，F 一小远景格就整格下溢到 den=0（实测 F=15 直接 NaN）。
        b = np.exp(-d2 / (TERRAIN_FALLOFF * TERRAIN_FALLOFF)) + \
            TERRAIN_FAR_WEIGHT * np.exp(-d2 / (TERRAIN_FAR_FALLOFF * TERRAIN_FAR_FALLOFF))
        h[iz] = (b @ ch) / b.sum(axis=1) - TERRAIN_DROP
    if not np.all(np.isfinite(h)):
        raise RuntimeError("terrain grid has non-finite heights")
    if np.abs(h).max() > 1e3:
        raise RuntimeError(f"terrain grid out of range: |h|max = {np.abs(h).max():.1f}")
    print(f"terrain grid={nx}x{nz} step={step:.0f} m  "
          f"range {h.min():.2f}..{h.max():.2f}")
    with open(os.path.join(OUT_DIR, "terrain.csv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("# x, z, y\n")
        for iz in range(nz):
            z = gz[iz]
            for ix in range(nx):
                f.write(f"{gx[ix]:.1f},{z:.1f},{h[iz][ix]:.2f}\n")

    # props.csv（原型存在才写）
    prop_dir = os.path.join(OUT_DIR, "props")
    if os.path.isdir(prop_dir) and any(f.endswith(".obj") for f in os.listdir(prop_dir)):
        with open(os.path.join(OUT_DIR, "props.csv"), "w", encoding="utf-8", newline="\n") as f:
            f.write("# proto, x, z, y, yaw_deg, scale\n")
            for (proto, d, lat, yaw_extra, sc, y_off) in PROPS:
                if not os.path.exists(os.path.join(prop_dir, proto + ".obj")):
                    continue
                if proto in LINE_BOUND_PROPS:
                    d = lap_line   # 见 PROPS 上方：起点线专属件贴在计时线上
                pos, fwd, rgt = frame_at(dense, d % lap)
                x = pos[0] + rgt[0] * lat
                z = pos[1] + rgt[1] * lat
                # yaw 由切线推：局部 +X 要对齐世界方向 d，则
                #   local X = (1,0) → (cosθ, −sinθ) = d  ⇒  θ = atan2(d_x, d_z)
                # 楼在赛道一侧时取"从赛道指向楼"的方向，**正面（局部 −Z）**就自动朝回赛道；
                # lat == 0 的跨赛道件（发车灯架）取切线方向，长轴自然横跨。
                if lat == 0.0:
                    aim = fwd
                else:
                    s = 1.0 if lat > 0.0 else -1.0
                    aim = (s * rgt[0], s * rgt[1])
                yaw = math.degrees(math.atan2(aim[0], aim[1])) + yaw_extra
                f.write(f"{proto},{x:.2f},{z:.2f},{y_off:.2f},{yaw:.1f},{sc}\n")

            if pit_knots:
                for index, accent in enumerate(TEAM_ACCENTS):
                    name = f"pitwall_{accent}"
                    if not os.path.isfile(os.path.join(prop_dir, name + ".obj")):
                        raise FileNotFoundError(name)
                    d = lap + GARAGE_STATION_FROM_ZERO - GARAGE_WIDTH / 2
                    d += 2.0 * GARAGE_WIDTH / GARAGE_BAYS * (index + 0.5)
                    pos, _, rgt = frame_at(dense, d % lap)
                    lat = -10.1
                    x, z = pos[0] + rgt[0] * lat, pos[1] + rgt[1] * lat
                    yaw = math.degrees(math.atan2(-rgt[0], -rgt[1]))
                    f.write(f"{name},{x:.2f},{z:.2f},0.00,{yaw:.1f},1\n")

    if os.path.isfile(os.path.join(prop_dir, "start_gantry.obj")):
        from sic_surroundings import populate
        populate(OUT_DIR, features)
    print(f"wrote {OUT_DIR}")
    return 0


def parse_out_dir(argv):
    """`--out <dir>` / `--out=<dir>`：写到哪里。缺省是仓库里的现行地图。"""
    for i, a in enumerate(argv):
        if a == "--out":
            if i + 1 >= len(argv):
                raise SystemExit("--out needs a directory")
            return os.path.abspath(argv[i + 1])
        if a.startswith("--out="):
            return os.path.abspath(a.split("=", 1)[1])
    return None


def main():
    global OUT_DIR
    check_only = "--check" in sys.argv
    no_pit = "--no-pit" in sys.argv
    out = parse_out_dir(sys.argv)
    if out is not None:
        OUT_DIR = out
    return write_map(check_only, no_pit)


if __name__ == "__main__":
    sys.exit(main())
