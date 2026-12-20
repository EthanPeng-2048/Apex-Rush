# 赛道曲面重做：生成 = 渲染 = 碰撞（实现文档）

状态：**R0 已落地（红基线，五条 `[FAIL]` 是预期）**，R1 待开工。本文是 [never-again.md](never-again.md) 的实施落点；动手前先读那份禁则。

关联：[never-again.md](never-again.md)（禁则，否决线）· [track-v4.md](track-v4.md)（现行参数场设计，P0–P7）· [physics-upgrade.md](physics-upgrade.md)（车辆物理组件）· [rpc-refactor.md](rpc-refactor.md)（RPC 后端）· [architecture.md](architecture.md)（分层）

---

## 0. 一句话目标

**一张曲面，一份几何。** 参数场是唯一真源；它采出来的三角化同时是渲染的几何和碰撞的几何，轮胎接触由碰撞求解器给出。系统里不存在"第二个表面高度来源"。

验收不是"门禁绿"，而是：**车以 250 km/h 沿任意一条走廊、任意横向偏移开过去，整车垂向加速度没有可辨识的接缝脉冲；看到的曲面和脚上踩的曲面是同一份数据。**

---

## 1. 现状事实清单（重做的起点）

| 事实 | 位置 | 性质 |
|---|---|---|
| 参数场是唯一解析真源：`Track::BandsAt(ci, d)` → 11 个边界点 | `rush-engine/src/core/profile.cpp` | 保留 |
| 一次采样得到 `TrackCell`（band × slice × segment，四角 + 平面法线 + 材质） | `rush-engine/src/track/track_model.cpp` `Track::Tessellate` | 保留（去掉"平面法线喂四顶点"的用法） |
| 渲染消费 `cells_`，每个格子发两个三角形，**四角共用格子法线** | `rush-engine/src/track/geometry.cpp` `PushStripQuad` | 改（AP-08） |
| 碰撞消费 `cells_`，但**沿 u 合并成刚性平板**（`FitBox` 顶面取四角中点面，长度上限 12 m），并带横向超覆盖（`kSlabBulge` 0.10 / `padX` 5 mm / 我这一轮加的 `kSlabSeamIntrusion` 0.15） | `rush-engine/src/track/collision.cpp` | 删（AP-02/AP-03） |
| 静态世界只有：路面平板 + 墙盒 + **一张 2.5 m 之下的安全平面** | 同上 | 改（AP-04/§3.5） |
| 地形是**只有网格、没有碰撞体**的外延 | `geometry.cpp` 地形段 | 改（§3.5） |
| 轮胎没有碰撞体：悬挂每步打 4 条向下射线（`RaycastBatch`），"未命中"即腾空 | `rush-engine/src/physics/vehicle_impl.cpp` `Suspension::Step` | 改（AP-04/§3.4） |
| 物理形状只有 box：`ShapeDesc` / `BodyDesc` 只有 `halfExtents`，没有类型字段；RPC 的窄相只有 `rpcBoxtoBox` | `rush-engine/modules/physics.cppm`、`third_party/rush-physics-core/collision/` | 改（§3.2/§4.3） |
| 路面走 `kColorShader`（顶点色 + 雾，**不打光**） | `rush-engine/src/render/raylib_impl.cpp` | 改（§3.3） |
| 门禁矩阵是"两张图 × 三个后端"（rpc / qu3e / nudge） | `src/main.cpp --drive-test` | 改（AP-07/§4.1） |

### 1.1 为什么"合并平板"必然颠（数值，不用猜）

设横向偏移 `L`，倾角从 0 线性爬到 8°（上海 T1 约 70 m）：

- 该处路面的**纵向坡度** = `-L·tan(bank(s))`，坡度随弧长的变化率 `κ_v = L·d(tan bank)/ds`
  在 `L = 7 m` 时约 **0.0002 /m**（每米坡度变 0.02%）。
- 合并平板把 `n` m 长的曲面压成**一块平面**，块间接缝的坡度跳变 ≈ `κ_v·n`：
  12 m 块 → 0.24%（车速 55 m/s 时垂向速度阶跃 0.13 m/s）。
- 更致命的是**高度**跳变：平板顶面取"四角在法向上投影的中点面"，相邻两块各自的中点面在接缝处
  不重合，偏差最大可达扭转的一半 ≈ **2.5 mm**。240 Hz 下 2.5 mm 在 4 ms 内的位移会被阻尼器
  读成 **0.6 m/s** 的冲击速度——这就是"减速带"。
- 而**逐格**（不合并）的四边形共享采样角点：接缝处高度恒等（C0），坡度跳变 ≈ `κ_v·1.5 m` =
  0.03%（55 m/s 时 0.017 m/s），低于可感知阈值。**所以"删掉合并"本身就是质变，不是调参。**

这条推算是本设计的定量依据，也是 AP-02 判定的依据。注意它同时说明：**"折角小"不是目标，
"没有高度跳变 + 坡度跳变低于阈值"才是目标，而后者由"碰撞几何 = 渲染几何 = 采样角点"保证。**

---

## 2. 设计铁律

1. **生成 / 渲染 / 碰撞 / 接触四者共享同一份几何**。任何一步"再算一遍表面高度"都是违规。
2. **碰撞曲面不许为省开销改形状**（不合并、不抽稀、不拉平、不膨胀）。开销只能省在 broadphase、
   批量查询、远处物体的视觉 LOD 上。
