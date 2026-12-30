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

### 3.4 轮胎：轮子探针 + 接触驱动力 —— **已落地（2026-12，R3）**

**设计改了一处，理由写在这里**：原稿写的是"每个轮子一个碰撞体，挂在车身上（同一 body 的
子形状）"。落地时判定那会给同一个自由度**两套解法**：这个模型的垂向力是弹簧/阻尼在接触点上
算出来的（§3.4 自己的下一段就是这么写的），而一个真挂在车身上的形状会被求解器按接触约束
再解一次——两套力律争同一个自由度，正是要消掉的那类振荡。Jolt 的
`VehicleCollisionTester*` 与 PhysX 的 `PxVehicleSuspensionRaycasts/Sweeps` 也是把轮子做成
**查询**而不是世界里的碰撞体。所以 R3 的形态是：

- **轮子探针（query）**：`IPhysicsWorld::ProbeWheel(center, radius, ignore)` → 最深接触
  {点、法线、穿透深度、表面类}。后端 `rpcScene::SphereContact` 把静态三角网格（路面 +
  出赛道地面）和盒子（墙、别的车）一起比，取 `separation` 最小的那个；网格命中通过它的
  材质代理盒上报，所以表面类与摩擦走的是和射线**同一条**路由。
- **每次两个采样球**（`SuspensionParams::wheelProbeHalfWidth` = ±0.15 m，覆盖胎宽）：取最深的
  那个——压路肩/板边时轮子骑的是**更高**的那一半。单个球在板边上只能看到一半。
- **探针球放在全伸展位置的轮心**：球底就是轮底，于是"穿透量 = 压缩量"。这样压缩量由碰撞
  直接给出，不再用"命中距离 − 轮半径"反推（反推要假设起点在轮心正上方、路面恰在正下方，
  压路肩、板边、车身已沉进路面时全都不成立）。
- **悬空判据只剩一个**：探针没有任何朝上的接触（法线 · 车体上轴 ≤ 0.25 的一律不算地面——
  墙和护栏的侧面会被盒子找到，但它们不是地面）。
- 轮胎力模型用探针给的**接触点**，法向力由弹簧/阻尼在该点算，切向力由轮胎模型按该点的滑移算。
- 数值：300 km/h = 83 m/s，240 Hz 子步 0.35 m。探针是**位姿的纯函数**（不是扫掠），所以
  "一个子步跨过 0.35 m"不会让它漏掉地面：球心沉到面以下只会让穿透更深，不会"没接触"。
  深度方向的兜底是 `kDeepContact = 1.5 m`（见 `rpcTriMesh::SphereContact` 的注释）。

**目标态仍是圆柱**（半径 = 轮半径、宽度 = 胎宽）：需要"圆柱 vs 三角"的接触生成。排在 §8 A-05
的余项里，理由见该行。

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

### 3.8 联机与回滚 —— **已核对（2026-12，R3）**

- 探针是**车身位姿的纯函数**：没有"轮子自己的位置"要存，也没有跨子步的接触缓存。所以
  `Vehicle::SaveState/RestoreState` 恢复位姿后，下一子步的接触必然逐位重算成同一个值。
  `Suspension::State` 里的 `corner.compression`（阻尼要用的上一次压缩量）本来就在快照里。
- 轮子的转角/转速（`state_.wheels[i]` 的滑移、`wheelOmega/wheelAlpha`）已在
  `VehicleSnapshotState` 里，与本次改动无关。
- **远端车不是 `Vehicle`**：`RemoteProxies::Build` 给每个远端座位建一个 `mass=0` 的静态盒，
  由 `SetTransform` 跟着快照走，没有悬挂、没有探针——所以不存在"远端车轮子参与接触"这件事。
  但那个盒**对本地车的探针可见**（它是盒子），也就是本地车可以把轮子压在别的车身上：这是
  想要的（能骑上去），不是缺陷。
- 门禁：`rollback`（回滚后 10 tick 逐位一致）与 `rc1remote` 全绿。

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
| 球体 | 轮子（第一步） | **已做（R3）**：`rpcBox::SphereContact` / `rpcTriMesh::SphereContact` / `rpcScene::SphereContact` |
| 圆柱 / 凸包 | 轮子（目标态） | 未做（§8 A-05 余项）；参考 Jolt `VehicleCollisionTesterCastCylinder`、PhysX `PxVehicleSuspensionSweeps`（源码未核对，§8 F-06） |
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
| G-05 | `ride: the wheel never loses the ground at 300 km/h` / `…never sinks below the road…` | 0 次丢面、0 次穿透 | R3 落地：**0 / 0**（两图） |
| G-06 | `ride: bumps per 100 m at 250 km/h` | 每 100 m 超过 0.5 g 的垂向脉冲 = 0（**不是**"孤立峰"：换了残差这个对象之后不需要长度限制，见 R3 落地记录） | R3 落地：**0**（两图，共 36.8 km 扫面） |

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
| `crease:` 退役 | **已退役（2026-12-29）** | 两个理由：① 它量的 `TrackCell::normal` **没有消费者**——渲染读 `CellCornerNormal`（解析法线），碰撞体读 `cell.corner[]` 由后端自己算三角形法线（collision.cpp §1），玩家碰不到这个字段；② 那个 5° 是照着实测挑的（实测 shanghai 4.73°、test_circuit 3.69°，而注释写"实测基线 1.65°/3.82°"），属于 [never-again AP-11](never-again.md)。换成 `surface: no zero-area cells`（零面积为 0，零容差），并把"扭转要和格子尺寸相称"的实测（shanghai 9.87×、shanghai_p0 1.45×、test_circuit 0.99×）留在 `[info]` 里等口径定下来再进门（T39） |

