# 判罚规则 v3（设计稿 + 现状盘点）

状态：**设计稿**（2026-12-27，待作者裁定）· 上游纲领：[v3-plan.md](v3-plan.md) §0 item 8 / §2 / §5 ·
几何契约：[track-v4.md](track-v4.md) · 联机契约：[online/protocol.md](online/protocol.md)、
[online/system-rc1.md](online/system-rc1.md) · 禁则：[never-again.md](never-again.md) AP-01…AP-10。

本文只做两件事：**盘点现状**（§1，全部带 `file:line`）、**给规则的可判定设计**（§2–§8）。

---

## 0. 本文的约束（先写清楚，后面的每条设计都受它约束）

### 0.1 与 v3-plan §2 的口径一致

§2 明确"**不承诺绝对拟真**，只承诺**可验证的拟真**"：每条都要有可测判据，做不到的写"未核"。
判罚规则照同一条办：**没有任何一条规则写成"像真实赛会那样"**，全部写成"给定输入 → 判定为真/假"。
凡是"合理""通常""视情况"这类词，都换成阈值 + 单位 + 落盘位置（`limits.csv`，见 §3.1）。

### 0.2 不破坏既有铁律

| 铁律 | 本文的落地方式 |
|---|---|
| **碰撞面是唯一几何**（track-v4 §4.1、never-again AP-01） | 出界判定**不新建几何**：只用 `Track::BandsAt` 在该弧长给出的白线横向位置（`lateral[3]` / `lateral[7]`，来源 `core/profile.cpp:96-97`）与**轮心**的横向偏移。轮心由 `VehicleParams.wheelbase/trackWidth` + 底盘位姿算出，与悬挂硬点是同一个公式（`vehicle_impl.cpp:928-934`）。 |
| **主机权威**（protocol.md §2、system-rc1 §3.1） | 全部判定只跑在主机/单机；客户端只做 HUD（§5）。客户端已有的本地簿记（`LanGame.cpp:1171-1181`）明确标注为 HUD 用。 |
| **不用容差常量圆几何差异**（AP-03） | 出界判定是**严格不等式**，没有米级 epsilon；白线宽度唯一的来源是 `line_w`（`profile.csv`）。任何将来想放宽的量必须进 `limits.csv` 并同时收紧门禁，不许写成隐藏常数。 |
| **门禁判别力自证**（AP-09） | 每条规则门禁自带一对合成输入：旧缺陷量级必须报警、合法几何必须不报警（§6 每条"判别力"列）。 |

### 0.3 FIA 引用纪律

全文只用两处 FIA 数据，且**都是沿用 repo 已有的转述，未独立核对条款号**：

- 维修区 fast lane ≤ 3.5 m —— repo 写作"F1 运动规则 23.3"（[track-v4.md](track-v4.md) §11 V4-P6 表格）。**未核**。
- 维修区张开斜率 ≤ 1 m / 20 m —— repo 写作"FIA 附录 O §7.3"（同上）。**未核**。

其余一律不写条款号。80 km/h 的 pit 限速不是 FIA 引用，是用户裁定（[v3-plan.md](v3-plan.md) §5 D-02
原文"实现 `zones.csv` 的 `pit_speed`（80 km/h 限速 + 越界提示）"）。

---

## 1. 现状盘点（代码级）

> 盘点时仓库里除已提交的两张图，还有一份**未提交的真实 SIC 作者源** `assets/maps/shanghai_intl/`
> （`git status` 里是 `??`）。文中凡写 `shanghai_intl` 的数字都来自这份工作副本，**不是已提交的事实**。

### 1.1 已有的（可复用，不要重写）

| 能力 | 位置 | 说明 |
|---|---|---|
| 弧长投影 | `track.cppm:226,240`，`track_model.cpp:1010` | `ProjectDistance(worldPos, hint)`，有 hint 时可增量查询。**所有进度判据的唯一入口**。 |
| 横断面（含白线横向位置） | `core.cppm:236-245`（`CrossProfile`）、`profile.cpp:55-134`、`track.cppm:216` | `BandsAt(corridorId, distance)` 给出 11 个横向边界：`lateral[3..4]` = 左白线（`line_l`）、`lateral[6..7]` = 右白线（`line_r`），`lateral[4..6]` = 沥青。 |
| 语义区 | `core.cppm:270-280`、`track.cppm:41-57,241`、`track_model.cpp:1082-1084` | 已有 3 个 kind：`Drs / PitSpeed / Sector`。**`Sector` 至今没有任何读取方**（全仓只出现在枚举与 CSV 解析里）。 |
| DRS 区判定 | `track_model.cpp:1221`、`Game.cpp:957-971`（玩家）、`1109-1110`（AI） | `InDrsZone(d)` 只查走廊 0。车辆侧的门是 `CarInput.drsZone → state.drsAvailable → drsActive`（`vehicle_impl.cpp:1084-1085`），所以**闸门只有一个插入点**。 |
| 圈数/圈速/名次 | `Game.cpp:1171-1283` | 越线判定 `prev > 0.75L && d < 0.25L`（`1191`）；最佳圈 `1195-1198`；`LapComplete` 广播 `1200-1208`；完赛 `1210-1222`；progress/名次 `1225,1251-1259`；`RaceEnd` `1265-1281`。 |
| 倒计时 | `Game.cpp:1172-1180`、`Game.h:450`（`phaseTimer_ = 3.5`） | 3.5 s 后 `Countdown → Racing`，green 的瞬间是 `phaseTimer_ <= 0`，**没有任何"灯序"数据**。 |
| 车辆接触事件 | `physics.cppm:129-145`（`ContactEvent`）、`Game.cpp:1149-1169` | 已有 `worldNormal`（A→B）、`impactSpeed`（沿法线的闭合速度）、`partA/partB`、`userDataA/B`。**目前只用于损伤与音效，没有任何归责**。 |
| 维修区走廊 | `main.cpp:2828-3047`（`RunPitCorridorTest`） | pit 是走廊 1（open），有 6 条既有门禁；限速区归属门禁在 `3006-3010`。 |
| 主机圈速权威 | `src/net/rc1/scoring.h:133-273`（`HostScorer`） | **已实现，但只被 `--rc1-selftest` 驱动**（`rc1_selftest.cpp:678,723`）；`LanGame.cpp` 里**没有任何调用点**，即游戏路径没接线。 |

### 1.2 缺的（本文要补的）

1. **无符号横向偏移查询**。`SurfacePointAt` 返回的 `lateral` 已被钳到剖面范围内（`core.cppm:246`），
   `ProfileAt` 的 `lateral` 同样钳住（`core.cppm:63`）。判"轮心在白线外"需要一个**不钳**的
   `lateral = Dot(pos − s.position, s.right)`。→ 新增 `Track::LateralAt(corridorId, distance, pos)`。
2. **轮心世界位置**。`WheelState.contactPoint` 只在 `grounded` 时有意义（`physics.cppm:897-901`），
   不能当"轮心"用（腾空轮读到的是过期值）。→ 新增 `Vehicle::WheelHub(corner)`，公式与硬点同源。
3. **每车规则状态**。`Racer`（`Game.h:45-65`）只有 lap/时间/名次，没有"出界中/本圈是否有效/待罚"。
4. **罚时进入结算**。完赛时间 `Game.cpp:1212` 直接等于 `raceClock_`，`RaceEnd` 里也没有罚时字段（`1272-1278`）。
5. **旗语**。全仓没有 sector 读取、没有 flag 状态、没有赛会控制。
6. **抢跳的可观测输入**。`ApplyPlayerIntent` 在 Countdown 期间把输入清零（`Game.cpp:976-977`），
   所以**今天物理上不可能抢跳**——判罚需要的不是车的位移，而是**车手输入的边沿**。

### 1.3 顺手记下的既有缺陷（都在本设计的影响面内）

| 症状 | 位置 | 后果 |
|---|---|---|
| **"GO!" 比绿灯早 0.5 s** | `Game.cpp:1478-1486`：`count = min(3, ceil(phaseTimer - 0.5))`，`count == 0` 打印 GO，而 `phaseTimer_` 还在 0.5…0 之间，`phase_` 仍是 `Countdown` | HUD 说走、车不能动 → 抢跳规则如果按"HUD 显示 GO 之后踩油门"判，判据和画面自相矛盾。**必须先修**（§4.2）。 |
| 倒计时 HUD 混读两个源 | `Game.cpp:1478` 读活的 `phase_`，`1400` 读快照的 `phaseTimer` | 灯序若照抄这个写法，同一帧可能读到"已绿 + 未绿"两种状态。灯序一律读快照。 |
| `zones.csv` 未知 kind **静默丢弃** | `map_csv.cpp:517-527`（`else continue`） | 作者把 `yellow`、`drs_detect` 拼错一行，这张图就少一个区且**没有任何报错**。这是"门禁看不见"的典型（AP-06）。 |
| `zones.csv` 倒置区间**静默丢弃** | `map_csv.cpp:532`（`if (end <= start) continue`） | 同上。 |
| `zones.csv` 比例被**静默钳制** | `map_csv.cpp:530-531`（`Clampf(...,0,1)`） | 作者写 1.05 会变成 1.0，没有提示。 |
| `ValidateMap` 只查区间的数，不查 kind 覆盖率 | `map_validate.cpp:205-210` | 没有"pit 走廊必须恰好一个 pit_speed 区"这类结构断言。 |
| 出界**唯一的反应是自动重置** | `Game.cpp:1227-1248` | 现在"冲出赛道"的代价是 4 s 后瞬移回中线；判罚上线后两者会叠加（§4.3 的交互）。 |

---

## 2. 规则清单（14 条实现 + 1 条结论为"不做"）

统一约定：

