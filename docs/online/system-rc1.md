# 联机系统设计 · RC1-patch2（车主权威 + 主机状态权威）

状态：**设计定稿（未实施）** · 谱系：v5 → v5.2 → **RC1-patch2** · 另案：[system-rc2.md](system-rc2.md)

> **一句话**：每辆车由车主本地模拟并上报；主机**不算全场权威物理**，只做状态权威（latest + 记分 + 同频转发）+ 短窗转移校验；他车在客户端用「保持输入连续积分」演进，锚到达时 **物理硬贴权威、渲染用衰减偏移**，禁止第二套物理位姿。
>
> **复杂度预算**：一个 `VehicleStep`、一个 `world`、一个转发循环、一个校验纯函数。拒绝：跨机冲量对账、全场 lockstep、输入冗余环、运行时自适应延迟、渲染用 corr 反推物理。

**精修记录（三轮，仅设计）**

| 轮次 | 找到的问题 | 处置 |
|---|---|---|
| R1 | §5.2 `proxy = R − corr` 且 `corr = R_old − T`、`R := T` ⇒ 位姿变成 `2T − R_old`（关于 T 反射） | 改为：**物理恒为 R；渲染偏移 `viewOff` 加在 R 上**；锚到达 `R := T`，`viewOff := oldDrawn − T`，指数衰减 |
| R2 | 软偏移若进碰撞 = 双位姿；`|err|<0.25` 直接 `R:=T` 时残留 corr 双计；heldInput 采样网格未定义；absent 无编码；Restart 清 remote 不完整 | 碰撞/哈希类状态只用 R；小误差同样清 `viewOff` 并重算；`spr` 网格写死；World 带 `absent`；Restart 清 remote+本车比赛态 |
| R3 | 校验 `prev.input` 保持语义与车主不一致会误报；`catch-up` 用 `input_k` 超过 `spr` 步未定义；N8 仍写「主机权威物理=0」与 §4.4 校验重算表述打架；Full/Delta 是否带 contact 未定 | 校验与车主同为「每 `spr` 步采样保持」；超 `spr` 的补步继续用同一保持帧并文档化；N8 改为「权威全场物理=0 + 校验开关分离」；contact **不上 World**，只在 CarReport |

以下为三轮合并后的定稿。未列出的行为不得实现。

---

## 0. 范围

### 0.1 目标

| # | 目标 |
|---|---|
| G1 | 自车零网络进控制回路：本地输入立即进本地模拟，无回滚 |
| G2 | 他车：保持输入连续积分；锚到达后物理贴权威，渲染用衰减偏移；权威=车主锚 |
| G3 | 主机角色**不跑全场权威物理**（§4.4 校验重算除外，不产生权威状态） |
| G4 | 单一 `step` 轴（积分计数）；开房纪元；外推/补步不用墙钟 |
| G5 | 圈/名次/完赛 = 主机在 step 轴上对 latest 的纯函数 |
| G6 | 定长协议、ENet 双通道、发现握手完整、可 selftest |
| G7 | 局域网优先；无行为级反作弊；含 §4.4 轻量转移校验 |

### 0.2 非目标

| 非目标 | 说明 |
|---|---|
| 行为级/重型反作弊 | 不做；§4.4 只标记 SUSPECT，不覆盖车主 |
| 中途加入/重连 | 开赛后名单冻结 |
| 主机权威物理 / 全场 lockstep | 不做 |
| CS2 式亚 tick 命中 | 不做 |
| 手动 IP UI | 沿用发现+房码 |
| AI 混编联机 | 不做 |
| 墙钟进入补步/校验公式 | 禁止 |
| 渲染偏移写回物理 | 禁止（单物理位姿 = R） |

### 0.3 术语

| 术语 | 定义 |
|---|---|
| 主机 Host | 状态权威 + 记分 + 同频转发 + §4.4 校验；**无全场权威物理** |
| 客户端 Client | 含主机电脑上的客户端；只模拟自己的车 |
| 车主 Owner | `seat` 对应客户端，该车唯一作者 |
| `step` | `u32` 积分计数（§2.3）；回绕用有符号差 |
| 纪元 | 进房 `Welcome` 设一次 `step` 初值；**不是**绿灯 |
| 锚 Anchor | 某车在 `step=k` 的 `{state, input保持帧, contact}` |
| `heldInput` | 在 `k` 采样、`[k+1, k+spr]` 保持的输入帧 |
| `spr` | `hz / net_hz`（派生，禁止独立配置） |
| 物理位姿 `R` | 该车动态体状态；**碰撞与一切游戏逻辑只读 R** |
| 渲染偏移 `viewOff` | 加在绘制位姿上的指数衰减偏移；**不进物理** |
| 记分环 | 主机短窗，**不参与分发** |

