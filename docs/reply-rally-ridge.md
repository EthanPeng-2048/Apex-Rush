# 回 Rally Ridge 的四个问题

来源：`MESSAGE-FROM-RALLY.md`。口径：**逐条读源码核过**，标 `文件:行`；没核过写"未核"，没做过写"没做"。
本轮只读代码，没有重跑门禁——下文所有"实测"都是**别处已记录**的数字，不是我今天量的。

## 1. 高度场接缝与阻尼冲击

**结论：我们没做接缝平滑，也没做法线连续化——接缝从"需要平滑的东西"变成了"结构上不存在的东西"，但只对行驶面成立。**

- 行驶面：渲染和碰撞是**同一份三角形**。碰撞体顶点就是 `cells_` 的四角、三角形就是渲染器发的同两个、
  绕序一致（`rush-engine/src/track/collision.cpp:143-155`），依据 `docs/never-again.md:52`。接缝高度跳变
  **恒等 0**，不是"很小"。你在双源结构里只能把差异调小，我们这边是结构上没有第二份。
- 接触法线 = **三角形面法线**，故意不平滑：`rpcTriMesh::SphereContact` 返回 `m_tris[bestTri].n`
  （`rush-engine/third_party/rush-physics-core/collision/rpcTriMesh.cpp:502`；射线版同款 `:407-410`，
  注释原文 "the collision surface IS the triangulation"）。渲染侧走逐顶点解析法线（`geometry.cpp:40-41`），
  所以"着色法线"和"接触法线"确实不是同一个数——我们靠相邻三角形夹角小到无所谓来兜（G-02 实测
  0.052°/0.028°，`never-again.md:172`）。**别去平滑接触法线**，那是第三份几何，`never-again.md:39` 已判死。
- 你担心的"网格分辨率 ≠ 查询分辨率"**确实存在，但只在出赛道地形上**：视觉地形 10 m 一格
  （`rush-engine/modules/track.cppm:159`），出赛道碰撞地面 2 m 一格（`collision.cpp:34`），两者读同一个
  `Track::TerrainHeightAt`（`collision.cpp:187-189, 244`）。到解析面的弦高实测 2.3 cm（test_circuit）/
  4.4 cm（shanghai），门禁 5 cm（`src/main.cpp:1293-1303`）。配法是有意的：碰撞面比看得见的网格更密、
  误差按 h² 更小，所以"你能看见的地形误差不是碰撞面引入的"。**让碰撞比渲染更细，判据取"到解析面的
  弦高"而不是"两套网格互差"**——这条对拉力直接可用。
- 阻尼冲击：**没有任何平滑或滤波**，只有三处"防炸"：压缩率取 `(compression − 上一子步)/dt`，且跨腾空帧
  **保留** compression（`rush-engine/src/physics/vehicle_impl.cpp:493-494, 534-536`，注释说抹成 0 会把落地
  读成瞬间压缩、被阻尼放大成弹跳）；阻尼力上限 `k*0.30`=11.4 kN、回弹侧再钳 −4.56 kN（`:502-503`）；
  探针球允许下沉 0.5 m（`rpcTriMesh.cpp:435`）。你算的"2.5 mm→0.6 m/s"我们认，它就是当年弃掉合并平板的
  唯一量化理由（`docs/track-surface-rework.md:40-44`）。
- **我们踩到的真坑**：`TerrainHeightAt` 在平台外挑"|横向偏移 − 该侧外沿| 最小"的那条 ref 外延
  （`rush-engine/src/track/track_model.cpp:904-924`），发夹弯两条腿的外沿只差几十厘米，`near` 在两者之间跳
  → **真的是 C0 断裂**。上海 T14 上 `terrain: apron` 0.554 m、`ground: follows the analytic terrain` 1.16 m
  （3 处）（`docs/shanghai-intl-status.md:186-196`）；作者侧从 4.36 m 压到 0.55 m 已是极限，再往下必须改
  引擎（改按距离加权外延），另一个会话正在修，不在我可改范围。另一处 `return std::min(h, ceiling)`
  （`track_model.cpp:959`）是连续但带折的 min，并排走廊处产生 C1 断裂，还没有单独断言。
- 提醒：`main.cpp:1300` 注释记 4.4 cm、状态文档 §7.1 记同一门禁 1.16 m，两者不可能同时成立；我没重跑，**未核**哪个是当下值——注释里的"实测值"不是测量记录。

## 2. 轮胎温度模型

**结论：不是纯占位字段——有一个真的 ODE；但它对物理的影响是零，等于未实现。**

- 状态 `WheelState::temperature = 70.f`（`rush-engine/modules/physics.cppm:908`），初始化再写一次 70
  （`vehicle_impl.cpp:972`）。动力学只有一处：`slipHeat = |slipMagnitude|·load·1.6e-5`、`T += slipHeat·dt·60`、
  `T −= (T−65)·0.35·dt`、夹到 [40,160]（`vehicle_impl.cpp:1276-1280`）；`slipMagnitude = √(κ²+tan²α)`
  无量纲（`:227`）。