- **判定主体**一律"主机"（`NetRole::Host` 或 `Offline`）。客户端同名的本地计算只许进 HUD。
- **采样率**：几何查询（横向偏移、速度）在 240 Hz 的 `UpdateRace` 里采；**判定**按 20 Hz 节流
  （累加 `ruleAccum_ += dt`，≥ 0.05 s 才评估一次）。理由：判罚不是物理，20 Hz 足够，
  避免在 240 Hz 热路径里加 4 次 `ProjectDistance`。
- **弧长判据**一律用 `ProjectDistance` + `BandsAt`，**不用时间差、不用上一帧位置外推**。
- **处罚类型**（`PenaltyKind u8`，全表固定）：
  `0 None · 1 Warning · 2 LapInvalid · 3 BestLapDeleted · 4 Time5s · 5 Time10s · 6 DriveThrough · 7 Disqualified`。
- 所有阈值都写在 `limits.csv`（§3.1），**代码里没有第二份**。

---

### R-01 赛道边界：四轮出白线

| 项 | 内容 |
|---|---|
| **触发** | 一辆车的**四个轮心**同时位于白线外侧（同一侧），且持续 ≥ `offtrack_min_s`（默认 0.15 s，滤掉单帧抖动）。 |
| **判定主体** | 主机。每车每 0.05 s 一次。 |
| **数据需求** | `Track::LateralAt(0, d_wheel, wheelHub)`（**新增**）；`Track::BandsAt(0, d_wheel).lateral[3]/[7]`（已有）；`Vehicle::WheelHub(i)`（**新增**，由 `wheelbase/trackWidth` + 底盘位姿算出，与 `vehicle_impl.cpp:928-934` 同一公式）。 |
| **处罚** | 本身**不罚**。它是 R-02 的证据来源；单圈出界次数 > `offtrack_warn_count`（默认 3）给 `Warning`。 |
| **HUD** | 屏幕中下 "OFF TRACK"（红）+ 四个轮位指示灯（FL/FR/RL/RR），哪个轮子在外就点亮哪个。 |
| **门禁** | `rules: four wheels past the line is the only off-track condition` |

**判据（可计算，无容差）**

对每个轮心 `h_i`（i ∈ {FL,FR,RL,RR}）：

```
d_i   = Track::ProjectDistance(0, h_i, hint = carD)     // 有 hint，增量查询
lat_i = Track::LateralAt(0, d_i, h_i)                   // 不钳，米，+ = 车手左侧
L3_i  = Track::BandsAt(0, d_i).lateral[3]               // 左白线外沿（负值）
L7_i  = Track::BandsAt(0, d_i).lateral[7]               // 右白线外沿（正值）
outLeft_i  = lat_i <  L3_i
outRight_i = lat_i >  L7_i
```

`offTrack = (outLeft_FL ∧ outLeft_FR ∧ outLeft_RL ∧ outLeft_RR) ∨ (outRight_* 全真)`。

三个必须写进代码注释的理由：

1. **符号约定**：`+lateral` 是车手**左手**侧（`core.cppm:187-188` 与 `profile.cpp:81-103` 一致），
   `lateral[3]` 是负的、`lateral[7]` 是正的。搞反会让整条判定镜像。
2. **每个轮子用自己的弧长**：轮心与车心差 ±1.8 m（`wheelbase/2`），在 8 m 半宽的弯里横向位置差
   可达十几厘米——用车的 d 去查四个轮子的白线位置，等于把判定放在错的弧长上。hint 用车的 d，
   一次投影两三个样品就收敛。
3. **走廊归属**：先查 `CorridorIdAt(carPos)`。车在 pit 走廊（走廊 1）时，白线用走廊 1 的剖面，
   且**不判 R-01**（pit lane 里压线是维修区违规，不是赛道边界）。车若已在剖面外（砂石里），
   `LateralAt` 仍然给得出值（它只做点积，不查剖面范围），这正是它必须不钳的原因。

---

### R-02 切弯 / 出界获利（弧长判据）

| 项 | 内容 |
|---|---|
| **触发** | 一次出界段（R-01 从真→假持续期间）满足：① 出界发生在**弯的内侧**；② 出界期间沿弧长前进 ≥ `cut_gain_min_m`（默认 2.0 m）。 |
| **判定主体** | 主机。 |
| **数据需求** | R-01 的逐轮横向符号；`Track::CurvatureAt(d)`（已有，`track.cppm:223`）；出界段起止的 `racer.lapDistance`（已有，`Game.cpp:1224`）。 |
| **处罚** | `LapInvalid`（本圈）；若 `gain ≥ cut_heavy_m`（默认 10 m）追加 `Time5s`。 |
| **HUD** | "LAP INVALID"（黄）+ 省下的米数 "CUT −12.4 m"；该圈在计时栏立即变灰。 |
| **门禁** | `rules: cutting the inside earns only the arc it skipped` |

**判据**

```
// 出界段（单个 RacersState 的 off 段记录）
entryD = d at 4-wheel-out 的那一采样
exitD  = d at 回到 4-wheel-in 的采样
arc    = wrap(exitD − entryD)            // 正向环绕展开，米
side   = 出界期间 lat_i 的符号          // −1 = 左侧，+1 = 右侧
curvSign(d) = sign(CurvatureAt(d))       // 左弯 / 右弯（与 lateral 同符号体系）
insideSide(d) = (curvSign > 0 ? +1 : −1) // 弯心在该侧（需与 core.cppm 的 right 定义对齐，门禁断言）
cut = (side == insideSide(midD)) && (arc >= cut_gain_min_m)
```

**为什么不用时间差**（写进代码注释，防止有人"优化"成时间比较）：时间差判据需要一条参考圈，
而参考圈本身受驾驶水平、物理标定、AI 噪声影响（v3-plan §2 对单圈门禁的同一条顾虑）。
弧长判据只用本车这一段自己的两个数（进了多少米、从哪一侧出的），**与速度无关、与对手无关、
可离线复现**。代价是它不判"出界后把时间还回去"的那类情况——FIA 的真实补救是"交还位置"，
那是 P1（§7）。

**side 的符号必须自证**：`insideSide(d)` 与 `lateral` 的正方向是两套约定（曲率符号来自中线切线，
横向正方向来自 `Cross(up, forward)`）。门禁 R-02 里带一条"在已知左弯（T1，官方 R 93.9→31.8，
v3-plan §3.1）的内侧出界必须判 cut、在外侧出界必须不判"的合成用例，把符号钉死。

---

### R-03 起跑抢跳

| 项 | 内容 |
|---|---|
| **触发** | 绿灯（`Countdown → Racing` 那一刻，`startStep`）之前，车手**输入**出现上升沿：`throttle` 从 < 0.2 升到 ≥ 0.5，且发生在 `[green − jump_window_s, green)`（默认 0.5 s）内。 |
| **判定主体** | 主机。单机由 `ApplyPlayerIntent` 记录；LAN 由主机读各 seat 的 `CarReport.input`（`wire.h:132-141`，含 `step`）与 `startStep` 比较。 |
| **数据需求** | 新：`RuleInputEdge`（每车上一帧 throttle + 时间戳）。已有：`phaseTimer_`（`Game.h:450`）、`netSession_->StartStep()`（`session.h:109`）、`rc1::Newer/StepDelta`（`step.h:11-18`）。 |
| **处罚** | `DriveThrough`。 |
| **HUD** | 五盏红灯灯序（0.7 s 一盏，全灭 = 绿）+ 判定时 "JUMP START"（红）+"DRIVE-THROUGH" 横幅。 |
| **门禁** | `rules: a jump start needs input before green` |

**判据**

单机：`ApplyPlayerIntent` 在 Countdown 分支（`Game.cpp:976-981`）**只记录不清零**：
把 `raw.throttle` 与 `greenAtSimTime` 一起送进规则层；车辆输入照旧清零（车依然不能动）。
LAN：主机对每个 seat 检查 `reported.step < startStep` 的最后一帧 `input.throttle`。

**必须写清的两个边界**：

1. **今天不可能"车抢跑"**：`Game.cpp:976-977` 把 Countdown 期间的 `CarInput` 整体置零，
   车一动不动。所以判罚对象只能是**车手意图**。这不是妥协——它比"车动了才算"更好判定：
   意图是离散边沿，不需要位移阈值，也不受绿灯那一帧的物理半步影响。
2. **先修 GO! 早 0.5 s**（`Game.cpp:1478-1486`）。否则玩家看着 "GO!" 踩油门被判抢跳，
   是 HUD 在骗人。修法：灯序与 "GO!" 都从同一个值算——`greenAt = phase_ == Racing`，
   `Countdown` 期间只画灯、不画 GO（§4.2）。

---

### R-04 维修区限速（80 km/h）

| 项 | 内容 |
|---|---|
| **触发** | 车速 > `pit_speed_kmh`（默认 80，`limits.csv`）且 `InZone(PitSpeed, d_pit, pitId)` 为真。 |
| **判定主体** | 主机。20 Hz。 |
| **数据需求** | `InZone(PitSpeed, ...)`（已有，`track.cppm:241`）；`CorridorIdAt(carPos)`（已有）→ 走廊 1 的弧长；`state.speedKmh`（已有）。 |
| **处罚** | 超速 > 0 且 ≤ `pit_speed_major_kmh`（默认 +10）→ `Time5s`；超过 → `Time10s`；超过 `pit_speed_dsq_kmh`（默认 2× 限速）→ `Disqualified`。 |
| **HUD** | 速度表旁 "PIT 84 / 80"（红），进区时 "PIT LANE"（白）提示；超速那 0.2 s 数字闪红。 |
| **门禁** | `rules: pit speeding is judged between the entry and exit lines` |

**入口/出口线怎么定**：**用 `pit_speed` 区间的两端**，不另立几何。

