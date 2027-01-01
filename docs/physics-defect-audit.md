# 物理缺陷审计与修复处方（2027-01）

状态：**审计台账 + 修复处方 + 防再犯禁则**。
范围：车辆动力学（`rush-engine/src/physics/**` + `physics.cppm`）、刚体求解器（`rush-engine/third_party/rush-physics-core/**`）、赛道横向手性（`track_model.cpp` / `profile.cpp` / `geometry.cpp`）。
**本文不含任何代码改动**——用户裁定"只找不修"。每一条给的是"改成什么"和"用什么断言证明改对了"。

关联：[never-again.md](never-again.md)（AP-01…AP-12 仍是上位禁则，本文新增 AP-13…AP-16）· [review-protocol.md](review-protocol.md)（四维审核）· [tyre-model-v2.md](tyre-model-v2.md) · [agent-bus.md](agent-bus.md) #19/#25/#26

---

## 0. 摘要

**审计起因**：用户报了两条同类缺陷——(a) LSD 在左右轮**等速**时固定给一侧加扭矩；(b) 左右前轮**束角用了同一个符号**。要求全仓排查同类问题。

**审计结论**：这两条不是孤例，是同一个结构缺陷的两个症状：**"必须按侧区分符号的量"在代码里没有可执行的侧向自由度**。顺着这条线一共挖出 **28 条**，其中 5 条 P0、9 条 P1、14 条 P2。**没有一条被现有门禁抓到过**——原因见 §3，是机制性的，不是运气。

用户报的两条，实测后果与量级：

| 用户描述 | 根因 | 量级 |
|---|---|---|
| LSD 等速给一侧加扭矩 | 预载在 `delta==0` 时直接成为扭矩偏置 | 直线加速恒向一侧偏，稳态轮速差 ≈0.08 rad/s |
| 左右前轮束角同符号 | 同一 yaw 角同时施加到两侧 = 整根轴被偏转，真束角恒为 0 | 前轴常驻 0.086° 转向；300 km/h 时 ≈0.29 g 侧向 |

**最危险的三条不是用户报的那两条**：

1. **ERS 回收不产生任何阻力矩**（D-01）——电池白拿 250 kW，再以 deploy 推出去，是净能量源。
2. **倒挡的反作用符号只在运动学里翻了、负载侧没翻**（D-02）——倒挡踩不住，曲轴自冲到断油。
3. **轮胎曲线在物理可达滑移区没有峰值**（D-04）——锁死不掉力、深滑移不丢抓地，ABS/TC 的物理基础不存在；而这正是 `docs/tyre-model-v2.md` 声称已解决的那件事。

**读法**：§2 是台账（可当 fix list 用，按 P0→P2）；§3 解释为什么全绿；§4–§6 是"怎么让它不再发生"，§7 是覆盖边界。

---

## 1. 分类学（八维）

每一条缺陷都能落进下面八维之一。**这个分类不是为了归档，是为了让"该配哪种断言"变成可推导的**：D1/D4 配量纲与边界断言，D2/D3 配指向断言，D5 配账本断言，D6/D7 配"消费者存在性"检查，D8 配判别力自证。

| 维度 | 含义 | 典型症状 | 该配的断言 |
|---|---|---|---|
| **D1 量纲/单位** | Nm 与 N、rad 与 deg、rpm 与 rad/s、每轮/每轴/整车口径、效率因子 | 某个参数调了没反应、或反应大 40 倍 | 从定义式反推的等式断言（不取实测） |
| **D2 作用点/力矩臂** | 力施错点、该给力偶只改了载荷、反作用缺失 | 车凭空侧倾、ARB 只改抓地不改刚度 | 力矩 = r×F 的独立复算 |
| **D3 符号/手性** | 横向对称量、曲率方向、yaw 正方向、camber lean、自回正方向 | 直线跑偏、一侧先饱和、稳定性项发散 | 指向断言（力必须朝哪个方向） |
| **D4 中立态/边界态** | 等速、零侧倾、零滑移、Fz≈0、钳位饱和、静止 | 对称输入产生不对称输出 | 中立态断言（输出必须恰好为 0/对称） |
| **D5 积分/稳定性** | 显式积分刚度上限、slew limit、阻尼符号、状态更新次序、能量注入 | 抖动、蠕行、高帧率与低帧率不同 | 守恒账本 + 子步无关性 |
| **D6 死参数/死输出** | 参数写了没人读、读了但结果丢弃、输出算了不消费 | 旋钮无效、调参无反应 | 参数扰动后读数必须动 |
| **D7 双份表示** | 同一物理量两份实现/两处常量 | 改一处另一处不动（AP-01/AP-12 的物理版） | 两处逐位相等 |
| **D8 可观测性** | 聚合量门禁、静默失效、-999 当有效值、NaN 未拦截 | 全绿但车不对 | 判别力自证（喂旧缺陷必须红） |

**三类"锚"**（本文件所有处方都落在其中一类，必须明确是哪一类）：

- **镜像锚**：把输入左右取反，输出必须逐项镜像。抓"左右不对称"。**抓不到符号两边一起错的**（见 D-06）。
- **指向锚**：某个力/力矩的方向能从物理反推，断言那个方向。抓"符号整体反了"，也抓不对称。
- **账本锚**：能量、动量、角动量必须闭合。抓"凭空造力/造能量"。

---

## 2. 台账

证据列：`读码` = 逐行推导；`算术` = 有可复算的数值；`多路` = 两个独立审计路径各自得出同结论。

### P0 — 能量/动量不闭环，或让整台车的物理失效

#### D-01 ERS 回收不产生任何阻力矩（净能量源）

- **位置**：`rush-engine/src/physics/ers_impl.cpp:50-53`（回收分支）+ `rush-engine/src/physics/vehicle_impl.cpp:391`
- **代码**：`regen = regenPower * min(1, brake*1.4); st_.charge += regen*dt/capacity;` —— 而 `st_.power` 在 `:39` 被置 0 后、回收分支不再写它。曲柄侧是 `ersCrank = ersPower > 0 ? ersPower/max(6,ω) : 0`，所以回收时曲柄扭矩贡献恒为 0，轮端也没有任何阻力。
- **错在哪**：能量账左边多了 250 kW，右边什么都没有。存进电池的能量随后以 deploy 扭矩推车 → 净能量源。三张地图上都看不出来。
- **后果**：每个制动段白充电（+6.25 %/s，约 16 s 充满），然后免费换成推力。"能量管理"这个玩法不存在。
- **处方**：
  1. `ErsUnit::Output` 增加 `regenTorque`（曲柄端，符号抵抗曲柄转动），在 `vehicle_impl.cpp` 叠进 `drivelineLoad_` 与 `ein.loadTorque`。
  2. `State.power` 在回收时应为**负**（发电=轴端取功），不要在回收分支留 0。
  3. 回收功率受 `regenerate = min(regenPower, ω_crank * 可承受制动力矩)` 约束，避免低速时把轮子拖停。
- **判别断言（账本锚）**：一段"加速→制动回收→deploy"循环后
  `ΣΔES + Σ∫P_deploy·dt + ΣΔKE_car + ΣΔKE_crank ∈ [-1%, +1%]`。今天是充电能量量级。

#### D-02 倒挡的反作用符号只在运动学里翻

- **位置**：`rush-engine/src/physics/vehicle_impl.cpp:1404` vs `:1535`
- **代码**：`caseOmega = (reverse ? -1.f : 1.f) * crankOmega / totalRatioNow;`（运动学翻了）
  `drivelineLoad_ = (rearFx + rearBrake) * wheelRadius / totalRatioNow;`（负载侧**没有** reverse 因子）
