# 联机系统设计（v5.2 · 车主权威 + 主机状态权威）

状态：**设计定稿（未实施）** · 取代 v4 主机权威物理路线 · 关联：[README.md](README.md)

> **总原则（复杂度预算）**：一个 `VehicleStep`、一个 `world`、一个转发循环、一个校验纯函数。任何需要仲裁、跨机冲量对账、全场 lockstep、输入带/冗余环的提案一律拒绝。所有修订必须是删代码或改一行语义。
>
> **修订后一句话**：所有端跑同一套 `VehicleStep`，N 辆同构动态车：自车本地输入永不纠偏，他车远端保持帧连续积分 + 补步 + 软纠偏（位置 + 限幅速度）；主机同频转发 + 短窗口转移校验（contact 限连续豁免）。Full 走可靠兜底，Delta 走不可靠 sequenced。权威仍是状态，不是物理。
>
> 与 v4 的根本差别：权威是 **状态** 不是 **物理**；网络上没有「主机算全场、从机回滚自车」这条链。

---

## 0. 范围与非目标

### 0.1 目标

| # | 目标 |
|---|---|
| G1 | 自车操控零网络往返：本地输入立即进本地模拟，无回滚 |
| G2 | 他车画面用「远端保持帧连续积分 + 软纠偏」贴近期真值；权威始终是车主锚 |
| G3 | 主机 CPU 不承担全场 240 Hz 车辆动力学 |
| G4 | 时间轴单一：固定物理步数 `step`，开房纪元对齐 |
| G5 | 圈数/排名/完赛由主机在 step 网格上从状态推导 |
| G6 | 协议可落地：定长/可断言、ENet 双通道、发现与握手完整 |
| G7 | 局域网场景；**不做**行为级/重型反作弊信任面（见 §0.2） |

### 0.2 非目标（本版明确不做）

| 非目标 | 说明 |
|---|---|
| 反作弊 | 不做行为级/重型反作弊信任面；**本版包含轻量转移校验（§4.4）**，不产生权威状态、不覆盖车主 |
| 中途加入 / 掉线重连 | 开赛后名单冻结 |
| 主机权威物理 / 全场 lockstep | 已否决为本版结构 |
| 输入时间戳亚 tick 命中（CS2 式） | 竞速不需要 FPS 命中刻度 |
| 手动 IP 直连 UI | 沿用发现 + 房间码 |
| AI 混编联机 | 不在本协议内 |
| 高精度墙钟参与外推公式 | 外推只用 `step` 与 `dt` |

### 0.3 术语

| 术语 | 定义 |
|---|---|
| **主机 Host** | 房间服务角色：状态权威 + 记分 + 分发。**不跑全场权威物理。** |
| **客户端 Client** | 游戏进程中的玩家端。主机所在电脑上的客户端**也是普通客户端**，只算自己的车。 |
| **车主 Owner** | 某 `seat` 车的模拟作者（该 seat 对应的客户端）。 |
| **step** | 物理步编号，`u32`，会话内单调（允许回绕，见 §2.4）；来源为 §2.3 积分计数。 |
| **纪元 epoch** | 进入联机会话并确认规则后的时间原点：`step=0`。**不是**赛道发车绿灯。 |
| **状态锚 Anchor** | 某车在某 `step` 上的完整自报状态（含保持输入与 contact bit）。 |
| **保持输入 heldInput** | 在 step `k` 采样、并在 `[k+1, k+spr]` 区间保持的输入帧。 |
| **软纠偏 corr** | 位置 + 限幅速度的指数衰减偏移；代理位姿 = `sim.pose − corr`。 |
| **记分缓冲 ScoringBuffer** | 主机为过线/排名/完赛保留的短窗口状态，**不参与联机同步**。 |

---

## 1. 角色与职责

```
                    ┌─────────────────────────────────────┐
                    │  主机（房间服务，无全场权威物理）      │
                    │  · 每车 latest 状态（权威状态）        │
                    │  · 同频转发（收到即发）                │
                    │  · 短窗口转移校验（§4.4）             │
                    │  · 记分缓冲 → 圈/名次/完赛            │
                    └──────────────┬──────────────────────┘
                                   │ 状态+输入 分发
          ┌────────────────────────┼────────────────────────┐
          ▼                        ▼                        ▼
   ┌─────────────┐          ┌─────────────┐          ┌─────────────┐
   │ 客户端 A     │          │ 客户端 B     │          │ 客户端 H*    │
   │ 同构动态车 A │          │ 同构动态车 B │          │ 同构动态车 H │
   │ 连续积分他车 │          │ 连续积分他车 │          │ 连续积分他车 │
   └─────────────┘          └─────────────┘          └─────────────┘
   * 主机电脑上的客户端 = 普通客户端
```

### 1.1 主机必须做

