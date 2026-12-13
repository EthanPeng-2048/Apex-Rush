# 联机系统设计 · RC2-patch0（输入链 / Step / Fold / Hash）

状态：**设计定稿（未实施）** · 谱系：链模型提案 → **RC2-patch0** · 另案：[system-rc1.md](system-rc1.md)

> **四个词**
>
> | 词 | 定义 |
> |---|---|
> | `Input` | 某座位在某步的**电平**（油门/刹车/转向/目标档/DRS/ERS 等）。无沿、无计数器。缺包唯一猜测 =「再交一次上一帧电平」。 |
> | `Step` | **主机**计数。`close` 之前不可变；每座位恰一条 `Input`。 |
> | `Fold` | `World(k) = WorldStep(World(k−1), Input[k])`。碰撞、尾流、圈数、完赛都在这一步，无旁路系统。 |
> | `Hash` | `Hash(k) = H(Hash(k−1), Input[k])` 再混入世界**量化**姿态。提交名。相同 ⇒ 世界相同。 |
>
> **一句话**：线上热路径只复制输入链，不传权威车态；工作副本 = checkout(已关闭 tip) + Fold 投机尾；猜错 = 丢副本、从快照重 Fold。git 提交/工作区；无第二位姿、无纠偏。
>
> **复杂度预算**：一个 `WorldStep`、一个关闭循环、一个 Hash、一个快照 pack。拒绝：输入可靠通道、运行时自适应 D、corr/插值藏跳变、状态包当权威、第二种物理。

**精修记录（三轮，仅设计）**

| 轮次 | 找到的问题 | 处置 |
|---|---|---|
| R1 | `D` 用 RTT 与单向两套公式；「收齐才关」会成第二时钟；无 Input 字节/MTU；交互距离未含尾流；子步未进 `buildSig`；缺 Restart/absent；N8 仍写主机不算物理 | 统一 D；**定时关+缺省填上一正式电平**；Input/row/尾深入头+断言；`R_interact≥尾流`；子步进身份；补 Restart/absent；N8=Fold 预算 |
| R2 | 8 步尾×8 车带宽未算；Hash 1s 才一次裸奔久；「远车不进约束岛」会禁碰撞；目标步用哪个 close 未写；结束/再赛未写；欢迎包缺 close/D/hz | 带宽表；Hash 随包或 ≤8 步；岛=接触图确定性构建；目标步=**已收最新 close+D**；终局冻结策略；Welcome/RaceStart 带全头部 |
| R3 | 本地每步 SaveWorld 成本；单折与尾流仍可能静默分叉；进房测 RTT 与 D 关系；子步数默认未钉；投机接触跳变与官方成绩边界 | 快照预算；单折条件写死「整脏段全程出 R_interact，否则整段 Fold 或 checkout」；进房公式；`substeps=2` 默认入头；**绘制=工作副本；官方=仅已关闭** |

以下为三轮合并定稿。

---

## 0. 范围

### 0.1 目标

| # | 目标 |
|---|---|
| G1 | 自车手感：净空下他人输入不改自车字节；重 Fold 后自车不动 |
| G2 | 轮对轮：接触只发生在同链同步；投机错了关闭时丢弃 |
| G3 | 无外推公式：猜的是电平，走的仍是 `WorldStep` |
| G4 | 无双位姿、无 corr、无幽灵墙 |
| G5 | 客户端不发位置、不拥有时钟；改显示改不了链 |
| G6 | 圈/名次/完赛 = 已关闭步上世界的纯函数 |
| G7 | 回放/观战 = 同链再 Fold |
| G8 | 局域网与公网同一份代码，只改头部 `hz`/`D` |
| G9 | 准入门：双机同构建 60s 逐步 Hash 全等，否则停 |

### 0.2 非目标

