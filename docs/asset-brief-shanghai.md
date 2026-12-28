# 上赛建筑建模需求表（交付给外部建模）

> **⚠ 本表 §1 的"尺寸"是错的，已由首次交付纠正（2026-12-28）。** 我量的是**世界空间 AABB**
> ——参考模型里的建筑都带节点 yaw，包围盒把"长"和"进深"混在一起了。例如维修楼：世界 AABB
> 进深 97.2 m，而原模型的**局部**进深只有 24.60 m。如果按 97 m 拉墙，形体就完全不像。
> **建模请用 `assets/import/buildings/dimensions.csv` 的 `local_x/local_y/local_z_m`**，
> 那是从 POSITION accessor 直接读的局部范围、再以底面中心归零。§1 表里的数字只保留作
> "这栋楼大概多长"的量级参考。

用途：`assets/maps/shanghai_intl/` 里的建筑道具（P 房、看台、控制塔、围场…）现在是我用
盒子参数化生成的，形体太薄。这份表把**要什么、多大、多少面、怎么导出**一次说清，照着做
就能直接进游戏，不需要来回改。

尺寸不是我编的：都在 `docs/track-orientation.md` 提到的赛道参考模型里量过（见 §5），
那是上赛的**真实几何**。参考模型只用来当尺子——它的顶点数据不能进发行包（授权原因，§4）。

---

## 1. 交付清单（按优先级）

P0 = 一个正常圈里一定看得见；P1 = 看得见但可以简；P2 = 远景/装饰。

| # | id | 是什么 | 实测尺寸（长×高×深，米） | 面数上限 | 优先级 |
|---|---|---|---|---|---|
| 1 | `main_grandstand` | 主看台（含雨棚、座席、后部媒体层） | 401 × 48 × 140 | 8,000 | P0 |
| 2 | `pit_building` | 维修楼 / P 房（26 车库开间 + 上部围场层） | 324 × 15 × 97 | 8,000 | P0 |
| 3 | `umbrella_stand_a` | 荷叶伞盖看台 A（伞形顶 + 下弦座席） | 183 × 23 × 256 | 5,000 | P0 |
| 4 | `umbrella_stand_b` | 荷叶伞盖看台 B（同上，可复用同一原型） | 190 × 20 × 250 | — | P0 |
| 5 | `grandstand_group_a` | 看台群 A（长条，一层） | 218 × 26 × 75 | 3,000 | P0 |
| 6 | `glasstower` | 玻璃塔（方形塔，两处复用） | 33 × 37 × 33 | 3,000 | P0 |
| 7 | `comms_tower` | 通讯塔（细高塔 + 顶部设备层） | 16 × 60 × 23 | 2,000 | P0 |
| 8 | `race_control` | 赛事控制塔（现在那个小盒子要换掉） | 17 × 36 × 20 | 2,000 | P0 |
| 9 | `paddock_complex` | 围场 / 媒体中心体块（含天桥入口） | 101 × 13 × 94 | 4,000 | P1 |
| 10 | `expo_stand` | Expo 看台（极长极低，背直道） | 205 × 17 × 296 | 4,000 | P1 |
| 11 | `grandstand_group_b` | 看台群 B | 72 × 18 × 245 | 2,500 | P1 |
| 12 | `grandstand_group_c` | 看台群 C | 115 × 18 × 249 | 2,500 | P1 |
| 13 | `grandstand_group_d` | 看台群 D | 90 × 19 × 121 | 2,000 | P1 |
| 14 | `kart_center` | 卡丁车中心 | 62 × 11 × 45 | 1,500 | P2 |
| 15 | `skybridge` | 天桥（两处复用） | 67 × 49 × 153 | 1,500 | P2 |

另外三个**不用建模**、我自己参数化生成就够：`start_gantry`（发车灯架，跨径已知 12 m）、
`tyre_wall`（2 m 标准段，重复拼）、`billboard`（12 × 4 广告牌）。如果顺手也可以给，但优先级最低。

