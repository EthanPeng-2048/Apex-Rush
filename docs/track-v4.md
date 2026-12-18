# 赛道与地图模型 v4（规范）

状态：**现行**。V4-P0（含 P0.1 补丁轮）已交付并全门禁通过；V4-P1 / P2 / P3 / P4 按 [§9](#9-分期) 推进。
关联：[architecture.md](architecture.md) · [track-v3.md](track-v3.md)（历史） · 门禁：[§7](#7-门禁) · 交付记录：[§11](#11-v4-p0-交付记录)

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
| 每个剖面段一个静态体（≈12 个 / 4 m） | 相邻共面四边形沿 u 合并成长条盒 | 5.5 km 的静态体从万级降到千级 | P1 |
| 地形 = 独立高度柱 + 混合半径启发式 | **地形 = 表面函数在 \|v\|>1 的外延** | "地形压穿路面"在数学上不可能 | P2 |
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

P0 已经做到的是**一次求值、两边消费**：`Track::BandsAt(corridor, distance)` 返回该弧长处的
`CrossProfile`（相邻两样品逐边界线性插值，带表恒定所以逐边界插值是安全的），网格构建器与
碰撞构建器都只从它取 11 个边界点，谁也不自己算偏移。

```cpp
CrossProfile Track::BandsAt(int corridor, float distance) const;   // 唯一几何来源
```

网格把**每个格**沿弧长按材质的交替周期切开（`PushStripQuad`）：颜色是烘在顶点上的，
不切的话一格一色，条纹周期就跟着采样间距跑——直道 4 m 一格几乎不变色、急弯 1.5 m 一格
变飞快，真机上看就是"路肩条纹越靠弯里越密"。切开后周期只由 `altPeriod` 决定（路缘 2 m、
上海缓冲 12 m、护栏板块 8 m）。代价是一条直道上的顶点数变多，仍远低于分块上限。

P1 在这之上做两件事（`docs/track-v4.md` §9）：
- **沿 v 的细分**（现在是带表给定的 11 个边界，倾角变化快的地方横向加密）；
- **碰撞块沿 u 合并**（相邻共面且同带 → 一个长条盒，长度上限 `kSlabMaxLen`），
  并给出唯一的误差常量 `chordError`（默认 1 cm）与"静态体 ≤ 1 块 / 10 m"的预算门禁。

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
- 标线仍是 v3 的 `Markings` 表（起跑格 / DRS 线 / 分区线）；并进要素表是 P2。

### 4.4 地形 = 外延

P0 保留 v3 的"剖面薄壳 + 向外过渡"，但三件事都换成了有理由的常量/参数：

| 项 | 现行 | 为什么 |
|---|---|---|
| 高度基准 | 该样品横断面的**最低点**（`TerrainRef::lowDh`） | 用"该横向偏移处的高度"时，路缘台阶、缓冲带坡度变化都是折点，10 m 网格的直边会从折点上方切进路面（真机：弯道外侧草地浮在路肩上，实测冒头 0.22 m）。最低点横向是常数、沿 u 连续，直边压不出路面 |
| 薄壳厚度 | `kTerrainShell = 0.20 m` | 网格直边的弦高预算：弦高 ≈ κ·h²/8，实测最坏 κ≈0.004 /m，10 m 格子只要 0.05 m，留 4 倍余量 |
| 网格步长 | `kTerrainMeshStep = 10 m`（构建器与门禁共用一个常量） | 25 m 格子实测要 0.32 m 薄壳才够，且地形轮廓跟着平台走得太糙 |
| 平台外沿外 | 先平铺**一格宽**的平肩，再按 `ProfileParams.blend` smoothstep 到远景 | 跨在平台外沿上的格子，靠外那个顶点若已被抬起来，直边就会切进路面；平肩让跨格两端都还在薄壳高度上 |

P2 把这一层换成真正的外延（同一个 `SurfaceAt` 在 |v|>1 的解析式），届时 `terrain.csv` 降级为远景雕塑。

### 4.5 作者源（v4）

```
assets/maps/<map>/
  centerline.csv            # x, z, y, corridor, closed, terrain_blend
  profile.csv               # corridor, u, key=value ...（关键帧，逐参数继承）
  bands.csv                 # role, material（9 条，顺序即契约；可选，缺省用内置表）
  walls.csv                 # corridor, u0, u1, side, offset, height, thickness, material
  materials.csv             # 不变（id 为键，索引按顺序）
  markings.csv / zones.csv / props.csv / props/<proto>.obj / terrain.csv / environment.csv   # 不变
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

- **运行时不读 v3**。`LoadMapFromFile` 只接受 `format_version == 4`；读到 v3 直接报错并在
  stderr 指出 `mapconv --upgrade`。**不留双读路径。**
- `mapconv` 只接受 v4 作者源；目录里只有 `track.csv`/`sections.csv` 时明确报错。
- 一次性升级：`mapconv --upgrade <v3_dir> <v4_dir>`。规则：
  - 每条具名断面折线**投影**成一组 `ProfileParams`（沥青段定半宽、两条边线定拱度与倾角、
    路缘段定 `kerb_w/kerb_h`、往外走的路缘外段定缓冲层宽与落差、第一段 `wall` 定墙的厚度）；
  - 折点弧长比例由 `KnotFractions` 给出（**工具与运行时用同一个函数**，否则关键帧会落在错的位置）；
  - 连续相同的断面合成一个关键帧；连续相同的断面区间合成一行 `walls.csv`；
  - `materials/markings/zones/props/terrain/environment` 原样复制。
- **拟合残差是工具的门禁**：主赛道 ≤ 0.05 m、支路 ≤ 0.25 m，超限即失败并打印 top3 与最差横向位置。
  实测：test_circuit 主赛道 0.0009 m、shanghai_p0 主赛道 0.0001 m、pit 支路 0.217 m
  （pit 折线里那条 0.4 m 宽的"线"其实是 0.22 m 的斜坡肩，参数场不表达它；护栏基座按墙要素处理，
  这块形状变化不影响可驶表面 —— 见 [§11](#11-v4-p0-交付记录) 的欠账）。

## 6. 工具链

| 工具 | 现状 |
|---|---|
| `mapconv` | v4 作者源 → `.rushmap`（`format_version 4`）；往返逐字段比对（带表/关键帧/墙全比） |
| `mapconv --verify` | `ValidateMap` + prop 内外翻 + **墙不压可驶表面**（逐要素 9 个采样点） |
| `mapconv --upgrade` | v3 作者源 → v4 作者源 + 拟合残差报告（主赛道 0.05 m / 支路 0.25 m） |
| `mapconv --preview` | 确定性 SVG：中线、平台外沿、**墙线**、标线、props、走廊重叠标红 |
| `mapimport` | 仍产 v3 作者源，提示里给的是 `--upgrade` 两步走（直产参数场是 P3） |
| `--dump-scene` | 不变（视觉回归的离线入口） |

## 7. 门禁

沿用 v3 全部（绕序、prop 内外翻、地形穿透、折线平滑度、进度精度、闭环收尾段、pit 走廊、
多层走廊、mapconv 往返/verify/preview），新增（`src/main.cpp` `RunProfileFieldTest`）：

| 门禁 | 内容 | 实测 |
|---|---|---|
| `profile: every sample has a valid cross profile` | 每个采样点的 `BandsAt` 都 `valid` | 1054 / 784 点 |
| `profile: band edges never cross` | 11 个边界沿弧长非降（带被拖到别处即失败） | 0 |
| `profile: half width is continuous` | 半宽沿弧长 ≤ 0.30 m/m | 0.0159 |
| `profile: bank angle is continuous` | 倾角 ≤ 1.00 °/m | 0.2517 |
| `profile: kerb width is continuous` | 路缘宽 ≤ 0.20 m/m | 0 |
| `walls: every wall element expands into geometry` | 要素数 = 展开条带数 | 2 / 4 |
| `walls: adjoining elements share the boundary segment` | 首尾相接的两行墙必须共用边界**段**（按样品归属会让每行末尾丢一段，护栏就成了断续方块） | 0 |
| `walls: never inside the drivable surface` | 墙内壁在**该侧**可驶表面之外 | 0 |
| `terrain: the mesh never rises above the road` | 复刻 10 m 地形网格，逐三角形采样比对路面（顶点压在剖面下不代表三角形也压得住） | 0（曾 14 点 / 0.22 m） |
| `mapconv --verify: 网格必须闭合` | prop 原型每条无向边两个方向用量相等（缺面/绕序反了都会破） | house 曾缺两块山墙 → 10 条开放边 |

P0 之后仍缺的门禁（随分期落地）：`tessellate: 误差上界`、`slab: 静态体预算`（P1），
`terrain: 恒不高于路面` 的解析版（P2）。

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
| **V4-P1** | `Tessellate`（沿 v 细分 + 碰撞块沿 u 合并）+ 门禁（误差上界 / 静态体预算） | 误差上界 ≤ 1 cm 全绿；静态体 ≤ 1 块 / 10 m | 待做 |
| **V4-P2** | 标线要素表 + 地形外延 + 采样与投影查询面收敛到 `SurfaceAt` | pit 入口无横穿、T1 无波纹（真机目检）+ 地形穿透门禁绿 | 待做 |
| **V4-P3** | 工具链：`--preview` 误差着色、`mapimport`/`make_*.py` 直产参数场 | 预览能指出细分不足的位置；生成脚本不再产 v3 | 待做 |
| **V4-P4** | 真上海导入（5.451 km / 16 弯）+ Environment | 真图可开、光照与天空来自同一份 `Environment` | 待做 |
| **收尾** | 删 v3 作者源痕迹、`--upgrade`、`sections.csv` 相关文档 | 仓库里搜不到 v3 断面引用 | 待做 |

## 10. 为什么这次不会再重演

v3 的规则是**人要记的约定**："混合只跨一个样品"、"网格与碰撞的细分规则必须完全一致"、
"地形不能压穿路面"。三条都被破过，因为约定不写在类型里。

v4 把它们变成**结构的性质**：

| 曾经被破的约定 | v4 的结构保证 | 门禁 |
|---|---|---|
| 两套几何必须一致 | 只有一套横断面，网格与碰撞都读 `BandsAt` | `section: collision matches ProfileAt` |
| 剖面拓扑必须一致（否则墙横穿路面） | 带表固定，参数只移动边界；墙是独立要素 | `band edges never cross` + `walls: never inside…` |
| 过渡必须跨一个样品 | 参数是弧长的连续函数（`profile.csv` 关键帧） | `half width / bank / kerb is continuous` |
| 地形不能压穿路面 | 高度基准是剖面薄壳（P2 起是同一个表面函数） | `terrain: never pokes through` |
| 静态体数量要控制 | 由 `chordError` 与曲率决定，且有预算门禁 | P1 |

## 11. V4-P0 交付记录

**改了什么**

- `rush-engine`：`core.cppm` 删 `ProfilePoint/CrossSection/CorridorSample.section`，换成
  `BandKind/BandDef/ProfileParams/CrossProfile/ProfileKey/CorridorPoint/WallSegment`；
  新增 `src/core/profile.cpp`（`DefaultBands/EvaluateProfile/SampleCrossProfile/ParamsAtFraction`）；
  `map_io` 升到 `format_version 4`（v3 文件直接拒绝）、`map_csv` 改读 v4 作者源、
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

1. **碰撞块未合并**：静态体数量仍是"每样品 ~10 个"，P1 的合并与预算门禁未做。
2. **地形仍是薄壳 + blend**，不是解析外延；`terrain.csv` 仍是高度柱（P2）。
3. **标线仍是 v3 的 `Markings` 表**，没有并进要素表（P2）。
4. **pit 支路折线的斜肩表达不了**：拟合残差 0.217 m，不压在可驶表面上，但那条 0.22 m 的
   斜坡肩在 v4 里变成"墙直接立在路缘外沿"。要还原就得在 `profile.csv` 里手工重画 pit 的剖面。
5. **`make_shanghai_p0.py` / `make_test_track.py` / `mapimport` 仍产 v3 作者源**：
   现在必须多走一步 `--upgrade`（P3 改成直产参数场）。
6. **P5 Environment**（天空只是清屏色、无雾/方向光）与 L3 的 pit 限速规则仍未接。