| 非目标 | 说明 |
|---|---|
| 输入可靠通道 | 禁止；用冗余尾 |
| 运行时自适应 D / 第二时钟 | 禁止 |
| corr / 插值 / 网格偏移藏跳变 | 禁止（会重生长双位姿） |
| 状态包当第二权威 | 快照仅 pack |
| 防房主改链 | 换专用服，客户端代码不动 |
| 行为级反作弊 / 防「合法坏输入」 | 不做 |
| 中途加入 | 不做 |
| 客户端发送位置/速度 | 禁止 |

### 0.3 术语

| 术语 | 定义 |
|---|---|
| `close` | 已关闭的最大 step；`≤close` 不可变 |
| 关闭行 row | 该 step 全座位 `Input`（缺省=上一正式电平；absent 见 §5.4） |
| 工作副本 | checkout(快照@某关闭步) + 投机 Fold 尾；**唯一渲染源** |
| 投机尾 | 未关闭步：用「保持上一电平」当 `Input` 预测 |
| 脏步 | 工作副本用过的 `Input` 与关闭行不一致的最早 step |
| 快照 pack | 某关闭步完整可恢复车态 + `Hash`；可靠通道按需 |
| `R_interact` | 交互半径（碰撞外扩∪尾流/吸附），入 `rules`，开赛锁死 |

---

## 1. 拓扑与角色

```text
所有人（含房主客户端）──Input──▶ 主机
                                 定时 close
                                 广播关闭行（带 R_tail 冗余尾）
                                 每步 Fold（主机也只 Fold 链，无捷径）
                                 周期广播 Hash；可靠发 Snapshot pack
客户端：收行写入链 → 工作副本 Fold → 渲染；官方成绩只读已关闭步
```

| 角色 | 必须 | 禁止 |
|---|---|---|
| 主机 | 定时关步、填缺、广播、Fold、Hash、记分、发 pack | 等待收齐才关；本地捷径读未关闭步；把 pack 当权威 |
| 客户端 | 发电平、收行、Fold 工作副本、Hash 校验、按需拉 pack | 发位置；自造时钟；corr；读未关闭步当官方成绩 |

---

## 2. 头部（开赛写死，赛中不改）

| 字段 | 说明 |
|---|---|
| `hz` | 关闭步频（LAN 120 / 公网 60） |
| `substeps` | `WorldStep` 内部子步数（默认 **2**：60 Hz→轮胎 240 Hz；120 Hz 可为 1）。不上网、不产生第二步号；**入 buildSig** |
| `D` | 关闭延迟（步） |
| `R_tail` | 每数据报冗余尾深度（默认 **8**；MTU 不够则减，不改通道模型） |
| `startStep` | ≡ 绿灯 step |
| 名单 / `buildSig` / `map` / `protoVer` / `R_interact` | 身份与交互半径 |

**`buildSig` 至少含：** `hz, substeps, dt, 求解迭代, 车辆/赛道参数摘要, map, protoVer, D, R_tail, R_interact, startStep 规则`。任一不符 → Reject。

### 2.1 `D` 公式（定稿，修 R1）

```text
T_budget = 房间实测 max(单向时延)     // 或 max(RTT)/2，实现钉死一种
D_raw    = ceil(T_budget / dt) + D_margin    // D_margin 默认 1 步
D        = clamp(D_raw, D_min, D_max)
LAN: hz=120, D_min=2, D_max=2
WAN: hz=60,  D_min=2, D_max=6   // 6 步 @60Hz = 100ms
进房条件: T_budget + process_margin ≤ D_max * dt
```

- `D` 在 **RaceStart** 按当前花名册测得写入头部；大厅晚到者开赛前补测，不达标 Reject(RoomFull 或新 reason: RttBudget)。  
- **禁止**运行时改 `D`。  
- 不够就降 `hz` 或拒入，**不加插值层**。

### 2.2 目标步（修 R2）

客户端上行：`targetStep = close_latest_received + D`。  
`close_latest_received` = 已收到的最新关闭行 step，**不是**本地推算。

---

## 3. `Input` 与数据报

### 3.1 单座位 `Input`（电平）