### R3 轮子探针（消掉"射线打空 = 腾空"）—— **已落地（2026-12）**

- 改：`Suspension::Step` 改读 `ProbeWheel` 的接触（形态见 §3.4）；"未命中 = 腾空"变成
  "没有任何朝上的接触"，不再是两种状态要特判。
- 删：`SuspensionParams::RayLength()`（行程不再反推）、`RayHit::inside`（"buried"这个概念
  本来就是因为射线没法表达穿透）、以及**整条批射线通道**（`IPhysicsWorld::RaycastBatch`
  / `rpcScene::RayCastBatch` / `RaycastMeshesBatch` / `rpcDynamicAABBTree::QueryBatch` /
  `rpcRayIndex::RaycastBatch` 的默认实现）——它存在的唯一理由就是"4 个悬挂硬点一次遍历"，
  现在没有调用者了。留着它等于给不存在的用途维护一条通路（AP-07 的镜像）。
- 后端新增：`rpcBox::SphereContact`（含"球心在盒内"的最近面逃逸）、
  `rpcTriMesh::SphereContact`（BVH + 平面距离 + `kEdgeSlop` 足迹判定）、
  `rpcScene::SphereContact`（网格 + 盒子取最深）。
- 门禁：G-05/G-06 见 §6 R0 的表；G-04 全绿；`rollback` / `rc1remote` 保持绿（§3.8）。

**落地记录**

| 项 | 状态 | 证据 |
|---|---|---|
| `ProbeWheel` 接口 + RPC 实现 | **已做** | 球 vs 三角形：`separation = dot(n,c) − planeDistance − radius`（负 = 重叠）；球心沉到面以下继续报更深的接触，不报"没找到" |
| `Suspension::Step` 读接触 | **已做** | 每轮 2 球（±0.15 m）取最深；`compression = 穿透量`；`suspensionLength = rest − compression` |
| 删 `RayLength` / `RayHit::inside` / 批射线 | **已做** | `RaycastBatch` 从接口、适配器、场景、BVH、ray index 与测试包装里全部消失 |
| 标定：静态压缩 = mg/(4k) | **已做**（新门禁 `suspension: static compression is the corner load`） | 实测 0.048 m（四轮），与 750 kg / 38 kN/m 完全一致——换探针没有改变静止高度 |
| G-05 300 km/h 不断地面 | **已做** | test_circuit 56210 采样 / shanghai 49730 采样，`miss = 0`、`below = 0` |
| G-06 每 100 m 垂向脉冲 | **已做** | test_circuit 67450 采样（19517 m）0 峰；shanghai 59675 采样（17267 m）0 峰 |
| 指标自证（合成输入） | **已做** | 2.5 mm 台阶（当年合并平板的缺陷）→ 1 个峰；400 m 半径竖曲线（实测 1.85 g、277 个样本）→ 0 个峰 |

**G-06 的指标在落地时换过对象（不是放宽），生产级审查之后又改了一次计数规则**

先按"接触面绝对高度"喂四分之一车模型，被边角噪声顶在门槛上（11 个假峰，全部
0.50~0.60 g）。根因是绝对高度里混着两样**合法**的东西：真实竖曲线（1~2 g、几百个样本）
与三角化的线性化（每跨一条三角形边界斜率变一次）。接缝只存在于"接触面 − 解析面"的
**残差**里（解析面连续由 G-02 保证、弦高预算只有 0.1 mm），所以改成量残差。

门槛没动，含义可换算：240 Hz 下 0.5 g ⇔ **1.8 mm 的台阶**；当年的 2.5 mm 台阶是
0.68 g，照样判得出；现在的实测残差 0.03 mm = 0.01 g，余量 50 倍。

审查抓到的两条（都已改）：

1. **剔"别人的面"不能按大小剔**。并排走廊（pit 入口贴着主赛道、实测高 9 mm）压在上面时，
   探针拿最深接触，踩的是别人那张面。第一版按 `|残差| > 2 mm` 逐样本剔除——而一条真缺陷
   （1.8~2.5 mm 的台阶）的残差就在同一量级，**过滤器把要检出的东西自己剔走了**，唯一
   守卫是"剔除比例 < 20%"，一两个样本的局部缺陷永远过关。改成按**长度**剔：连续 ≥ 20 个
   样本超 2 mm 才算"另一位面"（那是几十米长的重叠区），接缝只有 1~几个样本。剔除比例
   仍然有断言（< 20%），剔光了会失败。
