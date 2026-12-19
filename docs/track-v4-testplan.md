# 赛道与地图模型 v4 验收测试计划（现行）

状态：**现行**。覆盖 V4-P0 / P0.1 / P1 / P1.1 / P2 / P3 / P4 的自动化门禁与上屏人工项。
关联：[track-v4.md](track-v4.md)（规范与交付记录） · [track-v3.md](track-v3.md)（历史） · [architecture.md](architecture.md)

被测版本：主仓 `aa26857`，子模块 `rush-engine` `366ef1f`（master）。本文所有"实测"数字
都是这一版的输出；数字对不上不代表失败，但**PASS/FAIL 与量级**必须对上。

---

## 0. 十分钟路径（先跑这一条，全绿再谈其它）

```powershell
cmake --build build -- -j 8
cmake --build build-tools --target mapconv mapimport -- -j 8

# 作者源已改过就必须重新烘焙（*.rushmap 是构建产物，被 gitignore）
.\build-tools\tools\mapconv\mapconv.exe assets\maps\test_circuit  assets\maps\test_circuit.rushmap
.\build-tools\tools\mapconv\mapconv.exe assets\maps\shanghai_p0   assets\maps\shanghai_p0.rushmap

# 六个组合：两张图 × 三个后端
.\build\apex-rush.exe --drive-test --engine rpc
.\build\apex-rush.exe --drive-test --engine rpc    --map shanghai_p0
.\build\apex-rush.exe --drive-test --engine qu3e
.\build\apex-rush.exe --drive-test --engine qu3e   --map shanghai_p0
.\build\apex-rush.exe --drive-test --engine nudge
.\build\apex-rush.exe --drive-test --engine nudge  --map shanghai_p0
```

判据：六次都出现 `drive-test: OK (0 failures)` 与 `threaded-smoke: OK (0 failures)`。
`--drive-test` 里唯一"只有 RPC 有意义"的是圈速/漂移类的性能数字；**门禁本身三个后端
都要绿**（qu3e 是参考实现、nudge 是引擎内窄相，两者待 RPC 成熟后下线）。

> **即将作废（2026-12 决定）**：后端只保留 RPC，`qu3e`/`nudge` 一次性移除（[never-again.md](never-again.md) AP-07、
> [track-surface-rework.md](track-surface-rework.md) §4）。本节删到只剩两条 RPC 命令后，"六组合"这句话
> 一起删。在同一轮里，路面/碰撞/接触的几何要重做成一份（同文 §3），门禁 G-01…G-06 会取代
> `section: no holes on the band boundaries`、`crease:` 和整个 `slab:` 段。

本机墙钟（参考）：rpc 3.5 / 2.8 s，qu3e 12.5 / 12.7 s，nudge 82 / 89 s。

---

## 1. 自动化门禁

### 1.1 v4 P0 契约（两张图都必须绿）

| 门禁 | 看什么 | 本轮实测 |
|---|---|---|
| `profile: every sample has a valid cross profile` | 每个样品都能出 11 个边界 | 1056 / 796 |
| `profile: band edges never cross` | 带边界沿弧长非降（带被拖走即失败） | 0 |
| `profile: half width is continuous` | ≤ 0.30 m/m | 0.0159 / 0.0000 |
| `profile: bank angle is continuous` | ≤ 1.00 °/m | 0 / 0.2510 |
| `profile: kerb width is continuous` | ≤ 0.20 m/m | 0 / 0 |
| `walls: every wall element expands into geometry` | 要素数 = 条带数 | 2→2 / 4→4 |
| `walls: adjoining elements share the boundary segment` | 首尾相接的行共用边界段 | 0 |
| `walls: never inside the drivable surface` | 墙内壁在该侧可驶表面之外 | 0 |
| `section: collision matches ProfileAt` | 每条走廊 × 每条带中点 | 5051 点 / 2796 点，PASS |
| `section: physics surface class` | 射线打到的表面类别对 | 0 |
| `stack: lower point resolves to corridor 0` 等 | 多层走廊分层 | PASS |
| `pit: pit collision matches ProfileAt` | pit 走廊 | PASS |
| `mapconv --verify: 网格必须闭合` | prop 原型开放边 | 0 |