3. **接触点与法线来自碰撞求解器**。射线只允许做辅助测量，且不得把"未命中"映射成"腾空"。
4. **出赛道必须有地面**。赛道外掉进 2.5 m 深虚空在设计上不允许存在。
5. **每条承诺配一条无头门禁**；门禁期望值来自设计，不来自实现（AP-05/AP-06）。

---

## 3. 设计

### 3.1 唯一三角化

- 保留 `Track::Tessellate` 作为**唯一**的采样/三角化步骤：一次求出 `TrackCell[]`，每个格子带
  四角位置、材质、`d0/d1`、`slice/sliceCount`。
- 删掉 `collision.cpp` 里的一切合并与补偿：`Run` / `beginRun` / `extendRun` / `closeRun` /
  `FitBox` / `EmitSlab` / `SlabRun` / `kSlabBulge` / `kSlabSeamIntrusion` / `padX` / `extraX`。
- 碰撞与渲染**都按 `cells_` 原样消费**：同一组顶点、同一个遍历顺序。"渲染用的顶点"和
  "碰撞用的顶点"在门禁里逐点比对（§6 G-01）。
- 采样间距的预算里增加一条**接触面平滑预算**：`κ_v·L ≤ 0.05%`（L = 该格沿 u 的长度）。
  这条替代我上一轮加的 `crease:` 角度门禁——它直接约束"颠不颠"，而不是"看起来折多少度"。

### 3.2 碰撞表示：一个静态三角网格体（已定）

先说清代价落在哪：`rush-physics-core` 的窄相只有 `rpcBoxtoBox`，静态射线索引 `rpcStaticGrid`、
查询回调 `rpcQueryCallback::ReportShape(rpcBox*)`、broadphase 的 pair 生成，全都以 `rpcBox*`
为类型。所以"给路面一种曲面碰撞体"在 RPC 里的实际代价是**新增一种形状 + 三角形窄相**，
而不是"选哪种表示"——下面三条候选路线都要付这一笔。

既然如此，就选约束最少的那条：

**(c) 同源三角网格体（决定）**

- 碰撞侧只有**一个**静态体。它的顶点数组就是 `Track::Tessellate` 的 `cells_` 四角，索引就是
  网格 emit 用的同一组三角形；形状内部自带 BVH，broadphase 只看到一个 proxy。
- G-01（渲染顶点集合 == 碰撞顶点集合）变成**构造性**成立：不是测出来的相等，是同一块内存。
- 静态体：路面 7316 / 5784（合并后的块数）→ **1**。
- 多层道路成立：不要求 (x,z) 单值，立体交叉、桥上桥下都能直接表达。
- 接触面 C0 连续：相邻格子**共享顶点**，接缝高度跳变恒等 0；坡度跳变 ≤ `κ_v·L` ≈ 0.03%
  （§1.1，55 m/s 时垂向速度阶跃 0.017 m/s，低于可感知阈值）。
- 参考实现同构：Bullet `btBvhTriangleMeshShape`、Jolt `MeshShape`、PhysX `PxTriangleMesh`、
  Rapier `TriMesh` 都是"一个静态体 + 内部 BVH + 三角形窄相"。

**为什么不选另外两条**

| 方案 | 不选的理由 |
|---|---|
| (b) 程序化曲面高度场 | 接触生成内部仍然要落到三角形上（Bullet `btHeightfieldTerrainShape`、Jolt `HeightFieldShape`、Rapier `HeightField` 都是这样），(b) 只多一层间接；且要求 (x,z) 单值，多层道路直接失效 |
| (a) 每格一块凸板 | 静态体回到 15732 / 34759 个，broadphase 要另做专章；**而且盒顶面是平面、四边形四角一般不共面**，每格内仍留 ±`kChordError`/2 的高度残差 → 接缝仍有高度跳变，只是更小 |

最后一条是判定性的：盒顶面永远是平面，所以无论格子切到多小，"看着是一个曲面、踩着是一串平面"
这件事都还在——**折角再小也还是折角**。只有共享顶点的三角形能让接缝的高度跳变恒等于 0。

**与渲染的关系**：同一批顶点、同一组三角形，渲染侧唯一的差别是法线取解析值（§3.3）而不是
三角形面法线。这就是"看到的曲面和脚上踩的曲面是同一份数据"的字面含义。

### 3.3 渲染：同一份几何 + 连续法线 + 打光

- 顶点位置：`TrackCell` 的四角，与碰撞完全一致。
- **顶点法线**：按**解析曲面**在该点求（横向法线来自 `BandsAt` 的局部切向，纵向来自相邻样品，
  不取"格子平均"）。四角各带自己的法线 → 曲面连续，没有格边折痕（AP-08）。
- 顶点色保持逐格/逐切段（材质的交替周期不能靠格数），但湿滑等地形过渡类颜色按顶点取
  （本轮已修：地形 `PushQuadColors`）。
- 路面接光：`kColorShader` 增加与 `kLitShader` 同一套方向光/环境色，但**只对路面法线**生效，
  墙面/树仍然走原来的路径（历史上"给墙打光会黑一半"是顶点法线方向错，不是不能打光；修好
  法线后统一打光，视觉才和碰撞的"倾斜"对得上）。
- 渲染与碰撞的几何一致性门禁见 §6 G-01/G-02。

### 3.4 轮胎：真实碰撞体 + 求解器接触