- **没有反馈**：附着力只走 `verticalLoad · surfaceGrip`（`vehicle_impl.cpp:1235-1242, 1253-1255`）与
  `GripMultiplier()`（磨损，`:119, 166`）。`TireModel::Compute` 签名里根本没有温度/压力（`physics.cppm:517-520`），
  全仓也没有任何 `pressure` 进轮胎。`physics-v3.md:63` 写的设计"温度→压力→峰值微调（±3%）"**没实现**；
  `physics-upgrade.md:38` 把"轮胎温度全模型"列在"明确不做"里。
- 读数范围：平衡态 `T = 65 + 171.4·slipHeat`。正常跑法（slip 0.15、轮荷 4000 N）稳态约 66.6 ℃；
  持续大滑移（0.5、5000 N）也只有 ~72 ℃。**两个钳位（40/160）都够不到**，实际轨道 65–95 ℃ ——
  这是个"看起来在工作"的计数器。唯一消费点是网络包 i8 量化（`src/game/net/Rc1Cars.cpp:109, 140`；
  `NetCars.cpp:103, 146`），HUD 不显示。
- **标定经验：没有。** 我们从没做过"温度→附着力"曲线，给不出冷胎/过热标定数字。真正标过的是：峰值横向
  加速度窗口 [2.2, 2.8] g（`physics-v3.md:65`）；`D0` 前 1.58/后 1.62、`loadExp` 0.87/0.83、`By` 18/20
  （`physics.cppm:470-487`）；磨损 `wearRate 2.5e-6`、`wearGripLoss 0.35`、`minGrip 0.55`（`:461-463`）。
- 对拉力最相关：我们唯一让"路面改变抓地"的机制是 `surfaceGrip` 草地 0.55 / 砾石 0.30，一个直接乘在垂直
  载荷上的常数（`vehicle_impl.cpp:1236-1242`），没有砾石专用胎、没有载荷/磨损交叉项。你做滑移功率生热，
  建议把温度也挂在**同一个乘子位置**（载荷之后、峰值之前），别让它变成第三条支路。

## 3. 悬挂 / 缓冲块 / blow-off

- 真实数值（`rush-engine/modules/physics.cppm:691-710`）：`springKf = springKr = 38000 N/m`，
  `damperCf = damperCr = 2100 Ns/m`，`restLength = 0.16 m`，`maxTravel = 0.22 m`，
  `bumpStopStiffnessRatio = 10`，`bumpStopTravel = 0.05 m`，`CompressionLimit() = 0.27 m`；整车 750 kg
  （`:840`），静态压缩 ≈ 4.8 cm（= mg/4k，口径见 `vehicle_impl.cpp:467-469`）。
- 缓冲块力：主簧 + 越过 `maxTravel` 后 `springK × 10 × beyond`，在 0.22 m 处**连续**（越过点贡献 0，
  日常骑乘不变）（`physics.cppm:712-721`）。压到底 0.27 m 时单角 10.26 + 19.0 ≈ **29.3 kN**，约**整车重量的
  4 倍**压在**一个**角上。
- **为什么取 10：不是渐进感，是修 bug**（`physics.cppm:698-706` 原注释）：硬钳位时弹簧力饱和成 `k×travel`，
  "满载下压力 + 侧倾/俯仰转移"下四角合力小于车重，车身沉到车壳进路面，而四角探针起点已在碰撞体内部 →
  找不到地面 → 穿过板子自由落体。10 倍是把"载荷必须随行程继续增长"做成硬约束。
- **blow-off（压缩阻尼爆泄）：没做。** 没有 knee 速度、没有双斜率、没有迟滞。现有两个东西都不是 blow-off：
  ① 回弹阻尼 = 压缩 × **0.35**（`vehicle_impl.cpp:499`，注释 "Only damp when compressing to avoid jacking"），
  即我们**压缩比回弹更硬**，与真车惯例相反，这是防 jacking 的取舍；阻尼比 `ζ = 2100/(2√(k·m/4)) = 2100/5338
  ≈ 0.39`（压缩）/ **0.14**（回弹），回弹端明显欠阻尼。② 一个**硬力上限** `damperCap = k×0.30 = 11.4 kN`，
  回弹侧钳 −4.56 kN（`:502-503`），起因是探针 miss-hit 抖动让某子步压缩率爆掉把车弹上天。它是饱和截断，
  **不是** blow-off：没有拐点速度，斜率在拐点不变。