| ID | 职责 |
|---|---|
| H1 | 监听、握手、花名册冻结、开赛/重开/结束 |
| H2 | 维护 `hostStep`（由主机积分计数推进），随 `World`/事件携带；**不**用于客户端 step 改写 |
| H3 | 按 `seat` 保存 **latest 状态锚** 与 **prevReport**（§4.4） |
| H4 | 接收各客户端 `CarReport`（状态+保持输入+contact，带 step），更新 latest |
| H5 | 将 latest **同频转发**给其他客户端（收到即发，不合并、不脏标记） |
| H6 | 维护 **记分缓冲**：在 step 轴上判断过线、更新名次、完赛、发送事件 |
| H7 | 可靠通道：事件、名单、规则、`WorldFull`、`RequestFull` 应答 |
| H8 | **短窗口转移校验（§4.4）**：用上一报告状态 + 上一保持输入重算 `spr` 步，比对当前报告；contact bit 限连续豁免；标记 SUSPECT，不覆盖车主 |

### 1.2 主机禁止做

| ID | 禁止 |
|---|---|
| H-x1 | 跑**全场权威物理**（`world.Step` 作为权威、写回 latest、覆盖车主）；**允许** §4.4 的无状态转移校验（不产生权威状态） |
| H-x2 | 用主机模拟结果覆盖车主上报的状态（冲突时：**状态以车主上报为准**；主机只做合法性/记分） |
| H-x3 | 把「主机电脑上的客户端」当成第二套物理权威 |

### 1.3 每个客户端必须做

| ID | 职责 |
|---|---|
| C1 | 会话初值：`step` = `Welcome.hostStep`；之后由 §2.3 积分计数推进 |
| C2 | **只模拟自己的车**（作为完整动态体）：输入立即生效，无网络回滚 |
| C3 | 按 `net_hz` 打包 **CarReport**：状态 + 保持输入 + `step` + `contact`，发给主机 |
| C4 | 接收他车 latest 锚，**连续积分 + 软纠偏** 到本地 tick（§5） |
| C5 | 他车为 **同构动态体** 参与本地 `world`（互撞、不 `SetTransform`，见 §6） |
| C6 | 圈数/名次/完赛：**只镜像**主机事件与 HUD 状态，本地不算正式成绩 |
| C7 | 相位（Lobby/Countdown/Racing/Results）以主机为准 |

### 1.4 每个客户端禁止做

| ID | 禁止 |
|---|---|
| C-x1 | 把自己的车交给主机或他人模拟 |
| C-x2 | 把他车积分结果当作权威写回主机（连续积分 + 纠偏仅本地） |
| C-x3 | 用本地成绩覆盖主机记分 |

---

## 2. 时间与步数模型

### 2.1 为什么用 `step` 而不是高精度时间戳

物理步长固定：`dt = 1 / hz`，`hz` 写入 `rules`，两端锁死。

- 补步 / 新旧：`n = a − b`（整数减法，§5.2）
- 排序、去重：比较 `u32`（带回绕，§2.4）
- 墙钟时间戳 **不参与** 外推/纠偏公式；可选仅日志

### 2.2 纪元（epoch）

| 项 | 规则 |
|---|---|
| `step = 0` | 客户端收到并接受 `Welcome` 中的初值后，进入会话积分计数 |
| 含义 | 联机会话时间原点；**不是**发车绿灯 |
| 发车 | `RaceStart` 带 `startStep`，**`startStep` ≡ 绿灯 step**；倒计时显示区间为 `[startStep − countdown_steps, startStep)`，主机在 `green − C` 发 `RaceStart` |
| 重开 | `Restart` 带新的 `startStep`；`step` **不归零**（会话内继续单调），只重置比赛状态 |
| 离开再进 | 新会话、新 epoch、`step` 从 0 重新开始 |

### 2.3 本地 `step` 如何推进

`step` 是**仿真线程的积分计数器**：物理循环里 `step++`。墙钟只驱动 accumulator，**永不改写 step 标签**。

```text
// 物理循环
accumulator += wall_dt
while accumulator >= dt:
    step++
    world.Step(dt)
    accumulator -= dt
```

- 纪元初值只在 `Welcome` 时设一次。
- **删除**：`localStep = floor((wall−epoch)/dt)`、`ToleranceSteps` 纠偏、`hostStep` 周期广播对表。
- `hostStep` 仍随 `World`/事件携带，**仅用于相位边沿与诊断**，不参与 step 改写。
- `0x30 TimeSync` 降为可选诊断；`Ping/Pong` 保留测 RTT。

**理由**：墙钟标签与积分计数在卡顿后必然分叉（200 ms 卡顿 → 标签前跳 48 而积分没跟上 → 远端 `n = target − anchor` 系统性错位，米级）。积分计数恒自洽；晶振漂移由 §5.2 软纠偏吸收。

### 2.4 `u32` 回绕

- 比较一律用有符号差：`Newer(a,b) := (int32_t)(a - b) > 0`（同 16 位 seq 的做法）
- 会话时长 << 2^31 步（240 Hz 下约 102 天），局域网无风险
- **禁止** 用墙钟减法替代 step 新旧判断
- `step` 来源为 §2.3 积分计数，仍单调递增；回绕比较规则不变。