| 字段 | 类型 | 说明 |
|---|---|---|
| throttle, brake | u8 | 0–255 |
| steer | i8 | |
| gear | i8 | 目标档（电平） |
| drs, ers, wing | bit | 电平；沿由两端从同一电平序列导出，**禁止** `WorldStep` 外再做边沿状态机 |
| absent | bit | 不在场 |
| 保留 | bits | 写 0 |

约 **6–8 B/座位**。

### 3.2 关闭行 row

`step u32` + `kMaxCars` 槽位（空位零填）≈ 4 + 8×8 = **68 B**。

### 3.3 输入数据报（ch0 UnreliableSequenced）

```text
protoVer, msgType=0x10
firstStep u32          // 尾中最旧行的 step
count u8 ≤ R_tail      // 行数，先旧后新
rows[count]            // 每行 step + 全座位 Input
```

**MTU：** `static_assert(4 + 2 + R_tail * row ≤ 1200)`。  
默认 `R_tail=8`：`≈ 4+2+8×68 = 550 B`，8 车安全；若行变大优先减 `R_tail`（4→3），**不**改可靠通道。

**冗余语义：** 每包带最近 `R_tail` 步；丢 1–2 包靠后续尾补齐；补不到的步由主机关闭时「上一正式电平」与客户端「保持上一电平」一致（见 §5.1）。

**迟到：** 目标步已 `close` → **作废**，不回写历史。

### 3.4 主机关闭算法（定时关，修 R1）

```text
// 主机每步一次，按固定步进，不 wait-for-all
row[s] = 收到的本步 Input[s]，否则 = 该座位上一正式 Input（absent 继承策略 §5.4）
commit(close+1, row)      // WorldFold + Hash
close++
broadcast(close, row)     // ch0，带 R_tail 尾
if close % hz == 0: 可靠或同包携带 Hash(close)
```

主机自己的 Input **同样走网络路径**，关闭前不读本地未关闭状态。

---

## 4. `Fold` 与 `Hash`

### 4.1 `WorldStep` 硬条件（准入）

| 条件 | 要求 |
|---|---|
| `dt` | 固定 = 1/hz |
| 子步 | 固定 `substeps`，仅内部 |
| 迭代序 | 座位号升序；禁无序容器 |
| 岛 | 接触图确定性构建（座位序稳定）；**禁止**「远车永不进同一岛」（那会禁碰撞） |
| 墙钟/线程时序/步内随机 | 禁止 |
| 快照外隐藏状态 | **禁止**（否则 Hash 必炸） |
| Hash 姿态 | 毫米 / cm·s⁻¹ 量化；模拟本身须稳到该量级 |

### 4.2 Hash

```text
Hash(k) = H(Hash(k−1), rows.Input[k])  // 输入链
        再混 world 在 k 的全量量化姿态   // 抓 Fold 分叉
```

广播节奏（修 R2）：**优先每关闭步随包带 32 B Hash**；若带宽紧，≤8 步一次。Hash 不符 → 拉 pack（§7）。

### 4.3 官方 vs 绘制（修 R3）

| 用途 | 数据源 |
|---|---|
| 渲染 / 本地碰撞预览 | **工作副本**（含投机） |
| 名次、完赛、Lap 事件 | **仅已关闭步** 的 World（主机算，客户端可本地对已关闭步复算作 HUD） |
| 回放 | 全链再 Fold |

投机接触的跳变 **只允许**出现在工作副本；**禁止**用偏移/插值藏起来。

---

## 5. 客户端循环

### 5.1 算法

```text
// 初始化
close = Welcome.close; step初值按头部；checkout 无则等 Full/Snapshot

// 每本地帧
把本地电平 → CarReport，target = close + D
收包：写入链（按 step 插入；重复用 Newer）
if 存在脏步（工作副本用过的 Input ≠ 关闭行）:
    restore(快照 @ 最早脏步−1)
    Fold(最早脏步 … 当前目标)     // 一帧内合并；超预算 → §5.3
else:
    Fold(推进一步)                // 投机：保持上一电平
渲染工作副本
```

**缺包保持：** 客户端对未收到的步用「上一电平」——与主机关闭填缺策略一致，单包丢失在下一包 `R_tail` 到达前不会永久分叉。