- 每个轮子一个碰撞体，挂在车身上：
  - **第一步用球体**（每个轮子 2–3 个球并列覆盖胎宽）：窄相简单、稳定、能立刻消掉
    "射线打空 = 腾空"，也能给出真实接触点/法线。
  - **目标态用圆柱**（半径 = 轮半径，宽度 = 胎宽）：需要圆柱/凸包窄相与"圆柱 vs 曲面/三角"
    的接触生成；这是 Jolt `VehicleCollisionTesterCastCylinder`、PhysX `SuspensionSweeps` 走的路线。
- 轮胎力模型改用**接触点**（不是射线命中点）：接触点位置 + 法线 → 法向力由悬挂弹簧/阻尼在
  接触点上算，切向力由轮胎模型按接触点的滑移算。悬挂行程 = 轮心到接触点的距离（由碰撞给出），
  不再由射线长度反推。
- 悬空判据只剩一个：**轮子碰撞体与地面没有任何接触**。
- 数值：最高速 300 km/h = 83 m/s，240 Hz 子步 = 0.35 m/步，轮半径 0.33 m → 必须
  **CCD 或按速度收敛子步**，否则穿透（§6 G-05）。

### 3.5 赛道外必须有地面

- 碰撞体要覆盖到"整张地图的地面"，而不是"只覆盖平台"。于是"出赛道"变成"开上草地"，
  而不是"掉到 2.5 m 之下的安全平面"。
- 分两层，两层都来自同一个表面函数（`Track::SurfacePointAt` / `TerrainHeightAt`）：
  1. **路面网格体**：`cells_` 的原样三角化，只覆盖各走廊的剖面范围（§3.2 c）。
  2. **地面网格体**：同一表面函数在 (x,z) 上的加密三角化（步长 ≤ 2 m），覆盖全图，**压在路面
     之下**；它不是"第二份表面"，是被门禁强制严格低于路面的兜底层（现有的
     `terrain: never pokes through the road surface` 换到 2 m 分辨率继续守这一条）。
- 这样两块网格**不需要接缝对齐**：轮子压在路面上时够不到下面的地面层，离开路面后自然落到地面层。
- 地形网格（10 m）只作为**视觉远景**；轮子踩的地面是上面第 2 层，不是那张 10 m 网格
  （10 m 网格当碰撞体 = 10 m 一个坡折，等于一整套减速带，直接违反 AP-08）。

### 3.6 安全平面降级为 bug 网

- 保留 `floorY - 2.5` 那张平面，但语义改为"几何出 bug 时兜住车，别掉进无限远"。
- 新增门禁：**正常跑完一圈，任何轮子的任何接触点都不得出现在安全平面上**（§6 G-04）。
  一旦命中，就是几何缺陷，不是"正常的下限"。

### 3.7 性能与预算

| 项 | 现在 | 目标 | 约束 |
|---|---|---|---|
| 路面静态体 | 7316 / 5784（合并后） | **1**（方案 c：一个三角网格体） | 形状内部 BVH，broadphase 只看到一个 proxy；三角形数 = 格子数 × 2 |
| 地面静态体（平台外兜底） | 无（只有安全平面） | **1**（2 m 步长的地面网格体） | 必须严格低于路面；步长进预算门禁 |
| 墙/护栏静态体 | ~1.0k | 不变 | 墙仍是 box，独立要素 |
| 悬挂查询 | 4 条射线/车/子步 | 4 个轮子碰撞体的接触生成 | 与窄相同一相位，可批量 |
| 每个子步新增 | — | 轮子窄相（球/圆柱 vs 三角网格） | 8 车 × 4 轮 = 32 次局部查询/子步，每次落在一个 BVH 叶子上 |
| 渲染顶点 | 每格 4 顶点、1 法线 | 每格 4 顶点、**4 法线** | 顶点数不变，只多 3 个法线向量 |

### 3.8 联机与回滚

- 车身 + 轮子碰撞体都是**车身的一部分**（同一 body 的子形状），所以 `Vehicle::SaveState/
  RestoreState` 回滚车身位姿/速度时，轮子形状自动跟随——**不需要**新增"轮子状态"到快照。
- 但要核对：轮子的**转角/转速**（视觉与轮胎力用）是否已在快照里；若走近端插值，轮子碰撞体是
  否跟随插值位姿（远端车用 `mass=0` 代理，轮子不应参与接触）。
- 新增门禁：回滚后 10 tick 重跑，接触点序列逐位一致（沿用现有 `rollback[*]` 门禁）。

---

## 4. 物理后端策略

### 4.1 只保留 RPC —— **已落地（2026-12）**

用户裁定：**不要动 qu3e 和 nudge；缺功能就直接把它们踢出去。**

落地清单（比原计划多删了两样，都是同一件事的残余）：

| 删掉的东西 | 位置 |
|---|---|
| `Qu3eWorld` / `NudgeWorld` 两个适配器类 | `modules/physics.cppm` |
| `qu3e_impl.cpp` / `nudge_impl.cpp` / `nudge_unity.c` | `src/physics/` |
| `third_party/qu3e/**` / `third_party/nudge/**` | 子模块树（约 1.2 万行） |
| CMake：`add_subdirectory(third_party/qu3e)`、`nudge` target、两个源文件、`PUBLIC ... qu3e nudge` | `rush-engine/CMakeLists.txt` |
| `--engine` CLI、三后端矩阵、bench/stress 的 backend 参数 | `src/main.cpp` |
| `[physics] engine` 配置项 + 设置菜单里的 **PHYSICS ENGINE** 行（少一行，`kSettingsRowCount` 17→16） | `src/Game.cpp`、`Game.h` |
| `raycast_probe.{h,cpp}`（`RpcRaycastProbeAdd` / `Qu3eRaycastProbe`，只为 `--bench` 服务） | `src/physics/`、`rpc_impl.cpp` |
| `--drive-test` 的"测试世界按后端构造"（`MakeWorld(engine)` / `MakeTestWorld(engine, dt)`） | `src/main.cpp` |