- **错在哪**：倒车时后轮 `Fx < 0`，于是 `loadTorque < 0`，`Engine::Step` 里的 `net = gas - friction - loadTorque` 变成 `gas - friction + |load|` —— 反作用力矩反过来**驱动**曲轴。
- **后果**：倒挡完全无法由油门调节：曲轴自加速到断油转速，后轮持续满打滑；换挡逻辑（`rpm > shiftUpRpm`）与倒挡锁存互相打架，扭矩切断反复出现。
- **处方**：负载路径乘同一个 `reverseSign`；更稳的做法是让 `rearFx` 用轮自己的 `wheelForward` 取投影（`Dot(tire.force, c.wheelForward)`），让符号由几何而不是由一个手写的布尔决定。
- **判别断言**：全倒车油门，`rpm > 4000` 时 `d(rpm)/dt < 0`（今天为正，一直到 12500）。

#### D-03 LSD：预载在等速时成为扭矩偏置，斜坡项是正反馈（**用户报的第 1 条**）

- **位置**：`rush-engine/src/physics/vehicle_impl.cpp:490-518`，配合 `:1480`、`:1529-1531`
- **代码**：
  ```cpp
  const float omegaDiff = 2.f * st_.delta;                        // wL - wR
  const float biasTarget = Clampf(preload + ramp * omegaDiff, -biasMax, biasMax);
  st_.delta += ((st_.bias - in.fxTorqueDiff) / (2.f * iw) - params_.deltaDamping * st_.delta) * dt;
  out.driveL = (T_axle * 0.5f + halfBias) / r;
  out.driveR = (T_axle * 0.5f - halfBias) / r;
  ```
- **错在哪**（三处，互相独立）：
  1. **等速偏置**：`delta == 0` 时 `biasTarget = preloadAccel = +40 Nm`，于是 `driveL = T/2 + 20/r`、`driveR = T/2 - 20/r`。真实离合器式 LSD 的预载只定义"打破锁止所需的力矩"，等速时两侧必须等扭矩。
  2. **斜坡项符号反**：`ramp * (+2·delta)` 被积进 `accelSplit`，而 `:512` 里 `+bias` 让 `delta` **继续变大** —— 正反馈。真 LSD 的斜坡力矩应抵抗转速差。
  3. **偏置加到了更快的一侧**：`delta > 0` 定义为左后更快（`:1480`），而正 `bias` 加到 `driveL`（`:517`）—— 应为"从快轮取扭矩给慢轮"。
- **后果**：直线加速恒向一侧偏。稳态轮速差 ≈0.08 rad/s → 轮速差 ≈0.055 m/s → 约 100 N 牵引差 + 偏航力矩。
- **处方**：
  ```cpp
  const float s = Signf(st_.delta);                       // 0 时整项为 0
  st_.bias = -s * Clampf(preload + ramp * 2.f * std::fabs(st_.delta), 0.f, biasMax);
  ```
  即"预载是阈值不是源、斜坡抵抗转速差、符号由 delta 自己决定"。**并且**：`driveL/driveR` 无人消费（见 D-12），所以这条修完若不同时修 D-12，`delta` 仍只是打滑命令生成器。
- **判别断言**：
  - 中立态：直线上全油门 1 s，`|delta| < 1e-4` 且 `|ΔyawRate| < 0.01`。
  - 方向性：`delta = +0.2`、`fxTorqueDiff = 0` 单步后 `Δdelta < 0`。

#### D-04 轮胎曲线在物理可达滑移区没有峰

- **位置**：`rush-engine/modules/physics.cppm:540`（`TireShape`）、`:570`（`E = 0.97`）、`:625`（`PeakSlipRatio`）
- **代码**：`sin(C*atan(Bs - E*(Bs - atan(Bs))))`，前胎 `By=18, C=1.35, E=0.97`。
- **算术**（可复算，我独立跑过）：该曲线在 `s∈[0,3]` 上的 argmax 在 **s ≈ 1.45**，峰值 0.9997；`κ=0.13` 处只有 **0.926**，锁死 `κ=1` 仍有 **0.997**，`κ=3` 还有 0.93。也就是说**力几乎不随滑移衰减**。
- **错在哪**：`PeakSlipRatio() = tan(π/(2C))/By = 0.127` 这条闭式解**只在 `E = 0` 时成立**。`E=0.97` 把它推到 1.45（差 11 倍），于是：
  - ABS 的泄压起点（`absPeakSlip{Full,Sport} × PeakSlipRatio`，`vehicle_impl.cpp:774-789`）落在真实峰值的 **9 %** 处 —— 结构上**永远够不到峰值**；
  - 深滑移不掉力 ⇒ 锁死"免费"，TC 的物理依据同样不存在；
  - `docs/tyre-model-v2.md:66-67` 声称"峰值 κ≈0.12 / 深滑移真的会掉力"，与代码不符。
- **处方**（二选一，**不能保留"E=0.97 + 闭式峰值"这组**）：
  1. 保留闭式解的可解释性：把 `E` 按闭环重标到使 argmax 落在 0.12–0.15（`E ≈ 0` 附近），并重记基线；
  2. 保留形状自由度：把 `PeakSlipRatio()` 改成**数值 argmax**（对 `s∈[0,3]` 扫 2e3 点取峰），让门限自动跟曲线走。
- **判别断言**：`|argmax_{s∈[0,3]} shape(s) - PeakSlipRatio()| < 1e-3` **且** `shape(1.0) < 0.85`。改 `E→0` 后两条应同时变绿（自证判别力）。

#### D-05 束角两侧同号 = 静态转向偏置（**用户报的第 2 条**）

- **位置**：`rush-engine/src/physics/vehicle_impl.cpp:533-540`
- **代码**：
  ```cpp
  const float toe = IsFront(i) ? params_.toeF : params_.toeR;
  const Quat toeQ = Quat::FromAxisAngle(up, toe);
  wheelForward = Rotate(toeQ, frame.forward);
  wheelRight  = Rotate(toeQ, frame.right);
  ```
- **错在哪**：同一个 `+0.0015 rad` 施加到左右两轮，两轮的 `wheelForward` 指向**同一绝对方向**。于是：(a) 真正的束角恒为 0；(b) 整根前轴被偏转 0.086°，等价于常驻转向输入。后轴 `toeR = -0.0005 rad` 同病（常驻 −0.029°）。
- **量级**：`δ=0.0015 rad`、`L=3.6 m` ⇒ `R = L/δ = 2400 m`；300 km/h（83 m/s）时 `a_y = v²/R ≈ 2.9 m/s² ≈ 0.29 g`。这不是"手感细节"，是直道自己跑出去。
- **处方**：束角是**反对称量**，符号必须由侧决定：
  ```cpp
  const float toe = (IsFront(i) ? params_.toeF : params_.toeR) * kSideSign[i];
  ```
  并且旋转轴应过各自的轮心（绕 `up` 旋转车轮方向向量等价于绕整车 up 轴，只要只改方向向量就没问题；但要确认 `wheelRight` 也一起转，这一处目前是对的）。同时补 `kSideSign`（见 D-13）。
- **判别断言**：零转向、零侧倾时
  - `Dot(wheelForward[FL], geoRight)` 与 `Dot(wheelForward[FR], geoRight)` **异号**；
  - `mean(Dot(wheelForward[i], geoRight))` 的绝对值 `< 1e-6`（整轴不许有偏转）；
  - 同一断言对后轴成立。

### P1 — 符号 / 作用点错：能测出来、不至于让车不能开

#### D-06 静态外倾整体反号（四轮全跑正外倾）

- **位置**：`rush-engine/src/physics/vehicle_impl.cpp:651-654`，根因在 `:1122-1125`
- **代码**：`camber[0] = +camberStaticF + shift; camber[1] = -camberStaticF + shift;`（`camberStaticF = 0.030`）
- **错在哪**：`camberLean` 的语义是"轮顶朝**几何右**偏"（`physics.cppm:649`），而硬点把 `kFrontLeft` 放在 `x < 0`，同时 `+X = 几何左`（`:293`、`:804`、`:1132`）—— 所以索引 0 是**几何右轮**。于是：
  - 索引 0（几何右轮）拿到 `+0.030` = 轮顶朝右 = **外倾**；
  - 索引 1（几何左轮）拿到 `-0.030` = 轮顶朝左 = **外倾**。

  两轮都变成 **+1.72° 正外倾**（后轴 `0.040` → **+2.29°**），与 `physics.cppm:887` 注释 "static negative" 正好相反。