### 1.2 v4 P1 细分与静态体

| 门禁 | 看什么 | 本轮实测 |
|---|---|---|
| `tessellate: every band of every segment is a cell` | 格数覆盖每条带每一段 | 11005 / 9729 |
| `tessellate: every cell is within the twist budget` | 每格扭转 ≤ `kChordError` 5 mm | 最大 5.0 mm |
| `tessellate: analytic surface within the chord budget` | 解析剖面（不经采样）到碰撞顶面 ≤ 5 mm | 4.6 / 4.4 mm |
| `slab: no static body exceeds kSlabMaxLen` | 每块 ≤ 12 m | 0 |
| `slab: every body is closed by a limit` | 每块都由某条判据收尾 | 0 |
| `slab: merging removes at least 15%` | 比 P0 排布省 | 6782 块（−48%）/ 7219 块（−29%） |

### 1.2b v4 P5 真机补丁轮（护栏顶面 / 维修区入口）

| 门禁 | 看什么 | 本轮实测 |
|---|---|---|
| `winding: horizontal faces point up` | **现在覆盖护栏顶面**：夹具带一道 `side=Both` 的墙，两侧顶面都必须朝上 | 朝下 0（修复前 lateral<0 一侧 1304 个朝下） |
| `pit: pit lane meets the main track edge` | 维修道右沿与主赛道让出缓冲后的左沿共边：横向 ≤5 cm、高度 ≤5 cm | 45 个样品 / 0 不共边（横向 0.00 m、高度 0.000 m） |
| `pit: the entry mouth is open (no wall across it)` | 横向射线：入口开口处第一个墙面必须远 | 18.90 m（门限 12） |
| `pit: a wall separates the lane from the track` | 横向射线：维修中段第一个墙面必须就在主赛道左沿（**维修道被隔离墙隔开**） | 8.30 m（门限 10） |

### 1.2c v4 P7 门禁清账（表面类 / 采样预算 / 折角）

| 门禁 | 期望 | 说明 |
|---|---|---|
| `section: no holes on the band boundaries` | 0 | 相邻两条带的碰撞盒必须盖住共享边。把横向允差收成"只朝平台外侧多盖"会当场报 2 处、最深 5.457 m |
| `section: physics surface class` | 0（窄带除外） | 窄于 2×0.15 m 的带没有自己的面可宣誓，门禁对它们只裁决高度；stderr 会打"Inherit the neighbour's class"的条数 |
| `tessellate: analytic surface within the chord budget` | 0 格 / 最大 ≤5 mm | 两张图都是 0 格（4.6 mm / 4.4 mm）；出现非 0 先看采样预算（起终点两端、收尾段） |
| `crease: the surface never folds harder than the budget` | ≤5° | 实测 test_circuit 3.82°、shanghai_p0 1.65°。这是**几何折角**，路面 unlit、明暗不泄露面片 |

作者源规则（生成器里已经写成断言式的写法）：**带宽为 0 的带，落差必须也是 0**。宽度一路
收到 0 而落差不变，两个关键帧之间会插出一条近乎垂直的斜肩（实测 0.14 m 宽 / 0.41 m 落差
= 71°），细分怎么切都追不上，地形外延也会在那里失真。

无头看画面：`tools/shot_scene.py <scene.obj> <out.png> [--eye x,y,z --target x,y,z]`，
先 `--dump-scene scene.obj --map <name>` 导出。细节见脚本里的两条坑（1/z 深度、顶点色插值）。

### 1.2d v4-P8 曲面重做 R0 门禁（现在是**红基线**，绿了才算重做完）

见 [track-surface-rework.md](track-surface-rework.md) §6。这五条量的是**设计值**，
不是当前实现能做到的值：几何一致性类一律写 0，要变绿只能靠删掉合并平板、改成同源
三角网格，不许放宽容差（[never-again.md](never-again.md) AP-03/AP-05）。