**为什么连 `[physics] engine` 和设置里那一行也要删**：留一个只能选一个值的选项，界面会撒谎
（用户以为换得了），配置会漂（老配置里写着 `qu3e`，代码里没有这个后端）。删掉是让"没有选择"
这件事显式化。

`IPhysicsWorld` 保留：L2 `Vehicle` 只认它，换实现仍然不用碰玩法代码。删的是**为不存在的实现
写的兼容分支**，不是接口。

性能口径、门禁、文档从此一律不再提"三后端"。`architecture.md` §5、`physics-upgrade.md` §0.2、
`track-v4-testplan.md` §0 的条文已在同一轮改掉；`track-v4.md` 里的"三后端 0 failures"是历史
实测，加注保留不改写。

### 4.2 移除清单（一次性，不留兼容分支）

| 项 | 位置 |
|---|---|
| `Qu3eWorld` 适配器 + `qu3e_impl.cpp` | `rush-engine/src/physics/qu3e_impl.cpp`、`modules/physics.cppm` |
| `NudgeWorld` 适配器 + `nudge_impl.cpp`（**有凸多面体能力，但性能不可用**，不升级、直接删） | `rush-engine/src/physics/nudge_impl.cpp` |
| `third_party/qu3e`、`third_party/nudge` | 子模块目录 |
| `--engine` CLI 与三后端矩阵、`--stress --engine`、bench 的 backend 参数 | `src/main.cpp` |
| 门禁里为兼容 nudge/qu3e 写的分支（`RayHit.inside` 上报差异、单盒无标签路径等） | `src/main.cpp`、适配器 |
| 文档：`docs/track-v4-testplan.md` §0 的六组合、`track-v4.md` 各路"三后端 0 failures" | `docs/` |

### 4.3 RPC 需要的形状与查询

| 需要 | 用途 | 备注 |
|---|---|---|
| 静态三角网格体（§3.2 c） | 路面 + 平台外地面 | 必需；内部 BVH；射线与窄相读同一份三角形；替代 7.3k 静态体 |
| 球体 | 轮子（第一步） | 窄相最简单（球心到三角形最近点） |
| 圆柱 / 凸包 | 轮子（目标态） | 参考 Jolt `VehicleCollisionTesterCastCylinder`、PhysX `PxVehicleSuspensionSweeps` |
| 单个三角形 | 墙顶异形、道具、看台 | 网格体落地时顺带就有；本期不是必需 |

---

## 5. 参考实现与文献（实施前逐条核对源码）

> 原则：**抄结构与判据，不抄数值。** 下面每一条在动手前都要读源码确认，并把确认结论写回本节
> （哪一行、什么版本）。

| 来源 | 要借鉴的点 | 核对状态 |
|---|---|---|
| Bullet：`btHeightfieldTerrainShape`、`btBvhTriangleMeshShape` | 地面是**真几何**，射线与接触查同一份；heightfield 的局部查询怎么组织 | 待核对 |
| Bullet：`btRaycastVehicle` | 射线式悬挂的**前提**：它查的就是同一份碰撞世界，且路面处处有几何 | 待核对 |
| Jolt Physics：`HeightFieldShape` / `MeshShape`、`VehicleCollisionTesterRay` / `CastSphere` / `CastCylinder` | 同一套 VehicleConstraint 可在"射线"和"有体积的扫掠"之间切换；证明"接触来自碰撞体"可落地 | 待核对 |
| PhysX 4/5：`PxVehicleSuspensionRaycasts` vs `PxVehicleSuspensionSweeps` | sweep 版需要路面是 heightfield/trianglemesh；两种模式的取舍与数值要求 | 待核对 |
| Rapier：`HeightField` / `TriMesh`、`DynamicRayCastVehicleController` | 高度场局部查询与轮胎接触的最小实现形态 | 待核对 |
| TORCS / Speed Dreams：赛道 = 分段 + 倾角 + 高差的连续曲面 | "一张曲面"的组织方式（生成/渲染/碰撞都来自同一份赛道定义） | 待核对 |
| BeamNG（技术公开资料） | 全节点/全网格的单一碰撞世界，轮胎与路面同世界 | 待核对 |
| 本仓 `rush-physics-core`（Randy Gaul 血统，61 个文件在树内、非 submodule） | **窄相只有 `rpcBoxtoBox`**；静态射线走 `rpcStaticGrid`；查询回调只认 `rpcBox*`、broadphase pair 也只认 `rpcBox*` | **已核对**（2026-12，读 `collision/rpcCollide.h`、`scene/rpcScene.h`、`broadphase/rpcStaticGrid.h`）：这就是 §3.2 "代价落在新增形状类型" 的依据 |

**要特别核对的四个问题**：
1. 静态三角网格体怎么组织：BVH 的构建方式（SAH / 中位数切分 / 与射线索引共用还是各建一份），
   以及射线查询与窄相是否读同一份三角形加速结构？