### 5.2 补步成本（诚实记账）

模拟电平 ⇒ 投机与关闭行几乎步步不同 ⇒ 常态：

```text
每关闭步 ≈ restore + Fold(D+1) 步量级
LAN D=2 → 约 3× 纯增量
```

这是模型成本，不是 bug。旋钮只有：`D`、`hz`、`WorldStep` 单步成本。  
**禁止**再加显示平滑层掩盖。

### 5.3 脏跨度预算（修 R3）

```text
budget = 每帧允许的 Fold 步数（实现常量，入设计附件）
if 脏跨度 > budget 或快照不足:
    拉 Snapshot(close_host) → checkout → Fold 到目标   // 仍是 Fold，只是用 pack
```

本地每关闭步 `SaveWorld`，只留最近 **D** 步（+1 余量可选）。  
`SaveWorld/RestoreWorld` 必须整世界可恢复（含子步内轮胎积分器等）；引擎门禁见 §9。

### 5.4 单折优化（修 R1/R3）

```text
可用条件（脏段 [a,b] 内每一时刻）:
  变更车与所有他车距离 > R_interact
  且 不与他车共享约束岛（含尾流耦合）
否则: 整段 Fold（或 checkout pack）

单折结果 Hash 必须等于整段 Fold —— 优化不是第二种物理
```

`R_interact` ≥ 碰撞外扩 ∪ 尾流/DRS 吸附半径；默认建议 25 m 量级，**开赛锁死**。  
F1 大部分时间在 `R_interact` 外，单折可用；弯心/尾流区走整段。

### 5.5 absent / 超时

| 项 | 规则 |
|---|---|
| 编码 | `Input.absent=1` |
| 超时 | 主机：该座位 `stale_ms`（默认 300）无合法上报 → 下一关闭行起 absent=1 |
| WorldStep(absent) | 油门 0、按策略放到轨道外/冻结出碰撞（实现一种，双端同式） |
| 恢复 | 上报恢复后，**下一关闭步**起正常电平；不补历史 |
| PeerLeft | 可靠事件改名单；链从下一关闭步 absent |

### 5.6 无幽灵静止墙

断流不冻结 `mass=0` 墙；absent 由 `WorldStep` 定义，且车仍在链上可被撞（按 §5.5 策略）。

---

## 6. 相位与开赛 / 重开

### 6.1 无相位状态机

```text
step < startStep:  WorldStep 忽略油门，锁发车格（输入仍收、仍进链）
step >= startStep: 读链全量输入
倒计时显示 = (startStep − close) × dt
```

`startStep ≡ 绿灯`。主机在 `green − countdown_steps` 发 `RaceStart`。

### 6.2 开赛

```text
Host: FreezeRoster; FillRules(含 hz,substeps,D,R_tail,R_interact,startStep)
      Broadcast RaceStart{rules 全头部, startStep, close, Hash 或 Full}
Client: Build；显示倒计时；close >= startStep → 开赛显示
```

### 6.3 Restart（修 R1）

```text
Host: startStep' = close + countdown_steps
      清比赛态于 Fold：step == startStep' 时用格位初值（或 startStep'−1 末态锁格）
      Broadcast Restart{startStep', close}
Client: 丢弃工作副本与本地快照；等新 Full/Snapshot；不重置 close
```

`step` **永不归零**（会话内）。  
结果页再开 = 同 Restart。

### 6.4 终局

全员 `finished`（已关闭步判定）或主机 End：  
- 可靠 `RaceEnd`；  
- **继续 close 与 Fold**（车可保持/出链），直到 SessionEnd；或主机停收新比赛输入——二选一：**定稿为继续 Fold，finished 车 `WorldStep` 保持完赛态**。  
官方成绩只读判定时的已关闭步。

---

## 7. 快照 pack（可靠通道唯一载荷之一）