面数上限是**整栋**的三角形总数（不含后面的 LOD——我们还没有 LOD 切换，按单一预算交）。
参考量级：上面这些在参考模型里分别是 6.1k / 11.1k / 2.8k / 3.2k / 1.3k / 2.9k / 0.5k 三角形，
说明这个预算是够做出形体的。

---

## 2. 硬性技术约定（不合规就得返工，请逐条对照）

### 2.1 坐标与尺度
* **单位米，1:1 真实尺寸**，导出前不要预缩放（我们按实测尺寸校验 bbox）。
* **Y 轴向上**（Y-up）。
* **原点在建筑底面轮廓中心**，底面 `y = 0`。引擎摆放时是
  `rotate_y(yaw) * (local * scale) + (x, 地形高度 + y, z)`，所以 `y=0` 就是"坐在地面上"。
* **局部轴向**：`+X` = 建筑长轴（看台的座席延伸方向），`−Z` = 正面（座席看台面 /
  车库门 / 玻璃幕），`+Z` = 背面（进深方向），`+Y` = 上。
* 一个原型摆多次的情况（荷叶看台、玻璃塔、天桥、看台群）**只交一份**，我按位置摆。

### 2.2 网格
* **三角形绕序必须按右手法则朝外**：从外侧看顶点是逆时针，`cross(b−a, c−a)` 指向物体外。
* **顶点法线必须与绕序同向**。两条不一致的网格会被背面剔除吃掉——这轮"能从轮胎看进去"
  就是这么坏的，所以这条会作为验收项查（§3 的检查器会算每栋的绕序一致率，要求 > 99%）。
* 只交**三角面或四边面**（引擎会三角化），不要 ngon、不要隐藏物体、不要相机/灯光/空物体。
* 不要做镜像实例（用负缩放摆出来的左右对称件）。要对称就两边各建一份正常绕序的几何。
* 座席排、栏杆、雨棚肋这些**高频细节用贴图表现**，不要用几何堆——远看是剪影和贴图的活。

### 2.3 材质与贴图
* 引擎**没有 PBR**：一个网格只挂一张 albedo。所以请把颜色/明暗**画进 diffuse**，
  不要依赖 metallic/roughness/normal map（会被丢掉）。
* 贴图：PNG，sRGB，**单边 ≤ 2048**，一张建筑尽量只用一个 atlas。
* 玻璃幕这类可以用半透明贴图，但 alpha 会被引擎按整体 alpha 画，**请把"看起来是玻璃"
  的效果画在 diffuse 上**（淡蓝 + 高光条纹），而不是真的留透明。
* 不要做发光/自发光；不要烘焙光照/阴影进贴图（我们会在构建期自己烘方向光）。

### 2.4 交付格式与命名
```
assets/import/buildings/<id>/<id>.obj
assets/import/buildings/<id>/<id>.mtl
assets/import/buildings/<id>/<id>_diffuse.png
```
也可以直接给 `.glb`（贴图内嵌），我这边写导入。**文件名必须等于上表的 `id`**，
我按 id 生成 `assets/maps/shanghai_intl/props/<id>.obj` 并写进 `props.csv`。

---

## 3. 验收（我这边跑，返工点会写在结论里）

交付后我会依次查，任何一项不过就退：

1. **bbox**：与 §1 的实测尺寸偏差 ≤ 5%（我会打印实测 vs 规格）。
2. **绕序一致率 > 99%**：逐三角形算 `dot(cross(b−a, c−a), n)`。
3. **面数** ≤ 预算。
4. **原点/轴向**：bbox 底面中心 ≈ (0, 0, 0)，`+X` 沿长轴。
5. **贴图**：单边 ≤ 2048、sRGB、路径相对。
6. **进图不出现新门禁红**：`apex-tests --drive-test --map shanghai_intl` 的
   `winding` / `markings` / `surface` 这几项不许因为道具变红。

---

## 4. 授权（硬要求，不接受例外）

* 只收 **CC0 / CC BY / CC BY-SA**，或**你自己原创**。
* **不许用任何商业游戏的拆包素材**。这一轮的参考模型就是 F1 2010 的拆包
  （glb 里写着 `generator: "F1 2010 PSSG extractor"`、`source: tracks/circuits/shanghai`），
  它只能当尺子量尺寸，**顶点/贴图一个都不能进仓库**。