### 2.5 目标 tick（代理用）

客户端每本地物理 tick 采用 **T-A**：

| 约定 | 含义 |
|---|---|
| **T-A** | 代理位姿 = 与自车同 tick 网格上的位姿 |

默认 **T-A**。代理位姿 = `sim.pose − corr`（§5.2），与自车同 tick 网格；渲染与代理共用此位姿。文档与代码注释必须写明用了哪一种。

### 2.6 上行频率与物理频率

| 流 | 默认 | 说明 |
|---|---|---|
| 本地物理 | `[physics] hz`（240） | 自车模拟步进 |
| `CarReport` | `net_hz`（120） | 上行频率 |
| 主机分发 | `net_hz`（120） | **收到即转发**，不合并、不脏标记 |

`spr = hz / net_hz`（派生，禁止独立配置）。`net_hz` 写入 `rules`，开赛后锁定。

**删除**：`report_hz`、`snapshot_hz`、`world_hz`、`dirtyMask`、合并窗口。

**理由**：统一后「锚间隔 ≡ 输入保持间隔」，R3 输入保持与锚天然对齐。

---

## 3. 车辆数据模型

### 3.1 `CarReport`（客户端 → 主机）

一次上报 = **一个 step 上的一辆车**。

| 字段 | 类型 | 说明 |
|---|---|---|
| `protoVer` | u8 | 协议版本 |
| `msgType` | u8 | `0x10 CarReport` |
| `seat` | u8 | 座位 = 车 ID |
| `step` | u32 | 该状态对应的物理步 |
| `phase` | u8 | 该客户端认为的相位（主机可校验） |
| `state` | 见 §3.2 | 位姿、速度、车辆读出等 **完整可恢复状态** |
| `input` | 见 §3.3 | **step k 采样、并从 k+1 保持到 k+spr 的输入帧**；车主自己也用同一保持值积分 |
| `inputSeq` | u16 | 输入单调序号（边沿去重） |
| `lapHint` | u8 | 可选：本地圈数提示（**非正式成绩**，主机可忽略） |
| `contact` | u8 | 1 bit：本区间 `[k−spr, k)` 是否发生动态接触；用于 §4.4 校验豁免 |

**语义：**

- `state` = 车主模拟到 **完成 `step=k` 这一步之后** 的状态。
- `input` = **在 step k 采样、并在 `[k+1, k+spr]` 区间保持**的输入帧。车主每 `spr` 步采样一次，中间步复用同一帧。
- 外推/补步起点：`S_k` + `input_k`，连续推进 `spr` 步到 `S_{k+spr}`。

**步索引约定（采用）：**

```text
执行第 k 步：dt = 1/hz，从状态 S_{k-1} + heldInput → S_k
CarReport.step = k ，state = S_k ，input = 该保持帧
```

### 3.2 车辆状态 `NetCarState`（必须可恢复补步）

| 组 | 字段 |
|---|---|
| 变换 | 位置 · 四元数（见量化） |
| 速度 | `vel` · `angVel`（**世界系**） |
| 轮胎/悬挂 | 每轮：`grounded` · `compression`/`travel` · `slipRatio` · `slipAngle` · `omega` · `wear` · `temp` |
| 动力总成 | `rpm` · `gear` · `ersCharge` · `drsActive` · `wingMode` · 相关布尔 |
| 计时器 | 换挡计时 `u8` · DRS 激活延迟计时 `u8` · ERS 部署计时 `u16` |
| 其他 | `damage` 简表（可选） |

**首版即定点：**

- 位置：`i24` 或 `i32` 毫米
- 四元数：最小三元组 + 符号位；**编码唯一、`angVel` 为世界系**
- 速度：`i16` cm/s
- 滑移/温度/磨损：`i8`/`u8`

单车 state ≈ 66 B；7 车 ≈ 593 B，稳态安全。

**理由**：f32 全量 7 车 Delta ≈ 1314 B > MTU；定点是 §4.4 跨平台 determinism 的前提；计时器缺失会让「从锚补步」与车主分叉。

不传：赛道几何、车辆参数表、常量 → `buildSig + mapHash` 校验。

### 3.3 输入 `NetInputFrame`

| 字段 | 类型 | 说明 |
|---|---|---|
| `throttle` | u8 | 0–255 |
| `brake` | u8 | 0–255 |
| `steer` | i8 | -127–127 |
| `buttons` | u8 | handbrake / reverse / … |
| `drsPress` `wingPress` `overtakePress` | **u16** | 单调计数，接收端按 `(int16)` 差分只应用一次 |

**电平轴**：最新值优先；**翻转量**：计数差分。

**理由**：u8 在长丢包下会别名；u16 消除。

主机转发给他人时：带 `seat` + `step` + `input`（与锚同构）。

### 3.4 主机侧存储结构