| 项 | 规则 |
|---|---|
| 内容 | 某 `close=S` 的完整 `SaveWorld` + `Hash(S)` |
| 用途 | 追帧、Hash 不符、脏跨度超预算 |
| 不是 | 第二权威；只用于 checkout |
| 请求 | `0x5B RequestSnapshot{step?}`（缺省=主机最新 close）ch1 |
| 本地 | 每关闭步 Save，环深 D（+1） |
| 主机 | 可按需存最近 D 步或重放生成（实现选一，写死） |

`static_assert(pack ≤ 1200)`；超则分片可靠多包（仍是一次逻辑 pack）。

---

## 8. 记分与事件

- 主机对 **已关闭** World 做过线/圈/名次/完赛；**step 标签插值**，不读到达时刻、不读客户端 step。  
- 可靠事件：`LapComplete, PlayerFinished, RaceEnd, PeerLeft, Restart, SessionEnd`。  
- 客户端 HUD：镜像事件；本地预览可用已关闭步 Fold，**非正式**。

---

## 9. 协议总表

| ID | 名称 | 向 | 通道 | 说明 |
|---|---|---|---|---|
| 0x10 | InputRows | C→H | 0 seq | §3.3，带 R_tail 尾 |
| 0x11 | CloseRows | H→C | 0 seq | 关闭行广播，带 R_tail 尾 + 可选 Hash |
| 0x20 | Snapshot | H→C | **1 rel** | pack |
| 0x40–0x43 | Hello/Welcome/Reject/LobbyUpdate | | 1 rel | Welcome 含 close, hz, D, startStep(可后到), buildSig, map |
| 0x50 | RaceStart | H→C | 1 rel | 全头部 + startStep + close |
| 0x51–0x56 | Lap…Restart | H→C | 1 rel | |
| 0x58 | Bye | C→H | 1 rel | |
| 0x59 | Ping/Pong | | 0 | 测 RTT → 进房 D |
| 0x5A | RequestFull | C→H | 1 rel | 要 Close 全量重放窗或 Snapshot |
| 0x5B | RequestSnapshot | C→H | 1 rel | pack |

发现：独立 UDP（段+组播），与链语义独立。

### 9.1 身份

同 RC1：`playerId`、seat 花名册、Freeze 后不变、`GridPose(track,seat)`。

---

## 10. 异常

| 场景 | 处理 |
|---|---|
| 输入丢包 | 尾补齐；否则保持=主机填缺 |
| 迟到输入 | 作废 |
| Hash 不符 | Snapshot checkout → 重 Fold |
| World/Input 断流 > 3s | 提示；自车可继续投机；官方仍只认已关闭 |
| 主机消失 | 回菜单 |
| 版本/地图/D 预算不符 | Reject |
| 中途 Hello | 拒绝 |

---

## 11. 线程

| 线程 | 职责 |
|---|---|
| 主线程 | 渲染工作副本、输入采样、ENet |
| 仿真线程 | Fold/WorldStep、SaveWorld、Hash；**无第二 world** |
| 主机 Fold | 与客户端同一 `WorldStep` 代码路径 |

---

## 12. 配置（头部 + 少量本地）

**入 rules/头部（开赛锁死）：** `hz, substeps, D, R_tail, startStep, R_interact, buildSig, map, 名单`。

**本地 `[net]`：** `enable, player_name, room_code, game_port, discovery_*, max_players, stale_ms(300), full/空闲节流, autostart_race`。

**派生/禁配：** `dt=1/hz`；LAN/WAN 预设表见 §0 与 §2.1。

**删除：** corr_tau、verify_eps、tolerance、max_extrap、report/world/snapshot_hz、任何显示平滑键。

---

## 13. 局域网 / 公网

| | hz | D | substeps | 说明 |
|---|---|---|---|---|
| LAN | 120 | 2（≈16ms） | 1 或 2 | 输入常在折叠前已在链上，重折多为空操作或 1 步 |
| WAN | 60 | ceil(单向/dt)+1，≤6 | 2（轮胎 240） | 最坏约 D+1 步/帧重折；不够降 hz，不加插值 |

同一二进制、同一 `WorldStep`。

---

## 14. 带宽（默认 `R_tail=8`）