* 每个交付件要在 `CREDITS.txt` 里登记：作品名、作者、来源链接、授权类型
  （车模那两台就是这么登记的，见 `assets/import/LICENSES.md`）。
* 原创的话告诉我一句"原创"，我在 CREDITS 里按"本项目原创"登记。

---

## 5. §1 的尺寸是怎么量出来的

> **这一节的方法有缺陷，见开头的警告。** 下面量的是世界 AABB（把节点树的变换乘进去了），
> 而参考模型的建筑带节点 yaw，所以"长/进深"是两个轴混着的，**不能当建模的局部尺寸**。
> 正确的做法（首次交付采用的）：直接读 mesh 的 POSITION accessor 取局部范围，再以底面
> 中心归零。两者的差可以很大：维修楼 97.2（世界）vs 24.60（局部），荷叶看台 A 183（世界）
> vs 294.19（局部，因为它的长轴在世界里是另一个方向）。
> 表中的数只用来判断量级与优先级；**建模以 `dimensions.csv` 为准**。

参考模型（只读、不落盘）：
`C:\Users\ethan\Codes\ApexRush-Backups\shanghai-international-circuit.zip`
→ `source/Shanghai International Circuit.glb`（69.5 MB，311 个命名网格，16827 个节点）。

量的是每个网格在**世界坐标**下的 AABB（把节点树的变换乘进去），单位米，Y-up。
取的是 `*_physics`（碰撞体）网格的包围盒——碰撞体比视觉网格保守一点，所以这些尺寸
是**偏小**的下限，做形体时按视觉再放大 3–5% 没问题。

几个可以直接对着用的数（长 × 高 × 深，米）：

| 参考网格名 | 尺寸 | 对应我们哪个 id |
|---|---|---|
| `sha_grandstand_main_a` | 401.0 × 47.7 × 139.7 | `main_grandstand` |
| `sha_building_pitgarages_a` | 323.7 × 14.8 × 97.2 | `pit_building` |
| `sha_grandstand_underbrolly_a` | 183.1 × 22.6 × 256.3 | `umbrella_stand_a` |
| `sha_grandstand_underbrolly_b` | 189.9 × 20.0 × 250.0 | `umbrella_stand_b` |
| `sha_grandstand_group_a` | 218.2 × 25.7 × 74.8 | `grandstand_group_a` |
| `sha_grandstand_group_b` | 72.2 × 18.1 × 245.3 | `grandstand_group_b` |
| `sha_grandstand_group_c` | 115.1 × 18.4 × 248.6 | `grandstand_group_c` |
| `sha_grandstand_group_d` | 90.3 × 19.1 × 120.7 | `grandstand_group_d` |
| `sha_grandstand_expo_a` | 204.5 × 16.6 × 295.7 | `expo_stand` |
| `sha_building_glasstower_a` | 33.1 × 36.5 × 33.1 | `glasstower` |
| `sha_building_commstower_a` | 15.7 × 60.2 × 22.6 | `comms_tower` |
| `sha_building_commsplex_a` | 101.2 × 13.1 × 94.4 | `paddock_complex` |
| `sha_building_kartcenter_a` | 61.9 × 10.7 × 44.9 | `kart_center` |
| `sha_building_skybridge_b` | 67.0 × 49.3 × 153.3 | `skybridge` |
| `sha_infrastructure_brollyroof_a` | 34.5 × 47.1 × 33.0 | （荷叶伞盖单体，可并入看台） |
| `sha_hut_pitlanetower_a` | 6.9 × 6.0 × 4.1 | （维修道小塔，可选） |

`race_control`（赛事控制塔）没有单独网格，按上表 `commstower` + `commsplex` 的比例给了一个
17 × 36 × 20 的合理值；如果对方有真实资料可以改，改完告诉我，我按新的摆。

---

## 6. 我这边的对接动作（不需要对方做）