2. **"连续样本数 ≤ 3 才算峰"这条限制删掉了**。它本来是为了不把真竖曲线数成颠簸，但换了
   残差这个对象之后，真竖曲线/搓板/倾角都在解析面里、相减时一起被减掉，残差里不可能
   出现"持续的合法高值"；而这条限制会把一条 1 m 宽的真实缺陷（≈3.5 个样本）漏掉。
   现在：一段连续超阈值 = 一个脉冲，不看长度。持续几十米的残差高值另有
   `ride: the contact surface is the tessellation (chord budget)`（5 mm）先红。

**自证也一并改成走真实管线**（`scanLine`，含剔除那一步），五条：

| 合成输入 | 期望 | 实测 |
|---|---|---|
| 一个格子长（5 个样本）的 2.5 mm 台阶 | 判出 | 1 |
| 单样本 2.5 mm 尖刺 | 判出 | 1 |
| **1 m 宽**（4 个样本）的 2.5 mm 缺陷 | 判出（上一版会漏） | 1 |
| 残差里的一条竖曲线（28 m / 0.2 m） | 不判出，且推不过门槛 | 0 / 0.26 g |
| 400 个样本长的 8 mm 高残差（并排走廊） | 不判出，且被剔除 | 0 / 400（其余 9 条断言另计） |

自证自己返工过两次，都写着：单抛物线两端斜率不为零（那个 18 g 的峰其实是折角）；
0.405 m 的幅度撞上压缩量钳位（机械行程 0.27 m），加速度掉到 0.19 g。

**落地时抓到的一个真 bug**：`rpcBox::SphereContact` 在"球心已经在盒内"的分支里少加了半径，
于是球压得越深、报出的穿透越浅——被 `suspension: body does not sink under 300 km/h downforce`
当场抓住（车在 30 kN 下压力下直接沉进路面）。修法是 `separation = −(radius + 到最近面的距离)`。

**没做的**（记在 §8）：圆柱/凸包、胎宽上 3 球以上的接触面片（A-05 余项）；
Jolt/PhysX 源码核对（F-06——本轮的设计依据是"球心到三角形平面的有符号距离 + 足迹判定"
加仓内已有的力律，**没有**抄它们的实现，所以那份核对债仍然欠着，不能写成已核对）。


### R4 出赛道地面 + 后端收口 —— **全部已落地（2026-12）**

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
| A-01 | 删合并平板与全部补偿常量（`kSlabBulge`/`kSlabSeamIntrusion`/`padX`/`extraX`） | P0 | **已做**（R1b：`collision.cpp` 从 410 行删到 217 行，后续并入地面网格后为 297 行） |
| A-02 | 删 `slab:` 三条预算门禁；`section: no holes on the band boundaries` 改为恒 0 | P0 | **已做**（`slab:` 三条删除，换成 `surface mesh:` 三条正面断言） |
| A-03 | 删 `section: physics surface class` 的"窄带豁免"分支 | P0 | **已做**（窄带现在有自己的三角形，不需要豁免） |
| A-04 | RPC 增加**静态三角网格体**（方案 c）：BVH 构建 + 射线-三角 + 球/盒-三角窄相 + 专用 pair 通道 | P0 | **已做**（`collision/rpcTriMesh.{h,cpp}` 约 620 行 + 场景侧每材质一条代理盒；**球/圆柱窄相留给 R3**） |
| A-05 | 轮子碰撞体（球 → 圆柱）+ 接触驱动悬挂/轮胎力 | P0 | **球体探针已做**（R3：`ProbeWheel`，每轮 2 球，接触驱动弹簧/阻尼/轮胎力）。**余项**：圆柱/凸包窄相；胎宽上 3 球以上的接触面片——2 球在板边上来回取最深会给出一个 3 cm 级的压缩跳变，接触面片能把它抹平。两项都不在 R3 的验收里：圆柱是另一套几何（圆柱 vs 三角），接触面片则要先把"单一压缩量"改成"支撑面"，那是悬挂模型的改动 |
| A-06 | 三角网格体覆盖平台外地面（≤2 m 加密，严格低于路面；出赛道有地面） | P0 | **已做**（`BuildCollision` 第二张网格：TerrainHeightAt 2 m 采样，走廊包围盒 + 40 m；三条门禁 `ground mesh:` / `ground: every point…` / `ground: follows…` / `ground: never pokes…`） |
| A-07 | 渲染顶点法线（解析）+ 路面接光 | P0 | **法线已做**（G-02 0.052°/0.028°）；**接光未做**（E-04 真机项，见 §6 R2） |
| A-08 | 门禁 G-01…G-06 落地 | P0 | **G-01…G-06 全绿**（两图 0 failures）。G-05/G-06 在 R3 落地：300 km/h 扫面 0 丢面 0 穿透；250 km/h 每 100 m 垂向脉冲 0；两条都用合成输入自证过判别力 |
| A-09 | 高速穿透（CCD / 子步上限） | P1 | **已做**（不是靠 CCD：探针是位姿的纯函数，球心沉到面以下只会让接触更深，所以"跨过 0.35 m 就漏掉地面"这种穿透不存在；300 km/h 实测 0 丢面 0 穿透） |
| A-12 | shanghai 374.4/957.0 处路面有洞（1454 mm，直穿安全平面） | P0 | **已修**：R1 换网格后该顶点误差 0.0000 m。它原来是合并平板"用超覆盖盖住"的，删掉合并就没了 |
| A-13 | **开放走廊末样品不落在 length 上**：pit 出口的 `length` 是 700.5 m，末样品在 699.46 m，最后 1.04 m 的格子根本不存在，而 `ProfileAt`/`PositionAt` 在该区间照常给答案——**解析面有、碰撞面没有**，射线直穿安全平面。三条门禁同时指向它 | P0 | **已修**（根因在引擎重采样，不是内容：`Resample` 补末样品到 `length`）。`section: collision matches ProfileAt` 1.6075 → 0.001 m，`seat` 类与 `ride:` 同步转绿 |