- **为什么一直没人发现**：这个错**左右对称**。镜像/互换测试对它**完全无感**——这是"镜像锚"的边界，也是本文最值得记住的一条（见 §4 AP-15）。
- **后果**：每条轮胎常年多背 `3.0 × Fz × 0.03 ≈ 360 N` 的**外向**侧向力，吃掉前轴约 6 % 的横向余量；`camberGain`（`:649`）因同一手性错把侧倾-外倾增益方向也弄反了（外倾随侧倾被放大而不是抵消）。
- **处方**：手性统一之后（D-13），camber 由侧号生成：
  ```cpp
  camber[i] = -camberStatic(axle) * kSideSign[i] + (camberGain - 1.f) * roll * kSideSign[i];
  ```
  注意 `shift` 项也要乘侧号：侧倾时两轮朝**同一个绝对方向**倾斜，但 `camberLean` 是相对几何右定义的，所以左轮的数值必须取反。
- **判别断言（指向锚）**：
  - 零侧倾静态：`camber[i] * kSideSign[i] < 0`（四轮都是负外倾）；
  - 纯外倾工况：`Dot(fy·geoRight, camberLean) < 0`（向哪边倾就往哪边推——这一条**今天是对的**，不要动）。

#### D-07 ARB 载荷转移方向反、且从未施加力偶

- **位置**：`rush-engine/src/physics/vehicle_impl.cpp:637-643`
- **代码**：
  ```cpp
  const float arbF = params_.kArbF * (barCompression(kFrontLeft) - barCompression(kFrontRight));
  st_.corner[kFrontLeft].load  -= arbF;
  st_.corner[kFrontRight].load += arbF;
  ```
- **错在哪**（两处）：
  1. **方向反**：压缩更多的一侧（外侧）拿到 `-arbF`，即**减载**。真 ARB 的作用是提高该轴侧倾刚度 ⇒ 载荷转移更多 ⇒ **外侧加、内侧减**。
  2. **从不施加力偶**：撑杆力已在 `:598` 的 `ApplyForce(chassis, up * normalForce, contactPoint)` 施加完毕，这里只改 `corner.load`（喂轮胎的 Fz）。所以车身**从未收到防倾杆的力偶**，侧倾刚度一点没变，`kArbF/kArbR` 只改抓地分配。
- **佐证**：`docs/agent-bus.md` #19.3 与 #25/#26 的实测（ARB 修正后 `rollFreqDampedHz` 7.07 → 4.24、K 0.0666 → 0.1398）—— 那正是"力偶终于生效"的量级。
- **处方**：符号翻正 **+** 在两侧接触点施加等大反向的 `±up * |arbF|`（总力为零、只有力偶）：
  ```cpp
  const float arbF = kArb * (c[FR] - c[FL]);   // 外侧加
  load[FL] += arbF; load[FR] -= arbF;
  ApplyForce(chassis, up *  arbF, contact[FL]);   // 力偶
  ApplyForce(chassis, up * -arbF, contact[FR]);
  ```
  按 #26 的结论，力偶施点还要做专项（摇臂 vs 接地面），并且 `kArbF/kArbR` 必须**按目标侧倾刚度份额重标**，不能沿用旧值。
- **判别断言**：
  - 单侧压缩：该侧 `load` 增大、另一侧减小、`Σload` 严格不变；
  - 刚度：`kArbF × 10` 后 1 g 侧向工况的侧倾角**必须变**（今天是恒等——这正是"ARB 无效"的机器可验证据）；
  - 方向：`kArb` 从 0 加倍，外/内侧荷差必须变大。

#### D-08 手刹并入服务制动的 60:40 分配

- **位置**：`rush-engine/src/physics/vehicle_impl.cpp:462-474`
- **代码**：`if (intent.handbrake) brakeForce += params_.brakeForceMax * 0.65f;` 然后统一 `brakeFront = brakeForce*0.6*0.5`、`brakeRear = brakeForce*0.4*0.5`。
- **错在哪**：手刹力被当成服务制动的一部分，于是 **60 % 进了前轮**。而它还被 ABS 的 κ 泄压削掉（`:1447-1450`）。
- **后果**：拉手刹时前轮先抱死、车头重点头，甩尾动作做不出来；ESC 的 `rearBrakeScale` 还会顺带削手刹。
- **处方**：手刹走独立通道 `handbrakePerWheel[]`，只给后轴，且**不参与** ABS 的 κ 泄压（它是"我要锁死"的意图，不是"我要减速"）。
- **判别断言**：`intent = {brake:0, handbrake:1}` 时 `brakePerWheel[FL] == [FR] == 0` 且 `[RL] == [RR] > 0`。

#### D-09 气动航向稳定性项是发散符号，而门禁把它钉成"回正"

- **位置**：`rush-engine/src/physics/vehicle_impl.cpp:719-721`；门禁在 `src/tests/physics_tests.cpp:444-446`
- **代码**：
  ```cpp
  const float beta = std::atan2(Dot(frame.velocity, frame.right), max(|vLong|, 3));  // +X = 几何左
  const Vec3 sideForce = frame.right * (-qSide * params_.aeroClBeta * beta);
  const float yawMag = -qSide * Lref * (params_.aeroCnBeta * beta + params_.aeroCnR * yawRate);
  ```
  `aeroClBeta = 2.6`、`aeroCnBeta = 0.9`（`:917-918`）。
- **错在哪**：`beta > 0` = 速度指向车的左侧 = **车头在路径右侧**。要恢复，yaw 力矩必须是 **+Y（左转）**。代码给的是 `-Y`，两个导数的符号都是"顺着侧滑推"⇒ **发散**。代码块标题却写着 "Directional stability"、注释写着 "the stability terms vanish at standstill"。
- **更糟的一层**：`physics_tests.cpp:445` 断言 `yawMoment.y < 0` 并命名为 `"left slip -> restoring (negative) yaw moment"` —— **门禁把发散的符号写成了期望值**。这是 AP-05/AP-11 的加强版：不只是阈值来自实现，连**正负号**也来自实现。
- **量级**：70 m/s、`beta=0.05` 时约 −548 Nm，对轮胎偏航刚度的贡献是 3–10 % 的发散项。不是立刻失控，但它把本该存在的安全裕量吃掉了。
- **处方**：两项同时翻号，或把 `beta` 改成"车头相对路径"的定义并全仓统一（见 D-10）；门禁的期望值改为从"restoring 这个词"反推（恢复力矩必须与 beta 同号）。**先改正门禁的期望值，再改实现**（AP-11 的顺序）。
- **判别断言**：`beta = +0.05` 恒定时 `Dot(yawMoment, up) > 0`；`aeroCnBeta` 归零后 yaw rate 的衰减必须更慢（A/B 自证）。

#### D-10 同一份 beta 在两处反号

- **位置**：`rush-engine/src/physics/vehicle_impl.cpp:715`（aero，用 `frame.right`）vs `:806`、`:862`（ESC / 反打，用 `-frame.right`）
- **错在哪**：同一个物理量两套符号定义。`aeroCnBeta`/`aeroClBeta` 只能对其中一套标定，另一套实际反号。
- **处方**：抽成单一 `float BodySlipBeta(const CarFrame&)`（AP-01 的语义版），所有消费者共用；删掉 `geoRight = -frame.right` 这类局部副本。
- **判别断言**：同一状态喂 aero 与 ESC 两个消费者，`sign(beta)` 必须相同。

#### D-11 ESC 的转向修正往侧滑里打