```text
HostTable:
  epochWall
  hostStep
  perSeat[seat]:
    latest: { step, state, input, inputSeq, contact, recvWall }
    prevReport: { step, state, input }   // §4.4 校验用
    contactRun: u8                       // §4.4 连续豁免计数
  roster, rules, phase, startStep, ...
```

**联机同步只用 `latest`。** `scoreRing` 不参与分发。

---

## 4. 主机数据面

### 4.1 接收 `CarReport`

```text
on CarReport(r):
  if r.seat 不在 roster: drop
  if Newer(r.step, latest[seat].step):
      §4.4 校验(r)              // 可能标记 SUSPECT
      latest[seat] = r
      prevReport[seat] = r
      scoreRing.push(r)
      forward[seat] = true
  else: drop
```

**删除**：`dirty[seat]`、合并窗口。

### 4.2 分发 `WorldFull` / `WorldDelta`

**WorldFull**（进房、开赛、周期兜底、`RequestFull`）：

| 字段 | 说明 |
|---|---|
| `hostStep` | 当前主机步 |
| `phase` / `startStep` | 相位与比赛时钟相关 |
| `count` | 车数 |
| `cars[]` | 每车：`seat, step, state, input, inputSeq, contact` |

**WorldDelta**（稳态，同频转发）：

| 字段 | 说明 |
|---|---|
| `hostStep` | |
| `cars[]` | 本转发点更新过的 seat：同 latest 字段 |

**发送策略：**

| 条件 | 动作 | 通道 |
|---|---|---|
| 本 tick 收到 report | 下一转发点广播该车最新锚 | Channel 0 UnreliableSequenced |
| 进房/开赛 | Full | **Channel 1 Reliable** |
| 每 `full_hz`（1 Hz） | Full 兜底 | **Channel 1 Reliable** |
| 客户端 `RequestFull` | Full | Channel 1 Reliable |

**新增消息**：`0x5A RequestFull`（C→H，Reliable）：客户端某 seat 锚超过 `stale_ms` 未更新时请求。

**删除**：`dirtyMask`、`WorldDelta` 合并窗口、「WorldFull 与 Delta 同 Channel 0」旧策略。

**理由**：Full 与 Delta 同 Channel 0 时，Full 会被后续 Delta 的 sequenced 序号覆盖，1 Hz 兜底名存实亡。Full 低频可靠开销可接受；`RequestFull` 让客户端主动补洞。

### 4.3 频率汇总

| 参数 | 默认 | 写入 |
|---|---|---|
| `physics.hz` | 240 | rules / 本地 |
| `net_hz` | 120 | rules |
| `full_hz` | 1 | rules |
| `max_players` | 8 | rules |

### 4.4 主机短窗口转移校验

主机对每份 `CarReport(seat, k, S_k, input, contact)` 做**无状态转移校验**：

```text
on CarReport(r):
  prev = prevReport[seat]
  if prev is null: 跳过
  S' = prev.state
  重复 spr 次: S' = VehicleStep(S', prev.input, dt)   // 静态赛道，无其他动态车
  if r.contact == 0 and |S' − r.state| > verify_eps: 标记 SUSPECT
  if r.contact == 1: contactRun++; 若 contactRun > kContactRunMax: 强制校验
  else: contactRun = 0
  prevReport[seat] = r
```

- **成本**：8 车 × 120 Hz × spr(2) ≈ 1920 步/秒，与一台客户端同量级。
- **不产生权威状态、不覆盖车主**，与 H-x1 不冲突。
- **能抓**：速度/瞬移/抓地力/动力参数篡改、输入伪造、hz 错配、数值爆炸。
- **抓不了**：物理合法的假输入——这是本信任面的固有边界。
- **contact 限连续豁免**：`contactRun > kContactRunMax`（默认 5，约 83 ms @120 Hz）后强制校验，防止常置 1 绕过。
- **`verify_eps` 按速度分级**（首版可先固定 0.05 m，实测调）：
  - 低速 <20 m/s：0.02 m
  - 中速 20–50 m/s：0.05 m
  - 高速 >50 m/s：0.10 m

**成立前提**：§3.1 输入保持 + §3.2 定点。二者不是额外复杂度，是此红利的必要条件。

---

## 5. 客户端他车：连续积分 + 软纠偏

### 5.1 输入数据

每个远端 seat 维护：

```text
RemoteCar:
  R: sim state          // 持续演进的动态体状态
  heldInput: NetInputFrame
  corr: { pos, vel }    // 软纠偏偏移
  lastAnchorStep: u32
```

**删除**：`anchors` 有序环、`inputsAfter`、`kMaxInputGapSteps`。

### 5.2 连续积分 + 软纠偏