- 依据：`pit_speed` 已经是"限速生效区间"的语义（`core.cppm:270-274`），并且已有门禁
  `pit: pit-speed zone covers the lane / does not cover the main lap`（`main.cpp:3006-3010`）。
- 地面上那条线是**画**出来的：`markings.csv` 加两行 `solid`（在 pit 走廊上、u = 区间两端）。
  判定**永不读标线**——这样标线和区间不一致时不会改变判罚，只会被 `mapconv --verify` 抓到
  （§3.5 检查 5）。
- 现状数据缺陷：`shanghai_p0/zones.csv:6` 与 `shanghai_intl/zones.csv:7` 都是
  `pit_speed,0.0200,0.9800,pit`，覆盖 96% 的 pit 走廊。
  这是占位值，P0 必须按"入口线在 pit 走廊起点后 ≥ 50 m、出口线在终点前 ≥ 50 m"重写，
  并由 §3.5 的 verify 检查 4 兜住。

**判定边界的严格性**：`speedKmh > pit_speed_kmh` 严格大于；不做"超一点就算了"的容差。
量化误差（HUD 取整到 1 km/h）与判定无关——判定读浮点 `state.speedKmh`。

---

### R-05 不安全放出（v3 定义为"不安全合流"）

| 项 | 内容 |
|---|---|
| **触发** | 一辆车越过 pit **出口线**（`pit_speed` 区间终点）的那一采样，若另一辆车在主赛道上的弧长落在冲突窗内，且相对接近速度 ≥ `unsafe_release_closing_kmh`（默认 20）→ 对**出 pit 的车**判罚。 |
| **判定主体** | 主机。 |
| **数据需求** | 出口线的 `d_pit` = `pit_speed.end`（已有）；主赛道各车的 `lapDistance` 与 `speedKmh`（已有）。 |
| **处罚** | `Time5s`。 |
| **HUD** | "UNSAFE RELEASE"（红）+ 小地图上另一辆车高亮。 |
| **门禁** | `rules: an unsafe release needs a car inside the conflict window` |

**冲突窗（可计算）**

```
// 出 pit 车 B 在出口线处，主赛道车 A：
gap_m = wrap(A.lapDistance − exitMainD)          // exitMainD = ProjectDistance(0, pitExitPos)
conflict = (−unsafe_release_behind_m ≤ gap_m ≤ +unsafe_release_ahead_m)   // 默认 −30 / +60 m
         && (A.speed − B.speed 沿同一方向的投影) ≥ unsafe_release_closing_kmh
```

**为什么不是"从车库放出"**：v3 没有停站（没有换胎、没有静止车位）。维修区是一条可驶入的走廊
（`main.cpp:3012-3044` 已有"车能在 pit 里跑起来"的门禁），车不会停下来。所以
"release from the box" 在 v3 里**没有可判定的时机**。本文把它定义为**合流冲突**：
这是同一类事故在"全都是通过式维修区"下的唯一可观测形态。这条限制写进发布说明。

---

### R-06 碰撞归责

| 项 | 内容 |
|---|---|
| **触发** | 两个**不同车的底盘体**之间的 `ContactEvent`，`impactSpeed ≥ contact_min_kmh`（默认 25 km/h 折算 6.94 m/s）。 |
| **判定主体** | 主机（只有主机的 world 同时含两辆车的接触，客户端的世界里对手是代理体）。 |
| **数据需求** | `ContactEvent.bodyA/bodyB/worldNormal/impactSpeed`（已有，`physics.cppm:134-145`）；`world_->GetLinearVelocity`（已有，`physics.cppm:207`）；body 与车的对应（现在只有"这个 body 是不是玩家"的比对，`Game.cpp:1160-1166`，需要扩成"每个 body 属于哪个 seat"）；两车的 `progress`（已有，`Game.cpp:1225`）。 |
| **处罚** | 归责成立且闭合速度 ≥ `contact_penalty_kmh`（默认 30）→ `Time5s`；否则 `Warning`。 |
| **HUD** | "CONTACT — T{n}"（黄）+ 自车是否被判定的图标；结果页出事故列表。 |
| **门禁** | `rules: rear-ending a car ahead is a fault, being rear-ended is not` |

**判据（三个条件同时成立才算）**

```
n = worldNormal                       // A → B
// 1) 谁在往里挤：A 相对 B 的速度沿 n 的分量为正 = A 朝 B 去
vA, vB = world.GetLinearVelocity(bodyA/bodyB)
aggressor = Dot(vA − vB, n) > 0 ? A : B
victim    = 另一个
// 2) 是不是"从后面顶上去"：aggressor 必须在 victim 后面
rearEnd = progress(aggressor) < progress(victim)      // progress 已含圈数（Game.cpp:1225）
// 3) 不是并排擦碰：aggressor 的车头要指向接触法线
headOn = Dot(forward(aggressor), n_fromAggressorToVictim) > cos(30°)
fault = rearEnd && headOn
```

去抖：同一对 seat 每 `contact_cooldown_s`（默认 2.0 s）只判一次，防止一次长刮蹭被 240 Hz 判 480 次。

**必须承认的估计误差**：主机世界里对手车的位姿来自 `latest` 报告（`LanGame.cpp:1173` 附近，
`ApplyRc1WorldCar`），报告栅格 = `hz/net_hz`（240/120 = 2 步 ≈ 8.3 ms）。所以闭合速度带
±8.3 ms × 相对速度的误差；25 km/h 的门槛（相对误差 < 10%）刻意高于这个量级，而不是靠一个
"补偿系数"去圆（AP-03）。

---

### R-07 黄旗：局部限速

| 项 | 内容 |
|---|---|
| **触发（黄旗本身）** | 某车在 sector S 内**失去行进能力**：R-01 判定 `offTrack` 为真，且 `speed < 8 m/s`，持续 ≥ `yellow_cause_s`（默认 2.0 s）→ sector S 变黄。恢复：该 sector 内无"失能车"且 ≥ `yellow_clear_s`（默认 5 s）。 |
| **触发（超速）** | 黄旗 sector 内，车速 > `V_yellow(d)` 持续 ≥ `yellow_over_s`（默认 0.5 s）。 |
| **判定主体** | 主机。sector 归属由 `InZone(Sector, d)`（已有 kind，**至今无人读**，`core.cppm:270-274`）。 |
| **数据需求** | `sector` 区（`zones.csv` 已有 kind，需作者补 3 段覆盖全圈）；`CurvatureAt`；两辆车的 `lapDistance`（判超车用）。 |
| **处罚** | `LapInvalid` + `Warning`；黄旗下超车（同 sector 内 progress 次序互换）→ `Time5s`。 |
| **HUD** | 顶部黄条 + 小地图该 sector 染黄 + "SLOW" 提示；超越提示 "NO OVERTAKING"。 |
| **门禁** | `rules: a yellow sector limit is the AI's own pace, not a constant` |

**`V_yellow(d)` 用已有的参考速度公式，不引入新常数**

代码里已经有一条"这条路该跑多快"的公式——AI 的 `vTarget`（`Game.cpp:1037-1056`）：

```
aLatBase = 9.81 * 0.92 * 0.5*(frontTire.D0 + rearTire.D0)
V_ref(d) = sqrt(aLatBase / max(|CurvatureAt(d)|, curvFloor))
V_yellow(d) = yellow_speed_factor * V_ref(d)        // 默认 0.75
```

这样"黄旗限速"的含义是确定的：**必须降到 AI 自己的过弯速度的 0.75 倍**。
好处：① 不依赖作者逐个 sector 填速度；② 和 R1 轮胎标定自洽（标定一变，黄旗限速跟着变，
不会出现"轮胎改了但罚则没改"）；③ 门禁可以成对自证：定速 0.7×V_ref 跑黄区**不得**触发，
定速 V_ref 跑**必须**触发（§6 门禁 7）。

**AI 必须读黄旗**（这是 R-07 的硬性实现要求，不是可选项）：AI 的 `vTarget` 就在 `V_ref` 上
（`Game.cpp:1052-1056`），若不给它加一条 `if (inYellowSector) vTarget = min(vTarget, V_yellow(d))`，
AI 会在每一次黄旗下被判超速——那不是"AI 驾驶差"，是规则没接线。这一行加在
`Game.cpp:1056` 的 `Clampf` 之后。

> 这条借鉴的是"用系统自己的标尺"，而不是抄一个 F1 的百分比——真实赛会没有"黄旗下开到多少
> km/h"的数值规则，所以这里**不引 FIA**。

---

### R-08 蓝旗：让车

| 项 | 内容 |
|---|---|
| **触发（出示）** | 车 B 将被套圈（`lap(A) > lap(B)`），且 A 在 B 后方 `blue_flag_gap_s`（默认 1.2 s）以内（gap 用弧长/速度折算，见下）。 |
| **触发（判罚）** | 蓝旗出示后 `blue_pass_window_m`（默认 150 m）弧长内没有完成超越 → `Time5s`。 |
| **判定主体** | 主机。 |
| **数据需求** | 各车 `lap`（已有）、`lapDistance`（已有）、`speedKmh`（已有）。 |
| **处罚** | `Time5s`（被套圈车）。 |
| **HUD** | 左上蓝旗图标 + "LET THROUGH"；被套圈车的计时栏加蓝边。 |
| **门禁** | `rules: a blue flag must clear inside the pass window` |

**gap 折算（不用挂钟）**

```
gapM = wrap(dB − dA)                                   // A 在 B 后面多少米
vA   = max(A.speed, 5.0)                               // 防空速除零
gapS = gapM / vA                                       // 用 A 的速度折算时间
show = (lapB > lapA) && (gapS ≤ blue_flag_gap_s)
```

超越完成判据：`progress(B) > progress(A)`（progress 含圈数，`Game.cpp:1225`）。
"蓝旗窗口"的米数从**出示那一刻**的 `dA` 起算，所以在直线和弯道上是同一把尺子。