- **位置**：`rush-engine/src/physics/vehicle_impl.cpp:819` vs `:877`
- **代码**：
  ```cpp
  // DriverAssistance (ESC)：
  out.steer = Clampf(steerAngle + Clampf(beta*0.55f + excess*0.4f, -0.2f, 0.2f) * strength, ...);
  // DriverControls (反打)：
  steerTarget -= Clampf(demand, -1.f, 1.f) * maxCorr;      // demand = beta/… + excess/…
  ```
- **错在哪**：两处对同一 `beta/excess` 的作用**方向相反**。以右弯过度转向为例：`yawRate < yawRef ⇒ excess < 0`，车尾甩出使速度指向左侧 ⇒ 在 `geoRight` 口径下 `beta < 0`。正确动作是**左打**（`steerTarget` 增大）。`DriverControls` 做到了；`DriverAssistance` 却给 `steerAngle` 加负值，**往侧滑里打**。
- **后果**：ESC 开启（Full/Sport）时甩尾被顺着推，比不开辅助更容易转圈，同时与 `:824` 的偏航阻尼互相打架。
- **处方**：两处共用同一个"反打方向"函数，符号只允许有一个定义。
- **判别断言**：`beta = -0.1, excess = -0.5`（右弯过度转向）时，两处修正量符号必须相同（都应为正 = 左打）。

#### D-12 逐轮驱动扭矩接口恒传 0，LSD 输出无人消费

- **位置**：`rush-engine/src/physics/vehicle_impl.cpp:1484`（`Compute(..., 0.f, ...)`）、`:1531`（`(void)diff_.Step(din)`）、`rush-engine/modules/physics.cppm:1297`（`Output.driveL/driveR`）
- **错在哪**：`TireModel::Compute` 的 `driveForce` 形参在唯一调用点恒传 `0`，slaved 分支也根本不读它（`:194-197` 里 `omegaFree = omegaEntry`）；`Differential::Output.driveL/driveR` 全仓无消费者。
- **后果**：任何"逐轮扭矩"语义（LSD 真输出、单轮 TC 削减、扭矩矢量）都**无法落到轮胎**；LSD 只剩一条经 spin 命令的假路径，它的 `preload/ramp/lockFactor/biasRateLimit` 四个旋钮实际只有 `deltaMax` 有效。
- **处方**：二选一，不许保留"算了没人用"——
  1. **接通**：`driveL/driveR` → 轮胎 `driveForce`，slaved 分支读它；
  2. **删掉**：删 `Differential::Output` 与四个扭矩类参数，文件名级注明"本模型是运动学差速器"。
- **判别断言**：左后传 +2000 N、右后 0，两侧 κ 必须不同；或（若选 2）断言 `Differential` 结构里不存在扭矩类字段。

#### D-13 手性没有可执行真源（两类互斥注释同时存在）

- **位置**：主张 "+X = 几何左" 的：`physics.cppm:646`、`:1132`，`vehicle_impl.cpp:293`、`:804`、`:860`
  主张 "+X = right" 的：`vehicle_impl.cpp:945`、`:1586`
- **错在哪**：`+Z` 前、`+Y` 上、右手系的约束下 **`+X` 必为几何左**（`X = up × forward`）。所以：
  - `frame.right`（= `TransformDirection(chassis,{1,0,0})`）**名不符实**，它指的是几何左；代码里到处写 `-frame.right` 来拿真的右（`:806`、`:862`）；
  - `hardpoints_[kFrontLeft] = {-halfTrack, ...}` 在 `-X` = 几何**右** ⇒ **索引里的 "Left" 是右轮**；
  - `:945` 的注释 "+X=right" 是错的，而 `kWheelDraws` 与 camber 表是**跟着它**写的 ⇒ D-06。
- **后果**：每一个"按名字决定符号"的消费者都可能反；而"结构对称"的消费者（ARB 的配对、探针 ±halfWidth、车轮绘制）免疫 —— 这就是它至今既没被截图抓到、也过不了互换门禁的原因。
- **处方**：
  1. `frame.right` 改名 `frame.left`，或保留名字但增加 `frame.geoRight = -right` 并**删掉**所有局部 `geoRight` 副本；
  2. 定义唯一侧号表：`constexpr float kSideSign[4] = {+1.f, -1.f, +1.f, -1.f};  // 按几何左 = +1`
  3. 轮位枚举改实名（`kFrontGeoLeft` …）或至少在枚举旁写死 `static_assert` 与硬点 x 符号一致；
  4. `vehicle_impl.cpp:945` 那条注释必须删（它是错的）。
- **判别断言（启动时一次，失败即中止）**：
  `Dot(TransformDirection(chassis,{1,0,0}), Cross(up, forward)) > 0.99`
  **且** `hardpoints_[kFrontLeft].x * kSideSign[kFrontLeft] > 0`

#### D-14 赛道横向标签整体反手（`_l` 字段位于车手右侧）

- **位置**：`rush-engine/modules/core.cppm:187`（注释 "+lateral 指向 +X，即车手左手侧"）、`rush-engine/src/core/profile.cpp:61,93-95`、`rush-engine/src/track/track_model.cpp:346`
- **错在哪**：`right = Normalize(Cross(kUp, forward))` 在 +Z 前 / +Y 上的右手系里 = 几何**左**；于是 `+lateral` 是车手左侧。但所有 `_l` 字段（`half_width_l`、`runoff_in_l`、`WallSide::Left`、`RunoffLeft`、`EdgeLateralAt(..., true)`）都落在 **−lateral** 上 —— **所有"左"标签实际指车手右侧**。
- **后果**：这正是 `docs/agent-bus.md` #16.7「维修区相对真实世界是镜像的、`PIT_SIDE` 一直没落地」始终没被门禁发现的机制原因。左右不对称的数据（缓冲带只写在 `_l`、`runoff_drop_in_r = -0.65`）会落在与名字相反的一侧。
- **现状**：当前数据是**按翻转后的坐标重新写过的**，所以几何本身是对的（10 个 `OUTER_RUNOFF` 区域数值核对全部落在弯道外侧）。这是**潜在机制**，不是当前故障——但下一次重投影或修 pit 侧时一定会踩。
- **处方**：与 D-13 同一件事的两个域：引入唯一手性常量（`PIT_SIDE` 是它的第一个消费者），把 `_l/_r` 的语义钉死成"车手左/右"并让 `EdgeLateralAt(left=true)` 返回 **+lateral**；调用方里所有 `!pitOnRight` 这类手写补偿删掉。
- **判别断言**：`L != R` 的合成 profile 上
  `SurfacePointAt(c + geoLeft*5)` 必须取到 `_l` 的材质，`SurfacePointAt(c + geoRight*5)` 取 `_r`；
  且 `L==R && bank==0` 时 `lateral[k] == -lateral[10-k]`、`dh[k] == dh[10-k]`（镜像不变式）。

#### D-15 曲率被取绝对值，弯心侧由每个消费者各自重推

- **位置**：`rush-engine/src/track/track_model.cpp:349-363`（`raw[k] = std::acos(...)/local;`，恒 ≥ 0）；消费者如 `src/game/rules/RuleGeometry.cpp:105`
- **错在哪**：曲率是唯一能回答"弯心在哪一侧"的**反号量**，轨道层把它丢了；于是每个消费者重推，而 `RuleGeometry.cpp:105` 把 `Cross(f0,f1).y > 0` 注释成"向右转"——按物理是向**左**转。
- **后果**：割弯/出界/AI 限速的内外侧判定依赖各自的推导；修一次横向轴，这些判定会静默镜像。
- **处方**：`Track` 暴露**有符号**曲率 `CurvatureSignedAt(d)` 与 `InsideSideAt(d)`，全仓只此一份；所有消费者改读它。
- **判别断言**：`f0=(0,0,1)`、`f1=(-ε,0,1)`（物理右手弯）⇒ `CurvatureSigned < 0` 且 `InsideSide == 右`。