| A-10 | 联机：轮子/接触与快照、回滚、远端代理的一致性核对 | P1 | **已核对**（§3.8）：探针是位姿纯函数、无需新增快照字段；`rollback` 与 `rc1remote` 全绿；远端车是 `mass=0` 静态盒，没有 `Vehicle`/悬挂，但**对本地探针可见**（能骑上去） |
| A-11 | `--bench` 性能口径重定档（去掉静态体数量后重新测） | P1 | **已做**（R4：8 车 step 0.1242 ms / vehicle 0.0594 ms；探针行删除） |

### B. 物理后端收口

| ID | 项 | 优先级 | 状态 |
|---|---|---|---|
| B-01 | 移除 qu3e 适配器 + 目录 | P1 | **已做**（R4） |
| B-02 | 移除 nudge 适配器 + 目录 | P1 | **已做**（R4） |
| B-03 | `--engine` / 三后端矩阵 / bench backend 参数退役 | P1 | **已做**（R4；连带 `[physics] engine` 配置项与设置菜单 PHYSICS ENGINE 行。v2.0.0 审查又抓到 `RunThreadedSmokeTest` 还在往配置里写 `[physics] engine`，已删） |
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
| F-01 | **默认游戏端口 51232 落在 Windows 保留段里**（本机 `netsh int ipv4 show excludedportrange protocol=udp` = 51174–51273）→ **已修**，见下条 F-01R；原条目保留不改写（本机 `netsh int ipv4 show excludedportrange protocol=udp` = 51174–51273），`EnetTransport::Listen` 只试这一个端口就失败 → **这台机器上主持不了联机**。修法：`Listen` 在 `[port, port+15]` 里找第一个能绑的，并把实际绑到的端口回给会话层（`ad.gamePort` 要用它）。`--net-selftest` 的 4 条 enet 失败是这一条的同一根因（它写死 51232） | P1 | 未做 |
| F-02 | ~~`--net-selftest` 的 3 条 discovery 失败与本机组播回环有关，应报 SKIP~~ → **诊断被推翻，已修**：3 条失败不是组播回环，而是 F-01 的同一根因。两个发现 socket 都报 `(range busy, ephemeral)`，落在 53680/53681 这种临时端口上，而广播扇出仍然打向 51231–51238——谁也收不到谁。详见 F-01R | P2 | **已修** |
| F-03 | `rpc_impl.cpp` 里的 `// TEMP probe` 射线计时（`RpcRaycastProbeAdd` / `Qu3eRaycastProbe`）只为 `--bench` 服务，注释写着"remove with the probe"。删 qu3e 时一起清掉 | P2 | **已做**（R4：`raycast_probe.{h,cpp}` 删除，两处计时与 `leafTests` 计数一并清掉） |
| F-04 | `third_party/qu3e/math/q3Mat3.inl:53` 有一条 `-Wnontrivial-memcall`。它是 B-01 要删的代码，**不修**——修它等于给判死的路径续命（AP-07） | — | **已随 B-01 消失**（整个目录删除，警告不再存在） |
| F-05 | 出赛道地面网格的代理盒是**整图大小**，把静态射线网格推到 1024 格/轴的上限：cells=1050625，m_cellStart 约 4 MB。不是缺陷（上限本来就是防这个），但地图超过 ~4 km 时应该把代理盒拆块而不是整图一个盒 | P2 | 未做（已知，未到痛点） |
| F-06 | §5「参考实现与文献」的源码核对**一直没做**（Jolt `VehicleCollisionTesterCastSphere/Cylinder`、PhysX `SuspensionSweeps`、Bullet `btRaycastVehicle` 的取舍细节）。R3 的设计依据是"球心到三角形平面的有符号距离 + 足迹判定"加仓内已有力律，**没有**抄它们的实现，所以 §5 不许写成已核对 | P2 | 未做 |
| F-07 | 探针把 vehicle 段从 0.0594 抬到 0.1421 ms/step（8 车 / 240 Hz）：每车每子步 8 次 BVH 下降 + 8 次 broadphase 盒查询。`step` 本身没变（0.1242 → 0.1244），所以贵的是"每帧一次的车载计算"，不是求解器。可优化点：网格已给出深接触时跳过盒查询；按车缓存"附近有哪些网格" | P2 | 未做（已测，未到痛点） |
| F-08 | `rpcTriMesh::SphereContact` 的深层兜底是**硬悬崖**：球心沉到面下超过阈值就彻底没有接触，四轮同时读成腾空。阈值 v2.0.0 从 1.5 m 收到 `kMaxSink = 0.5 m`（见 F-11，收它的原因是向上探 1.5 m 会把头顶的面当成地面）。0.5 m 仍是悬挂行程（0.27 m）的近两倍，越界时安全平面盒接得住；但这条边界**没有断言看着**。真要做干净，应该在探针里区分"没找到"与"埋在下面太深"（后者的正确响应是位置级修正，不是更大的力） | P2 | 未做（阈值已收口，断言缺） |
| F-01R | **F-01 的正式修法（2026-12，v2.0.0）**：端口不再是常量，而是「端口段 + 回退段」。游戏端口 `51230..51237`，发现端口 `51238..51245`（原来是 51231，与游戏段在加上 span 后会重叠——顺手补了一条门禁 `game and discovery blocks never overlap`）；两段都在 Windows 动态保留段被整段关掉时退到 `39780..39787` / `39788..39795`。**关键是回退段必须是对手可计算的**：原来的回退是"临时端口"，等于每个实例绑一个别人猜不到的端口、广播还打向没人监听的固定段，现象与"没人在开局"完全一样。`ITransport` 新增 `BoundPort()`，`Listen` 改成收候选端口表（策略留在会话层，传输层只做机械部分）；v4 会话与 rc1 主机都用它把**真正绑到的端口**写进 ANNOUNCE。`--game-port` 连带的发现端口改成 `+kGamePortSpan`。门禁：`ports come from the plan`、`neither instance settles for an ephemeral port`、`the bound port comes from the plan`、`a second host moves to the next free port`、`the announcement carries the port the host bound` | P1 | **已做**（`--net-selftest` 从 7 FAILURE 到 OK） |
| F-09 | 握手包里还带着 `physicsEngine` 字段（默认 0 = qu3e），全仓无人赋值也无人读：每个客户端都在宣告一个已删除的后端 | P2 | **已做**（v2.0.0：字段从 `RulesPacket` 删除，v4 `kProtocolVersion` 2→3、RC1 `kProtoVer` 0x11→0x12；`rules` 211→210 B，`welcome` 269→268 B、`raceStart` 219→218 B 的字节数门禁同步改并写明推导（这是线格式变更，不是放宽）。旧版本对端现在会被版本检查干净拒掉） |
| F-10 | `docs/online/roadmap.md` 的 rollback 验收要求"三后端各跑一遍"（§`rollback[*]`），与现在的单后端不符；历史文档，加注比改写合适 | P2 | **已做**（v2.0.0：加注作废） |
| F-11 | **探针的"实心半空间"假设**：`rpcTriMesh::SphereContact` 把每个三角形当成向下延伸的实心体，所以**球心上方**的平面会被读成"球沉到了面下"。查询原本向上探 1.5 m，于是一座 1.4 m 高的桥面/隧道顶会赢过下方的路面，读成四轮到底。v2.0.0 把向上探的余量收到 `kMaxSink = 0.5 m`（两倍悬挂行程），越过就判"不是这张面"。**余项**：低于车身高度（约 1 m）的顶棚仍会被当成地面；真要区分得引入"面朝上/朝下"的几何上下文，属多层道路立项 | P2 | **已收口（0.5 m）** |
| F-12 | **阻尼上限的量纲**：`damperCap = k * 0.30f`，`k` 是 N/m，0.30 当作米来读即"压 0.30 m 的弹簧力"，量纲自洽；上限值是否合适是**调车问题**，不是缺陷。审查报告称"量纲错误"经核实不成立，不改（改它等于在没有对应门禁的情况下重调悬挂） | — | 明确不做 |
| F-13 | `CompressionLimit()` 0.27 m > `suspensionRestLength` 0.16 m，行程比杆全伸长还长，压缩量超过 0.16 m 时 `suspensionLength` 为负（轮子被画到轮心之上）。只在重砸路肩/落地时出现，`--drive-test` 的 `suspension:` 与 `ride:` 门禁都够不到那段。改 `restLength` 会动静态高度与 `kStaticSuspension = 0.112` 这组已入文档的数，属单独一轮 | P2 | 未做 |
| F-14 | 探针两球在胎宽上 ±0.15 m，球半径 0.33 m ⇒ 横向够到 0.48 m，轮子旁边 0.33 m 的路肩/板上沿不用接触就能"爬上去"；且支撑力施加在 `contact.point`（可偏离轮柱 0.15 m）会在倾斜/压肩时注入横滚力矩。前者是"两球当 28 cm 胎宽"的既定取舍（A-05 的接触面片才能干净解决），后者是施加点选择 | P2 | 未做（设计取舍，见 A-05） |
| F-15 | `rpcTriMesh::SphereContact` 的足迹判定只认"球心投影落在三角形内 ±2 cm"，所以球体压过 90° 台阶棱边（悬出可达 0.31 m）时报 miss，轮子在路缘/平台边缘会提前腾空；法线也只有面法线（棱边接触被量化成三角形法线）。**两项都是刻意的**：换成标准的"球心到三角形最近点"会在相邻三角形边上给出斜法线噪声，正是 R3 要消掉的东西。要做得干净需要接触面片（A-05） | P2 | 明确不做（见 A-05） |
| F-17 | **Web 包的音频回调每帧抛异常**（v2.0.0 在真实浏览器里发现的，不是读代码发现的）：miniaudio 的 WebAudio glue 用 `Module.HEAPF32.buffer` 包混音缓冲，新版 Emscripten 不再把 HEAP 视图挂在 `Module` 上 → 玩家第一次点击（解锁 AudioContext）之后 `onaudioprocess` 每帧抛 `Cannot read properties of undefined (reading 'buffer')`，**网页版从来没出过声**，控制台还刷满。另有 `Module._ma_device__on_notification_unlocked` 在 -O3 下不存在。修法：glue 改用模块作用域的 `HEAPF32`；未导出的解锁通知加 `typeof` 护栏（本游戏不消费设备通知，混音在数据回调里）。两处都在 `miniaudio.h` 里注明"Local change (Apex Rush)" | P1 | **已修**（浏览器实测：点击后 0 console error，菜单可键盘操作） |
| F-16 | 探针此前把**车身盒**（另一辆车）的 `userData` 当表面类读：那个字段在车身盒上是 part 标签（+1），part 1/2 正好解码成 Grass/Gravel，于是轮子压在别人前翼上会拿到 0.55/0.30 的抓地。v2.0.0 与射线/接触通路一样用 `meshMaterial >= 0` 区分代理盒，非代理盒不上报表面类 | P2 | **已修** |