---

## 1. 角色

```text
主机（无全场权威物理）
  latest[seat] · prevReport · 转发 · 记分 · §4.4 校验 · Full/Delta
        │ 状态+保持输入（同频）
        ▼
客户端 ×N（含主机机上的客户端）
  自车：完整动态体 R_self，本地输入
  他车：完整动态体 R_remote = 连续积分(heldInput)；锚到 → R:=T，viewOff 衰减
```

### 1.1 主机必须

| ID | 职责 |
|---|---|
| H1 | 监听、握手、FreezeRoster、开赛/Restart/结束 |
| H2 | 维护 `hostStep`（积分计数）；随 World/事件携带；**不改写客户端 step** |
| H3 | `latest` + `prevReport` + `contactRun` |
| H4 | 收 `CarReport`，§4.4 校验后更新 latest |
| H5 | **收到即转发**（不合并、无 dirtyMask） |
| H6 | 记分环 → 圈/名次/完赛 → 可靠事件 |
| H7 | 可靠：事件、名单、规则、**WorldFull**、Snapshot 应答 |
| H8 | §4.4 短窗转移校验；SUSPECT 只标记 |

### 1.2 主机禁止

| ID | 禁止 |
|---|---|
| H-x1 | 全场权威物理（`world.Step` 权威 / 写回 latest / 覆盖车主）；**允许** §4.4 无状态重算 |
| H-x2 | 用主机重算覆盖车主状态 |
| H-x3 | 把主机机客户端当第二权威 |

### 1.3 客户端必须

| ID | 职责 |
|---|---|
| C1 | `step` 初值 = `Welcome.hostStep`；此后仅 §2.3 积分推进 |
| C2 | 只模拟自车；输入立即生效；无网络回滚 |
| C3 | 每 `spr` 步（对齐 §3.1 网格）发 `CarReport`：state+保持输入+step+contact |
| C4 | 他车：连续积分 + 锚处理（§5）；**单物理位姿 R** |
| C5 | 他车 = 同构动态体，进同一 `world`；**禁止 SetTransform** |
| C6 | 成绩只镜像主机；本地不算正式名次 |
| C7 | 相位以主机为准 |

### 1.4 客户端禁止

| ID | 禁止 |
|---|---|
| C-x1 | 自车交给他人模拟 |
| C-x2 | 把 `viewOff` 写回 R 或当权威 |
| C-x3 | 本地成绩覆盖主机 |

---

## 2. 时间与 `step`

### 2.1 用 `step` 不用墙钟时间戳

`dt = 1/hz` 写入 `rules` 并进 `buildSig`。补步/新旧全是整数步差；墙钟只驱动 accumulator。

### 2.2 纪元

| 项 | 规则 |
|---|---|
| 初值 | 仅 `Welcome` 一次 |
| 发车 | `startStep ≡ 绿灯`；倒计时区间 `[startStep − countdown_steps, startStep)`；主机在 `green − C` 发 `RaceStart` |
| Restart | 新 `startStep`；**`step` 不归零**；清 remote + 本车比赛态（§8.1） |
| 再进房 | 新会话，`step` 从 0 |

### 2.3 积分推进（定稿）

```text
accumulator += wall_dt
while accumulator >= dt:
    step++
    world.Step(dt)          // 含全部动态体 R_*
    accumulator -= dt
```

- 删除：`floor((wall−epoch)/dt)`、`ToleranceSteps`、周期对表。
- `hostStep` 仅相位边沿/诊断；`TimeSync` 可选诊断；`Ping` 测 RTT。
- 卡顿后积分与墙钟标签分叉由本条消除；晶振差由 §5 软贴吸收。

### 2.4 回绕

`Newer(a,b) := (int32_t)(a-b) > 0`。禁止墙钟减法判新旧。

### 2.5 目标 tick（T-A）

绘制与逻辑网格 = 当前 `localStep` 同格。  
**物理碰撞用 R；绘制用 `R + viewOff`。** 禁止第三套位姿。