```text
// 每本地物理 tick
for seat in roster, seat != localSeat:
    R[seat] = VehicleStep(R[seat], heldInput[seat], dt)
    corr[seat].pos *= exp(-dt / tau)
    corr[seat].vel *= exp(-dt / tau)
    proxyPose[seat] = R[seat].pose − corr[seat].pos

// 收到新锚 (k, S_k, input_k)
onAnchor(seat, k, S_k, input_k):
    heldInput[seat] = input_k
    若 localStep − k > kCatchupMax:      // hz/10，派生
        R[seat] = S_k                     // 直接重置，接受一次跳变
        return
    T = S_k
    重复 (localStep − k) 次: T = VehicleStep(T, input_k, dt)
    err = R[seat].pose − T.pose
    若 |err| < 0.25 m:
        R[seat] = T                       // 常见，亚厘米，直接采用
    else:
        corr[seat].pos = clamp(err, ±2.5 m)
        corr[seat].vel = clamp((T.vel − R[seat].vel) × kVel, ±velCorrMax)
        R[seat] = T
```

- `kVel` 默认 0.3，`velCorrMax` 默认 5 m/s。
- `tau` = `corr_tau_ms`（默认 120 ms）。
- `kCatchupMax` = `hz / 10`（派生，禁止独立配置）。

**删除**：`Extrapolate(remote, target)` 每 tick 重推循环、`kMaxExtrapSteps`、`kAnchorStaleSteps`、`SetTransform`。

**理由**：旧伪码每 tick 重推 n≈12 步 → 21k 步/秒，反超 v4 主机；连续积分降到 1920 步/秒。软纠偏同时消掉「新锚无条件采用 → 微瞬移」，且**补速度修正**防止「位置拉回、速度仍偏」的振荡。

`VehicleStep`：**与本地自车相同的车辆动力学 + 静态赛道碰撞**；动态车之间靠同 `world` 内真实接触（§6）。

### 5.3 与本地 tick 的关系

每本地物理步：

```text
for seat in roster, seat != localSeat:
    R[seat] = VehicleStep(R[seat], heldInput[seat], dt)
    proxyPose[seat] = R[seat].pose − corr[seat].pos
```

自车不走外推，直接用本地模拟状态。代理就是 `world` 里那辆动态车，**不调用 `SetTransform`**。

### 5.4 输入缺失策略

| 情况 | 策略 |
|---|---|
| 锚未到 | 继续持有上一 `heldInput` |
| 断流 > `stale_ms`（300） | 走 §10 coast + 幽灵 |

**删除**：`kMaxInputGapSteps`、冻结分支。

### 5.5 外推上限与熔断

**整节删除。** 熔断由 `stale_ms` 统一表达（§10）。

**原则：** 连续积分 + 纠偏是 **本地显示与碰撞**，不是第二权威；权威始终是车主上报、主机分发的锚。

---

## 6. 碰撞模型（本机）

### 6.1 结构

| 对象 | 本地处理 |
|---|---|
| 自车 | 完整动态体，车主权威本地模拟 |
| 他车 | **与自车同构的动态体**（同质量、同碰撞体）；输入 = 远端保持帧；位姿 = 连续积分 + 软纠偏；`allowSleep=false` |
| 赛道/墙 | 静态几何，所有车参与 |

**他车之间也互相碰撞**（同一 `world` 动态体），起步堆叠/弯心并排自然正确。

**删除**：`mass=0`、`kinematic`、`SetTransform`、`allowSleep` 特例。

### 6.2 接触后果

1. 双方都在做「真值自车 × 预测他车」的接触判定，因此**两边都会注册接触、都拿到冲量，结构自带互易性**。
2. 剩余误差 = 预测误差，局域网下为厘米级；**不做跨机冲量对账**。
3. 他车被本地撞偏后不写回，由 §5.2 软纠偏拉回，与「权威始终是车主锚」一致。

**理由**：原「接受一个网络周期内的短暂不对称」归因错误。互易性来自结构，真正破坏它的是 `mass=0`（全反射，冲量 2 倍）。

### 6.3 与「主机状态权威」的关系

- 主机 **不** 裁决冲量  
- 主机 **只** 确认「每车最新状态是什么」  
- 分叉被限制在「上次锚 → 下次锚」之间，由补步 + 软纠偏收敛  

可选扩展（非本版）：主机在同 step 上做重叠检测并广播软推开——仍不算全场权威动力。

### 6.4 代理与自车同格

必须使用 **T-A**（§2.5），保证代理 step 与自车模拟 step 一致，避免「代理超前/落后一整步」造成的假碰撞。

代理位姿 = `sim.pose − corr`（§5.2），与自车同 tick。

---

## 7. 记分（主机）

### 7.1 数据来源

- 输入：`scoreRing`（各车 CarReport 的短环）+ `latest`
- 在 **step 轴** 上单调处理（同 step 冲突：取该 seat 更新的 report）

### 7.2 算法要点

| 项 | 规则 |
|---|---|
| 过线 | 位置投影/弧长回绕（与单机 `UpdateRace` 同一几何），以 **车主上报状态** 为准 |
| 圈数 | 主机维护 `lap[seat]`，过线 ++ |
| 名次 | 按 `progress = lap + d/total` 排序 |
| 完赛 | `lap >= rules.laps` → `finished`，发 `PlayerFinished` |
| 全员完赛或主机 `End` | `RaceEnd` |
| 正式成绩 | **仅主机**；客户端 HUD 镜像事件 |
| `lapHint` | 可忽略 |