2. 圆柱轮子 vs 三角网格的接触生成怎么做（最近点？采样点？接触面片？），稳定性如何？
3. 高速穿透用什么手段（CCD / 按速度收敛子步 / 静态网格的连续查询）？
4. 倾角下轮胎法向力分布：单接触点够不够，还是需要接触面片（patch）？

---

## 6. 分期与门禁

每期都必须**先有门禁再改代码**；每期的"删除"与"新增"同时发生（不许留旧路径）。

### R0 门禁先立（无头，不依赖渲染）—— **已落地，现为红基线**

| 编号 | 门禁（`--drive-test` 里的门禁名） | 期望 | 实测 test_circuit / shanghai_p0 |
|---|---|---|---|
| G-01a | `surface: every render vertex has a collision surface` | 0 缺陷 | 0 / 0（shanghai 另有 112 个顶点被并排走廊盖住，已计数、未隐藏） |
| G-01b | `surface: collision passes through every render vertex` | ≤0.1 mm（浮点地板：弦高预算 5 mm 的 1/50，不是留给几何误差的余量） | **7.0 mm / 1454 mm** |
| G-02 | `surface: vertex normals match the analytic surface` | ≤0.1° | **11.31° / 30.83°** |
| G-03a | `ride: the contact surface has no height steps at cell seams` | ≤0.15 mm（240 Hz 下 0.036 m/s） | **0.03 mm / 0.04 mm**（= 0.007 / 0.011 m/s） |
| G-03b | `ride: the contact surface is the tessellation (chord budget)` | ≤5 mm（= kChordError） | **0.1 mm / 0.1 mm** |
| G-04 | `ride: no probe ever reaches the safety plane` | 0 次 | 0 / **1** |
| G-05 | `ride: no tunneling at 300 km/h` | 穿透 ≤1 mm | **推迟到 R3**：要真实轮子接触点 |
| G-06 | `ride: bumps per 100 m` | >0.5 g 的孤立垂向峰 = 0 | **推迟到 R3**；现在由 G-03b 的 m/s 等效量代行 |

三条实现要点（都是踩过才知道的）：

1. **参考面用差分算，不复用网格构建器**。`ProfileAt` 的中心差分给出解析法线，和
   `Tessellate` 不是同一段代码，所以两边能互相证伪（和 `section: collision matches
   ProfileAt` 同一个思路）。沿 u 中心差分、沿横向**朝格内单侧**差分——带边界上剖面本来
   就有折角，取两侧平均等于把作者写下的折角抹平。
2. **G-01 按 (x,z) 归组、取组内最高角点**。相邻格共享角点，一组一条射线；带边界上同一个
   (x,z) 有两个高度不同的角点，向下的射线只能看到上面那个。并排走廊（pit 贴主赛道）
   覆盖在上面的情况单独计数打印，不许当成豁免悄悄跳过。
3. **G-03 量 r 的跳变，不量偏移本身**。三角化是解析面的分段线性插值，格内 r 就是弦高、
   本来就有几毫米；只有**接缝**处 r 才跳。所以阈值能压到 0.5 mm 而不冤枉合法弦高。

**三个后端曾报完全相同的数字**（RPC / qu3e / nudge）——门禁测的是几何，不是求解器。R1 起
矩阵只跑 RPC（§4.1）。

**G-03 的指标做过一次修订**（不是放宽阈值，是换对象）：原指标是"每 1 m 的 r 跳变 + 坡度
超出量 ≤0.05%"。R1 落地后实测 0.9 mm / 0.09% —— 因为三角网格本身是解析面的分段线性插值，
倾斜弯道上坡度在格内本来就按 1~2% 在变。**那不是缺陷，是线性化**，拿它当判据只会把"网格
逼近得对"判成失败。新指标只在**格缝两侧 ±5 mm** 上量：碰撞面的高度差减掉解析面的高度差，
剩下的就是这道缝贡献的阶跃；合法坡度只贡献 0.005×1% = 0.05 mm，而合并平板当年那道 2.5 mm
台阶会原样留下。

R0 顺手落地的两件事（`git` 里逐位可比）：`Track::CellCornerNormal()` 成为渲染器与 G-02 的
同一入口（现在返回格子平面法线，R2 只改这一个函数体）；`PushStripQuad` 改成四角各带法线
（四角相同时原样返回，`--dump-scene` 的 OBJ 与改动前**哈希相同**）。`Track::SafetyPlaneBody()`
给 G-04 一个可断言的 handle。

### R1 唯一三角化（RPC 三角网格体 + 删合并）

- **R1a 后端**：`rush-physics-core` 新增静态三角网格形状——BVH 构建、射线-三角
  （Möller–Trumbore）、球/盒-三角窄相、外加一条**专用 pair 通道**（网格是静态的，按动态体
  AABB 查 BVH 就够，不必把 `rpcBox*` 全面泛型化）。射线结果与盒命中按同一个"最近命中"合并，
  并列时用形状 uid 打破。
- **R1b 赛道侧**：`collision.cpp` 改为把 `cells_` 的顶点和索引交给一个网格体；删合并机制与
  全部补偿常量；`slab:` 三条预算门禁。
- 门禁：G-01 绿（构造性成立，不再是"测出来相等"）；G-03 的高度跳变立刻为 0；记录 G-06 基线。

**R1 已完成（2026-12）**，实测：