---

### R-09 DRS 规则（只在区 + 与前车差 < 1 s）

| 项 | 内容 |
|---|---|
| **触发（可用）** | `InDrsZone(d)` 为真 **且** 与前车的时间差 ≤ `drs_gap_s`（默认 1.0 s）。前车 = progress 最近的、正在前一圈/同圈的车。 |
| **触发（违规）** | 黄旗 sector 内 `state.drsActive` 为真（DRS 在黄旗下必须关闭）。 |
| **判定主体** | 主机出"可用"位；车辆侧仍由 `CarInput.drsZone → drsAvailable` 决定（`vehicle_impl.cpp:1084-1085`）。 |
| **数据需求** | `InDrsZone`（已有）；各车 progress（已有）；`drs_gap_s`（`limits.csv`）。 |
| **处罚** | 违规开 DRS → `LapInvalid` + `Warning`。 |
| **HUD** | "DRS RDY"（黄）只在可用时出现；被判不可用时显示 "DRS —" 灰字（解释为什么按 F 没反应）；黄旗下 "DRS DISABLED"。 |
| **门禁** | `rules: DRS needs both the zone and a sub-second gap to the car ahead` |

**"要不要 1 s 检测"——结论：要做，代价几乎为零**

| 维度 | 结论 |
|---|---|
| 判定成本 | 每车每 0.05 s 一次"找前车"：N ≤ 8，即 ≤ 64 次环绕比较/秒。可忽略。**不需要新的几何查询**，progress 已经算好（`Game.cpp:1225`）。 |
| 插入点 | 只有一处：把 `drsZone` 从 `InDrsZone(d)` 改成 `InDrsZone(d) && gapOk`。三条路径自动跟随：玩家锁存（`Game.cpp:957-971`）、AI（`1109-1110`）、客户端（`LanGame.cpp:1137-1150`）。HUD 的 "DRS RDY" 也跟着变，因为 `drsAvailable` 是 `params.capabilities && ctrl.drsZone`。 |
| 检测点 | **用 DRS 区的起点当检测点**（入区那一采样锁存 gap，区内不变）。真实 F1 的检测线在区**前**几十米，但那需要新数据（检测点偏移）。取舍：先用区起点，误差是"入区瞬间才被判定"，表现为玩家在区里前 1–2 s 感觉不到差别；代价 0，可回退。 |
| 可回退 | `limits.csv` 的 `drs_gap_s = 0` 表示关闭该规则（只判"在区内"），**两种行为都保留**，门禁成对覆盖（0 → 区内即可用；1.0 → 必须在前车 1 s 内）。这也满足 AGENTS.md 的"可插拔要给出两个实现"：同一接口一个真实现、一个 `gap_s=0` 的直通实现。 |
| 对平衡的影响 | AI 现在无条件请求 DRS（`Game.cpp:1110` `drsRequest = seasonDrs_`），1 s 规则会让 AI 在领先时拿不到 DRS——这正是对的。但它会改变 AI 圈速，所以门禁 `rules: DRS …` 必须同时断言"AI 单圈时间变化 ≤ 0.4 s"（回归护栏，不是拟真判据）。 |

---

### R-10 圈速无效

| 项 | 内容 |
|---|---|
| **触发** | 本圈内出现过 R-02（cut）、R-07（黄旗超速）、R-09（黄旗下开 DRS）任一。 |
| **判定主体** | 主机。标记落在**越线那一刻**（`Game.cpp:1191` 的 `++racer.lap` 之后）。 |
| **数据需求** | `RacerRuleState.lapDirty`（新）；每圈开始时清零（`currentLapStart` 的重置点，`Game.cpp:1199`）。 |
| **处罚** | 该圈 `LapInvalid`：`lastLapTime` 照常显示但标 "(INV)"，**不参与 `bestLapTime`**。 |
| **HUD** | 计时栏该圈时间灰化 + "(INV)"；`LapComplete` 事件里带 `invalid` 位给客户端。 |
| **门禁** | `rules: an invalid lap cannot become the best lap` |

**插入点（只有两行）**：`Game.cpp:1195-1198`

```cpp
racer.lastLapTime = lapTime;
if (!racer.lapDirty && (racer.bestLapTime <= 0.f || lapTime < racer.bestLapTime))
    racer.bestLapTime = lapTime;          // 原来没有 lapDirty 这一层
racer.lapDirty = false;                   // 新圈开始
```

`LapComplete`（`Game.cpp:1200-1208`）的 `bestLapMs` 因此自动是"有效最佳圈"。

---

### R-11 最佳圈删除

| 项 | 内容 |
|---|---|
| **触发** | 会话中任意时刻，某车当前 `bestLapTime` 所属的圈被追判为无效（例如 R-02 的重罚在完赛后复核、或 host 在 R-10 之外另判）。 |
| **判定主体** | 主机。 |
| **数据需求** | 每车最近 `kLapRing = 8` 圈的 `(lapIndex, lapTime, valid)`（新，`std::array`，无分配）。 |
| **处罚** | `BestLapDeleted`：`bestLapTime` 回落到 ring 里最近的有效圈；没有有效圈则置 0。 |
| **HUD** | "BEST DELETED"（红，2 s）+ 计时栏 BEST 立即换成新值。 |
| **门禁** | `rules: deleting the best lap falls back to the next valid one` |

**为什么要 ring 而不是只存一个数**：v3 的完赛结算（`Game.cpp:1265-1281`）会一次性广播
`bestLapMs`。若"删除最佳圈"只能作用于当前最佳，那它永远没有可回落的值。8 圈的 ring 足够
v3 的 3 圈默认赛制，也不引入任何动态分配（`Racer` 里是定长数组）。

---

### R-12 +5 s 罚时（应用与展示）

| 项 | 内容 |
|---|---|
| **触发** | R-02/R-04/R-05/R-06/R-07/R-08 判出的 `Time5s / Time10s`。 |
| **判定主体** | 主机。累计进 `RacerRuleState.penaltyMs`。 |
| **数据需求** | `penaltyMs`（新）；完赛路径 `Game.cpp:1210-1222`；结算 `1265-1281`。 |
| **处罚** | 完赛时 `racer.raceTime += penaltyMs/1000`，**只加一次**（`penaltyApplied` 标志）。 |
| **HUD** | 计时栏 "TIME 12:30.4 **+5.0**"（罚时单独一段，不混进时间）；结果页 "P4 1:32:10.4 (+5)". |
| **门禁** | `rules: time penalties are applied once, at the finish` |

**"只加一次"的证明**：`finished` 只置一次（`Game.cpp:1211`），罚时应用放在置 `finished` 的
同一个分支里，并用 `penaltyApplied` 二次保险——因为 `Finished` 之后 `UpdateRace` 在
`Game.cpp:1181` 直接 return，实际上不可能重入，但 `Restart`（`ResetGridForStart`，
`Game.cpp:985-990`）会把状态清回来，二次保险防的正是"重开一局后上一局的罚时被重复加"。

---

### R-13 drive-through（通过维修区）

| 项 | 内容 |
|---|---|
| **触发** | R-03（抢跳）或 R-06 的重判（`contact_drive_through_kmh` 以上）→ `DriveThrough` 待服。 |
| **判定主体** | 主机。 |
| **数据需求** | `driveThroughLaps`（剩余圈数，新）；进/出 pit 的弧长 = `pit_speed` 区间两端（R-04 同一份）；`CorridorIdAt`。 |
| **处罚** | ① 服务成立：进入 `pit_speed` 区间后，在区间内**未停车**（`speed > 5 m/s` 全程）穿过到出口线 → 服务完成，罚则清除。② `drive_through_laps`（默认 3）圈内未服务 → 完赛时折算 `Time20s`。 |
| **HUD** | "DRIVE-THROUGH PENDING — 3 LAPS"（橙）；进入 pit 后变 "SERVING"；完成时 "SERVED"。 |
| **门禁** | `rules: a drive-through is served between the pit lines` |

**为什么不做 stop-go**：stop-go 需要一个"停在指定车位 N 秒"的判定，而 v3 没有车位几何、
没有维修楼里的停车位（P 房只有建筑外观，`buildings.csv`）。drive-through 只需要"穿过走廊"，
用已有的 pit 走廊几何就能判定，所以 P0 只做它。

---

### R-14 取消资格（DSQ）

| 项 | 内容 |
|---|---|
| **触发** | 两个**确定性**触发条件之一：① pit 超速 > `pit_speed_dsq_factor`（默认 2.0）× 限速；② 累计 3 次未服务的 drive-through。 |
| **判定主体** | 主机。 |
| **数据需求** | R-04 / R-13 的计数（新）。 |
| **处罚** | `Disqualified`：该车 `finished = true`、`position` 置末尾、`raceTime` 不参与排序；`RaceEnd` 里 `finished = 0` 表示未完成（`wire.h:228-234` 已有字段，不改协议）。 |
| **HUD** | "DISQUALIFIED"（红）；名次板该行删除并显示在最底部 "DSQ". |
| **门禁** | `rules: disqualification has one deterministic trigger` |

**为什么不做"危险驾驶累计分"**：那是开放式判断（需要人判），v3 不引入不可判定的惩罚来源。
DSQ 只保留两个纯数值触发。

---

### R-15 安全车 / VSC —— **结论：不做**

| 选项 | 判断 |
|---|---|
| 安全车（SC） | **不做**。理由见下。 |
| VSC（虚拟安全车） | **不做**，但保留接口位置。 |

**理由（四条，按权重）**