### 2.6 频率

| 流 | 默认 | 说明 |
|---|---|---|
| 本地物理 | `hz`（240） | 含全部动态体 |
| `CarReport` | `net_hz`（120） | 上行 |
| 转发 | `net_hz`（120） | 收到即发 |

`spr = hz/net_hz`（默认 2）。`net_hz` 入 `rules`，开赛锁死。

---

## 3. 数据模型

### 3.1 `CarReport`

| 字段 | 类型 | 说明 |
|---|---|---|
| protoVer, msgType | u8 | `0x10` |
| seat | u8 | |
| step | u32 | 完成该步后的状态对应步 |
| phase | u8 | 客户端视图，主机可校验 |
| state | §3.2 | 完整可恢复 |
| input | §3.3 | **k 采样、[k+1,k+spr] 保持**；车主积分同用此帧 |
| inputSeq | u16 | 单调 |
| lapHint | u8 | 非正式，可忽略 |
| contact | u8 | 1 bit：`[k−spr,k)` 是否动态接触；**仅校验用，不上 World** |

**采样网格（定稿）：**  
令 `k ≡ startStep (mod spr)` 或会话内 `k % spr == 0`（实现选一种，开赛写死）。每 `spr` 物理步采样一次真实输入，中间步复用。`CarReport` 只在这些 `k` 发出。

**语义：**

```text
state = 完成 step k 之后
input = heldInput_k，保持到 k+spr（含）
补步/校验从 S_k 起用 heldInput_k 连续 spr 步 → S_{k+spr}
```

### 3.2 `NetCarState`（定点，首版）

- 位置 i32 mm 或 i24 mm · 四元数最小三元组+符号（编码唯一）
- vel/angVel：i16 cm/s，**angVel 世界系**
- 每轮：grounded, compression/travel, slipRatio, slipAngle, omega, wear, temp（i8/u8）
- rpm, gear, ersCharge, drsActive, wingMode…
- **计时器：** 换挡 u8 · DRS 延迟 u8 · ERS 部署 u16  
- 单车 ≈66 B；7 车 Delta≈593 B < 1200

不传：几何/参数表 → `buildSig+mapHash`。

### 3.3 `NetInputFrame`

| 字段 | 类型 |
|---|---|
| throttle, brake | u8 |
| steer | i8 |
| buttons | u8 |
| drsPress, wingPress, overtakePress | **u16**（int16 差分一次） |

电平最新值优先；翻转量差分一次。

### 3.4 主机存储

```text
HostTable:
  hostStep
  perSeat:
    latest: { step, state, input, inputSeq, contact, recvWall, absent }
    prevReport: { step, state, input }
    contactRun: u8
  scoreRing[]          // 仅记分，不分发
  roster, rules, phase, startStep, ...
```

---

## 4. 主机数据面

### 4.1 收 `CarReport`

```text
on CarReport(r):
  if r.seat ∉ roster: drop
  if !Newer(r.step, latest[seat].step): drop
  §4.4 verify(r)
  latest[seat] = r; absent=false
  prevReport[seat] = r
  scoreRing.push(r)
  forward(r)            // 同频
```

### 4.2 分发

**WorldFull**（Reliable ch1）：进房、开赛、每 `full_hz`(1)、`RequestFull`。  
字段：`hostStep, phase, startStep, count, cars[] {seat,step,state,input,inputSeq,absent}`。

**WorldDelta**（ch0 UnreliableSequenced）：本转发点更新的 seat，同 latest 字段 + `hostStep`。  
**无 dirtyMask、无合并窗。**

| 条件 | 动作 | 通道 |
|---|---|---|
| 收到 report | 下一转发点发该车 | 0 seq |
| 进房/开赛/1 Hz/RequestFull | Full | **1 rel** |

`0x5A RequestFull`：某 seat 超 `stale_ms` 未更新。

**理由：** Full 与 Delta 同 ch0 会被 sequenced 盖掉；Full 必须可靠。

### 4.3 频率表

| 参数 | 默认 |
|---|---|
| hz | 240 |
| net_hz | 120 |
| full_hz | 1 |
| max_players | 8 |

### 4.4 短窗转移校验