| 门禁 | test_circuit | shanghai_p0 |
|---|---|---|
| `surface mesh: the backend takes the one-mesh surface` | PASS（34759 格 → 69518 三角形） | PASS（15732 格 → 31464 三角形） |
| `surface mesh: the collision surface is the tessellation` | PASS，三角形数 = 格数×2 | PASS |
| `surface mesh: every band of every segment has cells` | PASS | PASS |
| `surface: collision passes through every render vertex` | 0.1 mm（探针自身的求交噪声） | 0.0 mm |
| `ride: the contact surface has no height steps at cell seams` | **0.03 mm** | **0.04 mm** |
| `ride: the contact surface is the tessellation` | 0.1 mm | 0.1 mm |
| `ride: no probe ever reaches the safety plane` | 0 | **2**（见 A-13） |

`section: collision matches ProfileAt` 从 3 cm 级降到 0.000（test_circuit）；
`section: no holes on the band boundaries` 的假缝消失（顺带修了射线-三角在共享边上的
漏判：Möller–Trumbore 的 u/v 判断加了 1e-5 的容差，否则正好压在带边界的探针会两条三角形
都不命中）。

**G-02 仍然是红的**（11.31° / 30.83°）：`CellCornerNormal()` 现在还是"一格一个平面法线
铺满四角"。这是 R2 的全部工作。

### R2 渲染同源（法线 + 打光）—— **法线已落地；打光待做**

- 改：`PushStripQuad` 四角各带解析法线；`kColorShader` 接方向光/环境色。
- 改：`crease:` 门禁退役，换成 G-02。
- 验收：真机看曲面是否连续（这一条必须人工上屏，但**不能只靠它**：G-01/G-02 是无头判据）。

**落地记录（已完成 / 未完成分开写）**

| 项 | 状态 | 证据 |
|---|---|---|
| `Track::CellCornerNormal` 返回解析法线 | **已做** | 法线只由 (走廊, 弧长, 横向位置, 朝内方向) 决定，与格子无关；G-02 11.31°/30.83° → **0.052°/0.028°** |
| G-02 换成独立输入路径（世界坐标 → 投影回 (ci,d,lat)） | **已做** | 否则它和实现读同一份中间量，等于自证 |
| `kColorShader` 接方向光 | **未做** | 历史症状（给墙打光会黑一半）的根因是顶点法线方向错；法线现在对了，但**打光要配合护栏/道具的法线一起验**，属 E-04 真机项。本轮不动它，避免把"看得见的错"换成"另一种看得见的错" |
| `crease:` 退役 | **保留**（原计划退役） | 它量的是 `cell.normal` 沿 u 的折角 = 网格自身的折面程度（碰撞面与它同源，接触法线会跟着跳），和 G-02 量的"渲染法线对不对"是两件事。留着它是**加**一条断言，不是减 |

### R3 轮子碰撞体（消掉"射线打空 = 腾空"）

- 改：`Suspension::Step` 改读轮子接触（先球体、后圆柱）；`Vehicle` 增加轮子形状；
  "未命中"分支删除。
- 门禁：G-04/G-05/G-06 从"基线"变成"必须 0"；回滚门禁（§3.8）保持绿。
- 删：`RayLength()` 反推、`RayHit::inside` 的"buried = 行程限位"特判（改为真实接触）。

**为什么本轮没做（写清楚，不是"忘了"）**：RPC 目前只有一种形状（`rpcBox`），
轮子要有碰撞体积就得在 fork 里加**球体**并且打通 broadphase / 窄相 / 求解器 /
射线索引四层；同时要把悬挂从"读一条射线"改成"读轮子接触"，还要重定
`Vehicle` 的接触点/法线/表面类来源、以及联机快照与回滚里的轮子状态（A-10）。
这是一个**功能级**改造，按本项目的纪律必须先立无头门禁（G-05 高速穿透、
G-06 每 100 m 垂向加速度孤立峰 = 0）再动代码；在没有真机驾驶验证的前提下
半途落地，会把"轮胎疯狂上下跳动"换成"另一处不明跳动"，比现状更差。

### R4 出赛道地面 + 后端收口 —— **地面已落地；后端收口待做**

- 改：地面网格体覆盖全图地面（§3.5）；安全平面降级（§3.6）。
- 删：qu3e / nudge 及其门禁矩阵（§4.2）。
- 门禁：G-04 全绿；`--drive-test` 只跑 RPC；`--bench` 口径重定档。

**落地记录**

| 项 | 状态 | 证据 |
|---|---|---|
| 出赛道地面碰撞网格 | **已做** | 高度全读 `TerrainHeightAt`（与视觉地形同一个函数），2 m 采样，覆盖走廊包围盒 + 40 m；新增三条门禁：处处有地板 0 miss、贴解析地形 ≤5 cm（实测 2.3/3.5 cm）、路面之上 0 poke |
| 地形查询桶索引 | **已做**（本项的前置） | `TerrainHeightAt` 原来每次全扫 5000 条 `terrainRefs_`，35 万个顶点要 70 s；桶索引把候选压到几十条，墙钟回到 13.8 s |
| `--drive-test` 只跑 RPC | **已做** | `--engine` 已删，`RunDriveTest` 只调一次 `RunDriveTestBody` + `RunRollbackTest` + `RunRc1RemoteTest`；`RunThreadedSmokeTest` 也钉 rpc |
| 删 qu3e / nudge | **已做**（2026-12，下一轮首项） | 代码 / 目录 / CMake / CLI / 配置项 / 设置菜单行 / raycast probe 全部删除，清单见 §4.1。删完两图 `--drive-test` 仍 0 failures、四个 rpc 单测 exit=0、`--ui-selftest` OK |
| `--bench` 口径重定档 | **已做** | 8 车（Release，240 Hz）：`step` 0.1242 ms、`vehicle` 0.0594 ms、`sync` 0.0458 ms、`narrow` 0.0700 ms、1% low step 0.2620 ms、3424 steps/s。口径变化：不再有"每个后端各跑一遍"，也没有 `raycast:` 探针行（探针已删）；`cells=` 现在是 1050625（地面网格的整图代理盒把静态射线网格推到 1024 格/轴的上限），见 §8 F-05 |