1. **它会与成绩权威正面冲突**。SC 期间全场降到 `V_ref × 0.6`，`HostScorer::DetectWrap`
   （`scoring.h:88-106`）判越线用的是"越过 0.75L → 0.25L"的窗口，而 SC 期间车会**多次**穿过
   该窗口边界（因为队形收拢时会出现前后车的 `progressM` 抖动）。要么加固 scorer 的窗口判据，
   要么让 SC 期间冻结圈数——两条都是对**成绩系统**的改动，不属于"判罚规则"的范围。
2. **"SC 下不得超车"是一条 O(N²) 的精确判定**。8 辆车两两相对位置每 tick 都要判"是否发生了
   位置互换"，而 SC 队形本身会让 `progress` 次序在弯心来回翻转（两车并排时 progress 相差 < 1 m）。
   一条会误判的"不得超车"规则，比没有这条规则更糟。
3. **它不在 v3 的交付清单里**。v3-plan §0 item 8 列的七项没有 SC/VSC（原文：赛道边界、切弯获利、
   起跑抢跳、维修区限速、碰撞判罚、旗语、圈速无效与罚时）。
4. **没有旗语数据的来源**。v3 没有赛道干事（marshal）系统；R-07 的黄旗是从"车失能"推出来的，
   SC 也可以这么推（严重事故），但推出来的 SC 时长和进出圈时机全靠猜，做出来只是"随机打断比赛"。

**接口预留（零成本）**：R-07 的 `FlagState` 已经是"每 sector 一个 flag kind"的结构（§5.3）。
将来的 VSC 就是 `FlagState` 的一个新 `kind` 值 + 一个全场速度上限，**不需要新 phase、
不需要新报文**。这条写在这里，是为了让 P1 的评估有落点，而不是留悬挂 TODO。

---

## 3. 数据模型

### 3.1 `zones.csv`：**不新增 kind**（复用三个已有的）

结论：`ZoneKind` 的三个值（`core.cppm:270-274`）够用，**不动枚举、不动 `.rushmap` 的 zone blob**。

| 用途 | 用哪个 kind | 现状 | 要补什么 |
|---|---|---|---|
| DRS 区 + 检测点 | `drs` | `shanghai_p0` 两段（`zones.csv:3-4`）；`shanghai_intl` 两段（`0.002–0.075`、`0.6604–0.8072`） | 无。检测点 = 区起点（R-09 的取舍）。 |
| 维修区限速 + 出入口线 | `pit_speed` | 两张图都是 `0.0200,0.9800,pit` 的**占位值**（96% 的 pit 走廊） | **按真实入口/出口线重写**（§3.5 检查 4）。 |
| 黄旗/蓝旗的扇区 | `sector` | `shanghai_p0` **没有**；`shanghai_intl` 有 3 段，但第 3 段止于 **0.9999**（不是 1.0）→ 末段 0.55 m 无扇区 | 补成严格铺满 [0,1]（§3.5 检查 3）。作者已经在做，只差这一处收口。 |

为什么**不**新增 `drs_detect` / `yellow_zone` / `flag` 之类：

- `drs_detect` 可以被"用区起点"吸收（R-09 已给取舍理由），加它等于加一个"只有几行代码读"的
  枚举值，还要升 `.rushmap` 格式。
- 黄旗/蓝旗是**动态状态**，不是作者数据。把它写进 `zones.csv` 就是给同一个语义造第二份真源
  （AP-01 的同型错误：一份几何/语义只能有一处来源）。→ 所以**不建 `flags.csv`**（见 §3.2）。

### 3.2 `limits.csv`：每张图一份

为什么它必须是**赛道的属性**、而不是 `config.rushconf` 里的本机设置：限速跟着赛道、并且
必须被 `mapHash` 覆盖（`protocol.md:63,78` 的握手校验）。若放在本机 config 里，两个
`mapHash` 相同、`config.rushconf` 不同的客户端会按不同限速判罚——这是"对手无法算出同一个
结论"（never-again AP-10 的同型错误）。

> **实现现状（2026-12-28，v3.0.1）——与本节最初设想的两处偏差，读代码时别被误导：**
>
> 1. **limits 目前没有进 `.rushmap`，因此也不在 `mapHash` 里。**
>    `EncodeLimitsBlob` / `DecodeLimitsBlobCompat` / `BlobLimitsSource` 三件只有在门禁和
>    `--drive-test` 里被调用；`Game.cpp` 的 `LoadLimitsForMap(DataRoot, mapName)` **不传 blob**，
>    所以运行时只走作者源（`<map>/limits.csv`），拿不到就走 `DefaultRuleLimits()`。
> 2. **不烘进 `.rushmap` 是分层约束，不是漏做**：`.rushmap` 的格式与读写都在引擎
>    （`rush-engine/src/core/map_io.cpp`），而 `RuleLimits` 是游戏层 `src/game/rules/` 的类型。
>    让引擎去序列化游戏层的 100 B 结构，等于让下层依赖上层（违反 AGENTS.md 的 L1/L2/L3
>    单向依赖）。**正确落法需要单独决策**：要么在握手层加一个 `rulesHash`（游戏层把
>    limits.csv 的内容哈希拼进校验），要么把 limits 提升为引擎层的"地图附加数据"。
>    在决策之前，跨机一致性靠"两边装同一份 assets"保证，不是靠 mapHash。
>
> 已落地的部分：**每张图必须自带 `limits.csv`**（`RuleGates.cpp` 的
> `rules: every map ships a limits.csv` 断言 `authorFiles == maps.size()`，已用"临时移走
> 上赛那份 → 2/3 FAIL"自证过判别力）。缺文件不再静默退回默认值。

```
# limits.csv —— 规则阈值。只写要覆盖默认值的那几行（与 profile.csv 同一个约定）
key,value,unit,note
pit_speed_kmh,80,km/h,维修区限速（v3-plan §5 D-02）
```

列名与单位（**只有这 4 列**）：

| 列 | 类型 | 单位 | 说明 |
|---|---|---|---|
| `key` | 标识符 | — | 必须命中下表；未知 key = `mapconv --verify` **硬错** |
| `value` | float | 见 `unit` | 范围按 check 1 校验 |
| `unit` | 枚举 | `km/h` `s` `m` `ratio` `count` `ms` | 只做文档与校验用，不参与计算 |
| `note` | 自由文本 | — | 作者注，可空 |

**完整 key 表（25 个 key，按语义归并成 16 行）**

| key | 默认 | 单位 | 读它的规则 |
|---|---|---|---|
| `pit_speed_kmh` | 80 | km/h | R-04 |
| `pit_speed_major_kmh` | 10 | km/h | R-04（超过限速多少进 Time10s 档） |
| `pit_speed_dsq_factor` | 2.0 | ratio | R-04 / R-14 |
| `pit_line_margin_m` | 50 | m | §3.5 检查 4（出入口线离走廊端头至少这么远） |
| `offtrack_min_s` | 0.15 | s | R-01（去抖） |
| `offtrack_warn_count` | 3 | count | R-01（单圈几次给 Warning） |
| `cut_gain_min_m` | 2.0 | m | R-02 |
| `cut_heavy_m` | 10.0 | m | R-02（追加 Time5s） |
| `jump_window_s` | 0.5 | s | R-03 |
| `unsafe_release_ahead_m` / `unsafe_release_behind_m` | 60 / 30 | m | R-05（"前/后"以出 pit 的车为基准，代码里后方取负，数据一律写正数） |
| `unsafe_release_closing_kmh` | 20 | km/h | R-05 |
| `contact_min_kmh` / `contact_penalty_kmh` / `contact_drive_through_kmh` | 25 / 30 / 60 | km/h | R-06 / R-13 |
| `contact_cooldown_s` | 2.0 | s | R-06 |
| `yellow_cause_s` / `yellow_clear_s` / `yellow_over_s` / `yellow_speed_factor` | 2.0 / 5.0 / 0.5 / 0.75 | s / s / s / ratio | R-07 |
| `blue_flag_gap_s` / `blue_pass_window_m` | 1.2 / 150 | s / m | R-08 |
| `drs_gap_s` | 1.0 | s | R-09（**0 = 关闭 1 s 规则**） |
| `drive_through_laps` / `drive_through_expire_ms` | 3 / 20000 | count / ms | R-13 |

（`unsafe_release_*`、`contact_*`、`yellow_*`、`blue_*`、`drive_through_*` 各成对/成组出现在同一行，实际 key 数按逗号分隔计 **25 个**。）

### 3.3 `markings.csv`：**不新增列、不新增 kind**

- pit 入口线 / 出口线用**已有的 `solid`** 写在 pit 走廊上（`corridor=pit`，`lateral0/lateral1`
  横跨 pit 平台宽，`material=marking`）。`MarkingKind` 不动 → `.rushmap` 的标线 blob 不变。
  现状：两张图都只有起跑格线（`shanghai_intl/markings.csv:2` 的 `checker`），**pit 出入口线还没有**。
- 起点格线已有（`shanghai_p0/markings.csv:3`、`shanghai_intl/markings.csv:2` 的 `checker`）。
- DRS 检测线同理可以用 `solid` 画，但**判定不读它**（R-09 用区起点）。

### 3.4 `.rushmap`：`format_version 5 → 6`

| 项 | 内容 |
|---|---|
| 改动 | `MapData` 增加 `RuleLimits limits;`（25 个 `float` = 100 B 定长 blob）+ `bool hasLimits`；`kMapFormatVersion`（`map_io.cpp:24`）改 6。 |
| 为什么升版 | 新增 blob 字段。`map_io.cpp:398-404` 的现有拒绝路径已经处理"旧版本 → 明确报错并指向 mapconv"，不需要新的兼容分支（也就不会出现"双读路径"，`track-v4.md:270-272` 的同一条纪律）。 |
| 为什么定长 struct 而不是 KV | ① 定长才能进 `mapHash` 且字节稳定；② 与 `ProfileParams` 同一条做法（`profile.cpp:25-28` 有 `static_assert` 保证"字段数 × sizeof(float)"，漏字段当场炸）。`RuleLimits` 照抄这个断言。 |
| 缺省 | `DefaultRuleLimits()`：作者没写 `limits.csv` 时用它，`mapconv` 与运行时读同一份（与 `DefaultBands()`/`DefaultEnvironment()` 同一个模式）。 |