### G. 门禁阈值 vs 推导值（AP-11 扫出来的账）

这一节记的是"阈值是从实测反推出来的"那一类门禁 —— 它们的通过依赖阈值本身，不是设计
承诺。[never-again.md](never-again.md) AP-11 立了规矩：阈值必须能推出来，推不出来就写
设计值让门真红，然后修实现。逐条结果如下。

| 编号 | 门禁 | 问题 | 现状 |
|---|---|---|---|
| G-01 | crease: the surface never folds harder than the budget | 量的 TrackCell::normal **没有消费者**；5° 是照实测挑的，注释写"实测基线 1.65°"而实测 4.73° | **已退役**（R2），换成零容差的 surface: no zero-area cells |
| G-02 | section: collision matches ProfileAt | 文档写容差 2 cm，代码写 3 cm | **已收口到 0.02**（实测 0.0111 / 0.0011 / 0.0008，三张图都过） |
| G-03 | [info] surface class: N narrow-band samples ... | classUnresolvable 从未自增，恒打印 0 —— 一条永远绿的假指标 | **已删**（R1b 删掉"窄带豁免"之后它就是残骸） |
| G-04 | 	urbo.lag_ms | 设计 tau = 0.40 s，判据写成 150–900 ms（上界等于没有） | **已改成 bs(t63-400) <= 5 ms**（实测 397.33；5 ms = 一帧 1.33 ms 的量化 + 端点偏差） |
| G-05 | section: polyline is smooth enough (no kerb sawtooth) | 注释自己推出"4° 预算里 2.4° 被平滑部分占掉，留给额外折角只有 1.6°"，代码却把 4° 全当余量；且上限随"作者每样品均值"放大，上赛发夹处绝对允许量 ≈14.5° | **未修**：实测超出 shanghai_intl 2.93° / test_circuit 1.94° / shanghai_p0 0.91°。按注释自己的推导收到 1.6° 会让两张图红 —— 修法在**重采样**（与 chord budget 12.9 mm、umps per 100 m 0.0065 同一根因：重采样在作者中心线之上又加了折），归 T22 |
| G-06 | ide: the contact surface is the tessellation (chord budget) / ide: bumps per 100 m at 250 km/h | 阈值本身是对的（5 mm = kChordError / 0），实测 0.0129 / 0.0065 就是**真红** | 保持红，归 T22。physics_tests.cpp 里"弦高预算只有 0.1 mm"的说法已改正（那是 test_circuit 的实测值，不是预算） |
| G-07 | erify.py 的 lap-sim cross-check | 0.30 s / 1.0 km/h / 0.10 MJ 三个容差都是"实测值的两倍"，属限幅器 | **已退役**，换成零容差的 lap-sim script（判车数据逐字一致 + 圈速在数据窗口内）。逐点差改用 	ools/lapsim_diff.py 量（T38） |
| G-09 | profile: platform never folds over itself | **新增的根因门**：世界坐标 = 中线 + right·L，偏移量 |L| 达到该处曲率半径时那条带穿过曲率中心**翻面**，相距几米的两片平台叠在同一块地面上。判据是偏移映射的雅可比 `1 + L·(dRight/ds·T) > 0`（**零容差**，0 是数学奇点）；宽带沿 s 变化只剪切、不改变单射性，所以不能拿相邻样品各自的外沿点连线去判（test_circuit 在 R=315 m、偏移 23.5 m 上那样误报过一次） | **已修（2026-12-30）**：三张图全绿。上赛雅可比最小 **+0.092**、翻面样品 **0 / 21306**（原 −4.15 / 75 个）；test_circuit 0.300 / shanghai_p0 0.312 不变。修法见 §H「最终修法」——dense 折点 + 窗常量 fold_room 收宽（缓冲带→半宽，pit 咬合区豁免右半宽） |
| G-08 | surface: cell twist stays within what its own size allows | 尺寸相关的扭转预算（min(kChordError, 最短边×tan1°)）在**收尖格**上口径未定：短边趋零时比值发散，会稳定误报 | **只打印不判定**（实测最大 9.87× / 1.45× / 0.99×），口径定下来再进门（T39） |