---

## 7. 明确不做 + 理由

| 不做 | 理由 |
|---|---|
| 给 qu3e / nudge 补形状与功能 | 用户裁定直接移除；nudge 虽有凸多面体能力但性能不可用，补它是给判死的路径续命（AP-07） |
| 用"悬挂查解析剖面"绕过碰撞几何 | 这是第三份几何（AP-01），用户已明确否决 |
| 保留合并平板并调小折角 | 高度跳变与坡度跳变同源，调参不消除（§1.1） |
| 用 10 m 地形网格当赛道外地面碰撞体 | 等于一整套 10 m 减速带（AP-08）；地面层要 ≤2 m 加密 |
| 用"每格一个独立盒"当路面碰撞体 | 盒顶面是平面、四边形四角一般不共面 → 接缝仍有高度残差，不满足 C0（§3.2 表） |
| 多层道路 / 立体交叉（本期） | 方案 (c) 在**表示上**支持它（不要求 (x,z) 单值），但内容、判层、联机回滚是另一件事；要做单独立项 |
| pit 斜肩 0.217 m（v3 升级通路） | v3 折线本来能表达斜坡肩，v4 参数场是另一种拓扑；只在升级别人的 v3 图时出现 |

---

## 8. 未做 / 待修总账（一条都不许丢）

优先级：**P0 阻断主体验**（颠、悬空、看不见曲面）· **P1 正确性**· **P2 内容/工具**。

### A. 曲面重做（本文）

| ID | 项 | 优先级 | 状态 |
|---|---|---|---|
| A-01 | 删合并平板与全部补偿常量（`kSlabBulge`/`kSlabSeamIntrusion`/`padX`/`extraX`） | P0 | **已做**（R1b：`collision.cpp` 410 行 → 217 行） |
| A-02 | 删 `slab:` 三条预算门禁；`section: no holes on the band boundaries` 改为恒 0 | P0 | **已做**（`slab:` 三条删除，换成 `surface mesh:` 三条正面断言） |
| A-03 | 删 `section: physics surface class` 的"窄带豁免"分支 | P0 | **已做**（窄带现在有自己的三角形，不需要豁免） |
| A-04 | RPC 增加**静态三角网格体**（方案 c）：BVH 构建 + 射线-三角 + 球/盒-三角窄相 + 专用 pair 通道 | P0 | **已做**（`collision/rpcTriMesh.{h,cpp}` 约 620 行 + 场景侧每材质一条代理盒；**球/圆柱窄相留给 R3**） |
| A-05 | 轮子碰撞体（球 → 圆柱）+ 接触驱动悬挂/轮胎力 | P0 | 未做（R3，理由见 §6 R3） |
| A-06 | 三角网格体覆盖平台外地面（≤2 m 加密，严格低于路面；出赛道有地面） | P0 | **已做**（`BuildCollision` 第二张网格：TerrainHeightAt 2 m 采样，走廊包围盒 + 40 m；三条门禁 `ground mesh:` / `ground: every point…` / `ground: follows…` / `ground: never pokes…`） |
| A-07 | 渲染顶点法线（解析）+ 路面接光 | P0 | **法线已做**（G-02 0.052°/0.028°）；**接光未做**（E-04 真机项，见 §6 R2） |
| A-08 | 门禁 G-01…G-06 落地 | P0 | **G-01/G-02/G-03/G-04 全绿**（两图 0 failures）；G-05/G-06 推迟到 R3 |
| A-09 | 高速穿透（CCD / 子步上限） | P1 | 未做（= G-05，R3） |
| A-12 | shanghai 374.4/957.0 处路面有洞（1454 mm，直穿安全平面） | P0 | **已修**：R1 换网格后该顶点误差 0.0000 m。它原来是合并平板"用超覆盖盖住"的，删掉合并就没了 |
| A-13 | **开放走廊末样品不落在 length 上**：pit 出口的 `length` 是 700.5 m，末样品在 699.46 m，最后 1.04 m 的格子根本不存在，而 `ProfileAt`/`PositionAt` 在该区间照常给答案——**解析面有、碰撞面没有**，射线直穿安全平面。三条门禁同时指向它 | P0 | **已修**（根因在引擎重采样，不是内容：`Resample` 补末样品到 `length`）。`section: collision matches ProfileAt` 1.6075 → 0.001 m，`seat` 类与 `ride:` 同步转绿 |

| A-10 | 联机：轮子/接触与快照、回滚、远端代理的一致性核对 | P1 | 未做 |
| A-11 | `--bench` 性能口径重定档（去掉静态体数量后重新测） | P1 | **已做**（R4：8 车 step 0.1242 ms / vehicle 0.0594 ms；探针行删除） |

### B. 物理后端收口