```text
verify(r):
  prev = prevReport[seat]; if !prev: return
  S' = prev.state
  repeat spr: S' = VehicleStep(S', prev.input, dt)  // 静态赛道
  if r.contact==0 and |S'-r.state| > eps(v): mark SUSPECT
  if r.contact==1: contactRun++; if contactRun>kContactRunMax: force check
  else: contactRun=0
```

- 成本：8×120×spr≈1920 步/s  
- **不产生权威状态**  
- 能抓：瞬移/参数/输入伪造/hz 错配；抓不了：物理合法的坏输入  
- `kContactRunMax=5`；`eps` 按速度：&lt;20→0.02m，20–50→0.05m，&gt;50→0.10m（可先固定 0.05）  
- 前提：§3.1 保持语义 + §3.2 定点；**与车主保持网格一致，禁止另一套采样**

---

## 5. 他车：连续积分 + 锚硬贴 + 渲染偏移

### 5.1 每远端 seat

```text
RemoteCar:
  R           // 动态体完整状态（唯一物理位姿）
  heldInput
  viewOff { pos, vel }   // 仅绘制：drawn = R.pose + viewOff.pos
  lastAnchorStep
```

无 anchors 环、无 inputsAfter。

### 5.2 每本地物理步

```text
R = VehicleStep(R, heldInput, dt)     // 含静态赛道；动态车在同 world 真实接触
viewOff.pos *= exp(-dt/tau)
viewOff.vel *= exp(-dt/tau)
// 绘制：R.pose + viewOff.pos；碰撞：只用 R
```

### 5.3 收锚 `(k, S_k, input_k)`

```text
heldInput = input_k
if localStep - k > kCatchupMax:          // hz/10 派生
    R = S_k
    viewOff = {0,0}                       // 接受一次绘制跳变
    return
T = S_k
repeat (localStep - k): T = VehicleStep(T, input_k, dt)  // 超 spr 仍用该保持帧
// 物理硬贴：
oldDrawn = R.pose + viewOff.pos
R = T
viewOff.pos = clamp(oldDrawn - T.pose, ±2.5m)
viewOff.vel = clamp((oldDrawnVel - T.vel) * kVel, ±velCorrMax)  // kVel=0.3, max=5
if |oldDrawn - T.pose| < 0.05m: viewOff = {0,0}   // 小误差直接对齐，防双计
```

**定稿要点（修 R1/R2）：**

1. **碰撞/游戏逻辑永远读 R，永不读 viewOff。**  
2. `viewOff` 只进绘制。  
3. 锚到达时 R **硬贴** T（不是软贴）；平滑只发生在绘制。  
4. 小误差清零 viewOff，避免残留偏移叠加。

参数：`tau=corr_tau_ms`（默认 120，100–150 起调）；`kCatchupMax=hz/10`。

### 5.4 输入缺失

| 情况 | 策略 |
|---|---|
| 锚未到 | 维持 `heldInput` |
| 断流 > `stale_ms`(300) | §10 coast+幽灵 |

无 `kMaxInputGapSteps` 冻结分支。

### 5.5 删除

每 tick 从锚重推、`kMaxExtrapSteps`、`kAnchorStaleSteps`、`SetTransform`、corr 写回物理。

---

## 6. 碰撞

### 6.1 结构

| 对象 | 处理 |
|---|---|
| 自车 | 动态体，车主权威 |
| 他车 | **同构动态体**（同质量碰撞体），`allowSleep=false`；输入=heldInput；状态=R |
| 赛道 | 静态，全员参与 |

他车之间真实互撞。禁止 mass=0/kinematic/SetTransform。

### 6.2 接触

1. 双方「真值自车 × 预测他车」→ 两边都得冲量，结构互易。  
2. 不做跨机冲量对账。  
3. 被本地撞偏的 R 不写回；下一锚硬贴车主状态；绘制偏移吸收跳变。

### 6.3 主机

不裁决冲量；只认 latest。

### 6.4 同格

T-A；绘制与逻辑同 `localStep` 网格。

---

## 7. 记分

- 源：`scoreRing` + `latest`，按 step 单调。  
- 过线：弧长回绕，**车主上报状态**；过线时刻用 **step 标签线性插值**（非到达时刻）。  
- 圈/名次/完赛仅主机；`lapHint` 可忽略。  
- 环深 `score_window_ms=1000` 或每 seat K=32（实现局部常量，不进玩家旋钮）。  
- 事件可靠：LapComplete, PlayerFinished, RaceEnd, PeerLeft, Restart, SessionEnd, 可选 CarRecovered/PartDamaged。