### P2 — 死参数 / 边界态 / 可观测性

这 13 条不改变"车能不能开"，但它们让**调参变成玄学**、让**门禁看不到东西**，而且修起来最便宜。按"改一行就能验"排序。

> 证据级别：D-16…D-22 是我逐行读过的；D-23…D-28（求解器内核）由单路审计给出，其中 D-25/D-27 的行号我已复核（`rpcTriMesh.cpp:256`、`rpcBody.cpp:245/253`），**D-24/D-26 只到"读码可疑"，修之前先写一条能红的断言**。

| ID | 位置 | 错在哪 | 处方 | 判别断言 |
|---|---|---|---|---|
| **D-16** | `vehicle_impl.cpp:747,760` | `tcDriveCap` 全仓只有赋值、**没有读者**（grep 已核）⇒ `tcBudgetReserveFull/Sport` 两个参数完全无效 | 要么接进 TC 的扭矩预算，要么删掉字段与两个参数 | 两个 reserve 值下 0-100 时间必须不同 |
| **D-17** | `physics.cppm:557` | `kStiff = 11` 无消费者（隐式解用割线刚度 `fFree/\|κ_free\|`），注释却称"供隐式滑移解用" | 删掉，或真的用它做隐式步的初始刚度 | 把它设成 1 与 1000，同一输入下的 κ\* 必须逐位相同（今天必然相同 = 自证死参数） |
| **D-18** | `vehicle_impl.cpp:1351`（`gearbox_.Compute(input, …)`）vs `:1317-1318`（`ers.brake = ctrl.brake`） | 制动力读**原始** `input.brake`；平滑后的 `ctrl.brake` 只喂 ERS 与 HUD ⇒ `brakeRate` 对摩擦制动无效。`throttleSmooth` 同理（引擎读 `aid.throttle` = 原始油门 × TC 削减） | 制动力改读 `ctrl.brake`；或删掉平滑器，别留"看起来在平滑"的假象 | `brakeRate = 1` 与 `100` 时首个子步的 `brakePerWheel` 必须不同 |
| **D-19** | `vehicle_impl.cpp:157,262` | 自由轮角速度被硬钳在 ±260 rad/s = **85.8 m/s = 309 km/h**。超过后前轮被人为钳住、κ 转负 ⇒ 前轮变成持续制动力 | 钳位按轮胎额定转速设，或去掉（让它由滑移解自然收敛） | 340 km/h 零油门零刹车跑 2 s，`\|κ_front\| < 1e-3`（今天约 −0.09） |
| **D-20** | `vehicle_impl.cpp:165`（`max(\|vLong\|,2)`）、`:245`（`max(...,10)`）、`TireModel::Params::slipDenomFloor = 0.5` | 同一函数里四处互不相同的低速地板。`v=(1,0.5)` 时真滑移角 26.6°，报出 14.0° —— 而 `slipAngleDeg` 正是 ESC 与门禁读的量 | 统一到 `slipDenomFloor`；`:245` 的注释写"与侧向同一个地板"而实际是 10，先让注释与代码一致 | `v=(1,0,0.5)` 单轮 `slipAngleDeg ≈ 26.6°` |
| **D-21** | `vehicle_impl.cpp:1509-1512` | `ΔT = \|slip\|·Fz·1.6e-5·dt·60` 把 N 当热容用：5 s 满滑移只升约 2 ℃，`Clampf(40,160)` 的上界**永不到达** ⇒ 所有温度相关逻辑从不触发 | 用真实热容/对流换热系数重写，并让"3 s 满滑移跨 110 ℃"变成设计值 | 3 s 满滑移胎温必须跨 110 ℃，且抓地有可测下降 |
| **D-22** | `vehicle_impl.cpp:1573,1590` | 接触损伤每个**子步**每事件累加（240 Hz），且 `ProcessContacts(…, float)` 丢掉 `dt` ⇒ 帧率相关 | 乘 `dt` 归一 | 2 m/s 持续接触 1 s 的损量 = 0.25 s 的 4 倍 |
| **D-23** | `third_party/rush-physics-core/common/rpcSettings.h:34-38` + `dynamics/rpcIsland.cpp:187-192` | 把 **`\|v\|²`** 与线性阈值比：`RPC_SLEEP_LINEAR=0.01` 实际是 **0.1 m/s**；`RPC_SLEEP_ANGULAR=3°` 实际是 **13.1 °/s**（都被开方放大） | 比较 `sqrt(sqrLinVel)`，或把常量改成平方值并改注释 | 慢速横滑（0.05 m/s）的车不许被判 Sleep；`SetToSleep` 前后位置必须一致 |
| **D-24** | `rpcIsland.cpp:59-70` | `if (v2 > MAX*MAX) 钳位` —— **NaN 与任何数比较都是 false**，于是 NaN 恰好绕过这个"安全网" | 先 `if (!isfinite(v)) { 归零 + 报错 }`，再钳位 | 注入 NaN 速度，断言下一子步有限且打了日志 |
| **D-25** | `collision/rpcTriMesh.cpp:256-257` | `if (t.n.y < 0) t.n = -t.n;` —— 所有三角面法线被无条件翻成**朝上**。顶棚/桥底/倒绕序面因此报出向上法线，把车往实体里推 | 只允许按**源绕序**定法线；要单面就显式标记朝向 | 构造一个倒绕序面，断言 `Dot(t.n, 真实外法线) > 0` |
| **D-26** | `scene/rpcScene.cpp:305,338` + `dynamics/rpcIsland.cpp:247` | ① `m_islandsValid = true` 之后**从不置 false**，`RemoveContact/RemoveBody` 不清缓存 ⇒ 下一个非检测子步会读已 `Free` 的约束；② `static` 体被每个 island 重新 `Add`，`m_islandIndex` 被最后一个 island 覆盖 ⇒ 冲量可能写进**错误的 body 速度槽** | `RemoveXxx` 里置 `m_islandsValid=false`；island 自己保存 `body → 局部下标` 映射，不要复用 body 上的字段 | `Solve` 入口断言 `m_bodies[cs->indexA] == cc->bodyA`（缓存路径今天必然失败） |
| **D-27** | `dynamics/rpcBody.cpp:245,253` | `m_force += force * m_mass`（线加速度被乘了质量）而 `m_torque += Cross(point-center, force)`（力矩没乘）⇒ 同一调用里两半量纲不一致。调用层已全部改走冲量，所以这是**活陷阱**而不是当前故障 | 统一成"牛顿"或"加速度"其一，并在函数名上写清 | 单位力作用于 100 kg 与 1000 kg 的 Δv 之比必须是 10:1 |
| **D-28** | `dynamics/rpcContactSolver.cpp:166-173` | 两轴摩擦**各自独立**钳位到 `μ·normalImpulse` ⇒ 方形摩擦锥，对角方向有效 μ 可达 **√2 倍** | 改成圆（锥）投影：`Pt = min(1, μPn/\|Pt\|)·Pt` | 施加斜向切速，断言 `\|Pt\| ≤ μ·Pn`（而不是 `\|Ptx\|,\|Pty\| ≤ μPn`） |

### 已排除（读过、判为正确，不要再查一遍）

以下都被至少两路独立审计确认**是对的**，列出来是为了下一轮不要重复劳动：