| 门禁 | 期望 | R0 基线（合并平板） | R1 之后（一张三角网格） |
|---|---|---|---|
| `surface mesh: the backend takes the one-mesh surface` | PASS | — | PASS / PASS |
| `surface mesh: the collision surface is the tessellation` | 三角形数 = 格数×2 | — | 69518 / 31464 |
| `surface mesh: every band of every segment has cells` | 0 | — | 0 / 0 |
| `surface: every render vertex has a collision surface` | 0 缺陷 | 0 / 0 | 0 / 0 |
| `surface: collision passes through every render vertex` | ≤0.5 mm（探针求交噪声） | **7.0 mm / 1454 mm** | **0.1 mm / 0.0 mm** |
| `surface: vertex normals match the analytic surface` | ≤0.1° | 11.31° / 30.83° | **11.31° / 30.83°（R2 未做）** |
| `ride: the contact surface has no height steps at cell seams` | ≤0.15 mm | **9.9 mm / 12.2 mm** | **0.03 mm / 0.04 mm** |
| `ride: the contact surface is the tessellation (chord budget)` | ≤5 mm | — | 0.1 mm / 0.1 mm |
| `ride: no probe ever reaches the safety plane` | 0 次 | 0 / 1 | 0 / **2**（同一处洞：A-13，pit 端头） |

几个可以直读的量：

- `ride:` 那行会把坡度超出量换算成 **250 km/h 下的垂向速度阶跃**：现状 **0.684 / 0.851 m/s**，
  而设计阈值 0.05% 只对应 **0.035 m/s**。这就是"开上去颠好几下"的物理量。
- shanghai 那处 1454 mm 的顶点偏差：射线从该渲染顶点往下 12 m，**直接穿到安全平面**
  （−1.658 m，`class=2`），说明那里确实没有碰撞面。三个后端、两条独立探针（顶点探针
  与 1 m 密探针）都指向同一个坐标 374.4/957.0 —— 与用户报的"轮胎一会在地面一会悬空"
  是同一个缺陷。
- **G-05（300 km/h 穿透）与 G-06（每 100 m 的颠簸峰计数）推迟到 R3**：它们要真实轮子
  碰撞体的接触点，用射线悬挂测等于测正在删除的那个机制。G-03 的坡度超出量就是 G-06
  的等效量（已换算成 m/s），R3 落地后换成整车垂向加速度的峰计数。

这五条现在是 `[FAIL]`：`--drive-test` 在 R0–R2 期间**预期是红的**，绿的只有这五行以外的
其余门禁。R1 之后前四条应当逐个转绿，G-04（安全平面）随 R1 转绿，R3 再补 G-05/G-06。

### 1.3 v4 P2 标线 / 地形外延 / 唯一表面函数（本轮新增）

| 门禁 | 看什么 | 本轮实测 |
|---|---|---|
| `markings: every marking element expands into strips` | 标线要素确实展开成条带 | 25 个采样点 |
| `markings: stay on the drivable surface` | 每条标线的每个采样点都在剖面范围内（带宽沿 u 变化时最窄那段会越界） | 0 越界 |
| `terrain: apron meets the platform edge (no step)` | 外沿外 1.0 m 处的地面只允许"最外带自身坡度 × 1 m + 2 cm（`kTerrainApronDroop`）+ 6.5 cm"，不许有 P0 那道 20 cm 台阶 | 424 / 266 个外沿采样，0 违例 |
| `terrain: the mesh never rises above the road` | 复刻 10 m 网格逐三角形比对路面 | 0（曾 43 点） |
| `terrain: never pokes through the road surface` | 采样点在路面之下 | 0 |
| `terrain: keeps a gap under the road` | 平台下方至少留 2 cm | 0.200 |
| `surface: outside the platform resolves to terrain` | 平台外必须有答案（不再返回 −1） | 2797 / 1784 个探针 |
| `surface: one function for road, apron and terrain` | `SurfacePointAt` 与 `ProfileAt` / `TerrainHeightAt` 一致 | 最大不一致 0.0000 m |

### 1.4 v4 P4 天光

