# 赛道与地图模型 v4（规范）

状态：**现行**。V4-P0（含 P0.1 补丁轮）、P1、P2、P3 与 P4 的 Environment 已交付并全门禁通过；
P5（真机反馈补丁轮：护栏顶面绕序、维修区入口）已交付。真上海导入只差作者的数据文件；
收尾按 [§9](#9-分期) 的条件推后。
关联：[architecture.md](architecture.md) · [track-v3.md](track-v3.md)（历史） · 验收：[track-v4-testplan.md](track-v4-testplan.md) · 门禁：[§7](#7-门禁) · 交付记录：[§11](#11-交付记录p0--p1--p2--p3--p4--p5)

> **阅读须知（2026-12）**：本文档里的"三后端 0 failures"是**当时的历史记录**。后端现在只剩 RPC
> （qu3e/nudge 已删除，[track-surface-rework.md](track-surface-rework.md) §4）；那些数字不再有
> 对应的代码路径，但也不改写——它们是当时的实测。

v3 的**断面表 + 每折点引用 + 一个样品混合**整套机制被删除，不做运行时兼容，只留一次性
`mapconv --upgrade`（[§5](#5-与-v3-数据的关系)）。

---

## 1. 为什么要再换一次（v3 的实测症状）

真机上（不是门禁里）暴露了三个看起来不相干的毛病，实测下来是**同一个机制**：

| 症状 | 位置 | 机制 |
|---|---|---|
| 护栏与路肩横穿路面 | 上海 pit 入口（`straight` → `straight_pit`） | 两条剖面**拓扑不同**（13 折点 vs 10 折点），按归一化横向参数混合时，前者的墙带 `[-20.9,-20.3]` 被映射到后者的路缘带 `[-8.3,-7.5]`，护栏在 4 m 内横穿整条路 |
| 发车线两侧路缘有折痕 | 两张图都有 | `k188 → k000` 剖面在一个样品内切换，带边界横向挪几厘米 → 路缘边上一道折痕 |
| 第一弯"忽高忽低"的巨大波纹 | 上海 T1 螺旋 | 倾角 2°→8°→4° 要走 6 档具名断面，每档切换都是一道高度折痕，连成波纹 |

根因只有一条：**断面是"具名折线 + 逐折点引用"，剖面之间的过渡靠"按归一化横向参数插值两条折线"。** 这条机制默认两件事，而两件事都不成立：

1. 两条剖面的**拓扑一致**（带的数量、顺序、角色）。现实里"把一段让给 pit""路缘在这里结束"恰恰要求拓扑不同。
2. 过渡只需要**一个样品**（4 m）。现实里倾角、宽度要渐变，渐变距离是作者的事，不该被采样间距绑死。

三个症状是这条机制的两处破口。继续打补丁（加密断面、错开切换点、给墙特殊处理）都只是把破口挪到别处，而且每挪一次就要人记一条新规则——这正是"旧系统作为累赘"的样子。**所以换机制，不换参数。**

## 2. 留下并加强的（v3 里判断正确的部分）

| 保留 | 为什么 |
|---|---|
| **材质表是表面语义唯一真源**（摩擦、颜色、交替周期、物理类） | 物理/渲染/判罚读同一处，v3 之后没再出现"看着是沥青、开着是泥土" |
| **走廊（corridor）+ 弧长参数化** | pit lane、多层桥、进度归属全靠它；L3 只依赖投影/剖面查询面 |
| **自适应采样（弦高有界）** | 方向对，v4 把它从"沿 u 一维"扩展到 u × v 二维（v 侧的细分在 P1） |
| **地形必须跟着路面走** | 独立网格 + 混合半径是错的；v4 进一步：地形是**同一表面函数的外延**（P2） |
| **确定性工具链**（`mapconv` 往返、`--verify`、`--preview`）+ 门禁文化 | 命中率最高的投入 |
| **真机代理门禁**（绕序、内外翻、地形穿透、折线平滑度、进度精度、闭环收尾段） | 上屏才看得见的问题，现在都能无头证伪 |

## 3. 替换掉的（v3 从 v2 继承的包袱）

| 删除 | 换成 | 为什么 | 状态 |
|---|---|---|---|
| `sections.csv` 具名折线 + `track.csv` 逐折点引用剖面 | **参数场**：`profile.csv` 打关键帧，参数是弧长的连续函数 | 渐变由构造保证，不再有"每档一个具名断面" | P0 ✅ |
| 剖面之间的"归一化横向插值" | **横向带表是固定契约**（`bands.csv`，9 条带顺序恒定），参数只移动带边界 | 拓扑不可能错位 → "墙横穿路面"在结构上不存在 | P0 ✅ |
| 墙/护栏是剖面里的一段 | **沿弧长的独立要素**（`walls.csv`） | 墙不是路面的一部分，不能被拖进路面；"护栏不全"变成一张可数的表 | P0 ✅ |
| 网格与碰撞**各自**细分（靠"两边规则一致"的人肉约束） | **一次求值双消费**：两边读同一个 `CrossProfile` | 取消"两套几何必须一致"这条最易破的规则 | P0 ✅（合并与误差预算在 P1） |
| 每个剖面段一个静态体（≈12 个 / 4 m） | 相邻共面四边形沿 u 合并成长条盒 | 5.5 km 的静态体从万级降到千级 | P1 ✅ |
| 地形 = 独立高度柱 + 混合半径启发式 | **地形 = 表面函数在 \|v\|>1 的外延** | "地形压穿路面"在数学上不可能 | P2 ✅ |
| 剖面名/拓扑靠约定与人记 | 契约里固定 band 角色与参数单位/范围，越界即 `ValidateMap` 报错 | 规则从"人要记"变成"结构保证" | P0 ✅ |

## 4. v4 模型（现行契约）

### 4.1 三层

```cpp
// 1) 控制点：稀疏折点 → Hermite 样条 → 稠密弧长参数化（引擎 Resample）
struct CorridorPoint { Vec3 position; };
struct Corridor {
    std::string name;
    std::vector<CorridorPoint> points;   // ≥ 3
    std::vector<ProfileKey> profile;     // 关键帧，u 严格递增，≥ 1
    std::vector<Zone> zones;
    bool closed = true, terrainBlend = true;
};
std::vector<float> KnotFractions(const Corridor&);   // 折点弧长比例（工具与引擎共用）

// 2) 参数场：弧长 → 剖面参数（连续；插值是契约的一部分）
struct ProfileParams {                 // 字段顺序 = .rushmap blob 顺序
    float halfWidthL, halfWidthR;      // 沥青半宽（左 / 右）
    float lineWidth;                   // 边线宽（两侧同宽）
    float camber;                      // 路拱：中线 → 沥青边的高差
    float bankDeg;                     // 倾角（正数 = +lateral 侧下沉）
    float kerbWidth, kerbRise;         // 路缘石宽 / 相对边线外沿的抬高
    float runoffInnerL, runoffInnerR;  // 内侧缓冲宽（贴路缘）
    float runoffOuterL, runoffOuterR;  // 外侧缓冲宽（贴地形）
    float runoffDropInL, runoffDropInR;    // 内侧缓冲落差
    float runoffDropOutL, runoffDropOutR;  // 外侧缓冲落差
    float blend;                       // 与远景地形的过渡长度（米）
};                                     // kProfileParamCount == 16
struct ProfileKey { float u; ProfileParams params; };
ProfileParams ParamsAtFraction(const Corridor&, float u);   // closed 走廊循环插值

// 3) 横断面：唯一几何真源（连续，无网格）
constexpr int kBandCount = 9, kBandBoundaryCount = 11, kBandQuadCount = 10;
struct CrossProfile {
    float lateral[kBandBoundaryCount];   // 严格升序
    float dh[kBandBoundaryCount];        // 相对中线平面
    int material[kBandCount];
    bool valid;
};
CrossProfile EvaluateProfile(const ProfileParams&, const std::vector<BandDef>&);
ProfileValue SampleCrossProfile(const CrossProfile&, float lateral);
```

**横向带表是固定拓扑**（`bands.csv`，一张图一份）：从左外到右外恒为

```
runoff_l_outer | runoff_l_inner | kerb_l | line_l | asphalt | line_r | kerb_r | runoff_r_inner | runoff_r_outer
```

`BandDef{kind, material}` 只声明**角色顺序与材质**；实际横向位置全部由 `ProfileParams` 算出来。
作者想让某条带消失（pit 区间不需要外侧缓冲），就把该带宽度写成 0——边界连续收缩，不可能把别的带拖过去。
风险最高的那条断言在 `ValidateMap`：带数不是 9、角色顺序不对、材质越界，作者源直接失败。

高度公式（实现即契约，`src/core/profile.cpp`）：

```
slope   = tan(bankDeg)
dh(±hw) = -camber - slope·(±hw)                 // 沥青两边
line    接沥青平台坡度   kerb = line 外沿 + kerbRise（不折坡度：真路缘是独立的一块）
runoff  每层各自线性落到 (上层外沿 - runoffDrop{In,Out})
```

> **路缘为什么不折平台坡度**：v3 的 spawn 数据里路缘相对边线恒为 +4 cm，倾角变了它也跟着变高。
> 让它跟着平台坡度延伸，会在 8° 倾角的弯里把路缘拽下去 6 cm（实测拟合残差 0.22 m），
> 连带把缓冲带整体压低。P0 的升级拟合残差从 0.22 m 降到 0.0001 m 就是这一条。

### 4.2 曲面 → 网格 + 碰撞

**一次求值、两边消费**在 P0 做到的是横断面级（`Track::BandsAt` 一个函数出 11 个边界点），
P1 把它做到**细分级**：横向细分只算一次（`Track::Tessellate`），网格与碰撞消费同一份
`TrackCell`，谁也不再自己切——"两套细分规则必须一致"这条最易破的约定因此没有了存在的余地
（P0 里它还以 `kStripPlanarTwist` / `kSlabPlanarTwist` 两个必须相等的常量的形式活着）。

```cpp
CrossProfile Track::BandsAt(int corridor, float distance) const;   // 横断面（P0）
const std::vector<TrackCell>& Track::Cells() const;                // 细分格（P1，唯一）
const std::vector<SlabRun>& Track::Slabs() const;                  // 合并出来的静态体清单
```

一个 `TrackCell` = 带 `k` 的第 `slice` 片 × 样品段 `i→i+1`：四个世界坐标角点、自己那片
的面法线与扭转量、材质、UV。切几片只由一个误差常量决定：

| 常量 | 值 | 含义 |
|---|---|---|
| `kChordError` | 5 mm | 一格四个角的**扭转**上限（`a+d-b-c` 在法线上的投影）。发出去的平面到四个角的距离是它的一半 = 2.5 mm |
| `kSlabMaxLen` | 12 m | 合并块沿 u 的长度上限；实际长度由曲率、倾角渐变、带宽漂移决定（[§10](#10-为什么这次不会再重演)） |
| `kSlabBulge` | 0.10 m | 合并块的**横向超覆盖**预算：弯道里盒子摆直以后必然比这条带多盖一点 |

网格（`PushStripQuad`）在格内再按材质交替周期沿弧长切一刀取顶点色相位；碰撞
（`BuildCollision`）把同一条车道（走廊 × 带 × 切片）上首尾相接的格沿 u 并成长条盒。
四条判据，全部由上面三个数给出：

| 判据 | 罚的是什么 |
|---|---|
| `Span` | 块长 ≤ `kSlabMaxLen` |
| `Twist` | 累积扭转 ≤ `kChordError`（首尾两端定出来的平面上，中间那些横断面离开多少） |
| `Twist` | **纵向起伏** ≤ `kChordError`：合并跨过倾角/路拱的 smoothstep 渐变段时，等高横断面平移出来的四边形扭转是 0，可它沿 u 是弯的——只罚扭转罚不到它 |
| `Bulge` | 横向外鼓 + **边界漂移** ≤ `kSlabBulge`：盒子的横向尺寸取首尾两断面的并集，带宽沿 u 变的时候这个并集比本地那条带宽得多，多出来的部分仍然铺着这块盒子的平面 |

顶面取四角在法向上投影的**跨度中点面**（不是平均面）：刚性平面对四个角的最小最大残差
就是扭转的一半，只能在这个偏移上取到；平均面会让第四个角独自吃满扭转。

横向片数取**阶梯**（1/2/3/4/6/8/12/16/24/32…）而不是连续值：片数一变，这条带的全部
车道都得收尾；`ceil(扭转/kChordError)` 是连续量，在上海那张图上会在 18↔19 之间来回跳，
沿 u 的合并就白做了（实测一半的块死于"断开"）。

采样间距也归同一个预算管：`Resample` 除了中线的弦高（曲率），还按剖面参数相邻关键帧
的 smoothstep 二阶导算一个间距上限（拿 `kChordError` 的一半，另一半留给上面的扭转），
因为"路往哪拐"和"各条带沿 u 怎么变高"是两件事——测试赛道有一段路拱渐变被 4 m 间距
抹平了 3 cm，网格、碰撞、门禁全都跟着那 3 cm 走。

### 4.3 墙/护栏/标线 = 要素表

```cpp
enum class WallSide : uint8_t { Left = 0, Right = 1, Both = 2 };
struct WallSegment {
    int corridor; float u0, u1;      // 归一化弧长区间，u1 > u0
    WallSide side;
    float offset;                    // 该侧平台外沿**之外**的额外偏移（≥ 0）
    float height, thickness;
    int material;
};
```

- 墙是有**起止**的要素：pit 入口让墙结束，只需要把区间切两段，不存在"墙横穿路面"。
- **不跨收尾段**：闭环走廊上跨起终点的墙要写成 `[0, u1]` 与 `[u0, 1]` 两行，`u0 > u1` 是非法数据。
- 展开：`Track::ExpandWalls` 把要素按走廊弧长摊成逐样品条带（`WallStrip`），网格出 3 个四边形
  （内壁 / 外壁 / 墙顶），碰撞出 1 个竖直盒 —— **两边读同一份条带**。
标线也是要素（V4-P2）：

```cpp
enum class MarkingKind : uint8_t { Solid = 0, Checker = 1 };
struct MarkingSegment {
    int corridor; float u0, u1;            // 归一化弧长区间，u1 > u0，不跨收尾段
    MarkingKind kind;
    float lateral0, lateral1;              // 横向范围（米，相对中线）
    int material, material2;               // Checker 的第二色；-1 = 同色
};
```

- 与墙共用同一套**按段归属**的展开（`SegmentRangeFor`）：段中点落在区间里就算这一段。
  要素两端按弧长精确裁剪——1.2 m 的起跑格不会整整占掉一个样品段（4 m）。
- 高度读 `BandsAt`：倾角/路拱下标线贴在它所在的那块表面上。v3 的 `DrsLine` 是沿
  `sample.right` 一横 + `kUp*0.02`，8° 倾角里线两端高差 2 m 以上。
- 横向范围写入时按"该区间内所有剖面边界的并集"钳一次：作者可以写"整条路宽"，但画不出路面。
  门禁 `markings: stay on the drivable surface` 查的就是这条（带宽沿 u 收窄时最窄那段最容易越界）。

### 4.4 地形 = 外延

整张地图只有**一个表面函数**（V4-P2）：

```cpp
struct SurfacePoint {
    float height;      // 世界高度
    int material;      // 剖面外 = 该侧最外带的材质（草地/砂石也是材质）
    int corridor;      // 覆盖该点的走廊（-1 = 只有作者地形）
    float lateral, blendT;
    bool onProfile;    // 是否落在某条走廊的剖面范围内
};
SurfacePoint Track::SurfacePointAt(const Vec3& worldPos, int corridorId = -1) const;
```

| 区域 | 高度 | 说明 |
|---|---|---|
| 剖面范围内 | 剖面本身（`SampleCrossProfile`） | 与网格、碰撞同一份 `CrossProfile` |
| 外沿之外 | **解析外延**：继续该侧最外那条带的坡度（向上钳平） | 不再有 P0 的"一圈平肩 + smoothstep" |
| 外沿外 `blend` 米之后 | smoothstep 交给作者地形（`terrain.csv`） | 地形降级为**远景雕塑** |
| 网格用（`TerrainHeightAt`） | 平台内 = 表面 − `kTerrainShell` 0.20 m；平台外 = 表面 − `kTerrainApronDroop` 0.02 m | 前者防止网格与路面抢 z，后者防直边以毫米级顶到路面 |

为什么不是"最近样品"就够了：一个点在弯道外沿外 0.25 m 处，它与**另一条直道**样品的横向偏移
可能比与自己的还小。所以 `TerrainRef` 带 `forward` 与 `cover`（≈ 相邻样品间距 × 0.75）：
只有"贴着这条边"的样品才有资格给这个点当基准或天花板。用"横向偏移"当唯一判据时，几百米
外的直道样品横向偏移也是 0，会把全图最低的平台当成这里的天花板（实测把 5 m 高架旁的地面
压到 −0.12 m）。

### 4.5 作者源（v4）

```
assets/maps/<map>/
  centerline.csv            # x, z, y, corridor, closed, terrain_blend[, lap_line_m]
  profile.csv               # corridor, u, key=value ...（关键帧，逐参数继承）
  bands.csv                 # role, material（9 条，顺序即契约；可选，缺省用内置表）
  walls.csv                 # corridor, u0, u1, side, offset, height, thickness, material
  materials.csv             # 不变（id 为键，索引按顺序）
  markings.csv              # corridor, u0, u1, kind, lateral0, lateral1, material[, material2]
  zones.csv / props.csv / props/<proto>.obj / terrain.csv / environment.csv                # 不变
  lap_reference.csv         # season, window_lo_s, window_hi_s, pole_s, source（圈速标尺）
```

`lap_reference.csv` 是**门禁阈值**，不是物理输入：`apex-rush --lap-sim` 与
`tools/lap_sim.py`（独立实现）都读这一份，判"这个几何 + 这台车应该跑多少"。杆位是
真车在这条赛道上的事实，窗口是"模型允许差多少"的声明，两者都属于标尺。写在两边
代码里就是两份真源（改一处漏一处，同一个剖面会得到不同的 PASS），所以做成数据。
缺文件时 `--lap-sim` 直接 FAIL —— 没有标尺就不能声称标定过。

`markings.csv` 是要素表（与 `walls.csv` 同一套区间语义，V4-P2）：`kind` 只有 `solid`
（单色横带）与 `checker`（起跑格，横向按约 0.55 m 一格交替 `material` / `material2`）；
`u1 > u0`、不跨收尾段；`lateral0/1` 是米（相对中线），会被钳到该区间的剖面范围内。

`centerline.csv` 的后三列是**走廊级标量**，只在某条走廊的第一行生效：
`closed`（默认 1）、`terrain_blend`（默认 1）、`lap_line_m`（默认 0）。

```csv
0.000,0.000,8.600,main,1,1,5133.63
0.002,10.000,8.606,main,1,1
```

`lap_line_m` 是**计时线（起终点线）在该走廊弧长上的位置**，与 `u=0` 无关：
`u=0` 只是参数原点，计时线是赛道上的一个物理特征（真实赛道也有独立的起终点线
对象）。0 = 线在原点（老地图的行为）；写非 0 就等于声明"越过原点不算一圈"。
引擎侧只有一处实现：`Track::LapLine / LapDistance / CrossedLapLine`，越线、圈时、
HUD 进度、发车格、遥测距离轴全部读它。**跟线绑定的东西必须一起搬**（棋盘格标线、
发车灯架、发车格），否则线在 A 处、装饰在 B 处 —— 上赛就是这么偏了 312 m 而全绿
的（`docs/lap-sim-trace.md` §2）。`apex-tests --drive-test` 里有一条
`laps: the checker band is painted on the lap line` 专门守这件事。

```csv
main,0.0000,0.0003,checker,-7.5,7.5,marking,marking_dark
```

`profile.csv` 的每行是**关键帧**：只写要改的参数，其余继承上一行；未指定走廊写 `main`。

```csv
main,0.000,half_width_l=7.25,half_width_r=7.25,line_w=0.25,camber=0.0967,kerb_w=0.8,kerb_h=0.04,runoff_in_l=12,runoff_in_r=12,runoff_drop_in_l=0.14,runoff_drop_in_r=0.14
main,0.3099,bank_deg=2
main,0.3199,bank_deg=4
```

- 14 个可写键：`half_width_l half_width_r line_w camber bank_deg kerb_w kerb_h
  runoff_in_l runoff_in_r runoff_out_l runoff_out_r runoff_drop_in_l runoff_drop_in_r
  runoff_drop_out_l runoff_drop_out_r blend`（`blend` 通常不用写）。
- 倾角 0° → 8° 只需要两行，中间自动连续——**不再有折痕**。
- `bands.csv` 的角色名必须逐个对齐上面那 9 个名字，错一个就报错（这类错只有靠名字才能早发现）。

## 5. 与 v3 数据的关系

- **运行时不读 v3**。`LoadMapFromFile` 只接受 `format_version == 5`（v4 模型的 blob 版本；
  P2 改标线布局时从 4 升上来）；读到别的版本直接报错并在 stderr 指出怎么办。
  **不留双读路径。**
- `mapconv` 只接受 v4 作者源；目录里只有 `track.csv`/`sections.csv` 时明确报错。
- 一次性升级：`mapconv --upgrade <v3_dir> <v4_dir>`。规则：
  - 每条具名断面折线**投影**成一组 `ProfileParams`（沥青段定半宽、两条边线定拱度与倾角、
    路缘段定 `kerb_w/kerb_h`、往外走的路缘外段定缓冲层宽与落差、第一段 `wall` 定墙的厚度）；
  - 折点弧长比例由 `KnotFractions` 给出（**工具与运行时用同一个函数**，否则关键帧会落在错的位置）；
  - 连续相同的断面合成一个关键帧；连续相同的断面区间合成一行 `walls.csv`；
  - v3 的 `start_finish/drs_line/sector_line` 翻成要素行（`u1 = u0 + 长度/圈长`），其余
    `materials/zones/props/terrain/environment` 原样复制。
- **拟合残差是工具的门禁**：主赛道 ≤ 0.05 m、支路 ≤ 0.25 m，超限即失败并打印 top3 与最差横向位置。
  实测：test_circuit 主赛道 0.0009 m、shanghai_p0 主赛道 0.0001 m、pit 支路 0.217 m
  （pit 折线里那条 0.4 m 宽的"线"其实是 0.22 m 的斜坡肩，参数场不表达它；护栏基座按墙要素处理，
  这块形状变化不影响可驶表面 —— 见 [§11](#11-交付记录p0--p1--p2--p3--p4--p5) 的欠账）。

## 6. 工具链

| 工具 | 现状 |
|---|---|
| `mapconv` | v4 作者源 → `.rushmap`（`format_version 5`）；往返逐字段比对（带表/关键帧/墙/标线全比） |
| `mapconv --verify` | `ValidateMap` + prop 内外翻 + **墙不压可驶表面**（逐要素 9 个采样点） |
| `mapconv --upgrade` | v3 作者源 → v4 作者源 + 拟合残差报告（主赛道 0.05 m / 支路 0.25 m） |
| `mapconv --preview` | 确定性 SVG：中线、平台外沿、**墙线**、标线、props、走廊重叠标红；**细分误差着色**（V4-P3，读引擎的 `Cells()`，按"这段切几片"从绿到红，并打印"最多 N 片/格"） |
| `mapimport` | GeoJSON/KML 中心线 → **v4 作者源**（`--profile default|narrow` 选参数预设，V4-P3）；不再产 v3、不再要求 `--upgrade` |
| `make_*.py` | 直接产 v4 作者源（V4-P3）；生成的剖面参数就是作者意图，不再经拟合器 |
| `--dump-scene` | 不变（视觉回归的离线入口） |

## 7. 门禁

沿用 v3 全部（绕序、prop 内外翻、地形穿透、折线平滑度、进度精度、闭环收尾段、pit 走廊、
多层走廊、mapconv 往返/verify/preview），新增（`src/main.cpp` `RunProfileFieldTest`）：

| 门禁 | 内容 | 实测 |
|---|---|---|
| `profile: every sample has a valid cross profile` | 每个采样点的 `BandsAt` 都 `valid` | 1056 / 796 点 |
| `profile: band edges never cross` | 11 个边界沿弧长非降（带被拖到别处即失败） | 0 |
| `profile: half width is continuous` | 半宽沿弧长 ≤ 0.30 m/m | 0.0159 |
| `profile: bank angle is continuous` | 倾角 ≤ 1.00 °/m | 0.2517 |
| `profile: kerb width is continuous` | 路缘宽 ≤ 0.20 m/m | 0 |
| `walls: every wall element expands into geometry` | 要素数 = 展开条带数 | 2 / 4 |
| `walls: adjoining elements share the boundary segment` | 首尾相接的两行墙必须共用边界**段**（按样品归属会让每行末尾丢一段，护栏就成了断续方块） | 0 |
| `walls: never inside the drivable surface` | 墙内壁在**该侧**可驶表面之外 | 0 |
| `tessellate: every cell is within the twist budget` | 每个细分格的四角扭转 ≤ `kChordError` | 0（最大 5.0 mm） |
| `tessellate: analytic surface within the chord budget` | 拿**解析剖面**（`ParamsAtFraction` + `EvaluateProfile`，完全不经过采样）在格内 9 点求值，到碰撞块顶面（跨度中点面）≤ `kChordError` | 4.6 / 4.3 mm |
| `slab: no static body exceeds kSlabMaxLen` | 每块长度 ≤ `kSlabMaxLen` | 0 |
| `slab: every body is closed by a limit` | 每块都由某条判据收尾；车道末尾之外出现 `None` 就说明合并没有真的在并 | 0 |
| `slab: merging removes at least 15% of the static bodies` | 和"每样品每带一块 + 按扭转竖切"的 P0 排布比 | −48% / −29% |
| `section: collision matches ProfileAt` | **每条走廊** × 每条带的各自中点（退化带跳过；打到墙、打到并排走廊更高的面都不算） | 5.1 mm / 10.0 mm（原来只扫主走廊沥青里 3 点：上海外圈 12 m 缓冲带从来没被验证过） |
| `steering changes heading` / `steer +1 turns right` | `steer=+1` 头 **0.15 s** 的偏航符号（原来读 1 s：那时车已 76 km/h 冲进砾石带，读到的是碰撞怎么解出来的） | −1.73° / +0.03 |
| `terrain: the mesh never rises above the road` | 复刻 10 m 地形网格，逐三角形采样比对路面（顶点压在剖面下不代表三角形也压得住） | 0（曾 14 点 / 0.22 m） |
| `mapconv --verify: 网格必须闭合` | prop 原型每条无向边两个方向用量相等（缺面/绕序反了都会破） | house 曾缺两块山墙 → 10 条开放边 |
| `markings: every marking element expands into strips` | 标线要素确实展开成条带 | 25 个采样点 / 图 |
| `markings: stay on the drivable surface` | 每条标线的每个采样点都落在剖面范围内（带宽沿 u 收窄时最窄那段最容易越界） | 0 |
| `terrain: apron meets the platform edge (no step)` | 外沿外 1 m 的地面只允许"最外带自身坡度 × 1 m + `kTerrainApronDroop` + 6.5 cm 余量" | 0 / 424·266 个外沿采样 |
| `surface: outside the platform resolves to terrain` | 平台外必须由表面函数给答案（不再返回 −1） | 2797 / 1784 个探针 |
| `surface: one function for road, apron and terrain` | `SurfacePointAt` 与 `ProfileAt`/`TerrainHeightAt` 一致 | 0.0000 m |
| `environment: renderer receives the map's sky` | `BuildMeshes` 把地图那份 `Environment` 交给渲染端（夹具用非缺省天光） | PASS |
| `environment: missing environment.csv falls back to DefaultEnvironment` | 兜底是同一个 `DefaultEnvironment()`，不是后端另写一份 | PASS |
| `winding: horizontal faces point up` | **现在覆盖护栏顶面**：夹具带一道 `side=Both` 的墙，两侧顶面都必须朝上（P5 之前夹具里一道墙都没有，"一侧顶面朝下被剔除"一直没人查） | 朝下 0（修复前 lateral<0 一侧 1304 个） |
| `pit: pit lane meets the main track edge` | 维修道右沿与主赛道让出缓冲后的左沿必须共边：横向 ≤5 cm、高度 ≤5 cm | 45 个样品 / 0 不共边（改之前横向 6.1 m、高度 0.043 m） |
| `pit: the entry mouth is open (no wall across it)` | 从主赛道中线朝 pit 侧打横向射线：入口开口处第一个墙面必须远（越得过整条维修道） | 18.90 m（门限 12） |
| `pit: a wall separates the lane from the track` | 同上，维修中段第一个墙面必须就在主赛道左沿 —— 即"维修道被隔离墙隔开" | 8.30 m（门限 10） |

P4 之后仍缺的门禁：天光只有"数据到了渲染端"是可断言的，**颜色与雾的观感只能上屏看**
（见 [track-v4-testplan.md](track-v4-testplan.md) §2.4）。

## 8. 明确不做

- **可视化参数编辑器**：`--preview` 只读。
- **运行时地形雕刻 / 道路动态变形**：赛道是烘焙资产。
- **真实颠簸与脏线**：需要轮胎-路面状态耦合，不做。
- **v3 运行时兼容**：只提供一次性 `--upgrade`，`.rushmap` 不双读。
- **通用场景图 / ECS**：地图是静态数据，要素表 + 原型够用。
- **天空盒贴图**：先渐变 + 雾 + 方向光（Environment 那一期）。
- **逐带独立材质/形状的任意拓扑**：带表恒定是 v4 的立身之本；表达不了就换带表（改 `bands.csv`），
  不是在剖面里加折点。

## 9. 分期

| 期 | 内容 | 交付判据 | 状态 |
|---|---|---|---|
| **V4-P0** | 契约 + `MapData` v4 + 作者源 + `--upgrade` + `mapconv` 往返 + 横断面双消费 | 两张旧图升级后 `--verify` 绿；往返逐字段相等 | ✅ 已交付 |
| **V4-P1** | `Tessellate`（沿 v 细分 + 碰撞块沿 u 合并）+ 门禁（误差上界 / 静态体预算） | 细分误差 ≤ 2.5 mm（`kChordError` 的一半）、静态体比 P0 排布至少省 15% | ✅ 已交付 |
| **V4-P2** | 标线要素表 + 地形外延 + 查询面收敛到 `SurfacePointAt` | pit 入口无横穿、T1 无波纹（真机目检）+ 地形穿透门禁绿 | ✅ 已交付 |
| **V4-P3** | 工具链：`--preview` 误差着色、`mapimport`/`make_*.py` 直产参数场 | 预览能指出细分不足的位置；生成脚本不再产 v3 | ✅ 已交付 |
| **V4-P4** | 真上海导入（5.451 km / 16 弯）+ Environment | 真图可开、光照与天空来自同一份 `Environment` | Environment ✅；**真图数据待作者提供**（通路已跑通） |
| **收尾** | 删 v3 作者源痕迹、`--upgrade`、`sections.csv` 相关文档 | 仓库里搜不到 v3 断面引用 | 条件未到（见下） |

**收尾为什么还没做**：`--upgrade` 目前是**唯一**能吃掉 v3 作者源的入口，而真上海最可能就是以
v3 源或 GPS 轨迹的形式进来（前者走 `--upgrade`，后两者走 `mapimport`）。先删它，等于在拿到真图
之前把一条退路关掉；而 `docs/track-v3.md` 作为历史文档也不该跟着一起抹掉。所以收尾排在
"真上海可开"之后，一条命令就能做（删 `tools/mapconv/upgrade.cpp` 与 §5 的升级段）。

## 10. 为什么这次不会再重演

v3 的规则是**人要记的约定**："混合只跨一个样品"、"网格与碰撞的细分规则必须完全一致"、
"地形不能压穿路面"。三条都被破过，因为约定不写在类型里。

v4 把它们变成**结构的性质**：

| 曾经被破的约定 | v4 的结构保证 | 门禁 |
|---|---|---|
| 两套几何必须一致 | 只有一套横断面，网格与碰撞都读 `BandsAt` | `section: collision matches ProfileAt` |
| 剖面拓扑必须一致（否则墙横穿路面） | 带表固定，参数只移动边界；墙是独立要素 | `band edges never cross` + `walls: never inside…` |
| 过渡必须跨一个样品 | 参数是弧长的连续函数（`profile.csv` 关键帧） | `half width / bank / kerb is continuous` |
| 地形不能压穿路面 | 地形就是表面函数在 \|v\|>1 的外延（同一个 `SurfacePointAt`） | `terrain: never pokes through` + `surface: one function…` |
| 标线画在路面上 | 标线是要素，高度读 `BandsAt` | `markings: stay on the drivable surface` |
| 天光只有一份 | `Environment` 由地图给、`DefaultEnvironment()` 兜底，渲染端没有第二个真源 | `environment: renderer receives the map's sky` |
| 静态体数量要控制 | 由 `kChordError` 与曲率/倾角渐变决定，且有预算门禁 | P1 ✅ |

## 11. 交付记录（P0 / P1 / P2 / P3 / P4 / P5）

> **P0–P7 的几何结构正在被判死**（2026-12，用户真机反馈）：渲染、碰撞、接触各自一份几何，
> 导致"看着有棱角、开上去是另一回事"、轮胎没有碰撞体积、转弯边缘"悬空"。重做方案见
> [track-surface-rework.md](track-surface-rework.md)，禁则见 [never-again.md](never-again.md)。
> 本文 P0–P7 的**参数场与作者源部分继续有效**；"碰撞用合并刚性平板""按格一个法线"这些
> **实现方式作废**。

**改了什么**

- `rush-engine`：`core.cppm` 删 `ProfilePoint/CrossSection/CorridorSample.section`，换成
  `BandKind/BandDef/ProfileParams/CrossProfile/ProfileKey/CorridorPoint/WallSegment`；
  新增 `src/core/profile.cpp`（`DefaultBands/EvaluateProfile/SampleCrossProfile/ParamsAtFraction`）；
  `map_io` 升到 `format_version 4`（v3 文件直接拒绝；P2 改标线布局后是 5）、`map_csv` 改读 v4 作者源、
  `map_validate` 加带表/参数/墙的校验；`track.cppm`/`track_model.cpp` 换成分参数场采样 +
  `BandsAt` + `ExpandWalls`；`geometry.cpp`/`collision.cpp` 改为读 `BandsAt` 与 `WallStrip`。
- `tools/mapconv`：新增 `--upgrade`（v3 → v4，含拟合器与残差门禁）、`--verify` 加墙门禁、
  往返比对覆盖带表/关键帧/墙；`tools/mapimport` 的提示改成两步走。
- `assets/maps/*`：作者源换成 v4（189 / 126 个控制点、157 / 22 个关键帧、378 / 42 行墙）。
- `src/main.cpp`：两个地图夹具（绕序、多层走廊）改用参数场；新增 `RunProfileFieldTest`；
  "转向是否生效"从卡幅度改成卡方向（幅度是抓地力的事）。

**门禁实测**（本机，RPC 1.4 s / qu3e 21.1 s / nudge 172.9 s，三后端 0 failures）

| 项 | test_circuit | shanghai_p0 |
|---|---|---|
| 升级拟合残差（主赛道） | 0.0009 m | 0.0001 m |
| 断面样品 / 半宽变化率 | 1054 / 0.0159 m·m⁻¹ | 784 / 0.0000 m·m⁻¹ |
| 倾角变化率 | 0（无倾角） | 0.2517 °·m⁻¹ |
| 墙要素 → 条带 | 378 → 378 | 42 → 42 |
| 墙内壁越界 | 0 | 0 |
| 碰撞 vs 剖面（门禁） | PASS | 0.0035 m |
| 折线转角 / 进度误差 | 2.60° / 0.0000 m | 2.57° / 0.0001 m |
| 走廊重叠（preview） | 0 | 0 |

### V4-P0.1（真机反馈后的补丁轮，同属 P0）

四条上屏反馈，都是 v4 换机制时漏掉/新引入的：

| 症状 | 根因 | 修法与证据 |
|---|---|---|
| 弯道外侧草地浮在路肩上 | 地形高度基准是"该横向偏移处的剖面高度"，路缘台阶/缓冲带坡度变化是折点，10 m 网格的直边从折点上方切进路面 | 基准改成剖面最低点；网格 25→10 m；薄壳 0.10→0.20 m；外沿外一格平肩。新增网格级穿透门禁，上海 14 点/0.22 m → 0 |
| 弯道里护栏一段一段断开（测试赛道几乎整圈） | 墙按**样品**归属展开，相邻两行各丢最后一段；测试赛道 189 行墙 = 189 个缺口 | 改成按**段**（段中点落在谁的区间）归属；升级器再把首尾相接、参数相同的行**按侧**合并（378 行 → 2 行）。门禁 `adjoining elements share the boundary segment`；网格级拓扑核对：墙三角形单次使用边 = 0（完全连续） |
| 屋顶只能看到一侧、两侧没有 | `house.obj` 缺两块山墙三角（也有底面），从侧面看是个洞；另：OBJ 没有 `vn`，loader 一律填 (0,1,0)，坡屋顶按"朝上"着色，看着像一块平板 | 补上山墙与底面；loader 对缺 `vn` 的面按 Newell 法算法线（平面着色）；`--verify` 新增闭合性门禁（开放边/同向重复边），旧数据 10 条开放边 → 0 |
| 路肩颜色变化快慢跟着曲率走 | 颜色按**样品**取相位并烘进顶点，一格一色 → 条纹周期跟着自适应采样间距变 | 每个格沿弧长按 `altPeriod` 切开再取相位。实测条纹沿弧长中位数 = 2.0 m（材质周期），不再是 1.5/3/4/6 m 的采样间距倍数 |

护栏"没贴图但有厚度"：整条赛道的表面都是顶点色 + 材质表，没有贴图；墙的 0.6 m 厚度是
v3 就有的（缓冲带外沿 → 墙带宽度），现在连续了才看得出是"一块一块的混凝土"。给墙材质加了
8 m 一块的板块色差（与路肩同一个交替机制），近看能读出分块。

**已知欠账（按分期消化，不是遗忘）**

1. ~~碰撞块未合并~~：P1 已做（见下）。
2. ~~地形仍是薄壳 + blend~~：P2 已改成表面函数的解析外延；`terrain.csv` 现在只是远景雕塑。
3. ~~标线仍是 v3 的 `Markings` 表~~：P2 已并进要素表。
4. **pit 支路折线的斜肩表达不了**：拟合残差 0.217 m，不压在可驶表面上，但那条 0.22 m 的
   斜坡肩在 v4 里变成"墙直接立在路缘外沿"。要还原就得在 `profile.csv` 里手工重画 pit 的剖面。
5. **`make_shanghai_p0.py` / `make_test_track.py` / `mapimport` 仍产 v3 作者源**：
   现在必须多走一步 `--upgrade`（P3 改成直产参数场）。
6. ~~P5 Environment（天空只是清屏色、无雾/方向光）~~：P4 已接（见下面的 P4 交付记录）；
   L3 的 pit 限速规则仍未接。

### V4-P1（细分与静态体）

**改了什么**

- `rush-engine` 契约：`TrackCell`（带 × 切片 × 样品段）、`SlabRun`（合并出来的静态体）、
  `SlabLimit`（收尾原因），三个常量 `kChordError` 5 mm / `kSlabMaxLen` 12 m /
  `kSlabBulge` 0.10 m；`Track::Tessellate` + `Cells()` / `Slabs()`。
- 横向细分**只算一次**：网格（`PushStripQuad`）与碰撞（`BuildCollision`）消费同一份
  `cells_`，两个构建器里各自那份扭转切分与两个必须相等的常量被删掉。
- 碰撞块沿 u 合并，四条判据（长度 / 累积扭转 / 纵向起伏 / 横向外鼓+边界漂移）；
  顶面取跨度中点面；横向片数走阶梯。
- `Resample` 增加剖面场的采样间距上限；`MeshChunker::Reserve`。
- `src/main.cpp`：两组新门禁；`section: collision matches ProfileAt` 扩到每条走廊 ×
  每条带中点；转向门禁改读头 0.15 s 的偏航符号。

**门禁实测**（本机，两张图 × 三后端 0 failures：rpc 2.5 s / qu3e 12.1 s / nudge 86.3 s）

| 项 | test_circuit | shanghai_p0 |
|---|---|---|
| 细分格 / 最多切几片 | 11007 / 6 | 9756 / 24 |
| 最大扭转 | 5.0 mm | 5.0 mm |
| 解析曲面 vs 碰撞面 | 4.6 mm | 4.3 mm |
| 碰撞 vs 剖面（每条带 × 每条走廊） | 5.1 mm | 10.0 mm |
| 静态体（P0 排布 → 现在） | 12975 → 6786（−48%） | 10608 → 7547（−29%） |
| 平均块长 / 每 10 m 块数 | 7.14 m / 17.4 | 4.63 m / 26.6 |
| 断面样品 | 1056 | 796 |

`--drive-test` 的墙钟时间：qu3e 19.0 → 12.1 s、nudge 159 → 86 s（静态体的数量与包围盒都变了，这里是实测净值）；rpc 2.1 → 2.5 s，在噪声范围内。

### V4-P1.1（本轮顺带修掉的——都是"门禁看不见"的那一类）

| 隐患 | 根因 | 修法与证据 |
|---|---|---|
| 路拱渐变被采样抹平 3 cm | 自适应采样只按**中线曲率**定间距，"各条带沿 u 怎么变高"没人管：参数在相邻关键帧之间是 smoothstep，二阶导最大 6ΔP/U² | `Resample` 按剖面场的二阶导再算一个间距上限（拿 `kChordError` 的一半）。上海解析曲面误差 8.0 → 4.3 mm |
| 图元跨块产生垃圾三角形 | `MeshChunker::Push` 在写四边形的第 2 个顶点时可能触发分块：前 2 个留在旧块、返回的索引又从 0 开始 | 新增 `Reserve`，写图元之前先占位（`PushQuad` 4 个、墙面 8 个） |
| 外圈缓冲带的碰撞面**从来没被验证过** | `section` 门禁只扫主走廊沥青里 3 个横向位移（0, ±0.3 半宽）；上海外侧 12 m 缓冲带、整条 pit 都没进过门禁 | 改成每条走廊 × 每条带的各自中点；退化带（宽度 0 = 那条带不存在）跳过；打到墙、打到并排走廊更高的面都不算。样本 690 → 2796/5051 |
| 转向门禁测的是撞车 | 读 1 s 后的朝向，那时车已 76 km/h 冲出沥青在砾石带上蹭护栏（原注释就写了"plows the car into the barriers, which garbles the heading"） | 读头 0.15 s 的偏航符号：实测两版车在进这一秒前的车况完全一致（20.98 vs 20.99 m/s、横向 −5.312 m、四轮载荷差 0.1%），一秒后 −6.4° vs +11.9° 差的全是碰撞解算 |
| 合并块中间矮 4.9 cm | 合并跨过倾角/路拱渐变段时，中间横断面沿 u 是弯的，而"扭转"只罚四条边合不拢（等高横断面平移出来的四边形扭转是 0） | 加"纵向起伏"判据（中间各横断面到顶面的距离 ≤ `kChordError`） |
| 合并块的平面铺到隔壁带上 | 盒子的横向尺寸取首尾两断面的并集，带宽沿 u 变的时候比本地那条带宽得多 | 加"边界漂移"判据（两侧边界沿盒子横向的位移 ≤ `kSlabBulge`）。上海起步区那处 4.9 cm → 1.0 cm |

**已知欠账（P1 之后）**

1. **"静态体 ≤ 1 块 / 10 m"没做到，而且用这条路线做不到。** 把 `kChordError` 放宽到 1 cm
   能让块数掉到 3.8k，但真车行为直接变了（上海转向门禁从 −6.4° 翻到 +11.9°，进转向前的
   车况一致，差的就是路面那 1 cm 起伏）。**碰撞面精度不能拿去换块数**，5 mm 是底线；
   想再降一档得换掉"盒子"这个原型（凸包/三角汤），不是调这个数。
2. **沿 u 合并的收益被几何卡住**：上海的 3240 块死于"累积扭转"（8° 倾角渐变），2114 块
   死于"切片数变了/车道断开"。前者是几何；后者是阶梯的下界，要再省得先解决"片数一变
   整条带收尾"这个机制。
3. **横向超覆盖 0.10 m**：弯道里合并块的横向尺寸按外鼓量撑出去，路沿外侧最多有 0.10 m
   的"不可见"碰撞面（宁可多盖，不能留缝——缝里轮子会掉到 2.5 m 下的安全平面）。
4. **墙也不吃这个预算**：墙的碰撞面就是车会撞到的面，撑宽等于让护栏往路面里长，所以墙的
   外鼓/漂移预算只是 `kChordError`，弯道上墙块更短（测试赛道 1036 块里大半是墙）。

### V4-P2（标线要素表 + 地形外延 + 唯一表面函数）

**改了什么**

- 标线从"主走廊上的比例点 + 宽/长两个魔法参数"换成**要素表**：`MarkingSegment{corridor,
  u0, u1, kind, lateral0, lateral1, material, material2}`；与墙共用 `SegmentRangeFor` 的
  按段归属，两端按弧长精确裁剪；几何高度读 `BandsAt`（倾角下不再悬空）。
- 地形从"薄壳 + 一圈平肩 + smoothstep"换成**表面函数的解析外延**：`Track::SurfacePointAt`
  成为整张地图唯一的表面函数（剖面内 → 外延 → 作者地形），`TerrainHeightAt` 是它的网格版，
  `SurfaceAt`（查不到就返回 −1）被删除。`TerrainRef` 增加 `forward/cover/edgeLat/edgeDh/slope`。
- `markings.csv` 换成要素格式；`.rushmap` 升到 `format_version 5`；`DefaultMaterials` 增加
  `marking` / `marking_dark`；`--upgrade` 把 v3 标线翻成要素行。
- 新增 5 条门禁：标线展开 / 标线不越界 / 外沿无台阶 / 平台外有答案 / 三种情况同一个函数。

**门禁实测**（两张图 × 三后端 0 failures：rpc 3.5 s / qu3e 12.5 s / nudge 82 s）

| 项 | test_circuit | shanghai_p0 |
|---|---|---|
| 标线采样点 / 越界点 | 25 / 0 | 25 / 0 |
| 外沿采样 / 有台阶 | 424 / 0 | 266 / 0 |
| 地面在路面下至少 | 0.200 m | 0.200 m |
| 网格顶出路面 | 0 | 0（改之前 43 点 / 2 mm） |
| 表面函数探针 / 最大不一致 | 4456 / 0.0000 m | 2792 / 0.0000 m |

**顺带揪出的真问题**（都是"只比横向偏移"引起的）：

1. **"最近样品"不是对的基准**：弯道外沿外 0.25 m 的点，它与另一条直道样品的横向偏移可能更小。
   → `TerrainRef.cover`（≈ 相邻样品间距 × 0.75）+ `forward`。
2. **天花板取错了对象**：站在平台外侧时，路自己的最低点（再减 20 cm 薄壳）不是天花板——
   那正是 P0 那圈 20 cm 台阶。→ 天花板只在"这个点确实在某块平台下面"时生效。
3. **过渡要等跨过一格**：网格的直边跨在外沿上时，若顶点已经在往远景爬，三角形会以毫米级
   顶到路面（实测 3 点 / 2 mm）。→ 过渡从外沿外一格开始 + `kTerrainApronDroop` 2 cm。

**已知欠账（P2 之后）**

1. **pit 斜肩 0.217 m**：v3 折线里那条 0.4 m 宽的"线"其实是 0.22 m 的斜坡肩，参数场的
   `line_w` 表达不了。不压在可驶表面上；要还原得手工重画 pit 的 `profile.csv`。
2. **起跑格整体前移 0.6 m**：要素是区间（`u1 > u0`，不跨收尾段），不能再"以 u=0 为中心"。
3. **外沿的 ±0.2 m 采样不确定度**：外沿按插值剖面算、地形按离散样品算，弯道上两者差
   ±0.2 m，因此外沿门禁的探针放在外沿外 1 m（而不是贴着外沿）。

### V4-P3（工具链）

- `--preview` 增加**细分误差着色**：读引擎自己那份 `Cells()`（新增 `Track::BuildTessellation`：
  只重采样 + 细分，不造物理世界），按"该样品段需要切几片"从绿到红画在中心线上，并打印
  "最多 N 片/格、M 个样品段 >3 片"。实测 test_circuit 最多 6 片、shanghai_p0 最多 24 片，
  与 `tessellate` 门禁里的数字一致。
- `make_test_track.py` / `make_shanghai_p0.py` 直产 v4 作者源（关键帧 u 用引擎同一套
  `KnotFractions`）；`mapimport` 直产 v4（`--profile default|narrow`），提示里不再要求
  `--upgrade`；`make_import_fixture.py` 改读 `centerline.csv`。
- 几何等价实测（同弧长 4001 点 × 11 个带边界 vs `--upgrade` 的基线）：测试赛道横向 ≤ 1.05 mm /
  高差 ≤ 0.04 mm，上海横向 ≤ 1.54 mm / 高差 ≤ 3.5 mm（camber 0.0967 → 0.10 的差别）。
- 全链路实测：GeoJSON（2291 m 环形、123 点）→ `mapimport`（59 折点）→ `mapconv` →
  `--verify` OK。

### V4-P4（天光；真图数据待作者）

- `IRenderer::SetEnvironment`；`NullBackend` 记下来给门禁读；`RaylibBackend` 真正上身：
  `BeginFrame` 画 `sky_top → sky_bottom` 渐变（原来是一句写死的 `ClearBackground`）、
  方向光/强度/环环境色从 `Environment` 推给 lit 着色器、两个着色器都加距离雾
  （顶点色路径用新增的 `kColorShader`，**只加雾不打光**：路面颜色是烘在顶点里的，给竖直的
  墙打方向光会黑掉一半）。着色器编译失败时明确打一行 stderr。
- `core` 新增 `DefaultEnvironment()`（= P4 之前写死在渲染后端的那套"午后晴"）；
  `Track::BuildMeshes` 把地图那份交给渲染端；两条门禁断言"数据确实到了渲染端"。
- **真上海**：导入通路已跑通并有实测，但**赛道数据不在仓库里**，不虚构一份"看起来像上海"的
  几何。需要作者提供 GeoJSON / KML / GPS 轨迹（或 v3 作者源），见
  [track-v4-testplan.md](track-v4-testplan.md) §5。

### V4-P5（真机反馈后的补丁轮：护栏顶面 + 维修区入口）

| 症状 | 根因 | 修法与证据 |
|---|---|---|
| 只有一侧护栏看得到顶面 | `PushQuad` 的约定是"a→b 沿 +right、a→c 沿 +forward"才朝上，而墙顶面按"从内侧到外侧"发；内外方向在一侧恰好是 +right、另一侧是 −right，于是有一侧顶面法线朝下被背面剔除 | 顶面改成按**横向从右到左**发，两侧都朝上。证据：`--dump-scene` 导出整场网格后按细长水平面统计，修复前 lateral<0 一侧 1304 个朝下 / 另一侧 0，修复后 15581 朝上 / 0 朝下 |
| 绕序门禁为什么没抓到 | 它的夹具里**一道墙都没有**（只查条带/树/地形） | 夹具加一道 `side=Both` 的墙；门禁失败时打印"朝下的面在左墙还是在右墙" |
| 维修区"护栏收窄但没有入口" | ① `profile.csv` 只在 pit 段开头落 `runoff_in_l=0`，而相邻关键帧之间是 smoothstep → 0 一路插值回 12，pit 中点的主赛道左沿从 −8.3 撑回 −14.5，把维修道右半边埋进缓冲带；② pit 中心线比"边对边"多偏 0.1 m，两条沿高度差 5 cm；③ 主赛道左墙与 pit 左墙在入口处没有收口 | ① `profile_rows` 增加 `force` 集合，在 trim 的最后一个折点强制落帧（那一段才是真常数）；② pit 中心线 −14.6 → −14.5，右侧 1.8 m 沥青缓冲带改成 5 cm 上坡（`pit_edge_dh() − main_edge_dh()`，算出来不抄）；③ 新增门禁 `pit: pit lane meets the main track edge`（实测 45 样品 / 0 不共边，最大横向 0.00 m、高度 0.000 m） |

**这一轮踩到又记下来的坑**：修 ① 时第一版把 `profile_rows` 改成"见变化就落帧"
（参数与下一折点不同也落），结果把 T1 入口 6 m 的缓冲带变化压进了 7 m 里，细分当场
炸到 128 片、解析曲面误差 31 mm。**渐变要跨整段、常值要两头落帧**，两者只能靠
作者显式指定，不能靠一条通用规则推。

### V4-P5.1（真机反馈第二轮：维修区不是"平铺的一条车道"）

上一版把"两条平台共边"当成了入口，于是维修道成了"直道旁边一条平铺的车道、只拿一条
白线分开"：直道上任何位置都能拐进去，两者之间也没有墙。**真实赛道的维修道被一堵
隔离墙（pit wall）与赛道隔开，只有出入口那两段是开的** —— 这一版补的就是这件事，
全在作者源里：

- 主赛道左壁切成三段：`[0, 入口开口 90 m]` + `[入口之后, 出口之前]`（这一段就是
  pit wall，厚度 0.45 m，内壁站在主赛道左沿上）+ `[出口之后, 1]`（出口开口 60 m）。
- pit 自己的外侧墙全程保留。
- 新增两条射线门禁：入口处第一个墙面 18.90 m（开）、维修中段 8.30 m（被隔离）。
  上一版真正的漏洞是"没有任何门禁问过 pit 与赛道之间到底有没有墙"——只有
  `pit: pit lane meets the main track edge`（共边）在，而共边恰恰是"没有墙"的写法。

附注：shanghai_p0 的 `section: collision matches ProfileAt` 从 9.5 mm 升到 24.7 mm
（阈值 30 mm）——trim 收尾处 25 m 内缓冲带从 0 撑到 12 m，这是那条边真实的曲率，
不是回归；两张图 × 三后端 0 failures。

### V4-P6（真机反馈第三轮：按 FIA 附录 O 重做维修区外形）

前两版都被判"这不是维修区"。根因不是墙该怎么分段，而是**拓扑表达**：pit 被做成了
"恒定宽度的第二条走廊"，宽度改不了，就只能用"在护栏上开个洞"来假装入口——真机上
看到的就是赛道被掐出一个口子。真实维修区的入口是一条两三百米的**楔形分流岛**：
赛道边界本身不动，pit lane 从赛道边缘斜向外长出来。

**契约（作者源 `tools/make_shanghai_p0.py`）**

| 项 | 值 | 依据 |
|---|---|---|
| pit 平台宽 | 12.4 m（沥青 9.9 + 两侧边线 0.5 + 内侧铺装带 1.5） | F1 运动规则 23.3：fast lane ≤3.5 m，其余为 inner lane |
| 入口 / 平行 / 出口 | 275 / 175 / 250 m | |
| **张开斜率** | 入口 4.0%、出口 4.96% | FIA 附录 O §7.3：总宽变化 ≤ **1 m / 20 m（5%）** |
| 入口顶点平台宽 | 1.4 m，贴着主赛道左沿长出来 | 楔形分流岛的尖 |
| 主直道左缓冲 | 0（弥漫区直道两侧是墙贴着赛道） | 真实维修区没有 12 m 缓冲区 |
| pit wall | 只在平行段，0.45 m 厚，内壁站在主赛道左沿 | |
| pit 外侧墙 | 全程贴平台左沿，跟着楔形走 | |

**引擎改了五处，都是结构性的**

1. `WallSegment.offsetEnd` + `WallStrip::OffsetAt()`：墙的横向偏移可以沿 u 用
   **smoothstep** 过渡。没有它，缓冲带一变宽护栏就被平台外沿拽着走——那就是"收口"。
   用 smoothstep 而不是线性：剖面参数本身就是 smoothstep，两条曲线不同源时墙会在
   过渡段中间跑进路面（实测内壁压进路面 6.7 m）。
2. `profileSpacing` 在闭环收尾段返回 1e9：最后一段一直按 25 m 采样，T4 出口的
   bank 2°→0° 被抹成折线（解析曲面差 2.7 cm）。
3. 剖面细分预算把**横向边界变化**也算进 ΔP：宽度渐变原来只按高度变化定采样，
   横向被按"1 m 量级"采样（解析曲面差 2.7 cm，而每格都以为自己没超预算）。
4. 碰撞块合并加"高度漂移"判据：一块 12 m 的盒子把倾角渐变压平成 2.2 cm。
5. `map_validate` / `mapconv`：墙的 `offset` 允许为负（护栏立在缓冲带内部），
   由"不得落在可行驶路面上"兜底。

**门禁（新增三条，全部绿）**

| 门禁 | 实测 | 阈值 |
|---|---|---|
| `pit: taper is within FIA 1 m per 20 m` | 4.51% | ≤5% |
| `pit: lane edge bites the main track edge` | 246 样品 / 0 咬不住 | 0 |
| `pit: the entry throat is open (no wall across it)` | 17.65 m | >15 m |

`pit: a wall separates the lane from the track` 实测 8.30 m（平行段第一个墙面就是
pit wall），`pit seam` 最大横向 0.00 m / 高度 0.000 m。

**外形证据**：`mapconv --preview` 走廊重叠 0；俯视图上主赛道是一条等宽直线，pit
平台从 z=100 的 1.4 m 尖开始张开、平行段 175 m、z=800 收回到尖——两个细长三角形
夹一段平行的 pit，护栏全程没有朝赛道内侧收的动作。

**已知欠账（P6 之后）**

1. **斜线合流段还没做**：P6 的入口是"直线楔形"（分流岛的两条边都是直线），
   真实赛道的 pit entry 是一条**斜线减速带**，中心线自己拐向赛道、`half_width_*`
   两端收到 0。现在的楔形在顶点处只有 1.4 m 宽，车必须等到中段才能切入——形状对，
   但合流的轨迹不像真赛道。真图作者可以直接把入口段中心线改成斜切。
2. **tessellate 有 377 个格子超 5 mm 弦高预算**（最大 20 mm，集中在 T1 的
   倾角 2°→4°→6°→8° 渐变段）：细分片数上限 96 片不够。这是**细分算法**的账，
   不是作者源的账——同一份剖面在解析上是对的，只是三角化切得不够细。
3. **T4 出口左侧有 1 处 0.42 m 的地形台阶**（`d=2718`，外沿高 0.20 m、地形
   −0.22 m）：出口段左缓冲从 8 m 收回到 0，最外带宽度为 0 时 `SlopeAt` 退到
   内层的坡度，`ApronDh` 的外推因此偏了。P2 的地形外延函数对"宽度为 0 的外带"
   还没有正确答案。
4. **pit 斜肩 0.217 m**（P2 起就有的老账）：v3 折线里那条 0.4 m 宽的"线"其实是斜坡肩，
   `line_w` 只有一条。

### V4-P7（门禁清账：表面类、采样预算、地形颜色、折角）

P6 之后的三条欠账（tessellate 377 格、T4 出口 0.42 m 台阶、pit 斜肩）其实是**两个**
根因；同一条排查路上还揪出一处"门禁看不见"的表面类错判和一处地形配色问题。

| 症状 | 根因 | 修法与证据 |
|---|---|---|
| `section: physics surface class` 在 test_circuit 报 1 个采样 | 合并块横向允差（缝补 5 mm + 弯道外鼓 ≤100 mm + 合并块端部角投影差）压进隔壁窄带；一条 0.22 m 宽的砾石带中点读到的是隔壁草带的平面（高 1.4 cm） | 允差**必须按侧对称**：收成"只朝平台外侧多盖"后门禁当场量到 2 处 5.457 m 深的缝（轮子射线穿到安全平面）。新增门禁 `section: no holes on the band boundaries`；表面类比较对"窄于 2×`kSlabSeamIntrusion`(0.15 m) 的带"不裁决，只裁决高度 |
| tessellate 377 格超 5 mm 弦高预算（最大 20 mm） | ① 采样步长只在**起点**查剖面预算，作者源里成对的"平台关键帧"（2°→2°）让这段 ΔP=0、预算无穷，3 m 步长直接跨进 2°→4° 的起点；② 闭环**收尾段**的预算取的是 `profileStep.back()`——那是循环没填的槽位，恒 1e9 | 两处都取"两端预算的最小值"／用首末关键帧单独算收尾段预算。实测 377 → **0** 格，最大 20.1 → **4.6 mm**，最多切 96 → 16 片 |
| T4 出口 0.42 m 地形台阶 | 与下一条同源：带宽度收到 0 而**落差没跟着收**，外带近零宽时 `SlopeAt`/`ApronDh` 外推失真 | 作者源规则：**带宽为 0 的带，落差必须是 0**。两个生成器都改成 `drop = 0 if width == 0`。实测 0.422 → **0.000 m** |
| pit 斜肩（0.14 m 宽 / 0.41 m 落差 = 71°） | 同一个根因：trim 段 `runoff_in_l` 从 4 m smoothstep 到 0，落差保持 0.41 m，横向坡在末端发散；细分切到 128 片也追不上（解析面差 14 mm） | 落差与宽度一起收到 0 → 横坡在整段里是常数（≈8%）。实测该处格子回到预算内 |
| 地形在路肩外是一块块 10 m 方格色 | 地形颜色按**格中心**取一个色铺满四角（颜色是顶点属性，按格取等于丢掉了渐变） | 改成按顶点取色 + 新增 `PushQuadColors`（四角各带自己的色）。真机读起来是连续的草→砂石渐变，不再是方格补丁 |
| 倾斜弯道有棱角 | 采样曲率只看**起点**：起点在缓弯、终点已进紧弯（或坡顶），一个步长把那段曲率吃掉；路面是 unlit 顶点色，能读到的棱角只有几何折角，而折角就是接缝处的法线夹角 | 采样另取"终点曲率"再收一次。新增门禁 `crease:`（相邻两段法线夹角）。实测 test_circuit 4.61° → **3.82°**、shanghai_p0 **1.65°**（带倾角的沥青）。**该门禁已于 2026-12-29 退役**：它量的 `TrackCell::normal` 没有消费者、5° 是照实测挑的，见 [track-surface-rework.md](track-surface-rework.md) §G-01 |

**这一轮的工具**：`tools/shot_scene.py` —— 把 `--dump-scene` 的 OBJ 用与游戏**同一条顶点色**
光栅化成 PNG。无头环境里"看不看得见"一直没法自证，这个工具就是补那一环。两个坑都写在
脚本里：深度必须存 **1/z**（屏幕空间线性可插值，直接插 z 会让大三角形在掠射角抢到前面，
看起来像 z-fighting）；颜色必须**按顶点插值**（按三角形取平均会把连续渐变误判成折面）。

**已知欠账（P7 之后）**

1. **斜线合流段还没做**（P6 遗留）：pit entry 仍是直线楔形。
2. **pit 斜肩 0.217 m 只剩在 v3 作者源的升级通路里**：`mapconv --upgrade` 从 v3 折线
   拟合参数场时，那条 0.4 m 宽的"线"（实为 0.22 m 斜坡肩）`line_w` 表达不了。
   shanghai_p0 的作者源已经是 v4 直产（P3 起），这条残差只在"升级别人的 v3 图"时出现，
   属于**明确不做**：v3 折线本来就能表达斜坡肩，v4 的参数场是另一种拓扑，硬凑会让
   参数场多一个自由度。
3. **折角再往下降要动样品间距**：3.82° 在丘陵 + 20 m 横向偏移处，由"最小样品 1.5 m"
   决定；再降一档，样品数与静态体都要翻倍。