- 逐轮侧偏角 / 横向力 / 自回正力矩链条（`vehicle_impl.cpp:144,290,296,1517`）：`vLat` 用轮自己的 `right` 轴、`fy` 显式反号、`alignMoment = -fy·trail`，右转时 `fy<0 → align>0` = 回正，与 `physics.cppm:635` 的注释一致；后轮 `trail = 0` 确实为 0。
- 摩擦椭圆耦合（`:227-232`）：`fx=fMag·κ/σ`、`fy=-fMag·lat/σ`，`|F| = fMag ≤ peak` —— 是真正的椭圆缩放，不是硬切（**只有 camber 那一项在圆外**，见 D-06 的处方注）。
- 隐式纵向滑移解的代数与量纲（`:187-210`）：`c = dt·r²/(Iw·vRef)` 无量纲、Newton 式与注释的闭式解逐字等价、`1+c·k` 钳到 0.25 是**缩小**修正量（保稳），不是放大。
- 曲柄惯量折算（`:1344-1347`）`I_c + 2·I_w/R²` 正确；换挡重定标保持 `ω/R` 不变，轮胎看不到跳变。
- 倒车时的横向力方向：`atan2` 虽丢了 `vLong` 的符号，但 `fy` 恒反抗 `vLat`，方向物理正确（真问题只在 D-20 的地板口径）。
- 制动 60:40 的 per-wheel 半量算术（`brakeFront = brakeForce*0.6*0.5`）；**只有手刹那一行错**（D-08）。
- `rollSteerF` 两侧同号：侧倾转向是**轴级**效应，两前轮同向是对的（且默认 0）。这条与 D-05 的区别值得记住：**轴级效应同号，轮级束角反号**。
- `SaveState/RestoreState` 的逐轮排列（`:1195-1199`/`:1222-1228`）：同一 `i` 索引、`brakePerWheel_`/`wheelKappaRelax` 都带上了，无错位。
- 悬挂探针的 ±halfWidth 双球取最深（`:556-567`）：左右对称、压路肩语义正确。
- 车数据接线：`assets/cars/*.csv` **确实**通过 `VehicleParamsForSeason`（`lapsim.cpp:289-421`）接进了游戏（`Game.cpp:252-253`），包括 `brakeForceMax = brake_decel_cap_g × mass × g`。审计过程中一度怀疑"CSV 只喂圈速标尺"，已核实为**误报**。
- 气动 `frontShare` 随俯仰的符号（点头→更多前部下压力）、`sideForce`、`aeroCnR` 的阻尼方向。
- 赛道 `camber` 的 `gradL/gradR`（`profile.cpp:69-79`）是正确镜像对（倾斜项有意反号），不是同号复制。
- 赛道墙体通道、地形侧索引、`PushPaintSlice`、树冠绕序：镜像正确。
- `localCenterOffset` 的平行轴定理（`rpcBox::ComputeMass` + `CalculateMassBody:637`）：符号与参考点都对。
- 四元数积分与 `m_invInertiaWorld = R·I⁻¹·Rᵀ` 每子步重算：正确。
- 法向冲量是累积式非负投影（`rpcContactSolver.cpp:197-199`），不出负冲量。

---

## 3. 为什么 28 条一条都没被抓到

不是"运气不好"。四条机制，每一条都能在本仓指到具体代码：

### 3.1 门禁从来没有按轮位取过数

`grep -n "FrontLeft\|FrontRight\|RearLeft\|RearRight" src/tests/` → **零命中**。
测试里出现的只有轴级口径（`wheel < 2` 判前轴、`wheels[2]/[3]` 取后轴）。也就是说，"左前轮是什么状态"这个问题，205 项手感读数里**一次也没被问过**。凡是不对称的缺陷，在这个体系里**结构上不可观测**。

### 3.2 现有的横向读数全是镜像不变量

绕圈工况最有说服力的两个判据，恰好把左右差**主动抵消**掉：

```cpp
// src/tests/feel_tests.cpp:1018-1023
const float slipFront = MeanAbs(f, i0, i1, [](const Frame& x) {
    return 0.5f * (std::fabs(x.slipDeg[0]) + std::fabs(x.slipDeg[1]));   // 左右取模再平均
});
```

同文件的注释把理由写得很清楚（`:1010`）："稳态圆周里左右轮的滑移角同号但量级不同，带符号求均值会把两侧差抵消"——为了让读数**稳定**而取模平均，副作用是**对左右不对称完全不敏感**。`betaDeg`（带符号均值）、`loadFrac`（按轴求和）同理。
D-03 的单侧偏置、D-05 的整轴偏转，在这个读数上**一阶为零**。

### 3.3 期望值来自实现，连正负号也是

```cpp
// src/tests/physics_tests.cpp:445
check(out.yawMoment.y < 0.f, "left slip -> restoring (negative) yaw moment", ...);
```

按物理，`beta > 0`（速度指向车左）需要 **+Y** 力矩才叫回正。这条断言把**发散的符号**写成了"restoring"（D-09）。AP-05/AP-11 管的是阈值，这里是更根本的一层：**期望值的正负号也是从实现里抄来的**，于是门禁从"验证"退化成"刻录"。

### 3.4 聚合量把细节盖住

`lap-sim` 看圈速、`--feel` 看 205 项聚合读数。D-01（免费能量）、D-02（倒挡自加速）、D-04（曲线无峰）、D-05（整轴偏转）**全都不改变圈速到超过 2 % 阈值**；D-04 甚至让车"更好开"（不打滑、不掉力），方向上是**变绿**的。一个只量聚合量的标尺，对"两处错互相抵消"（AP-12）和"错得让车更顺"都没有免疫力。

**归纳**：本仓的门禁擅长回答"车能不能跑完一圈、数值有没有跳"，从来不回答"这个力/这个力矩**朝哪个方向**、**该不该为零**"。而 D-01…D-15 全部落在这个空白里。

---

## 4. 防再犯：四条新禁则

写进 [never-again.md](never-again.md) §2（编号接 AP-12）。每条按该文件的门槛写齐「症状 / 根因 / 禁则 / 怎么一眼认出 / 替代」。

### AP-13 必须按侧区分的量，不许只有一个标量槽位

- **症状**：束角、外倾、ARB 载荷、LSD 预载、手刹分配 —— 这些量在物理上有"大小 + 侧号"两个自由度，代码里只有一个 `float`，于是实现者只能把同一个数喂给两侧。
- **根因**：数据模型比物理少一个自由度。`float toeF` 这个字段**在语法上就无法表达**束角。缺的不是一行代码，是一个槽位。
- **禁则**：任何物理上按侧区分（或按侧反号）的量，其**声明处**必须能表达侧号：要么 per-corner 数组，要么 `(magnitude, kSideSign[i])` 的显式乘积。**禁止**在消费点用 `IsFront(i) ? xF : xR` 这种"按轴取参"的形状去覆盖一个"按轮取参"的量。
- **识别特征**：`IsFront(i) ?` / `IsRear(i) ?` 出现在一个本应按轮区分的量上（本仓现有 8 处命中，只有 `toe` 那处是错的）；参数名是单数而语义是成对的（`toeF`、`camberStaticF`）；同一个 `Quat::FromAxisAngle(up, x)` 在四轮循环里不带侧号。
- **替代**：`kVals[i] = base * kSideSign[i]`，且 `kSideSign` 只有一份（AP-14）。

### AP-14 手性只能有一个真源，且必须是可执行的

- **症状**：`+X` 到底是几何左还是右，靠注释；两类互斥注释同时存在（`physics.cppm:1132` 说左、`vehicle_impl.cpp:945` 说右）；`frame.right` 这个名字指的是左；`kFrontLeft` 物理上是右轮。
- **根因**：把"约定"当成"共识"。约定没有可执行的锚，就会在两次改动之间漂移，而**漂移是不可见的**——车是左右对称的，截图看不出来。
- **禁则**：
  1. 手性只允许由**一个**常量/函数表达（`kSideSign[]`、`geoRight = -right`、`PIT_SIDE` 是同一个东西的三个消费者）；
  2. 名字必须与几何一致：叫 `right` 就得指向右，叫 `Left` 就得在左侧。做不到就改名，不许用注释补偿；
  3. 必须有一条**在启动时执行**的断言（不是测试里的，是运行时/`static_assert` 的），失败即中止。
- **识别特征**：代码里出现 `-frame.right` 这类"取反才拿到真右"的表达式（本仓 2 处）；枚举名带 Left 而硬点 `x < 0` 且 `+X` 是左；`docs` 与代码对手性的说法不一致。
- **替代**：`assert(Dot(TransformDirection(chassis,{1,0,0}), Cross(up, forward)) > 0.99f)` 一次写死；`kSideSign[]` 与硬点表互校。