### H. 上赛 7 条红的根因：平台翻面（2026-12-30）

一节的门禁里有 6 条同时红（`ride: chord budget` 13.7 mm、`ride: bumps` 0.0097、
`ride: cell seams` 0.36 mm、`terrain: apron` 0.386 m、`ground: follows` 0.064 m、
`ground: never pokes` 1 次），它们分散在三个测试函数里、量的对象各不相同，所以
一直被当成几个独立缺陷。这一轮把每一条都打了现场，结论是**同一个根因**：

**平台横向偏移超过了该处的曲率半径，偏移曲线自交（翻面）。**

证据链（都在 `build-static-avx2` 上量的）：

| 门禁 | 现场 | 说明 |
|---|---|---|
| `ride: chord budget` 13.7 mm | ci=0 seam=532.3 lat=−17.888，命中类 = **Grass**，`TerrainHeightAt` 给 9.5988、`SurfacePointAt` 给 9.8736（= 路面） | 竖着连打三层：9.8869 / 9.8733 / 9.5994。最上一层的**任何走廊解析面都无法解释**（主赛道 9.8736、pit 在 77 m 外），而枚举覆盖该 (x,z) 的格子发现是 `band=0` 的**三段**：d=528.6、528.8、**532.3** —— 相距 3.7 m 的两片平台叠在同一块地面上 |
| `terrain: apron` 0.386 m | ci=0 side=0 d=2803.7，外沿 4.426，地面 4.041 | `TerrainSampleAt`（新加，见下）显示这个点落在**另一个样品**的平台内（沿边插值前 `signedEdge=−0.007`，插值后＋0.015，但另一个样品仍把它判成平台内），地面因此被压到那个平台的低壳。`CorridorIdAt` 却报 −1：沿中线投影的查询看不见"另一片平台" |
| `ground: follows` 0.064 m | (698.3, 229.0) | 2 m 地面网格在发夹弯外沿上的弦高 κ·h²/8，κ≈1/8 m⁻¹ —— 外沿自己在那儿转 180° |