| 门禁 | 看什么 | 本轮实测 |
|---|---|---|
| `environment: renderer receives the map's sky` | `Track::BuildMeshes` 把地图那份 `Environment` 交给渲染端（夹具用一份**非缺省**天光） | PASS |
| `environment: missing environment.csv falls back to DefaultEnvironment` | 没有 environment.csv 时兜底是同一个 `DefaultEnvironment()`，不是后端另写一份 | PASS |

### 1.5 保守门禁（v3 遗留，别退化）

绕序（`winding: horizontal faces point up`）、prop 内外翻、折线平滑度（≤4°，实测 2.62 / 2.37°）、
进度精度（≤0.25 m，实测 0.000）、闭环收尾段、`mapconv --verify`、`mapconv` 往返逐字段相等。

### 1.6 工具链（一条命令一项）

```powershell
# 往返 + 结构校验（作者源 -> rushmap -> 再读回来逐字段比）
.\build-tools\tools\mapconv\mapconv.exe assets\maps\test_circuit "$env:TEMP\tc.rushmap"
.\build-tools\tools\mapconv\mapconv.exe --verify assets\maps\test_circuit

# 预览 + 细分误差着色（V4-P3）：stderr 必须打出"细分着色：最多 N 片/格，M 个样品段需要 >3 片"
.\build-tools\tools\mapconv\mapconv.exe --preview assets\maps\test_circuit "$env:TEMP\tc.svg"
#   期望：test_circuit 最多 6 片、58 个样品段 >3 片；shanghai_p0 最多 24 片、157 个样品段 >3 片
#   SVG 里中心线上那条粗线就是着色：绿=1 片（共面）、黄≤3、橙≤8、红>8

# 生成脚本直产参数场（V4-P3）：跑完必须重新烘焙，否则 .rushmap 还是旧的
python tools\make_test_track.py
python tools\make_shanghai_p0.py

# GeoJSON -> v4 作者源 -> 烘焙 -> 校验（V4-P3/P4 的导入通路）
python tools\make_import_fixture.py assets\maps\shanghai_p0 "$env:TEMP\line.geojson"
New-Item -ItemType Directory -Force "$env:TEMP\imported" | Out-Null
.\build-tools\tools\mapimport\mapimport.exe "$env:TEMP\line.geojson" "$env:TEMP\imported"
.\build-tools\tools\mapconv\mapconv.exe "$env:TEMP\imported" "$env:TEMP\imported.rushmap"
.\build-tools\tools\mapconv\mapconv.exe --verify "$env:TEMP\imported"
#   期望：1 ring 123 点 -> 59 折点，length 2291 -> 2297 m，closed，profile 'default'，verify OK
```

`--upgrade`（v3 作者源 → v4）仍然保留，但它现在也会把 v3 的标线翻成要素行：

```powershell
.\build-tools\tools\mapconv\mapconv.exe --upgrade <v3_dir> <v4_dir>
#   期望输出里带 "(N sections, K profile keyframes, W wall rows, M markings)"
```

---

## 2. 人工上屏测试（有显示器，按顺序做）

> 每一条都写成"看哪里 / 应该怎样 / 如果不对，问题在哪个机制"。`**回退**` 是出问题时的
> 单个提交（`git revert <sha>` 即可，不需要连坐）。

### 2.1 P0/P1 回归（已有症状不许复发）

1. **上海 pit 入口不横穿**：从主直道驶向 pit。**应该**：护栏在 pit 入口干净地结束，
   没有一条墙斜穿路面。**不对**→ 要素表/展开（`walls.csv`、`ExpandWalls`）。**回退** `c9530a9`。
2. **上海 T1 螺旋无波纹**：2°→8°→4° 倾角段全油门通过。**应该**：路面连续地压下去再回来，
   没有周期性起伏。**不对**→ `kChordError` 太小/采样间距（`Resample` 的剖面场预算）。
3. **发车线两侧无折痕**：停车看起跑格两侧的路缘边。**应该**：路缘边是一条连续的线，
   带边界不横向跳。**不对**→ `profile.csv` 关键帧或 `ParamsAtFraction`。
4. **弯道贴外沿**（P1 欠账）：压到外侧缓冲带最外沿。**应该**：脚下比视觉路面略高一点点
   （碰撞块横向最多多盖 10 cm），不出现"看着在草地上、实际悬空"。**不对**→ `collision.cpp` 的
   外鼓/漂移判据。**回退** `c9530a9`。