### AP-15 每个子系统必须过「中立态」与「指向性」两条断言

- **症状**：等速时 LSD 给一侧加扭矩、零转向时整轴偏转、零侧倾时四轮正外倾、ARB 把载荷从外轮搬给内轮 —— 全都是在**对称输入**下出现了**不对称或反向的输出**。
- **根因**：验收只做"有输入 → 有响应"，从不做"对称输入 → 对称输出"。而后者是**免费的**：不需要基线、不需要标定、不需要实测，期望值从对称性本身就能推出来。
- **禁则**：每个物理子系统（差速器、制动、转向、悬挂、ARB、气动、胎温、损伤）必须同时具备两条断言：
  1. **中立态**：在对称中立输入下（等速 / 直行 / 零侧倾 / 零滑移），所有按侧区分的输出必须**恰好**相等或恰好反号（零容差，不是"小于某个数"）；
  2. **指向性**：每个力/力矩的方向必须能从物理反推并断言（外倾推力朝倾侧、ARB 载荷给外轮、阻力逆速度、回正力矩朝恢复方向、回收力矩抵抗转动）。
- **识别特征**：子系统有"响应测试"但没有"零输入测试"；门禁里出现 `fabs(...)` 把该保留的符号抹掉；注释里出现"restoring/damping/稳定"但没有任何断言检查它真的是那个方向。
- **替代**：§5 的六条配方。
- **重要边界**：**中立态断言抓不到"两边一起错"**（D-06 的四轮正外倾就是），**镜像断言也抓不到**。所以这两条不能互相替代，必须都有。

### AP-16 功率与符号必须闭环

- **症状**：ERS 回收不给阻力矩（D-01）；倒挡把符号在运动学里翻、在负载侧不翻（D-02）；LSD 的偏置输出了却没人消费（D-03/D-12）。
- **根因**：把一个量在**一处**改了符号/加了功率，没有同步它在**同一条因果链**上的另一半。物理的每一对"作用/反作用"、"功率源/功率汇"都是一条必须闭合的链。
- **禁则**：
  1. 任何功率源（deploy、回收、驱动、阻尼）必须在同一帧有一个可测的**对应项**（阻力矩、能量变化、损失项）；断言用账本形式（`ΣΔE ≈ 0`），不是"看起来合理"；
  2. 任何 `reverseSign` / `-1` 符号因子，必须在**同一条路径的所有环节**出现（运动学、负载、积分、状态），并且断言"翻转后行为仍可解释"（倒挡踩得住油门）；
  3. 算出来的量必须有消费者：`(void)xxx.Step()` 这种丢弃必须写明"故意丢弃"或删掉调用。
- **识别特征**：功率/扭矩变量在手算下符号自相矛盾；`reverse ? -1 : 1` 只出现一次却影响多个下游量；`(void)` 吞掉带 `Output` 的调用（本仓 2 处，`diff_.Step` 是其中一处）。
- **替代**：账本断言 + "翻转不变式"断言。

---

## 5. 六条可直接落地的门禁配方

按 `docs/never-again.md` AP-09（判别力自证）与 AP-11（阈值不许照实测挑）写。**每条的期望值都从对称性/物理/定义式推出，没有一条来自"实测多少"。**

| # | 名称 | 输入怎么造 | 断言什么 | 期望值来源 | 它能抓本文的哪几条 |
|---|---|---|---|---|---|
| **S-1** | `sym: mirror parity` | 同一初始状态跑两遍，第二遍把所有横向量取反（`steer → -steer`、横向初速取反、侧风取反） | 逐轮状态、yaw、横向位置逐项**镜像相等**（`load'[L]==load[R]`、`yaw' == -yaw`） | 镜像对称性本身（零容差） | D-03、D-05、D-11、D-12 |
| **S-2** | `sym: neutral state is symmetric` | 直行、等速、零侧倾、零滑移、零转向 | `\|driveL - driveR\| == 0`、`\|ΣFy\| == 0`、`\|yawMoment\| == 0`、两前轮 `wheelForward` 关于纵轴对称 | 对称性（零容差） | D-03、D-05 |
| **S-3** | `sym: toe is antisymmetric` | 静态、零转向 | `sign(dot(forward_L, geoRight)) == -sign(dot(forward_R, geoRight))` 且 **均值 == 0** | 束角的定义 | D-05（也顺带抓 D-13 的手性） |
| **S-4** | `tire: the curve has a peak where we say it does` | 数值扫 `s∈[0,3]`，2e3 点 | `\|argmax - PeakSlipRatio()\| < 1e-3` **且** `shape(1.0) < 0.85` | 峰值的定义 + "锁死该掉力" | D-04 |
| **S-5** | `arb/diff: direction of transfer` | 单侧压缩 +x；`delta = +0.2` | ARB：该侧 `load` 增大、`Σload` 不变；LSD：`Δdelta < 0` | "ARB 给外轮加/差速器抵抗转速差" | D-03、D-07 |
| **S-6** | `energy: power sources close the books` | 加速→制动回收→deploy 循环 | `ΣΔES + Σ∫P·dt + ΣΔKE ∈ [-1%, +1%]` | 能量守恒 | D-01、D-02 |

**每条都必须自带自证**（AP-09）：把"当年那个缺陷"注进去必须红，把"合法工况"注进去必须绿。可用的注入物：`kSideSign` 取反（S-1…S-3 必须红）、`E = 0`（S-4 必须**变绿**）、`kArb` 取反（S-5 必须红）、删掉回收阻力矩（S-6 必须红）。

**顺序要求（AP-11）**：先把门禁写成真的（今天会红），再修实现。**不许**先修实现再补一条"照着新数值写"的断言。

---

## 6. 机械可查清单（本仓实测命中）

改一处、看一眼就能发现"这类东西回来了"的形状。下面每条都附本次审计的命中数，数字会随修复下降——**下降本身就是进度度量**。

| 形状 | 为什么可疑 | 本仓命中 |
|---|---|---|
| `IsFront(i) ? xF : xR` | 按轴取参覆盖了按轮语义 | **8**（其中 `toe` 那处是 D-05） |
| `Quat::FromAxisAngle(up, <侧无关角>)` 在四轮循环内 | 两侧同角度旋转 | **3**（`toe`、`steer+rollSteer`、测试夹具）；`steer` 那处是**对的**（轴级效应） |
| `-frame.right` / `frame.geoRight` 局部副本 | 手性靠取反补偿 | **2** |
| `(void)xxx.Step(...)` | 输出算了不消费 | **2**（`diff_.Step` = D-03/D-12） |
| `reverse ? -1.f : 1.f` | 符号只在局部翻 | **1**（D-02，正是缺了另一半） |
| `Clampf(..., ±260.f)` / 其他"物理上限"字面量 | 边界态悄悄改物理 | **2**（D-19） |
| `max(\|vLong\|, N)` 中的 `N` | 低速地板口径不一 | **3 处 4 个值**（D-20） |
| `sqrX > <线性阈值>` | 量纲开方错 | **1**（D-23） |
| `if (x > MAX)` 用于 NaN 防护 | NaN 恒 false | **1**（D-24） |
| 测试里出现 `fabs(左) + fabs(右)` / 按轴求和 | 镜像不变量，对左右差不敏感 | **多处**（`feel_tests.cpp:1018-1023` 为代表） |

**一条治本的做法**：把上面第一行（`IsFront(i) ?`）和第 4 行（`(void)…Step`）做成 `tools/verify.py` 的静态检查项——它们**零容差、零基线、不依赖构建**，改一行就能加。这是本文件里性价比最高的单项。

---

## 7. 覆盖边界与后续

**已覆盖**（逐行读完 + 交叉验证）：