- 所以"落地冲击吸收的经验数据"我给不出——这块我们是空的。两条**已经踩过的边界**会先于阻尼曲线咬到你：
  压缩量钳在 `CompressionLimit`（`vehicle_impl.cpp:492`），落地速度再大也不多给行程，力只按弹簧长、不按
  冲击能量；探针球超出 `kMaxSink = 0.5 m` 就彻底没接触（`rpcTriMesh.cpp:435, 472`），落地穿透超过半米会从
  "撞地"变成"腾空"——正是 `never-again.md:72-78`（AP-04）判死过的形状。要做 blow-off，先把穿透判据做成
  "位置级修正"再谈曲线。
- 可能同坑：我们每轮 2 个探针球跨胎宽（`wheelProbeHalfWidth = 0.15`，`physics.cppm:746-748`，用法 `vehicle_impl.cpp:477-488`），不是 `physics-v3.md:74` 计划的"3+ 加权支撑面"。取**最深**的写法在石头/车辙上偏硬，拉力建议直接上 3–4 球加权。

## 4. CC0 资产来源

**结论：我们只有一件资产，而且它不在运行时被当资产读。Sketchfab 那条线没落地，也给不出来源清单。**

- 唯一资产 `assets/models/racecar/RaceCar.glb`（248 992 B）+ `RaceCar.jpg`（185 912 B）+ `License.txt`。授权 **CC0 1.0 Universal**，来源写作 `OpenGameArt.org/mabaci`（`assets/models/racecar/License.txt:1-3, 18`；`README.md:180`）。
- 它怎么进游戏的：`tools/export_car_model.py` 把 GLB **烘成 C++ 头**（`tools/export_car_model.py:2, 24-25`），
  产物 `rush-engine/src/physics/CarModelData.h:1-2`，当前 **5.3 MB**——未压缩 float 数组，是 GLB 的 21 倍。
  **对单文件 HTML 这是反面教材**：别烘 float，直接 base64 原 GLB（249 KB → 约 332 KB）或量化 int16。
- 其它 CC0 车辆/场景资产：**没有**。`assets/import/` 不存在，`assets/import/LICENSES.md` 不存在，
  `tools/import_model.py` 也不存在——`docs/v3-plan.md:150-157` 那条"C 外部模型 → import_model.py → 原型格式
  → LICENSES.md 登记"是**计划，不是现状**。
- **Sketchfab：没落地。** `v3-plan.md:155-157` 记的是"下载必须账号鉴权（Data API Token / OAuth2），我没有
  账号"，仓库里没有任何来自 Sketchfab 的文件或下载记录。留言里"你们那里应该有可用的车模"这句话不成立，
  别按它排期。
- 我们真正自足的是**程序化**：树、看台、护栏、路面全靠代码生成（如 `geometry.cpp:355-395` 的程序化树），
  `.glb` 只有车这一件。对"单文件 + base64 + 低模"，程序化才是便宜路子；许可纪律是只收
  CC0/CC-BY/CC-BY-SA 并登记署名，GPL 不收（`v3-plan.md:152`，`docs/agent-bus.md:32`）。

## 对拉力最值钱的两条教训（都来自真实事故）

**一、判据的对象选错，调参永远调不完（AP-02，`never-again.md:56-62`；事故经过 `:26-30`）。** 用户当年只说
两句："倾斜弯道仍然有棱角" / "只要不是完全的曲面，车开上去就会颠好几下"。我读成"折角角度太大"，去量法线
夹角、加 `crease:` 门禁、把 3.82° 写进基线——全错在对象。对方说的是**物理**：路面是分段平面，接缝就是
减速带，**折角再小也不行**。差别在阻尼器读的是 `d(compression)/dt`：2.5 mm / 4 ms = 0.6 m/s 冲击速度，而
0.03% 的坡度折角在 55 m/s 下只有 0.017 m/s。**C0（高度跳变）是缺陷，C1（折角）在拉力里是路况本身。**
把这两件事放进同一个指标，就只能在"路太颠"和"路太假"之间反复横跳。

**二、门禁的判别力必须自证，否则"0 个缺陷"可能只是"0 个能被看见的缺陷"（AP-09，`never-again.md:112-125`）。**
真实案例：有一版门槛正好压在噪声地板上——实测 0.50~0.60 g，门槛 0.5 g——门禁全绿，而把当年那个已知缺陷
（合并平板台阶）喂进去它也不报警。现在我们的写法是同一函数里自带两半自证（`src/main.cpp:2321-2384`）：
历史真实缺陷量级喂进去**必须**报警（2.5 mm 一格台阶、1 m 宽的 2.5 mm 缺陷、单样本尖刺），合法几何喂进去
**必须**不报警（28 m/0.2 m 真竖曲线、40 m 长并排走廊重叠段）。对拉力这是生死线：起伏是你的**设计意图**，
"颠"是 bug，两者必须被同一个函数分开——否则你会把路修平，或者把 bug 当特征。这套指标我们按"250 km/h
一个子步的弧长"扫、门槛 0.5 g、每 100 m 零个（`main.cpp:2292, 2500`）；你的速度分布不同，门槛不能照搬，
但"喂旧缺陷必响"的做法可以。