收到货后我做：格式转换 → 写进 `props.csv` → 重烧 `.rushmap` → 跑门禁 → 出一张
俯视 + 一张玩家视角截图给对照。建筑在**构建期**会按地图的 `environment.csv` 把方向光
烘进顶点色（`rush-engine/src/track/geometry.cpp` 的 `LightBake`），所以对方不需要考虑光照。

---

## 7. 首次交付的验收与返工单（2026-12-28）

**通过项**（我方独立复算，不读交付包的 `validation.json`）：

| 项 | 结果 |
|---|---|
| 15 项资产齐全、id 与 §1 一致 | ✔ |
| 绕序与法线同向 | ✔ 100%（逐三角形 `dot(cross(b−a,c−a), n) > 0`） |
| bbox vs `dimensions.csv` 的 `local_*` | ✔ 偏差 0.00% |
| 原点 | ✔ 底面中心 (0,0,0)、y_min = 0 |
| 贴图 | ✔ 2048×2048 RGB、共享色板图集（15 张同 SHA，各栋 UV 占不同区域） |
| 面数 vs 预算 | ✔ 最大 5,140 / 8,000 |
| 授权 | ✔ `CREDITS.txt` 逐项声明原创、未复用参考模型顶点/UV/贴图/品牌 |

**返工件：15 栋全部不水密。** `mapconv` 直接拒绝整张图、不生成 `.rushmap`：

```
mapconv: prop 'main_grandstand' 的网格不闭合（开放边 270、同向重复边 288）：
         缺面或绕序不一致，真机上从侧面看是个洞
```

我方按位置焊接后逐栋统计（对照组：同一检查器下我们自建的 `start_gantry` / `tyre_wall`
都是 0 开放边 0 重复边，说明判据本身没问题）：

| id | 三角形 | 开放边 | 多于 2 面共用的边 |
|---|---|---|---|
| main_grandstand | 5,140 | 252 | 0 |
| umbrella_stand_a | 4,592 | 864 | 48 |
| umbrella_stand_b | 4,580 | 864 | 48 |
| expo_stand | 3,356 | 396 | 0 |
| pit_building | 2,736 | 0 | **250** |
| glasstower | 2,224 | 1,136 | 96 |
| grandstand_group_c | 1,896 | 216 | 0 |
| skybridge | 1,440 | 96 | 0 |
| grandstand_group_a / b | 1,312 | 144 | 0 |
| comms_tower | 800 | 8 | **160** |
| race_control | 800 | 8 | **160** |
| paddock_complex | 628 | 4 | 0 |
| grandstand_group_d | 556 | 54 | 0 |
| kart_center | 196 | 4 | 0 |

**请这样修**（不需要改形体，只是把壳封起来）：

1. **焊接接缝**：相邻面在接缝处位置相同但顶点不共用（差 1e-3 量级），先按位置合并
   重复顶点再导出。开放边表里 `kart_center` / `paddock_complex` 只剩 4 条，就是这一类。
2. **补端面/裙板**：屋面、座席这类薄壳的四周自由边要补上侧裙或端墙（`main_grandstand`
   252 条、`umbrella_stand_*` 864 条、`expo_stand` 396 条、`glasstower` 1,136 条）。
   底部那一圈也要补一个地面封板（我们的水面/地面不会替它挡）。
3. **去掉 >2 面共用的重复边**：`pit_building`(250)、`comms_tower`(160)、`race_control`(160)
   有共面重叠面，请删掉重复面（两块面重合会在远处打架出闪）。
4. 验收标准就一条：`mapconv <地图目录> <输出>.rushmap` 不再报 `开放边 / 同向重复边`。

**摆放（我方已完成，等模型合规即可生效）**：生成器不再手写 yaw，改为按该处赛道切线推导
——`θ = atan2(sign(lat)·rgt_x, sign(lat)·rgt_z)`，这样**正面（局部 −Z）自动朝回赛道**；
`lat = 0` 的跨赛道件（发车灯架）取 `θ = atan2(fwd_x, fwd_z)`，长轴自然横跨。
另外记一笔：本地图的 S/F 线落在维修道中段（pit span 4900→5600 跨过 d=0），所以主直道是
**跨 d=0** 的，摆在主直道上的楼要用负数 d（或等价地 +lap）。