5. **测试赛道 3.87 km 处的宽度渐变段**：那里块被切到约 2 m。**应该**：没有颠簸。
6. **护栏连续性**：绕整圈看护栏。**应该**：没有"一段一段断开"的缺口。**不对**→ 段归属。
7. **屋顶**：测试赛道的房子两侧都有屋顶、坡面有明暗。**不对**→ `house.obj` / 法线。

### 2.2 P2 新增（本轮）

8. **草地与路肩外沿齐平**：站在弯道外侧看路面边缘与草地的接缝。**应该**：齐平（以前草地
   恒比路肩外沿低 20 cm，像一圈台阶）。**不对**→ `TerrainHeightAt` 的薄壳/外延分支。
   **回退** `ba917c1` 的引擎提交 `f50a06a`。
9. **平台外 10~30 m 的地面顺着坡走**：看路肩外的地形。**应该**：先顺着最外侧那条带（砂石/草地）
   的坡度继续往外，30 m 左右交给远景地形；不再有一圈**死平**的肩带。**不对**→ `ApronDh` / `blend`。
10. **地形顶出路面为 0**：绕圈看有没有草地/砂石冒头。**应该**：一处都没有。
11. **起跑格**：停在发车线前。**应该**：格子横跨整条沥青（约 15 m），贴在地面上——在倾角段
   也一样（以前是沿 `sample.right` 一横，8° 倾角里两端能差 2 m 以上）。位置从 `u=0` 起
   向前 1.2 m（以前以 `u=0` 为中心，整体前移了 0.6 m，属预期）。
12. **pit 入口线/DRS 线**（如果作者加了）：任何 `markings.csv` 里的 `solid` 行都应该贴在
   它覆盖的那条带上，不悬空、不压到带外。

### 2.2b P5 真机补丁轮（本轮）

20. **两侧护栏都有顶面**：绕圈看左右两道护栏的顶面（尤其站在弯道外侧往里看）。
    **应该**：两侧都看得到 0.6 m 宽的顶面（混凝土色），不再有一侧"只有竖直面、
    顶上是空的"。**不对**→ `geometry.cpp` 里墙顶面的绕序。**回退** `366ef1f`。
21. **维修区入口**（shanghai_p0）：沿主直道正常行驶，看向左侧。**应该**依次是：
    - 起跑线后约 50 m 起，左侧护栏**断开 90 m** —— 这就是入口，路面与主赛道平齐
      （没有台阶、没有缝、没有埋在缓冲带里的"沥青岛"），可以直接拐进去；
    - 拐进之后，你和主赛道之间**有一堵墙**（pit wall，0.45 m 厚、1.2 m 高）一直陪你
      到维修区末端 —— 直道上其他位置的车**进不来**；
    - 末端墙再开 60 m 的出口，汇回主直道。
    **不对**→ `walls.csv` 里主赛道左壁的三段区间（入口开口 / 隔离墙 / 出口开口）。
    **回退** `f477a1a`（隔离墙）、`aa26857`（共边与 trim）。

### 2.3 P3 工具（不需要开车）

13. **预览着色**：打开 `--preview` 生成的 SVG。**应该**：中心线上有绿/黄/橙/红分段；
    红色集中在上海 T1 的倾角渐变段与测试赛道的宽度渐变段。**若整条都是绿**→ 着色没接上。
14. **生成脚本不再产 v3**：`python tools\make_test_track.py` 后 `git status` 里**只应有**
    `assets/maps/<name>/` 下的 v4 文件；不应出现 `track.csv` / `sections.csv`。
15. **导入通路**：第 1.6 节那条 GeoJSON 链。**应该**：直接得到 `centerline.csv / profile.csv /
    bands.csv / materials.csv / markings.csv`，`--verify` OK，提示里不再要求 `--upgrade`。

### 2.4 P4 天光（本轮）

16. **天空渐变**：抬头看地平线以上。**应该**：上深下浅的渐变（以前是一块死蓝的清屏色）。
    **不对**→ `RaylibBackend::BeginFrame` / `SetEnvironment`。**回退** `ba917c1`。