- 车辆动力学：`vehicle_impl.cpp` 全文、`physics.cppm` 的 Params/TireLaw/TireModel/Suspension/Differential/AeroKit、`ers_impl.cpp`、`collision_bus.cpp`
- 刚体求解器：`rush-physics-core` 的 dynamics / collision / broadphase / common / math
- 赛道横向手性：`track_model.cpp`、`profile.cpp`、`geometry.cpp` 的左右对称面、以及生成器十个 `OUTER_RUNOFF` 区域的数值核对

**未覆盖**（审计被用户"先出报告"的时限中止，**这些区域一条结论都不能当成"已检查"**）：

- `src/game/**`（辅助系统逐轮作用、HUD 的轮位映射、网络逐轮状态量化）——**风险最高**，因为 D-13 的手性错会直接传到显示与联机
- `src/tests/**` 与 `tools/verify.py` 的完整门禁清单（本文件 §3 只抽查了与横向读数直接相关的部分）
- `tools/make_*.py` 生成器的左右列写入路径（D-14 的下游）
- 渲染/相机/小地图的镜像（上赛整体镜像过一次，见 `docs/track-orientation.md`）
- `lapsim.cpp` / `lap_sim.py` 两份 QSS 实现的逐字段一致性（AP-12 的复核）

**建议的修复顺序**（按"改动风险 × 收益"排，不是按严重度）：

1. **D-13 + D-14**（手性真源）：一切符号修复的前提。先加断言，会让 D-06 等一批当场变红——这是**好事**，说明门禁终于有判别力了。
2. **D-04**（曲线峰值）：影响 ABS/TC/整个手感标定，先定这条再谈其他标定。
3. **D-01 / D-02**（能量与倒挡）：独立、低耦合、收益直接。
4. **D-03 + D-12 一起**（LSD）：只修 D-03 会得到一个"方向对了但仍无扭矩语义"的差速器。
5. **D-05 / D-06 / D-07 / D-08**（转向、外倾、ARB、手刹）：修完必须**重记 feel 基线**（会动 K、平衡、侧倾频率）。
6. P2 里挑 D-16…D-22（死参数/边界态）：纯收益，无标定牵连。

**每一批的门槛不变**：`python tools/verify.py --quick` 三张图 0 failures + 一次独立 review（`docs/review-protocol.md` §1）。修 D-04/D-05/D-06/D-07 会动基线，按 AP-05 必须在同一提交里给出"旧判据守的是什么、为什么它错了"。

---

## 8. 审计过程本身的两条教训

1. **并行只读审计能出真东西，但必须自己复核**。本次 6 路并行，其中至少 2 条结论在复核时被推翻（"CSV 没接进游戏"、"静态外倾是一正一负"）。**子代理的结论一律当"线索"不当"证据"**——本文件每条都标了证据来源（读码/算术/多路），标 C/B 的不许直接进修复。
2. **用户报的两个症状指向同一个结构，不是两个孤例**。收到"LSD 单侧加扭矩"和"束角同号"时，如果只修这两处，下一轮会以第三种形式回来（外倾、ARB、曲率符号已经在等着了）。**症状是采样，结构才是缺陷。**

---

## 9. 收版（v3.1.0）时新登记的两条

不是新缺陷，是"审计没覆盖到的门禁质量"问题。两条都在把 work 分支合并进发布树时才暴露。

### G-01　feel 基线跨平台不稳定，且不稳定项是"事件触发窗口"

- **现象**：同一个提交、同一套源码，Linux Release 与 Windows `release-static-avx2` 各记一份基线，
  205 项里 108（2025）/ 100（2026）项**逐位相同**，其余最多差 1.12%，但有 3 项越过 2%：
  `BrakeCreep.creepLast3sM`（−3.27%）、`Standstill.slopeSpeedMax`（−7.89%）、
  `StepSteer.100kmh.overshootPct`（−2.99%）。README 里那条 2% 线是**唯一**的判据。
- **根因**：这三项的读数**以"某个事件发生的时刻"为起点**（速度首次 <0.3 m/s、首次 <0.05 m/s 并保持
  0.5 s），起点差一个物理步长，窗口就整体平移一格。而 mm 级、0.1 个百分点级的量对一格非常敏感。
  libm/向量化带来的 1 ulp 差异在迭代里放大到 1e-3，正好够把一个事件挪一步。
- **后果**：基线只在记录它的平台上成立。换平台跑 `verify.py` 会红，而红的不是物理 ——
  这正是"门禁失去判别力"的形态：红什么都说明不了。
- **处方**：把这两个窗口改成"按步数"计数（例如"触发那一子步之后的第 720 个步"），
  或者把判据换成与窗口起点无关的量（蠕行位移对时间的积分、坡上稳态速度）。
  在改之前，重记基线必须写明平台；本版（v3.1.0）的记录见 `feel-metrics.md` §5.5。
- **不许的解法**：把 2% 放宽。那样这 3 项就永远判不了（AP-11）。

### G-02　`--lap-sim` 读的是 `.rushmap`，而 `.rushmap` 是 gitignore 的

- **现象**：work 分支提交里 `feel-metrics.md` 写 lap-sim 1:29.857 / 1:31.974，而**同一个提交**的
  `tyre-model-v2.md` §6.3 仍写 1:29.874 / 1:31.983。发布树（重新烘焙后）跑出来是
  1:29.874 / 1:31.983 —— 与后者一致。
- **根因**：`LoadMapData` 的运行时路径只读烘焙产物（`map_csv.cpp` 的注释写明"runtime game path
  uses .rushmap only"），而 `.rushmap` 不进版本库、`verify.py` 每轮都会重烧。作者在旧烘焙上
  读了圈速并写进文档，于是同一个提交里出现两个圈速。
- **判别实验**（已做）：同一 `mapconv.exe` + 同一批 CSV 连烧两次 SHA256 相同 ⇒ 烘焙本身确定；
  所以差异只能来自"记录时用的不是这份烘焙"。
- **后果**：`doc numbers vs baseline` 这条门会把文档与**当前烘焙**比，于是它其实在判
  "文档是不是用这台机器上的烘焙写的"。这是"尺子依赖被测物"（AP-12 的同形）。
- **处方**：要么让 lap-sim 走 CSV（与 `tools/lap_sim.py` 一致，那才是独立标尺），
  要么在打包/收版流程里把烘焙产物固定下来并把它的哈希写进文档。
- **本版的处置**：按发布树订正文档数字，并在 `agent-bus.md` #29 记下这次订正的理由与证据。

### G-03　AP-14 / AP-16 的两处残留（v3.1.0 独立评审指出）

- **AP-14 未闭环**：车辆侧的真源已经唯一（`kSideSign[]`、`RuleGeometry.h` 改用 `wheel::`
  具名常量），但**赛道侧的名字仍与几何相反** —— `rush-engine/modules/track.cppm:34` 的
  `Sample::right` 实为 `Cross(up, forward)`，那是车手**左**；`track_model.cpp:1348` 里还有一处
  局部 `left = lateral < 0`。按 AP-14 的原文"名字必须与几何一致，做不到就改名，不许用注释补偿"，
  这两个名字该改。
- **AP-14 的"启动即执行断言"仍缺**：现在只有 `WheelAxes.h` 的编译期 `static_assert`，它只自证
  "数组本身长这样"，**不校验运行时车体朝向**。处方是那一条：
  `assert(Dot(TransformDirection(chassis,{1,0,0}), Cross(up,forward)) > 0.99f)`。
- **AP-16③ 残留**：`vehicle_impl.cpp:753` 的 `(void)rearLoad;` 没有写"故意丢弃"或删掉。
- **为什么这一版不改**：三处都在子模块 `rush-engine` 里，且都是命名/注释级而非行为级；
  改它们要再动一次子模块指针，等于把"被评审的树"与"发布的树"错开，收益不抵风险。
  **下一轮动任何手性相关代码之前先做这三条**。