---

## 8. 会话

### 8.1 相位

```text
Host:   Idle→Advertising→Lobby→Loading→Countdown→Racing→Results→Lobby
Client: Idle→Searching→Joining→Lobby→Loading→Countdown→Racing→Results
```

- phase 仅主机写；Racing 拒 Hello；ESC=离开。  
- **Restart / PeerLeft：客户端清空全部 remote（R, heldInput, viewOff）并重置本车比赛态（圈/计时/格位）。** 不新增 raceGen 字段。

### 8.2 开赛

```text
Host:
  FreezeRoster(); FillRules()
  startStep = hostStep + countdown_steps    // ≡ 绿灯
  Broadcast RaceStart{rules, startStep, hostStep}
  phase = Countdown
Client:
  应用 rules → Build
  显示 [startStep−countdown_steps, startStep)
  hostStep >= startStep → Racing
```

倒计时秒 = `(startStep−hostStep)×dt`。**禁止**此处刷新/重置 hostStep 纪元。

### 8.3 进房

| 步 | 内容 |
|---|---|
| 1 | Hello |
| 2 | Welcome{seat, rules, hostStep, map, sessionId} |
| 3 | 本地 step 初值 = Welcome.hostStep |
| 4 | LobbyUpdate |
| 5 | 开赛 §8.2 |

无 RTT→step 估算、无周期对时、无 Tolerance。

---

## 9. 协议

| ID | 名称 | 向 | 通道 | 频率 | 载荷 |
|---|---|---|---|---|---|
| 0x10 | CarReport | C→H | 0 seq | net_hz | seat,step,state,input,inputSeq,contact |
| 0x20 | WorldFull | H→C | **1 rel** | 1Hz/事件 | hostStep,phase,startStep,全车 latest(含 absent) |
| 0x21 | WorldDelta | H→C | 0 seq | net_hz | hostStep, 更新车 |
| 0x30 | TimeSync | H→C | 0 | 可选 | hostStep（诊断） |
| 0x40–0x43 | Hello/Welcome/Reject/LobbyUpdate | | 1 rel | | 同 v5 语义 |
| 0x50–0x56 | RaceStart…Restart | H→C | 1 rel | | startStep 等 |
| 0x58 | Bye | C→H | 1 rel | | |
| 0x59 | Ping/Pong | | 0 | 可选 | RTT |
| 0x5A | RequestFull | C→H | 1 rel | 事件 | |

发现：独立 UDP，端口段+组播（与状态机独立）。

### 9.1 尺寸

小端 LSB-first；定长；`static_assert(WorldFull≤1200)`；`static_assert(CarReport≤200)`；`protoVer` 不兼容 → Reject。

### 9.2 身份座位

`playerId=FNV1a64(name)`；seat=花名册序；Freeze 后不变；同 id → DuplicatePeer；`GridPose(track,seat)` 双端同式。

---

## 10. 异常

| 场景 | 处理 |
|---|---|
| CarReport 断流 > stale_ms(300) | 主机 latest.absent=true 并广播；客户端 coast（油门 exp 衰减）+ **无碰撞幽灵** + 角标 |
| PeerLeft | 立即移除代理；清 remote |
| World 断流 > 3s | 提示；自车可继续 |
| 主机消失 | 回主菜单 |
| 旧 step report | 丢弃 |
| 版本/地图不符 | Reject |
| 中途 Hello | 拒绝 |

**禁止**冻结静止碰撞墙。

---

## 11. 线程

| 线程 | 职责 |
|---|---|
| 主线程 | 渲染、输入、ENet、收发 |
| 仿真线程 | **一个 world**：自车+他车动态体；锚经双缓冲；**无 SetTransform** |
| 主机角色 | 主线程网络层；**禁止**全场权威 StepPhysics |

邮箱：输入 主→仿；状态 仿→主（三缓冲）；网络主线程独占。

---

## 12. 配置 `[net]`

| 键 | 默认 |
|---|---|
| enable, player_name, room_code, game_port, discovery_* | 同前 |
| max_players | 8 |
| net_hz | 120 |
| stale_ms | 300 |
| corr_tau_ms | 120 |
| verify_eps | 0.05 |
| kContactRunMax | 5 |
| full_hz | 1 |
| autostart_race | false |