17. **雾**：看远处（>500 m）的路面与建筑。**应该**：发白、逐渐融进天空色；两张图浓度不同
    （`shanghai_p0/environment.csv` 是 0.0012，`test_circuit` 没有 environment.csv → 走
    `DefaultEnvironment()` 的 0.0009）。**若完全没雾**→ 看 stderr 有没有
    `render: 着色器编译失败…`（那种情况会退回默认着色器，画面能开但天光不生效）。
18. **方向光**：看带贴图的 props（看台/房子）。**应该**：朝太阳的面亮、背面暗（以前是三个
    写死的常量，与地图无关）。
19. **路面不能被"打折"**：路面/路缘/地形仍然是烘好的顶点色，只是加了雾；**不应**出现墙的
    竖直面明显变黑（那是把顶点色路径也送进方向光的结果，本版特意没做）。

---

## 3. 已知欠账（出现不算失败）

1. **静态体 ≤ 1 块 / 10 m 做不到**：5 mm 的碰撞面精度不能拿去换块数（放宽到 1 cm 会让上海转向
   从 −6.4° 翻到 +11.9°）。再降一档要换掉"盒子"原型。
2. **弯道横向超覆盖 0.10 m**：宁可多盖，不能留缝（缝里轮子会掉到 2.5 m 下的安全平面）。
3. **墙不吃横向预算**：弯道上墙块更短（测试赛道 6782 块里 1034 块是墙）。
4. **pit 斜肩 0.217 m 残差**：v3 折线里那条 0.4 m 宽的"线"是 0.22 m 的斜坡肩，参数场的
   `line_w` 表达不了；不压在可驶表面上，要还原得手工重画 pit 的 profile.csv。
5. **`terrain.csv` 仍是远景雕塑**：外延（0~blend）由表面函数给，blend 之外由高度柱给。
6. **L3 的 pit 限速规则、天空盒贴图**：仍未接。
7. **真上海**：`shanghai_p0` 是夹具不是真上海。导入通路（GeoJSON → v4 → 烘焙 → verify）已经
   跑通，但**真图的数据文件不在仓库里**，需要作者提供（见 §5）。

---

## 4. 一次完整回归的勾选清单

```
[ ] cmake --build build            0 error
[ ] cmake --build build-tools      mapconv / mapimport 0 error
[ ] mapconv 烘焙两张图             1 corridors/189 + 2 corridors/126，无警告
[ ] master 子模块指针 = 366ef1f；git status 干净
[ ] rpc   × test_circuit           OK
[ ] rpc   × shanghai_p0            OK
[ ] qu3e  × test_circuit           OK
[ ] qu3e  × shanghai_p0            OK
[ ] nudge × test_circuit           OK
[ ] nudge × shanghai_p0            OK
[ ] mapconv --verify 两张图        OK
[ ] mapconv --preview 两张图       细分着色行出现（6 / 24 片）
[ ] 人工 §2.1 (7 项)
[ ] 人工 §2.2 (5 项)
[ ] 人工 §2.2b (2 项：两侧护栏顶面 / 维修区入口)
[ ] 人工 §2.3     (3 项)
[ ] 人工 §2.4 (4 项)
```

---

## 5. 真上海导入需要什么（P4 剩下的唯一数据步）

`tools/mapimport` 吃的是 GeoJSON / KML 的**中心线**（LineString 或 KML `<coordinates>`）。
拿到下面任意一种就能出真图：

- 官方/测绘的赛道中心线 GeoJSON（最省事，直接 `mapimport` → `mapconv`）；
- 或者一段 GPS 轨迹（导成 GeoJSON LineString，同一套流程）；
- 或者 v3 作者源的 `track.csv`（走 `mapconv --upgrade`，它的拟合残差门禁会告诉你
  参数场表达不了哪一段）。

导入后需要作者补的三件事（导入只给中线，形状是作者的事）：
`profile.csv` 的倾角/宽度关键帧、`walls.csv` 的护栏要素、`zones.csv` 的 DRS/pit 区间。