```text
row ≈ 68 B
下行/客户端 ≈ hz × (R_tail × row + 开销)
LAN 120×8×68 ≈ 65 KB/s + 包头
WAN 60×8×68 ≈ 33 KB/s
主机出口 ≈ × 客户端数（LAN 8 人 ≈ 0.5–0.7 MB/s，可接受）
Hash 32 B/步可忽略；Snapshot 仅按需
```

超预算：减 `R_tail` 或压 row，**不**改通道语义。

---

## 15. 准入门（硬停止）

```text
两台机器、同一构建、同一 60s 输入链：
  逐步 Hash 全等；任一不等 → 停，禁止边做边加纠偏
```

`WorldStep` 满足 §4.1；`SaveWorld` 无隐藏状态；量化与模拟同量级（mm / cm·s⁻¹）。

**同构建**要求写明：不同 CPU 仅允许在相同 exe + 相同 SSE2 基线且无 FTZ 差异时参与门禁；AVX2 包不得与基线包混测。

---

## 16. 验收

| ID | 标准 |
|---|---|
| N1 | 双机 60s Hash 全等（门禁） |
| N2 | LAN：输入覆盖；单包丢失靠尾自愈；无永久分叉 |
| N3 | 交互距离外单折 Hash = 整段 Fold；距离内走整段 |
| N4 | 官方名次/完赛只依赖已关闭步；与回放 Fold 一致 |
| N5 | 重 Fold 后净空自车状态字节不变（G1） |
| N6 | 投机接触取消/发生 → 一次跳变后两端同一已关闭事故；**无 corr** |
| N7 | absent 车可被撞、不造静止墙；恢复不补历史 |
| N8 | Fold 预算：8 车 LAN 单 Fold p95、含 D=2 重折帧预算达标（数值实现前定） |
| N9 | 房主输入也进链；无本地捷径（代码审查项） |
| N10 | selftest：行编译码、关闭填缺、迟到作废、Hash/pack 恢复 |

---

## 17. 已知唯一伤口（不修）

**交互距离内、链未关闭的步：** 工作副本可能先撞后被取消，或相反 → **一次跳变**，非持续拉扯。  
跳完两边是同一场事故。F1 大部分时间在 `R_interact` 外，跳变不发生。

**禁止**用网格偏移/渲染外推藏跳变。  
跳得难看 → 缩小 `D` 或提高 `hz`（同一旋钮族），仍不加第二套位姿。

---

## 18. 房主信任

听服务器的房主可改链，**本机制抓不到**。  
防房主 = 同一客户端代码 + 专用服务器进程；不加校验层。

「物理合法的坏输入」仍在信任边界外（与 RC1 §4.4 抓不到的同类）。

---

## 19. 决策摘要

| 项 | 结论 |
|---|---|
| 权威 | **输入链**；状态是 checkout，不是网上的东西 |
| 热路径 | 只复制链；不传权威车态 |
| 猜错 | 丢工作副本，从快照重 Fold |
| 关闭 | 定时关；缺省=上一正式电平；迟到作废 |
| D | 开赛写死；单向公式；超预算不进房 |
| 冗余 | R_tail 尾；无输入可靠通道 |
| 快照 | pack only；可靠按需 |
| 相位 | `step < startStep` 锁格；无状态机 |
| 他车优化 | 单折仅当全程出 `R_interact` 且不同岛；Hash 必等 |
| 与 RC1 | 二选一真源；禁止混用两套权威 |

---

## 20. 删除清单（对链提案）

**删除（重复实现）：** 锚环、软纠偏/viewOff、contact bit 校验、幽灵冻结、记分环作同步、客户端 step 时钟、状态热路径包、§4.4 转移校验（链模型不需要）、RequestFull 旧义并入 Snapshot/Close 重放。

**保留：** 四词模型、星型、定时关、8 级冗余（R_tail）、pack、LAN/WAN 表、准入 Hash 门禁、房主无捷径、伤口不藏。

---

*RC2-patch0 为链谱系唯一设计真源。偏离须先改本文。*