### 7.3 记分缓冲深度

- 保留最近 `score_window_ms`（默认 **1000 ms**）的 report 或每 seat 最近 K 条（K=32）
- **不** 用于向客户端同步历史
- 用于：过线在两次 report 之间时的插值判断（用 step 线性插位置即可）

过线时刻用**车主上报的 step 标签插值**，不用到达时刻；终点线位于直道时曲率≈0，60 Hz 采样插值误差毫米级，名次判定足够。

### 7.4 事件（可靠通道）

`LapComplete` · `PlayerFinished` · `RaceEnd` · `PeerLeft` · `Restart` · `SessionEnd` · `CarRecovered`（若启用本地复位上报）· `PartDamaged`（可选，来自车主上报的损伤摘要）

---

## 8. 会话状态机

### 8.1 相位

```text
Host:   Idle → Advertising → Lobby → Loading → Countdown → Racing → Results → Lobby
Client: Idle → Searching  → Joining → Lobby → Loading → Countdown → Racing → Results
```

- `phase` 仅主机写；客户端镜像  
- Racing 期拒绝 `Hello`  
- 比赛中 ESC = 离开房间（不暂停）  
- 重开仅主机  
- 客户端收到 `Restart` / `PeerLeft` 时**清空全部 remote 状态**（`R`、`heldInput`、`corr`）。`Restart` 是可靠有序事件，清空即可，不新增 `raceGen` 字段。

### 8.2 开赛序列

```text
Host:
  FreezeRoster()
  FillRules()
  startStep = hostStep + countdown_steps   // startStep ≡ 绿灯
  Broadcast RaceStart{rules, startStep, hostStep}
  phase = Countdown

Client:
  收 RaceStart → 应用 rules → 本地 Build
  倒计时显示区间 [startStep − countdown_steps, startStep)
  hostStep >= startStep → Racing
```

倒计时秒数 = `(startStep − hostStep) × dt`。

**删除**：「epoch 已建立或此处刷新 hostStep」一句。

### 8.3 进房与纪元

| 步骤 | 内容 |
|---|---|
| 1 | 发现 → `Hello` |
| 2 | 主机 `Welcome{seat, rules, hostStep, map, sessionId}` |
| 3 | 客户端本地 `step` 初值 = `Welcome.hostStep`；之后由 §2.3 积分计数推进 |
| 4 | 大厅 `LobbyUpdate` |
| 5 | 开赛见 §8.2 |

**删除**：`baseStep = hostStepH + rtt/2/dt` 估算、周期对时算法、`ToleranceSteps` 纠偏。

---

## 9. 协议消息总表

| ID | 名称 | 方向 | 通道 | 频率 | 载荷要点 |
|---|---|---|---|---|---|
| 0x10 | `CarReport` | C→H | 0 unseq-seq | net_hz | seat, step, state, input, inputSeq, **contact** |
| 0x20 | `WorldFull` | H→C | **1 rel** | full_hz / 事件 | hostStep, phase, 全车 latest |
| 0x21 | `WorldDelta` | H→C | 0 seq | net_hz | hostStep, 更新车 latest |
| 0x30 | `TimeSync` | H→C | 0 | 可选诊断 | hostStep, epoch（**降级为诊断，不用于纠偏**） |
| 0x40 | `Hello` | C→H | 1 rel | 一次 | buildSig, mapHash, name, playerId |
| 0x41 | `Welcome` | H→C | 1 rel | 一次 | seat, rules, hostStep, map, sessionId |
| 0x42 | `Reject` | H→C | 1 rel | 一次 | reason |
| 0x43 | `LobbyUpdate` | H→C | 1 rel | 变化 | 名单 |
| 0x50 | `RaceStart` | H→C | 1 rel | 每场 | rules, startStep, hostStep |
| 0x51 | `LapComplete` | H→C | 1 rel | 事件 | seat, lap, timeMs |
| 0x52 | `PlayerFinished` | H→C | 1 rel | 事件 | seat, position, timeMs |
| 0x53 | `RaceEnd` | H→C | 1 rel | 每场 | entries[] |
| 0x54 | `PeerLeft` | H→C | 1 rel | 事件 | peerId |
| 0x55 | `SessionEnd` | H→C | 1 rel | 一次 | reason |
| 0x56 | `Restart` | H→C | 1 rel | 事件 | startStep, hostStep |
| 0x58 | `Bye` | C→H | 1 rel | 一次 | — |
| 0x59 | `Ping` / `Pong` | C↔H | 0 | 可选 | 诊断 RTT |
| 0x5A | `RequestFull` | C→H | 1 rel | 事件 | 请求 Full（某 seat 锚超 `stale_ms` 未更新） |

发现层（独立 UDP）：沿用 ANNOUNCE / QUERY，端口段 + 组播（与 v4 发现兼容可复用实现，**语义上与本状态机独立**）。