### 3.5 `mapconv --verify` 新增 5 条校验

全部加在 `tools/mapconv/main.cpp` 的 `Verify()`（`:327-380` 之后），与既有的 prop 闭合/墙不压路面并列。

| # | 校验 | 判据 | 为什么它必须是硬错 |
|---|---|---|---|
| 1 | `limits: every key is known and in range` | key 必须命中 §3.2 的表；`unit` 合法；值在 [min,max]（逐 key 给出）；重复 key 报错 | 未知 key 若静默忽略，就复刻了 `zones.csv` 未知 kind 静默丢弃的老问题（`map_csv.cpp:526`） |
| 2 | `zones: unknown kind is an error` | `map_csv.cpp:517-527` 的 `else continue` 改成 `Fail()`；`532` 的 `if (end <= start) continue` 改成 `Fail()`；`530-531` 的钳制改成超范围 `Fail()` | 这是**修既有缺陷**，不是新功能：拼错一个 kind 现在整张图少一个区且无报错 |
| 3 | `zones: sector zones tile the lap` | 走廊 0 上 `sector` 区间必须首尾相接覆盖 [0,1]，无缝隙、无重叠；且 `sectorCount ∈ [3,8]` | R-07/R-08 的 sector 归属依赖它；有缝就等于"某些地方没有黄旗"。**现状会红**：`shanghai_intl` 的末段止于 0.9999（缺口 0.545 m） |
| 4 | `zones: one pit_speed zone per pit corridor, inside the lane` | 每条 open 走廊最多一个 `pit_speed`；`start*len ≥ pit_line_margin_m` 且 `(1−end)*len ≥ pit_line_margin_m` | 挡住"限速区盖住合流段"这类数据错（现状 `shanghai_p0` 是 2%…98% 的占位值） |
| 5 | `markings: the pit lines sit on the zone ends` | pit 走廊上 `solid` 标线的 `u0/u1` 与 `pit_speed` 区的两端相差 ≤ 0.5 m（弧长） | 标线只是画出来的东西；不一致时**判定不变**，但目检会被误导。0.5 m 是**数据一致性容差**（作者源的两个数），不是几何容差 |

---

## 4. 状态机

### 4.1 与 `RacePhase` 怎么接：**P0 不新增枚举值**

`RacePhase`（`Game.h:35-43`）的注释写明"前六个值的数字顺序被 `--drive-test` 与截图自动化断言，
LAN 追加在最后"。本文遵守这条，并且给出**更强的结论**：**判罚不该进 phase**。

理由：phase 是**全局**的，而且它是输入闸门——`ApplyPlayerIntent`（`Game.cpp:950-981`）、
`UpdateAI`（`1002-1005`）、HUD（`1478-1496`）都按 phase 分支。若给"被罚"造一个 phase，
一台车被判 drive-through 就会把**所有人**的输入清零。所以：

- **每条规则的状态是每车的**（`RacerRuleState`，挂在 `Racer` 上）。
- **全局的只有"赛道状态"**（旗语 mask），它是一个独立的小结构，不占 phase。
- P0 新增 phase 值：**0 个**。
- 若 P1 要做独立的成绩/复核界面，在 `Lan` **之后**追加 `RacePhase::Results`（`= 7`），
  前六个值的数字不变，既有断言不受影响。这条是 P1 的备选，不是 P0 的需求。

### 4.2 灯序（顺手修掉 GO! 早 0.5 s）

```
greenAt         = (phase_ == RacePhase::Racing)                  // 唯一的"绿"定义
countdownTotal  = Game.h:450 的 phaseTimer_ 初值 3.5 s（保持不动，测试节奏不变）
light(i)        = phaseTimer_ > 3.5 − (i+1) * 0.7   (i = 0..4)     // 五盏，每 0.7 s 亮一盏
lightsOut       = greenAt
```

- **"GO!" 只在 `greenAt` 之后画**，不再用 `ceil(phaseTimer − 0.5)` 推（现状 `Game.cpp:1479-1486`
  在 `phaseTimer ∈ (0, 0.5]` 时就已经画 GO，而车还不能动）。
- 灯序与 HUD 一律读**快照**（`frameSnap_->phase` / `frameSnap_->phaseTimer`），
  不读活的 `phase_`（现状 `1478` 与 `1400` 混读两个源）。
- 车手看到的"绿"和 R-03 判的"绿"因此是**同一个布尔**。

### 4.3 全局转换表（phase × 规则层）

| 当前 phase | 事件 | 规则层动作 | 下一 phase |
|---|---|---|---|
| `Menu/Settings/RaceSetup` | 进入任一 | `RulesReset()`：清空所有 `RacerRuleState`、`flags_`、`penaltyMs` | 不变 |
| `RaceSetup` | START | 装填 `greenAtSim = 0`（单机）/ `startStep`（LAN） | `Countdown` |
| `Countdown` | 每 tick | 采 R-03 的输入上升沿；判红白灯；**不判任何其它规则** | 不变 |
| `Countdown` | `phaseTimer_ ≤ 0` | 记 `greenAtSim`；`flags_ = Green`；**清 `lapDirty`** | `Racing` |
| `Racing` | 每 0.05 s | R-01/02/04/05/06/07/08/09/13 全量判定；每圈越线判 R-10/11 | 不变 |
| `Racing` | 任一车 `lap ≥ totalLaps_` | R-12 应用罚时（每车一次）→ R-13 未服务折算 → R-14 生效 | 见下一行 |
| `Racing` | 单机：本地车完赛 / LAN 主机：全员完赛（`Game.cpp:1263-1266`） | 冻结判定；广播 `RaceEnd` + `PenaltyBoard` | `Finished` |
| `Finished` | 每 tick | **只读**：不再判任何规则（防"完赛后被追罚"导致结果页跳动） | 不变 |
| `Finished` | ENTER（`ResetGridForStart`，`Game.cpp:985-990`） | `RulesReset()` | `Countdown` |
| 任意 | ESC → `Menu` | `RulesReset()` | `Menu` |
| `Lan` | — | 无（大厅里没有比赛） | — |

### 4.4 每车出界 FSM（R-01/R-02）

| 状态 | 转移条件 | 动作 |
|---|---|---|
| `OnTrack` | 四轮同时在外 | → `OffCandidate`，记 `t0` |
| `OffCandidate` | 持续 < `offtrack_min_s` 就回内 | → `OnTrack`（丢弃，不记事件） |
| `OffCandidate` | 持续 ≥ `offtrack_min_s` | → `OffTrack`，记 `entryD`、`side`、`arc = 0` |
| `OffTrack` | 每采样 | `arc += wrap(d − prevD)`；`lapDirty` 在退出时按 `cut` 置位 |
| `OffTrack` | 四轮回到线内 | → `OnTrack`，判 `cut`（R-02）：成立则 `lapDirty = true` + 可能 `Time5s` |
| `OffTrack` | 车被自动重置（`Game.cpp:1236-1248`） | → `OnTrack`，**丢弃该段**（不算 cut） |

最后一行是**必须写明的交互**：现在的"出界/翻车安全重置"（`1227-1248`）会把车瞬移回中线，
瞬移会造成一个巨大的 `arc` 跳变。若不丢弃，任何一次自动重置都会被判成"切弯 50 m"。
所以：`Reset(pose)` 由规则层可见（`RacerRuleState.resetSerial++`），出界段遇到新 serial 即作废。

### 4.5 每车圈有效 FSM（R-10/R-11）

| 状态 | 转移 | 动作 |
|---|---|---|
| `LapValid` | `lapDirty = true`（R-02/07/09） | → `LapDirty` |
| `LapDirty` | 越线（`Game.cpp:1191`） | 写 `lapRing[lap] = {time, invalid}` → 不更新 `bestLapTime` → `LapValid` |
| `LapValid` | 越线 | 写 `lapRing[lap] = {time, valid}`；可能更新 `bestLapTime` |
| 任意 | 追判删除最佳（R-11） | `bestLapTime = ring 里最近有效圈`；广播 `Penalty(BestLapDeleted)` |

### 4.6 每车罚时 FSM（R-12/R-13/R-14）

| 状态 | 转移 | 动作 |
|---|---|---|
| `None` | R-04/05/06/07/08 判出时间罚 | `penaltyMs += n×1000`；广播 `Penalty` |
| `None` | R-03/06 判出 drive-through | → `DrivePending(lapsLeft = 3)` |
| `DrivePending` | 车进入 `pit_speed` 区间 | → `Serving` |
| `Serving` | 穿过出口线且全程 `speed > 5 m/s` | → `Served`（清罚，广播） |
| `Serving` | 中途掉头/退出 pit 走廊 | → `DrivePending`（不消耗圈数） |
| `DrivePending` | 每越线 `lapsLeft--` | `lapsLeft == 0` → `Expired`：`penaltyMs += 20000` |
| `Expired` | 完赛 | R-12 一起结算 |
| 任意 | R-14 触发 | → `Disqualified`（终态） |
| `Disqualified` | 完赛 | `finished = true`、`position = 末尾`、`RaceEnd.finished = 0` |

### 4.7 全局旗语 FSM（R-07/R-08）