顺带修掉的两个**真缺陷**（不是门禁问题）：

1. **`TerrainHeightAt` 的外沿/平台内是硬切换**：外沿外 2 cm、平台内 28 cm（低壳），
   跳变正好落在平台外沿上。门禁在外沿外 1 m 读到的是深壳，而 2 m 地面网格跨着这
   道崖插值又会在路面上冒头（实测 +13 mm）。现在外沿两侧给同一个高度
   （`kTerrainApronDroop`），降深沿横向在 1.5 m 内完成——全在最外那条带（≥3 m）
   底下，看不见。
2. **只取"最近样品"的边**：相邻样品的外沿横向位置相差 ~1.1 m（上赛 d≈2803 实测），
   于是"外沿外 1 m"的那一点被判成"平台内 7 mm"。现在按**沿边插值**（`TerrainRef`
   新增 `prev/next/prevLen/nextLen`，按弧长在相邻样品之间插值，t 钳到 ±0.5，两个
   样品在中点给出同一个值）。
3. 天花板（"别的平台底下的地面必须更低"）原来对自己也生效，把外沿那一支又压回低壳。
   现在排除选中的那个样品，只压"别的平台下面"。

这三处让 `TerrainHeightAt` 成为**连续**函数（原来是分段硬切换），
`test_circuit` / `shanghai_p0` 因此掉了一条 `terrain: keeps a gap under the road`
的假红（那条门禁原来写死 `> 0.02`，而外沿的设计间隙就是 `kTerrainApronDroop`
= 0.02 —— 现在读同一个常量）。