| ID | 项 | 优先级 | 状态 |
|---|---|---|---|
| B-01 | 移除 qu3e 适配器 + 目录 | P1 | **已做**（R4） |
| B-02 | 移除 nudge 适配器 + 目录 | P1 | **已做**（R4） |
| B-03 | `--engine` / 三后端矩阵 / bench backend 参数退役 | P1 | **已做**（R4；连带 `[physics] engine` 配置项与设置菜单 PHYSICS ENGINE 行） |
| B-04 | `architecture.md` §5、`physics-upgrade.md` §0.2、`track-v4-testplan.md` §0 的"三后端"条文作废 | P2 | **已做**（R4；`track-v4.md` 的历史实测加注保留） |

### C. 本轮（v4-P7）已落地的改动——保留，但要跟着重做复核

| ID | 项 | 状态 |
|---|---|---|
| C-01 | 采样预算两端取小（剖面步长跨关键帧） | 已做，保留 |
| C-02 | 闭环收尾段预算单独计算（原取到空槽位 1e9） | 已做，保留 |
| C-03 | 采样曲率看终点（折角 4.61° → 3.82°） | 已做；R2 后由 G-02 取代 `crease:` |
| C-04 | 作者源规则"带宽 0 ⇒ 落差 0"（两个生成器） | 已做，保留（同时消掉 T4 0.42 m 台阶） |
| C-05 | 地形按顶点取色 + `PushQuadColors` | 已做，保留 |
| C-06 | `tools/shot_scene.py`（无头看画面；1/z 深度、顶点色插值两条坑） | 已做，保留 |
| C-07 | `kSlabSeamIntrusion` / 窄带豁免 / `section: no holes…` | **本轮补丁，R1 删除**（AP-03） |

### D. 赛道 v4 遗留（不属重做，但必须跟着走）

| ID | 项 | 优先级 | 状态 |
|---|---|---|---|
| D-01 | pit entry 斜线合流段（现在仍是直线楔形，顶点只有 1.4 m 宽）；出口端头同理——pit 走廊末端 5 mm 之外没有路面也没有地形的历史问题，已由 A-06 的地面网格兜住，但"楔形收成点再汇入主平台"仍是内容侧的账 | P2 | 未做 |
| D-02 | L3 的 pit 限速规则（`zones.csv` 已有 `pit_speed` 区间，游戏规则未实现） | P1 | 未做 |
| D-03 | 天空盒贴图（P4 只接了渐变/雾/方向光） | P2 | 未做 |
| D-04 | 真上海数据（需要作者给 GeoJSON/KML/GPS；导入通路已跑通） | P2 | 阻塞：等数据 |
| D-05 | pit 斜肩 0.217 m（仅 v3 升级通路） | — | 明确不做（§7） |

### E. 真机验收（必须人工，且每条都要有对应的无头判据）

| ID | 项 | 状态 |
|---|---|---|
| E-01 | 250 km/h 过 T1/T4：无接缝颠簸（对应 G-03/G-06） | 未验 |
| E-02 | 转向大、压路肩/缓冲带边缘：轮子不再"悬空"（对应 G-04） | 未验 |
| E-03 | 出赛道开上草地：有地面、不追地板（对应 A-06） | 未验 |
| E-04 | 倾斜弯道视觉连续（对应 G-02） | 未验 |
| E-05 | GUI 大厅/联机点击流程（历史遗留：无头只验到会话层） | 未验 |

### F. 生产级审查记下的账（本轮扫出来，未在本轮修）

| ID | 项 | 优先级 | 状态 |
|---|---|---|---|
| F-01 | **默认游戏端口 51232 落在 Windows 保留段里**（本机 `netsh int ipv4 show excludedportrange protocol=udp` = 51174–51273），`EnetTransport::Listen` 只试这一个端口就失败 → **这台机器上主持不了联机**。修法：`Listen` 在 `[port, port+15]` 里找第一个能绑的，并把实际绑到的端口回给会话层（`ad.gamePort` 要用它）。`--net-selftest` 的 4 条 enet 失败是这一条的同一根因（它写死 51232） | P1 | 未做 |
| F-02 | `--net-selftest` 的 3 条 discovery 失败（announce/searcher/one-row）与本机组播回环有关：Python 侧 `IP_ADD_MEMBERSHIP` 能成功，但 lo 上的回环投递没到。测试应把"平台不支持组播回环"报成 SKIP 而不是 FAIL，并保留广播/回环单播通路作为判据 | P2 | 未做 |
| F-03 | `rpc_impl.cpp` 里的 `// TEMP probe` 射线计时（`RpcRaycastProbeAdd` / `Qu3eRaycastProbe`）只为 `--bench` 服务，注释写着"remove with the probe"。删 qu3e 时一起清掉 | P2 | **已做**（R4：`raycast_probe.{h,cpp}` 删除，两处计时与 `leafTests` 计数一并清掉） |
| F-04 | `third_party/qu3e/math/q3Mat3.inl:53` 有一条 `-Wnontrivial-memcall`。它是 B-01 要删的代码，**不修**——修它等于给判死的路径续命（AP-07） | — | **已随 B-01 消失**（整个目录删除，警告不再存在） |
| F-05 | 出赛道地面网格的代理盒是**整图大小**，把静态射线网格推到 1024 格/轴的上限：`cells=1050625`，`m_cellStart` 约 4 MB。不是缺陷（上限本来就是防这个），但地图超过 ~4 km 时应该把代理盒拆块而不是整图一个盒 | P2 | 未做（已知，未到痛点） |