### 9.1 位序与尺寸

- 小端，LSB-first  
- 定长优先；`static_assert` 尺寸  
- `protoVer` 单调，不兼容则 `Reject(ProtocolMismatch)`  
- 单包 ≤ 1200 B  
- `static_assert(sizeof(最大 WorldFull 包) ≤ 1200)`；`static_assert(sizeof(CarReport) ≤ 200)`。

### 9.2 身份与座位

- `playerId = FNV1a64(规范化名)`（可沿用 `identity.h`）  
- `seat` = 花名册按 `playerId` 升序；开赛 `FreezeRoster` 后不变  
- 同名/同 id → `Reject(DuplicatePeer)`  
- 车与 seat 绑定；网格 `GridPose(track, seat)` 双端同式  

---

## 10. 异常与超时

| 场景 | 处理 |
|---|---|
| 某车 `CarReport` 断流 > `stale_ms`（300） | 油门按 `exp` 衰减继续积分（coast），代理转**无碰撞幽灵** + 角标；`PeerLeft` 立即移除代理 |
| 客户端收 World 断流 > 3 s | 提示不稳定；自车仍可本地开 |
| 主机消失 | 回主菜单 |
| 上报 step 旧于 latest | 丢弃 |
| 地图/构建/版本不符 | `Reject` |
| 中途 `Hello` | 拒绝（Racing/Results） |

**删除**：冻结最后位姿、`>3 s 他人冻结`。

**理由**：83 m/s 的车冻结 = 向所有人的物理世界注入一堵 `mass=0` 的墙，一次 250 ms 抖动毁掉整场。coast 更简单且不造墙。

---

## 11. 线程与主机内部分工（实现约束）

| 线程 | 职责 |
|---|---|
| 主线程 | 渲染、输入 Consume、ENet Poll、`CarReport` 发送、World 接收 |
| 仿真线程 | **跑全场一个 `world`**（自车 + 他车代理，均为同构动态体）；锚经双缓冲传入；**不调用 `SetTransform`** |
| （无） | 主机角色 **禁止** 全场权威物理线程 |

数据邮箱：

- 输入：主线程 → 仿真线程（现有 `PlayerIntent` 模式可复用）  
- 状态：仿真线程 → 主线程（三缓冲快照）  
- 网络：主线程独占 `ITransport`  

主机角色与客户端角色可同进程：主机逻辑在主线程网络层，**不** 调用全场权威 `StepPhysics`。

---

## 12. 配置 `[net]`

| 键 | 默认 | 说明 |
|---|---|---|
| `enable` | true | |
| `player_name` | "" | |
| `room_code` | 0 | |
| `game_port` | 51230 | 起 8 个端口；整段不可用时退到 39780 起的同宽段（ADR-07b） |
| `discovery_port` | 51238 | 起 8 个端口；整段不可用时退到 39788 起的同宽段（ADR-07b） |
| `discovery_port_span` | 8 | 两个段共用这个宽度 |
| `discovery_multicast` | true | |
| `max_players` | 8 | |
| `net_hz` | 120 | 上行=转发统一频率 |
| `stale_ms` | 300 | 断流后转幽灵 |
| `corr_tau_ms` | 120 | 软纠偏时间常数（手感单点，重点调） |
| `verify_eps` | 0.05 | 转移校验阈值（可按速度分级） |
| `kContactRunMax` | 5 | contact 连续豁免上限 |
| `full_hz` | 1 | Full 兜底 |
| `autostart_race` | false | |

**删除**：`report_hz`、`world_hz`、`snapshot_hz`、`timesync_hz`、`tolerance_steps`、`max_extrap_steps`、`input_gap_steps`、`score_window_ms`（记分环深度可为常量或保留实现局部常量，不进玩家旋钮）。

**派生量**（禁止独立配置）：`spr = hz / net_hz`、`kCatchupMax = hz / 10`。

`[physics] hz` 仍为物理步进；开赛后与 `rules` 一致。

---

## 13. 与单机 / AI 模式的关系

| 模式 | 自车 | 他车 | 网络 |
|---|---|---|---|
| 单机 | 本地 | AI 本地 | 无 |
| 联机客户端 | 本地（车主） | 同构动态体 + 连续积分/纠偏 | 本协议 |
| 联机主机电脑上的客户端 | 本地 | 同构动态体 + 连续积分/纠偏 | 本协议 |
| 主机服务 | 无 | 无 | 仅状态/校验/记分/分发 |

**「所有车都是自己处理油门刹车」** 在联机里 = 每个 seat 的车主处理自己的输入；AI 模式 = 本地 AI 写同一 `CarInput`。协议层统一为「谁的车谁上报」。

---

## 14. 验收标准