| 状态 | 转移 | 动作 |
|---|---|---|
| `Green` | 某车在 sector S 失能 ≥ `yellow_cause_s` | → `LocalYellow`（把 sector S 对应位置 1）；广播 `FlagState` |
| `LocalYellow` | sector S 内无失能车 ≥ `yellow_clear_s` | 清 sector S 位；`mask == 0` → `Green`；广播 |
| 任意 | 蓝旗条件成立（每车独立） | 该车 `blueFlag = true`（走快照的 `flags` 保留位，§5.2） |
| 任意 | `blue_pass_window_m` 内未完成超越 | R-08 判罚 |

---

## 5. 联机

### 5.1 权威模型（先说清 RC1 到底谁拥有什么）

RC1 是**车手拥有自己的车 + 主机拥有成绩**（`system-rc1.md` §3.1，代码实证：客户端
`LanClientSimTick` 步自己的车并 `SendCarReport`，`LanGame.cpp:1120-1219`；主机把每 seat 的
最新报告当权威并回广播）。因此：

| 判定对象 | 判在谁身上 | 依据 |
|---|---|---|
| 车的位姿/速度（出界、限速、进出 pit） | **主机**，但读的是**该车自己的报告** | 主机不重算对手的物理 |
| 两车接触（R-06） | **主机** | 客户端世界里对手是 `Rc1RemoteFleet` 的代理体，位姿由主机广播的锚点驱动，接触事件里的对手状态不权威 |
| 起跑抢跳（R-03） | **主机**，读各 seat `CarReport.input` 与 `startStep` 比较 | `wire.h:132-141` |
| 圈速/名次/罚时（R-10…R-14） | **主机** | 唯一有权改成绩的一方 |
| 旗语（R-07/R-08） | **主机**生成；客户端只显示 | — |

**必须承认的信任边界**：R-01/02/04/05 的证据来自被判车自己的报告，所以一个改过的客户端
可以少报自己的出界。这在 RC1 的权威模型里**不是新增的弱点**——它本来就可以谎报位置，
只是那时会"瞬移"。写进发布说明，不做加密/后台复核（那需要遥测回放，属 P1 之外）。

### 5.2 走什么包（全部走通道 1 可靠有序，`protocol.md:16`）

快照（通道 0、不可靠）**只承载连续显示量**；任何会改成绩的东西必须走可靠通道。

| 报文 | ID | 方向 | 频率 | 字段（body） | body B | +2 hdr |
|---|---|---|---|---|---|---|
| `Penalty` | `0x5D` 新 | 主机→广播 | 事件（< 5 场） | `seat u8 · kind u8 · penalty u8 · lap u8 · value u16 · step u32` | 10 | **12** |
| `FlagState` | `0x5E` 新 | 主机→广播 | 变化时 | `sectorMask u16 · kind u8 · reserved u8 · hostStep u32` | 8 | **10** |
| `PenaltyBoard` | `0x5F` 新 | 主机→广播 | 完赛一次 | `count u8` + N×(`seat u8 · position u8 · totalMs u32 · status u8`) | 1+8×7 = 57 | **59** |
| `LapComplete` | `0x51` 改 | 主机→广播 | 每圈每车 | 现 14 B（`seat u8 · lap u8 · lapTimeMs u32 · bestLapMs u32 · step u32`）**+ `invalid u8`** | 15 | **17** |
| `WorldFull`/`WorldDelta` | `0x20/0x21` | 主机→客户端 | 原样 | **0 新字节**：蓝旗/无效圈塞进 `NetCarState.flags` 的**保留位 6/7**（`wire.h:100-101` 只用到 bit0..5） | 0 | 0 |

**为什么要新的三个包而不是塞进快照**：① 快照是不可靠的，丢一个"罚时 5 s"事件玩家永远不知道
自己被罚；② 快照每车块已经 71 B，哪怕只塞 1 B/车（8 B/包 × 30 Hz = **240 B/s** 常驻，
> 400 B/场的事件流总量）；③ 与既有 `LapComplete/PartDamaged` 的模式一致（`protocol.md:166-179`
的"状态迁移瞬间产生一次 + 可靠有序 = 恰好一次"）。

**字节估算**

```
新增流量 = Penalty  ≤5 × 12 B = 60 B / 场
         + FlagState 变化 ≤ 20 次 × 10 B = 200 B / 场
         + PenaltyBoard 1 × 59 B = 59 B / 场
         ≈ 320 B / 场（< 0.4% 的握手一次性开销）
快照          +0 B/包（复用保留位）
LapComplete   +1 B/圈/车（8 车 × 3 圈 = +24 B / 场）
合计 < 400 B / 场，相当于 1 秒快照流量的 1/10。
```

### 5.3 协议版本号怎么处理

| 项 | 做法 |
|---|---|
| 版本号 | `rc1::kProtoVer`（`wire.h:27`）`0x12 → 0x13`。 |
| 握手拒绝 | 不动逻辑：`Hello` 校验版本不符即 `Reject(ProtocolMismatch)`，客户端显示 "VERSION MISMATCH"（`LanGame.cpp:65-67` 已有）。**不留双读路径**（`track-v4.md:270-272` 同一条纪律）。 |
| 金标准字节 | `protocol.md:207`（§9.9）要求"每个报文有固定金标准字节向量"。`--rc1-selftest` 现在只有尺寸断言（`rc1_selftest.cpp:145-146,231`），**没有逐字节金标准**。新增/改动 4 个报文时补 5 个金标准向量（`Penalty` / `FlagState` / `PenaltyBoard` / 新 `LapComplete` / 一个带 bit6-7 的 `NetCarState`）。 |
| 尺寸断言 | `wire.h:352-354` 的 `static_assert` 保持不变（新包远小于 200 B / 1200 B）。 |
| 文档同步 | `protocol.md` §2 的尺寸表是 v4 口径；RC1 的 `LapComplete` 实际多一个 `step`（`wire.h:217`）。改协议时把两个文档的尺寸列**同时**改成以 `wire.h` 为准（§8 未核清单第 3 条）。 |

### 5.4 客户端只做什么

| 客户端行为 | 允许 | 说明 |
|---|---|---|
| 画四轮出界指示灯 | ✅ 本地算 | 同一个 `Track` 查询、同一份代码，客户端算出来的**布尔**必然等于主机（确定性），但**它永远不产生罚则** |
| 画 pit 速度数字 + 红/白 | ✅ 本地算 | 同上；`PIT 84/80` 的红色不需要等主机（显示延迟 1 RTT 会让玩家以为没超速） |
| 画 "LAP INVALID" / "BEST DELETED" / 罚时 | ❌ 只能用主机事件 | 这是成绩，必须与主机一致 |
| 画旗语 / 蓝旗 | ❌ 只能用 `FlagState` + 快照保留位 | 客户端算不出别人的"将被套圈"（它没有权威圈数） |
| 本地圈数（`LanGame.cpp:1171-1181`） | ✅ 仅 HUD | 已有代码的注释已经这么写；R-10 上线后本地圈数**依然只是显示** |

---

## 6. 门禁（15 条 `--drive-test`）

全部按既有模式写成 `int RunRulesXxxTest(IPhysicsWorld&, const Config&)`，注册在
`main.cpp:3936-4032` 的同一个块里，命名一律 `rules:` 前缀。每条都自带**判别力自证**
（AP-09：同一个函数里，旧缺陷量级必须报警、合法输入必须不报警）。