**派生（禁配）：** `spr=hz/net_hz`，`kCatchupMax=hz/10`。  
**删除：** report_hz, world_hz, snapshot_hz, timesync_hz, tolerance_steps, max_extrap_steps, input_gap_steps。  
`[physics] hz` 入 rules 与 `buildSig`。

---

## 13. 单机 / AI

| 模式 | 自车 | 他车 | 网 |
|---|---|---|---|
| 单机 | 本地 | AI 本地 | 无 |
| 联机 | 本地 | 同构+积分/硬贴 | 本协议 |
| 主机机客户端 | 本地 | 同上 | 本协议 |
| 主机服务 | — | — | 状态/校验/记分/分发 |

「谁的车谁上报」；AI 写同一 `CarInput`。

---

## 14. 验收

| ID | 标准 |
|---|---|
| N1 | 自车与同设置单机无感差（无网络回滚） |
| N2 | 锚后绘制跳变 p95 ≤ 0.05 m/帧（viewOff 吸收）；输入覆盖 ≥85%；断流无静止墙 |
| N3 | 主机角色：全场权威物理调用 = 0；`verify_eps` 关时校验调用亦 0 |
| N4 | 满房 60s 无掉线；1 Hz Full 可靠与 Delta 交错收敛 |
| N5 | 圈/名次/完赛 = 主机记分；无第二套正式成绩 |
| N6 | selftest：编解码、step 新旧、补步、记分、**viewOff 不进物理** 断言 |
| N7 | 撞他车后 ≤3×tau(360ms) 绘制误差 ≤0.3m；并排 2s 两端 R 位置差 ≤1.0m |
| N8 | ① 主机权威全场物理=0；② 8 车客户端仿真 p95 ≤ 2.0 ms/帧；③ 校验开关分离计量 |
| N9 | 注入瞬移/改参 100% SUSPECT；合法 0 误报；**SUSPECT 不改变 latest** |

---

## 15. 实施切片（设计序，不落地）

| 切片 | 内容 |
|---|---|
| S0 | 与 v4 路径编译隔离 |
| S1 | step 纪元 + Hello/Welcome + 发现 |
| S2 | CarReport + latest + Full/Delta |
| S3 | 连续积分 + R 硬贴 + viewOff（仅绘制）+ 同构动态体 |
| S4 | 记分 + 事件 + 开赛/Restart |
| S5 | absent/coast + §4.4 + 配置 + 验收 N1–N9 |

**分组：** A 协议语义（保持输入/频率/step/定点）→ B 物理（同构+积分+viewOff）∥ C 主机（校验/开赛/Restart）→ D 收尾。A 先行。

---

## 16. 决策摘要

| 项 | 结论 |
|---|---|
| 权威 | 车主物理 + 主机状态；校验不产生权威 |
| 主机算物理 | 否（权威）；允许 §4.4 |
| 时间 | 积分 step；无对时纠偏 |
| 他车 | 连续积分；锚硬贴 R；viewOff 仅绘制 |
| 碰撞 | 同构动态体；互易；不跨机对账 |
| 历史 | 不分发；仅记分 |
| 成绩 | 仅主机 |
| 反作弊 | §4.4 轻量；非行为级 |
| 与 v4 | 铲平 |

---

## 17. 开放项

已拍板：`net_hz=120` 全量 state+contact；定点；无合并窗；`startStep≡绿灯`；`VehicleStep`+静态赛道。  

**唯一开放：** `corr_tau_ms` 手感（100–150 起调）。

---

## 删除 / 新增 / 保留

**删除：** kinematic、SetTransform、mass=0、每 tick 重推、anchors 环、inputsAfter、dirtyMask、合并窗、冻结墙、step 纠偏、tolerance、周期对时、双位姿 corr、contact 上 World。

**新增相对 v5 原稿：** §4.4、contact bit、计时器字段、RequestFull、absent、**viewOff 与 R 分离（修 R1）**、采样网格（修 R2/R3）。

**保留：** 车主+状态权威、不裁决冲量、scoreRing 不分发、仅主机记分、T-A、回绕差分、发现握手座位、中途加入/lockstep/亚 tick 非目标、step 插值记分。

---

*RC1-patch2 为本谱系唯一设计真源。偏离须先改本文。*