| ID | 标准 |
|---|---|
| N1 | 自车操控与同设置单机无感差异（无网络回滚路径） |
| N2 | 重锚位姿跳变 p95 ≤ 0.05 m/帧；输入覆盖率 ≥ 85%；断流不产生静止碰撞代理 |
| N3 | **主机角色模块内**全场权威物理调用计数 = 0（`verify_eps` 关闭时校验调用亦为 0） |
| N4 | 满房 60 s 无掉线；Full 1 Hz 可靠兜底与 Delta 交错下状态收敛 |
| N5 | 圈速/名次/完赛与主机记分一致；客户端不产生第二套正式成绩 |
| N6 | `--net-selftest`：编解码、step 新旧、补步、记分过线 0 失败 |
| N7 | 他车代理被撞后 **≤ 3×corr_tau_ms（360 ms）** 内位置误差收敛到 ≤ 0.3 m；两车并排 2 s 后两端位置差 ≤ 1.0 m |
| N8 | ① 主机角色全场权威物理 = 0；② 8 车客户端仿真线程 ≤ 2.0 ms/帧 p95 |
| N9 | 转移校验：注入速度/瞬移/参数篡改 100% 标记；合法输入 0 误报 |

---

## 15. 实施切片

| 切片 | 内容 | 门禁 |
|---|---|---|
| S0 | 废弃 v4 会话/预测/插值路径的引用边界（可并行保留旧代码至 S4） | 编译隔离 |
| S1 | `step` 纪元 + Hello/Welcome + 发现复用 | selftest 握手 |
| S2 | `CarReport` + 主机 latest + `WorldFull/Delta` | 双进程 loopback 状态收敛 |
| S3 | 客户端连续积分 + 软纠偏 + 同构代理 + T-A | 视觉/日志误差 |
| S4 | 记分环 + 事件 + 开赛状态机 | 圈速对账 |
| S5 | 超时/角标/配置/转移校验/文档回写 README | N1–N9 |

**落地分组（可并行）**：

| 组 | 内容 | 依赖 |
|---|---|---|
| A 协议/语义 | R3 输入保持、R4 统一频率、R5 step 计数、R7 定点 | 可先行 |
| B 物理统一 | R1 同构代理、R2 连续积分+软纠偏、R6 coast | 依赖组 A |
| C 主机/记分 | R8 转移校验、R9 开赛语义、Restart 清空 | 可与组 B 并行 |
| D 收尾 | Full 可靠通道、验收改写、配置精简、文档回写 | 依赖前三组 |

**组 A 必须先于其余三组**：R3 输入保持是 R2 精确复现与 R8 校验的共同前提。

---

## 16. 决策摘要（本版）

| 决策 | 结论 |
|---|---|
| 权威结构 | **车主权威物理 + 主机权威状态**；主机含轻量转移校验（不产生权威状态） |
| 主机是否算物理 | **否**（权威物理）；允许 §4.4 校验重算 |
| 主机机上的客户端 | **普通客户端，只算自车** |
| 时间轴 | **积分计数 `step` + 开房纪元初值**；外推/纠偏不用墙钟、不用对时纠偏 |
| 他车显示 | 保持帧连续积分 + 软纠偏（位置 + 限幅速度） |
| 他车碰撞 | 同构动态体，双方都拿冲量，不做跨机冲量对账 |
| 主机历史 | **不参与联机同步**；仅记分短环 |
| 成绩 | **仅主机记分** |
| 反作弊 | 轻量转移校验（§4.4），非行为级信任面 |
| 与 v4 | **铲平重做**；不在 v4 回滚/插值上继续修补 |

---

## 17. 开放参数

1. ~~CarReport 频率/全量~~ → **拍板：`net_hz=120`，每 report 带完整 state + contact bit。**
2. ~~位置编码~~ → **拍板：定点。**
3. ~~WorldDelta 合并窗口~~ → **删除，统一 `net_hz` 转发。**
4. ~~倒计时以 hostStep 边沿~~ → **拍板：`startStep` ≡ 绿灯，以 `hostStep` 边沿为准。**
5. ~~外推用完全相同 world.Step 还是简化~~ → **拍板：同构单车积分（`VehicleStep`），静态赛道。**

剩余唯一开放项：`corr_tau_ms` 手感调参（建议 100–150 ms 起调）。

---

## 删除 / 新增 / 保留清单

**删除**：`kinematic` 代理、`SetTransform`、`mass=0`、每 tick 重推循环、`anchors` 环、`inputsAfter`、`dirtyMask`、合并窗口、冻结分支、step 纠偏、`tolerance`、周期对时、`input_gap_steps`、`max_extrap_steps`、`report_hz`/`world_hz`/`snapshot_hz`/`timesync_hz`、f32 首版。

**新增（仅 4 处）**：§4.4 转移校验、`CarReport.contact` 1 bit、§3.2 计时器字段、`0x5A RequestFull`。

**保留不动**：车主权威 + 主机状态权威、主机不裁决冲量、`scoreRing` 不分发、仅主机记分、T-A、u32 回绕差分、发现/握手/座位、非目标里的中途加入/lockstep/亚 tick、§7.3 插值。

---

*本文是 v5.2 的唯一设计真源。实施偏离本文时必须先改本文再改代码。*
