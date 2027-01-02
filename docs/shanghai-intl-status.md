# 上海国际赛道（shanghai_intl）落地状态

## 当前维修区与周边

- 维修道对应 OSM [107371147](https://www.openstreetmap.org/way/107371147) 和
  [107371138](https://www.openstreetmap.org/way/107371138)。地图中心线采用同一投影，
  从 T16 外侧独立绕入，沿发车直道并行，随后并回主赛道。车库以
  [156328694](https://www.openstreetmap.org/way/156328694) 定位。平行段中心为指挥台
  留出空间，入口与出口的高度和横坡沿主赛道接入。
- 进度查询沿入口至出口所连接的主赛道段计算，避免靠近后直道的维修道弯被投影到上一段。
  走廊几何查询和规则区的位置仍使用各自的弧长。维修区限速线用同一组站位生成标线和区间。
- 维修楼有 26 个编号车库开间，11 座指挥台与前 22 个开间成对对应，余下 4 间为备用开间。
  车库内轮胎架、工作台、遥测屏、电脑、电台均为静态原创道具。车库外的停车标线只指示位置。
- `tools/data/sic_surroundings.geojson` 按 ODbL 1.0 记录了道路、停车地、树列、水系和
  建筑轮廓及各自 OSM way ID。模型高度和通用外观为近似。虚拟赛场公开画面用于核对
  场地结构，TUMFTM 上海数据用于对照主赛道宽度和形状。
- 上赛维修道门禁检查两个真实连通口及墙的净空、沿路坡差、限速区、连续进度和实车沿维修道转弯。
  旧的连续楔形拼边检查用于 P0 夹具。1:20 的宽度约束检查沥青车道与边线，
  车库作业区和维修墙走台由同一剖面中的独立沥青缓冲带提供。
  Linux 实测维修道长约 756 m，两处接缝高差均约 1 mm 或更小。
  独立实车检查由主赛道驶入、走完整段并汇回主赛道，逐帧确认车下方始终有路面。
- 外露墙段起点和终点使用同一批护栏网格角点、法线和混凝土贴图。闭环或相接的墙带贯通。

## 历史门禁记录

状态：**作者源已生成、`mapconv --verify` OK、运行期门禁 20 红 → 8 红**（2026-12-28）。
本文是这条线的工作交接：谁接手都从 §5 往下走，不要重新猜。

关联：[v3-plan.md](v3-plan.md)（数据来源与官方数字）· [never-again.md](never-again.md)（AP-01…AP-10）·
[track-surface-rework.md](track-surface-rework.md)（曲面重做）

---

## 1. 已经做成的

| 项 | 结果 |
|---|---|
| 生成器 | `tools/make_shanghai_intl.py`（`--check` 只打印指标，`--no-pit` 出无维修区变体） |
| 几何来源 | OSM way 156328670（ODbL，`tools/data/sic_centerline.geojson`）→ centripetal CR 0.5 m → 16 遍低通平滑 → 缩放到 **5451.24 m** |
| 朝向 | 原点在终点线，首段朝 +Z（与 `make_shanghai_p0.py` 一致）；S/F 取维修楼末端（OSM 实测 312 m 处） |
| 16 弯编号表 | `CORNER_TABLE`：T1 173.5 / T3 420 / T6 1247 / T11 2806.5 / T13 3145 / T14 4461.5（官方半径标注在表里） |
| 高程 | 官方锚点 4.50 / 11.24（T2）＋坡度上限 3% 上 / 8% 下；实测 **up +1.79% / down -2.00%** |
| 维修区 | `+lateral`（引擎右）侧——OSM `building=garages` 实测就在这一侧；跨终点线，700 m + 首尾各 8 m |
| 建筑 | 8 个原型在 `props/`，`docs/buildings-shanghai.md` 有尺寸与来源 |
| `mapconv --verify` | **OK** |
| `--drive-test` | test_circuit **0**、shanghai_p0 **0**、shanghai_intl **8** |

### 实测弯心半径（接手要用）

`curvature_at` 用的是 ±4 m 平滑窗口，**量不到真实发夹弯**：T14 它只报 18.31 m。
真实值要按多跨度切线转角量（`min_radius_at`：跨度 1…8 m 各算一次总转角取最小）：

| 弯 | 官方半径 | 实测（16 遍平滑） | 偏差 |
|---|---|---|---|
| T3 | 31.80 | **26.03** | −18% |
| T6 | 18.70 | **16.60** | −11% |
| T11 | 8.80 | **13.79** | **+57%** |
| T14 | 10.07 | **8.18** | −19% |

T14 的实测最小值随平滑遍数：0 遍 4.69 / 4 遍 6.88 / 8 遍 7.75 / 16 遍 8.18 /
24 遍 8.26（饱和）。**平滑是把半径拉大的方向**，"少平滑"会让 T14 更偏离官方值。

---

## 2. 官方锚点（门禁要用的）

- 总长 5451.24 m · 16 弯（7 左 9 右）· 最长直道 1175 m（T13–T14）
- T1 93.90 → T3 31.8（收缩螺旋）· T11 8.80 → T13 120.55（展宽螺旋）· T6 18.70 · T14 10.07
- 高程 4.50…11.24（最高 T2）· 上坡 ≤3% · 下坡 ≤8% · 宽 13–15 m（T14/T15 最宽 20 m）
- 单圈基准：2025 杆位 1:30.641（Piastri）· 2026 杆位 1:32.064（Antonelli）

---

## 3. 当前实测（`--drive-test --map shanghai_intl`，2026-12-30 平台翻面收尾后）

```
lap=5444.90（源）/ ENGINE_TOTAL=5450.78（引擎米制）  main knots=10890（0.5 m dense）  pit knots=120
profile keys=4524（FOLD_RAMP=98；>4800 会把引擎打崩，见 continue-platform-fold §9.3）
elevation min=4.50 max=11.24
grades: up +1.79% @ 5350 m, down -2.00% @ 680 m
tessellate: 178470 格（最多切 3 片），最大扭转 0.0050 m，解析曲面离碰撞面最大 0.0025 m
profile: 偏移雅可比最小 +0.092，翻面样品 0 / 21306   PASS（G-09 已修）
profile: half width / kerb width 连续性 PASS
ground: follows 0.011 m（门禁 0.05）· apron 0 台阶 · pit seam 0 咬不住
lap-sim 2025 1:29.874 / 2026 1:31.977（两季均在杆位窗口内）
verify --quick 14/14 PASS
```

---

## 4. 20 条红门的最终处置

| # | 门禁 | 起点 | 终点 | 处置 |
|---|---|---|---|---|
| 1 | `tessellate: every cell is within the twist budget` | 43 | **0** | 作者侧：平台宽度收到真实量级（见 §6.1）；引擎切片上限 128 **没动** |
| 2 | ~~`crease: the surface never folds harder than the budget`~~（已退役） | 157.2° | 当时 4.11° | 同上 + 落差按横坡给；该门禁 2026-12-29 退役，换成 `surface: no zero-area cells` |
| 3 | `section: no holes on the band boundaries` | 975 | **1** | 同 1；剩 1 点见 §7 |
| 4 | `section: collision matches ProfileAt` | 4.017 | **PASS** | 同 1（内侧平台不再穿过曲率中心） |
| 5 | `surface: collision passes through every render vertex` | 3.89 | **0.0005** | 同 1；离 0.5 mm 地板只差一丝，见 §7 |
| 6 | `surface: vertex normals match the analytic surface` | 0.125° | **0.088°** | 同 1 |
| 7 | `ride: height steps at cell seams` | 4.000 | **0.00011** | **转绿** |
| 8 | `ride: the contact surface is the tessellation (chord)` | 4.000 | **0.0129** | 同 1；剩 1.3 cm 见 §7 |
| 9 | `ride: bumps per 100 m at 250 km/h` | 0.2167 | **0.0130** | 同 1；剩 1.3 个/100 m 见 §7 |
| 10 | `ground: follows the analytic terrain` | 1.63 | **1.85** | 作者侧地形改成 softmin（§6.4）；剩 1.16 m 见 §7 |
| 11 | `ground: never pokes above the drivable surface` | 641 | **2** | 同 10 |
| 12 | `terrain: the mesh never rises above the road` | 13 | **0** | 同 10 |
| 13 | `terrain: apron meets the platform edge (no step)` | 4.359 | **0.378** | 同 10；剩 3 个样品见 §7 |
| 14 | `pit: lane edge bites the main track edge` | 169/169 | **1** | 作者侧：pit 中心线算错一个 line_w、让出缓冲带的区间没跨线（§6.2） |
| 15 | `pit: the entry throat is open` | 7.25 | **17.53** | 作者侧：walls.csv 的右侧墙 u 写成 1.027（越界行 = 全段有墙）+ 补维修道外侧墙 |
| 16 | `pit: taper is within FIA 1 m per 20 m` | 15.7% | **4.62%** | 作者侧：张开段 150 m smoothstep → 250 m **线性** |
| 17 | `pit: pit collision matches ProfileAt` | 1.473 | **0.002** | 同 14 |
| 18 | `pit: pit surface is road` | 6 | **0** | 同 14 |
| 19 | `section: polyline is smooth enough` | 10.28° | **2.93°** | **判据修订**（§5）——唯一一条改了判据的门禁 |
| 20 | `section: physics surface class` | 151 | **0** | 同 1 |

---

## 5. 判据修订记录（old → new → why）

`docs/never-again.md` AP-05 要求：门禁的期望值只能来自设计承诺，放宽必须先改设计文档
并说明前提变化。这一条修订属于"原判据编码了 p0 夹具的布局假设"，记录如下。

### `section: polyline is smooth enough (no kerb sawtooth)`

- **旧判据**：`每样品转角 ≤ 4°`（绝对量，`docs/shanghai-intl-status.md` 旧 §4.5）。
- **旧判据保护的是什么**：重采样在作者写下的中心线之上**又加了折角** —— 真机上
  两侧路肩出现可见锯齿。p0 夹具最紧 R=45 m、样品间距 1.9 m ⇒ 平滑部分 2.4°/样品，
  余 1.6° 抓"多加的折"。
- **为什么必须改**：那个 4° 编码的是**夹具的弯道半径**。上海 T14 是真发夹弯
  （官方 R=10.07 m，实测 8.18 m），引擎的 `kMinStep = 1.5 m` 在 R=8.18 上每样品
  转 10.5° —— 任何**正确**实现都过不了 4°。这不是"实现达不到"，是判据量错了对象。
- **新判据**：`每样品转角 ≤ 同一坐窗口内作者折线的每样品平均转角 + 4°`。
  窗口 = ±4 个样品。参照量取 `Corridor::points`（作者折点，几何真源）在窗口里的
  总转角 ÷ 样品数。
- **为什么新判据不比旧的宽**：4° 在旧判据里是**整个**预算（平滑 2.4° + 余量 1.6°）；
  新判据把 4° 全部当余量用，只是把"平滑部分"换成按本项目自己的几何算。
  test_circuit 实测 1.94°、shanghai_p0 0.91°、shanghai_intl 2.93°，三张图都过。
- **判别力自证（AP-09，同一函数里）**：
  - `polyline metric: a smooth resample adds no turn` —— 合成 R=9 m 圆弧、作者折点
    直接当样品，报 **1.91°**（这是该指标的**离散地板**：朝向是中心差分、两端被钳位）。
  - `polyline metric: a 0.3 m sawtooth is caught` —— 同一段圆弧上把折点横向抖动
    0.3 m，报 **19.4°**。合法输入与真缺陷差一个数量级。
- **残留风险**：2.93° 与地板 1.91° 之间只有 1.0° 余量。若以后把 `kMinStep` 调小、
  样品加密，超出量会自动下降；若几何再出现更紧的弯，这条会重新变红——那是**对的**。

---

## 6. 这一轮改了什么（按根因）

### 6.1 平台宽度（最大的一条）

旧值：直道基准 15/20 m，弯外侧 `8+0.18R` 夹到 30/+10 ⇒ 单侧最多 78 m，
**整个平台最宽 121 m**。而实测最小半径 8.18 m（T14）。

后果（全部实测过）：
1. 内侧带的横向偏移（46 m）**超过曲率半径** ⇒ 那条带穿过曲率中心**翻面**，
   世界坐标里自交。这是 4.0 m 台阶 / 157° 折角 / 975 个带边界洞的同一个根因。
2. 弯外侧 78 m 的带 + 平台扭转 ⇒ 单格要切 128 片还不够。

新值：直道 1.5/4.0，弯外侧 5…11 / 11…17，弯内侧 0.30/0.50（见生成器常量）。
另加两条**构造函数上的**约束：
- `INNER_RADIUS_CLEARANCE = 1.2`：内侧平台半宽 ≤ 该处曲率半径 − 1.2 m；
- `KERB_CLEARANCE = 0.9` + 路缘预算：路缘石在引擎里只有一个值（两侧同宽），
  所以按"内侧还放得下多少"定；R=8.2 的 T14 上连 1.2 m 路缘都放不下，
  那条弯的**内侧缓冲与路缘一起压成恰好 0**（"太紧的窗"抑制，用路缘自己的 28 m 过渡）。

`KNOT_STEP_CORNER` 2.0 → 1.0（弦高 sag 0.085 → 0.013 m）；`RUNOFF_SLOPE` 0.025 → 0.012。

### 6.2 维修区

- 中心线 `lat = PIT_EDGE + half + line_w`：**漏掉了 line_w**，内沿落在 6.90，
  比主赛道外沿（7.25）深进 35 cm。
- 中心线的 `half` 用 `pit_half`（首尾尖点为 0），剖面写的是 `max(PIT_HALF_MIN, …)`
  ⇒ 出入口内沿各偏进 0.55 m。两边统一。
- `in_pit_section` 写的是 `x = d if d >= s else d + lap`：起点**之前**、还没跨线的
  弧长被加了一圈，落到 10331 ⇒ 维修区起点前最后几米完全没让出缓冲带。
  改成"只有落在跨线那一段才 +lap"，并前后各留 25/10 m 余量（剖面关键帧在折点上）。
- 让出缓冲带的区间从 `[span0, 平行段末]` 扩到 `[span0−25, 出口尖]`。
- `walls.csv` 的右侧墙 `u(span[3])` = 5600/5451 = **1.027 > 1**，整行 u0 > u1 变成
  全段有墙 ⇒ 入口段量到首个墙面 7.25（要求 >15）。改成跨线折算回 [0,1)。
- 补维修道**自己的外侧墙**（`pit,0,1,right`）：没有它，入口张开段的横向射线一路打空。
- 张开段 150 m smoothstep → 250 m **线性**（FIA 1 m/20 m；smoothstep 峰值是平均的
  1.5 倍，会吃掉三分之一的预算）。
- 首尾各延长 8 m 等宽小段（`PIT_STUB`）：断面门禁在 d=0 打射线，而开放走廊的 d=0
  正好是第一排格子的边界，射线会从边上漏下去（命中地面网格，低 0.2 m）。
- `PIT_DROP` 0.03 → 0.045：引擎的地形外延在主赛道外沿下 0.02 m，pit 只低 0.03 时
  地形比 pit 面高 1 cm ⇒ 射线打到草地。

### 6.3 剖面落盘：逐字段容差

`runoff_drop_*` 是**由带宽推出来的**（`RUNOFF_SLOPE × 宽度`）。旧的 `KNOT_MERGE_TOL
= 5e-4` 对两者一视同仁 ⇒ 出现"宽度写了、落差没写"的错配，引擎拿上一帧的落差配这一帧
的宽度：带宽被压到 1 mm 时那道落差还在，那条带成了一条**竖直的针**（实测 T14 内侧
0.001 m 宽 / 0.001 m 落差，相邻两格法线折 9°，最高 148°）。
现在 `FIELD_TOL`：drop 字段用 1e-6。

### 6.4 地形（作者源）

三种口径都试过并记在生成器注释里：
1. `min(150 m 半径内所有路面高程) − 1.2`：逐点取最小，分片脊线把地形切成斜坡，
   10 m 的地面渲染网格追不上 —— 加密到 15 m 反而更糟（1.63 → 2.64 m）。
2. `最近样品高程 − 1.2`：两段赛道等距处最近样品会跳，做成 3.5 m 的悬崖。
3. **现在**：`h = −L·ln(mean exp(−hᵢ/L))`（L=1.2 m，150 m 内的样品），比最小值高
   `L·ln N ≈ 1 cm`，但处处 C∞，渲染网格能以毫米级贴合，且始终不超过局部最低路面。
   网格步长 50 m → 15 m。

---

## 7. 还没解决的 9 条（按可信度排序）

### 7.1 `ground: follows the analytic terrain` 1.16 m / `terrain: apron` 0.554 m（3 处）

**同一个引擎性质**：`Track::TerrainHeightAt`（`track_model.cpp:885`）在平台外挑
`near = |横向偏移 − 该侧外沿|` **最小**的那条 ref，然后顺着它的坡度外延。发夹弯上
（内侧半径只剩 2–4 m）两条腿的平台外沿离同一点只差几十厘米，`near` 会在两者之间跳，
而两者的高程差多少，外延就差多少。

作者侧能做的都做了：把内侧平台压到曲率半径以内之后台阶从 4.36 m 降到 0.55 m，
但**不能为 0** —— 这是"最近边外延"这个定义的固有 C0 断裂。要真修得动引擎
（改成按距离加权的外延），而 `TerrainHeightAt` 不在本轮允许改的范围内
（只允许动细分切片上限/横向切分）。

### 7.2 `ride: the contact surface is the tessellation` 0.0129 m

碰撞面在格缝处离解析面 1.3 cm。`tessellate: analytic surface within the chord budget`
是 0.0025 m —— 也就是说**格内**吻合，差的是某几道缝。热点在 T14/T11 一带
（`88.1/9.9/161.9`、`-297.7/4.9/-761.2`）。同族的
`surface: collision passes through every render vertex` 0.0005 m（已经贴着 0.5 mm
地板）、`ride: bumps` 1.3 个/100 m 应该一起转绿。

已试过并记录：`KNOT_STEP_CORNER` 1.5 → 1.0 把 sag 从 0.0575 降到 0.0129（同时把
`ride: height steps` 从 0.0030 拉到 0.00011 转绿）；再加密到 0.75 反而把
`height steps` 拉回 0.0011、`collision passes through every render vertex` 从
0.0005 涨到 0.0029 —— **采样密度与格缝的相位**决定这个数，不是单调关系。
下一步应该在"太紧的窗"里把内侧带宽的过渡段拉长（让 Δlateral/Δu 进 `budgetBetween`
假设的 smoothstep 形状），而不是继续加密折点。

### 7.3 三个单点（1 个样品 / 2 个样品）

- `section: no holes on the band boundaries` 1 点（d=712 m，0.048 m）
- `ground: never pokes above the drivable surface` 2 点
- `pit: lane edge bites the main track edge` 1 点（横向 0.17 m）

都是零散的单点，不是族。7.2 修好之后很可能自愈（同一个几何失配）。

---

## 8. 已踩过的坑（都已修，别再踩）

1. `frame_at` 不能用 `index * DENSE_STEP` 当弧长——CR 采样有累积漂移，维修道中心线
   被挪出赛道 158 m。改成按真实弧长二分。
2. 旋转把切线转到 +Z 时符号写反，残留 2θ（首段朝向偏离 63°）。
3. `centerline.csv` 的列序是 `x, z, y`，第 3 列才是高度。
4. 维修道若 `terrain_blend=0`，地面网格会从旁边直接跨过维修道戳穿路面。必须 1。
5. `weight()` 窗口函数必须**内外都连续**。
6. 相邻弯窗重叠时不能按"最大权重的窗口"整体切换内外侧——S 弯上左右会瞬间互换。
   `converge()` 用加权平均（`base·(1−W) + avg·W`），对窗口顺序不敏感。
7. props 的 `y` 是**地形之上的偏移**；yaw 在 +X 侧要 +90、−X 侧要 −90。
8. **`curvature_at`（±4 m 窗口）量不到真实发夹弯**。T14 它报 18.31 m，真实 8.18 m。
   任何"平台宽度 vs 半径"的判断都要用 `min_radius_at`（多跨度切线转角），
   否则会得出"14 m 宽的车道放得下 43 m 平台"这种结论。
9. **零宽度的带是合法的，毫米级的带不是**。带宽从 0 连续长回来时会经过 1 mm 的
   针，那条针的法线被纵向坡度支配。要么恰好 0，要么 ≥ 5 cm。

---

## 9. 2026-12-30 建筑摆放重排（用户报"建筑物全跑赛道上了"）

用户反馈原话："建筑物位置全是错误的，现在建筑物全跑赛道上了，都没法开"。
量完之后确认这是**从外包建筑进场那天起就存在的缺陷**，不是翻面造成的回归：

| 提交 | 压在沥青上的 prop |
| --- | --- |
| `91b61c4` v3.0.0（自建 8 个原型） | 0（只有 `start_gantry` 跨赛道，设计如此） |
| `020f36b` 接入外包 15 栋 | **6**：`umbrella_stand_a/b`、`grandstand_group_a`、`expo_stand`、`comms_tower`、`grandstand_group_b` |
| `00a901a` 翻面收尾后（本轮改动前） | **4**：`umbrella_stand_a/b`、`grandstand_group_a`、`expo_stand` |

根因两条，都不是几何算错：

1. **没有任何门禁查过 prop footprint 与行驶面的关系**（`continue-platform-fold.md` §10
   与 agent-bus #13 第 5 条都记过这笔账）。几何、碰撞、圈速、语义区全部自洽，
   所以 5 条红门禁一个都没抓到它 —— 又一次"只有人眼能发现"（AP-06 的反例）。
2. 反侧（`lateral` 负号）在主直道旁**只有约 48 m 可用**：赛道外沿 7.25 m 到"蜗牛"弯
   只差 58 m。旧表把 294/291/225 m 长、39/29 m 深的看台摆在 −62/−62/−74 m，
   于是它们横穿 T1–T4。`expo_stand` 是另一回事：191 m 进深只退 96 m，前缘压线 0.5 m。

修法：`PROPS` 整表重排（每栋楼的 `d` 对 OSM 真实建筑，见
`docs/buildings-shanghai.md` §4.2），并新增零容差门禁
`props: no footprint on the racing surface` / `... on the pit lane`（同文档 §4.3）：
五例判别力自证（压在中心线 / 离 30 m / 压在维修道中线 / 6 m 以上悬空桁架 /
跨过 5 m 平面的箱子）、
采样步长按每条走廊最窄沥青带宽推出（本图实测：主赛道最窄 11.76 m → 步长 2.94 m、
维修道最窄 1.0 m → 步长 0.25 m），
并在运行时打印所有 `[SKIP]`（内置原型 / 跨空实例 / 未扫的走廊），
`start_gantry` 的维修道例外是**计数行**而不是静默放行。

实测：

```
place2.py（逐顶点到两条中线的最小距离 + 有向盒 SAT）
  最小余量 12.0 m @ umbrella_stand_a（沥青半宽 7.25 → 4.75 m 余量）
  props 互穿 0 对
apex-tests --drive-test --map {test_circuit,shanghai_p0,shanghai_intl}  0/0/0 failures
A/B：旧 props.csv 重烧 .rushmap → 门禁报 4 栋压主赛道 + 1 栋压维修道；
     现行 props.csv → 0
python tools/verify.py --quick   14/14 PASS
```

**遗留给下一轮的一条**：本图的**维修区相对真实世界是镜像的**。OSM 的
`building=garages` 落在 `rgt` 的负号侧（实测 |lat| 44.2 m、321×32 m），而本图的
维修道在正号侧（`PIT_EDGE` 7.16 m）。2026-12-29 那次 `project()` 翻面只翻了中心线，
"绝对侧"的维修道与 `PROPS` 没有跟着翻（`docs/track-orientation.md` §5 要的
`PIT_SIDE` 常量一直没落地）。所以 §3 那些绿门禁守的是"内部一致"，不是"和现实一致"。
本轮 `PROPS` 按本图自己的维修道摆（车库门必须对着维修道），没有自作主张翻世界。

**另一条已知但没在本轮处理的事**：props 只按**落点一处**的地形高度落地
（`position.y + TerrainHeightAt(x, z)`），所以一栋长楼压在坡上时两端会有高差。
实测主看台（405 m）脚下地形跨 3.08 m、维修楼（332 m）跨 2.78 m —— 端头会浮起或埋进
地里约 1.5 m。要让楼坐平，得给 props 一个"落地基准高程 + 四周找平"的机制（AP-01 的
单真源写法：读 `TerrainHeightAt` 的四角取设计标高，别另开一套高度函数）。旧摆放也
是同一个病，不是本轮引入的。

附带一条副作用记录：`start_gantry` 靠维修道那条腿必然踩在维修道沥青上（灯架净跨
20 m，腿在 ±10…±11.5 m，而维修道内沿就在 7.16 m）。门禁因此只在维修道这一支上
按名字放行它；主赛道沥青照样断言。等 `PIT_SIDE` 落地、维修道翻到另一侧后这个
例外应当自然消失。