**最终修法（2026-12-30，`verify --quick` 14/14）**——两件事都做了，且都没动行驶面设计宽度的判据：

1. **折点整圈 0.5 m dense 落盘**（`centerline.csv` 1990 → 11010 点）：样条没有
   "10 m → 1 m 间距跳变"可切，建出的曲线与源折线逐点一致，R≈2.8 m 尖折消失。
   配套 `LAP_TARGET` 迭代校准（5444.90）+ `ENGINE_TOTAL=5450.78` 把 `lap_line`
   换算到引擎米制，守住"建出圈长 = 作者源圈长"（checker band ≤ 3）。
2. **窗常量 `fold_room` 收宽**（生成器 `params(d)`，与 kerb_val 同一哲学）：
   每个弯窗预计算 `room = min(三点外接圆, Hermite sheared 半径) × FOLD_R_DERATE(0.78)
   − KERB_CLEARANCE(0.9)`，按 `FOLD_RAMP=98 m` 权重混入；收宽顺序缓冲带 → **半宽**
   （不收 kerb_w——左右共享单值）；**pit 让出区间 ±FOLD_RAMP 内不收右半宽**
   （那里 R≈10 m 不构成翻面，收了会把 pit 咬合缝顶出 3 cm）。d=4465.9 收完
   雅可比 −0.139 → 门禁过。

顺带解掉的两个**真缺陷**（与翻面无关但挡门禁）：

- **物理堆 20 MB 耗尽**（`rpcMemory.h`）：dense 折点下墙段 ~41k 个 body+box ≈ 21 MB，
  `Allocate` 返回 NULL 后 placement-new 打出 0xC0000005（零输出、固定偏移）。
  扩到 **128 MB**（推导写在常量注释里），并给 `CreateBody`/`AddBox` 加了空指针
  显式失败 + `EmitWall` 失败计数上报（不再静默丢墙）。
- **`ground: follows` 的两处归属跳变**（0.73 → 0.011）：
  ① 内场"两段赛道等距脊"（最小等距 e=21.15，两段 y 差 4 m）上，`BLEND=30` 的
  交接半径 40 m 让两层外延各占 70%，winner 一翻脸地面跳 2.6 m —— `BLEND` 改
  **10**（交接完成于外沿外 20 m < 脊的 21.15 m），脊上两侧都交还作者地形；
  ② 侧向 45 m 处沿轴零点落在相邻样品的 cover 缝里（|along|=1.62/1.27 > 1.12），
  整格候选全灭掉回纯网格，与邻点的外延差 0.17 m —— `TerrainSampleAt` 在
  `!near` 时**退到桶内中心最近的样品**走同一条外延公式（最近的不会是"几百米外
  直道样品"），不再掉纯网格。apron 门禁因此保持 0 台阶（cover 地板动过 2 会把
  别的平台天花板引进来，已回退，实测 0.307 m 红 → 撤回）。

#### H.1 两处试过并**撤回**的方案（实测否决，别再走一遍）

| 假说 | 做法 | 实测结果 |
|---|---|---|
| 样条的切线丢掉了长度权重 | `HermiteCR` 换成弦长参数化的中心差分 `m = (p2−p0)·\|p2−p1\|/(\|p1−p0\|+\|p2−p1\|)` | **更差**：雅可比 −4.15 → **−4.26**，还带红 `surface: collision passes through every render vertex`（0.0080）与 `ground: follows`（0.064 → **0.891**）。已 `git checkout` 撤回 |
| 折点太稀（1 m 弯 / 10 m 直） | 把作者的 0.5 m dense 折线整圈写进 `centerline.csv`（1870 → 10903 点） | fold **−4.15 → −0.205**、`ride chord`/`cell seams` 两条**转绿**——方向对；但**建出来的圈长改了**（`laps: checker band` 差 7.18 m，圈速 1:30.45 → 1:29.95），破坏"建造长度 = 作者源长度"这条不变量，已撤回 |

第二条的结论留着：翻面主要是**样条在"10 m 直道 → 1 m 弯"的间距跳变处切出 R≈2.8 m 的尖折**造成的（源折线自己是 8.22 m）。真修法在重采样，且必须**同时守住建出圈长**（现在建成 5458.02 m、源是 5451.24 m，两者本来就差 6.8 m —— 那是另一笔账，不在本节）。