| # | 门禁名 | 夹具（合成输入） | 判据 | 判别力（AP-09 自证） |
|---|---|---|---|---|
| 1 | `rules: four wheels past the line is the only off-track condition` | 把车**摆放**在已知弧长处（不靠开）：① 横向偏移让四个轮心都在 `lateral[3]` 外 5 cm；② 只让三个轮在外（用 yaw 角摆）；③ 四个轮都在线内 5 cm | ① 真 ② 假 ③ 假 | 把"三个轮在外"喂进去必须**不**报（旧实现若用"车身中心在白线外"就会误报）；负值同理测右侧 |
| 2 | `rules: cutting the inside earns only the arc it skipped` | 在 T1（左弯）摆两段轨迹：内侧出界 20 m 弧长 / 外侧出界 20 m 弧长；再一段内侧出界 1.5 m 弧长 | 内侧 20 m → cut=true 且 `arc ≈ 20 ± 0.5`；外侧 → cut=false；1.5 m → cut=false（< `cut_gain_min_m`） | 把 `cut_gain_min_m` 调到 0.5 时第三段必须变 true（证明门槛真的在读数据，不是硬编码） |
| 3 | `rules: a jump start needs input before green` | ScriptedInput：① 绿灯前 0.3 s 踩油门 ② 绿灯前 0.8 s 踩（超窗）③ 绿灯后 0.1 s 踩 ④ 绿灯前 0.3 s 踩但只到 0.4 | ① 判 ② 不判 ③ 不判 ④ 不判 | 把 `jump_window_s` 设 1.0 时 ② 必须变判（证明窗口参数在读） |
| 4 | `rules: pit speeding is judged between the entry and exit lines` | 在 pit 走廊上把车摆在区间**内** 50 m 处、区间**外**（入口前）20 m 处，各设 90 km/h | 区间内 → 判；区间前 → 不判；80.0 → 不判；80.1 → 判 | 把 `pit_speed_kmh` 设 100 时 90 km/h 必须不判（证明读的是数据） |
| 5 | `rules: an unsafe release needs a car inside the conflict window` | 两车：B 在出口线，A 在主赛道 `gap_m = +30 m` / `+80 m`（窗外），各给 40 km/h 相对速度 | +30 → 判 B；+80 → 不判；窗内但相对速度 5 km/h → 不判 | 相对速度反向（A 在减速）必须不判（证明方向而非距离在起作用） |
| 6 | `rules: rear-ending a car ahead is a fault, being rear-ended is not` | `MakeWorld()` 两个 `Vehicle`：① A 从后以 60 km/h 撞静止 B ② B 从后撞 A ③ 并排 30° 掠碰 ④ 正面 5 km/h 推挤 | ① 判 A ② 判 B ③ 不判 ④ 不判（< `contact_min_kmh`） | 把 `contact_min_kmh` 设 5 时 ④ 必须变判 |
| 7 | `rules: a yellow sector limit is the AI's own pace, not a constant` | 同一黄 sector 里用定速巡航跑两遍：① 目标速 `0.70 × V_ref(d)` ② 目标速 `1.00 × V_ref(d)`；③ 自动驾驶（AI 已按 R-07 读黄旗）跑一圈 | ① 不触发 ② 触发，且触发点速度 ≈ `0.75 × V_ref(d)` ±5% ③ 不触发 | 把 `yellow_speed_factor` 设 1.2 时 ② 必须不触发（证明限速真的来自数据，而不是一个写死的 `0.75`） |
| 8 | `rules: a blue flag must clear inside the pass window` | ① 被套圈车在 150 m 内被让过 ② 被套圈车 **加速**（不让）跑 200 m | ① 不判 ② 判 `Time5s` | 把 `blue_pass_window_m` 设 400 时 ② 必须不判 |
| 9 | `rules: DRS needs both the zone and a sub-second gap to the car ahead` | ① 前车差 0.8 s ② 差 1.5 s ③ `drs_gap_s = 0` 时差 5 s | ① `drsAvailable = true` ② false ③ true | 三档互斥即为判别力；另外断言 AI 单圈时间变化 ≤ 0.4 s（回归护栏） |
| 10 | `rules: an invalid lap cannot become the best lap` | 跑两圈：第一圈干净 1:40，第二圈更快 1:35 但途中标记 `lapDirty` | `bestLapTime == 1:40`；`lastLapTime == 1:35` | 清掉 `lapDirty` 时 `bestLapTime` 必须变 1:35（证明 gate 读的是 dirty 位） |
| 11 | `rules: deleting the best lap falls back to the next valid one` | ring 里塞 `{1:38 valid, 1:35 valid, 1:36 invalid}`，对 1:35 追判删除 | `bestLapTime == 1:38` | 把 1:38 也标无效 → `bestLapTime == 0`（证明回落链完整，不是只回退一格） |
| 12 | `rules: time penalties are applied once, at the finish` | 累计 `penaltyMs = 5000`，完赛一次，再 `ResetGridForStart` + 完赛第二次 | 第一次 `raceTime = clock + 5`；第二次也只有新的 5 s（不是 10） | 同时断言 `RulesReset()` 后 `penaltyMs == 0`：漏清零时第二次会变 `clock + 10`，门禁当场红 |
| 13 | `rules: a drive-through is served between the pit lines` | ① 从 pit 区间入口开到出口，全程 > 5 m/s ② 中途停车 3 s ③ 3 圈内不进 pit | ① `Served` ② 回到 `DrivePending` ③ `Expired` + `+20 s` | 把 `drive_through_laps` 设 1 时 ③ 必须在第 1 圈末就过期 |
| 14 | `rules: disqualification has one deterministic trigger` | ① pit 区间内 170 km/h（2× 80 = 160） ② 累计 3 次未服务 drive-through ③ 只有 1 次未服务 | ① DSQ ② DSQ ③ 不 DSQ | 把 `pit_speed_dsq_factor` 设 3.0 时 ① 必须不 DSQ |
| 15 | `rules: the lateral query agrees with BandsAt at every sample` | 三张图（`test_circuit` / `shanghai_p0` / `shanghai_intl`）× 全部走廊 × 每 5 m 取样：在 `lateral = BandsAt(...).lateral[k]` 处造一个点，再问 `LateralAt` | 误差 < 1e-3 m（**这是同一个式子的两次求值，不是容差**） | 在点里加 0.5 m 横向偏移，`LateralAt` 必须跟着变 0.5（证明它真的在算，而不是返回剖面值） |

**第 15 条的存在理由**：R-01 的整个判据都压在 `LateralAt` 与 `BandsAt` 是**同一套几何**上。
如果它们各自跑一套横向定义，出界判定就会和画面上的白线错位（AP-01 的同型错误）。
这条门禁把"两处必须一致"变成可断言的事实，而不是一条要靠人记的约定。

**`--drive-test` 之外**：§3.5 的 5 条 `mapconv --verify` 校验，以及 `--ui-selftest` 里加一条
"HUD 的 OFF TRACK / PIT / 旗语三处指示在无头截图里至少各出现一次"（沿用既有截图自动化的模式）。

---

## 7. 分期

### P0（v3 必须，缺一不算完）

| 组 | 内容 |
|---|---|
| 引擎查询 | `Track::LateralAt`（§1.2 第 1 条）+ `Vehicle::WheelHub`（第 2 条）+ 门禁 15 |
| 数据 | `limits.csv` + `MapData.limits` + `format_version 6` + 5 条 verify + 两张图补 `sector` 区、重写 `pit_speed` 区、加 pit 出入口标线 |
| 规则 | R-01…R-14（14 条） |
| 状态 | `RacerRuleState`（出界段、`lapDirty`、`lapRing[8]`、`penaltyMs`、`driveThroughLaps`、`resetSerial`）；`flags_`（sector mask + 每车 blue）；§4.3 转换表 |
| HUD | 灯序（含修 GO! 早 0.5 s）+ OFF TRACK 四轮指示 + PIT 限速 + LAP INVALID (INV) + 罚时显示 + 黄/蓝旗 + DRIVE-THROUGH 横幅 + DSQ |
| 联机 | `kProtoVer 0x13`；`Penalty(0x5D)` / `FlagState(0x5E)` / `PenaltyBoard(0x5F)`；`LapComplete.invalid`；`NetCarState.flags` bit6/7；5 个金标准字节向量 |
| 门禁 | 15 条 `rules:` + §3.5 的 5 条 verify + 1 条 UI |

### P1（v3 不做，理由给足）

| 项 | 为什么不是 P0 |
|---|---|
| "交还位置"（give the place back，出界获利的 FIA 式补救） | 需要判"该还给谁"，而 order 在同一时刻可能有多个候选（连续被超两辆）。判据不唯一 → 不可判定，先只做 `LapInvalid`。 |
| 蓝旗的"防守变线"判据 | 需要横向速度剖面与"变线意图"，是开放式判断；P0 只用"必须被超越"这个纯位置判据。 |
| 停止-出发（stop-go）罚 | v3 没有停车位几何（P 房只有建筑外观），无法判定"停在指定车位 N 秒"。 |
| 事故回放/赛会复核界面 | 需要遥测录制（新子系统），与判罚无关。 |
| 判罚分（license points）与赛季累计 | 需要赛季存档，v3 没有赛季系统。 |
| 排位赛/冲刺赛的不同罚则档 | v3 只有一种比赛形式（`Game.cpp` 的 `totalLaps_`，`Game.h:452`）。 |
| `RacePhase::Results`（独立成绩页） | P0 在 `Finished` 里叠一层就够；加 phase 要走"追加在末尾"的流程，收益不足。 |
| VSC 的实际实现 | 见 R-15 的四条理由；接口位已留（`FlagState.kind`）。 |

### 明确不做（不是"以后再说"，是不做）

| 项 | 理由 |
|---|---|
| **安全车** | R-15 第 1/2/4 条：与成绩权威冲突、O(N²) 误判风险、没有干事系统。 |
| **VSC** | 同上第 2/3 条；且它会让"单圈门禁"（v3-plan §2 的 1:30.0–1:34.0）在 VSC 圈上失去意义。 |
| **湿地/雨旗** | 需要轮胎-路面湿滑耦合（`track-v4.md` §8 已把"真实颠簸与脏线"列为不做，同一根源）。 |
| **红旗** | 红旗要重排发车格并可能改变比赛距离，属"赛事流程"而非判罚；v3 没有该流程。 |
| **"危险驾驶"主观判罚** | 不可判定；DSQ 只保留两个纯数值触发（R-14）。 |
| **作弊复核（服务端重算对手物理）** | 与 RC1 的"车手拥有自己的车"权威模型正面冲突，属协议级重做，不在 v3。 |

---

## 8. 未核清单（写清"核对了什么、没核对什么"——v3-plan §5 F-06 的同一条纪律）

1. **FIA 条款号**：全文仅两处 FIA 数据，均为 repo 既有转述（fast lane 3.5 m；pit 张开斜率
   1 m/20 m），**条款号未独立核对**。
2. **"80 km/h"**：不是 FIA 引用，是用户裁定（v3-plan §5 D-02）。真实各赛道限速在 60/80 km/h
   之间取值，v3 用赛道属性（`limits.csv`）表达，不用常数。
3. **`protocol.md` 的尺寸列与 RC1 实现有漂移**：§2 表写 `LapComplete` 12 B，RC1
   `LapCompletePacket`（`wire.h:212-218`）含 `step u32`，实为 14 B body / 16 B 含头。
   本文按 `wire.h` 估算（§5.2），改协议时两处一起改。
4. **`rules` 块尺寸两处不一致**：`protocol.md:6` 写 211 B、§4.1 标题写 210 B。本文按"210–211"
   记录，未核哪个是准的。
5. **`core.cppm` 的注释还写着 `format_version 4`**（`:412`、`:457`），实际
   `kMapFormatVersion = 5`（`map_io.cpp:24`）。是注释过期，不是行为错误。
6. **`HostScorer` 只接在自检里**（`scoring.h:133-273` 被 `rc1_selftest.cpp:678,723` 驱动，
   `LanGame.cpp` 无调用）。本文假设它将来是主机圈速权威，但 P0 的圈速/罚时判定落在
   `Game::UpdateRace`（`Game.cpp:1171-1283`）里。两者若并存会**重复计圈** → 接线时必须二选一，
   这条留给成绩系统的设计稿，本文只标记风险。

