# PACEBORNE: Formula（Apex Rush Online）v3.2.0

发布于 2027-01-02。Windows x64 单一平台。包名 `paceborne-formula-3.2.0-win64-avx2-static.zip`，
可执行文件仍是 `apex-rush.exe`（源码标识一律没动，理由见 `series-plan.md` 的品牌迁移段）。

**一句话**：这一版把「声音」从"有 DSP"推到"**玩家真的听得见**"——双耳空间音频接进包里，
顺手抓到并修掉一处交付缺陷：**v3.1.0 的发行包根本没有 `assets/audio/`，那一版在玩家机器上是静音的**。
悬架按轮端刚度重标（5 Hz / ζ 0.52 + 高速阻尼吹通）、2025 的 MGU-K 按 FIA 规则订正到 120 kW，
输入侧补上鼠标与异步加载，计圈守卫第一次有门禁。

---

## 1. 交付物

| 包 | 内容 | 说明 |
|---|---|---|
| `paceborne-formula-3.2.0-win64-avx2-static.zip` | `apex-rush.exe` + `assets/` + `CREDITS.txt` + `RELEASE-NOTES.md` | Windows x64，**静态 CRT**（目标机不需要 VC++ 运行库），x86-64-v3 基线（AVX2+FMA，Intel Haswell 2013+ / AMD Excavator 2015+） |

`apex-rush.exe` **3,659,264 B**（v3.1.0 是 3,611,648 B，+1.3%）。包 **25.18 MB**（164 个文件，
未压缩 42.60 MB；与 v3.1.0 相比只多了下面这四份音频表）。构成与上一版同一量级：车模 `.cvb` 13.73 MB、
建筑 OBJ 作者源 5.53 MB、`.rushmap` 6.16 MB、CC0 贴图 12.34 MB；运行时只读 `.rushmap`。

**本版给包加了 12 KB，但这 12 KB 是决定性的**：`assets/audio/` 的四份 CSV
（`tuning.csv` / `engine_harmonics.csv` / `events.csv` / `engine_level.csv`）。
缺少它们时 DSP 核心在启动时报

```
[audio] DSP 核心起不来：cannot open audio data file 'assets/audio/tuning.csv'
```

然后整条音频通路不工作——**v3.1.0 的包就是这个状态**，而仓库侧的 `--audio-selftest` 一直是绿的，
因为它跑的是工作树。这一版把打包脚本补上这四份表，并加了一条判"交付物"的门（见 §6）。

---

## 2. 头号变化：双耳空间音频

上一版音频是"总线的等功率声像"，文档里明确写着"不做 HRTF"。这一版把它做了，并且是**逐车**的：

| 做法 | 参数 |
|---|---|
| 头相关响应 | MIT KEMAR normal pinna（作者 Bill Gardner / Keith Martin，Copyright 1994 MIT Media Laboratory），由 `rush-engine/src/audio/generate_hrtf.py` + Debian libmysofa 数据离线生成 `kemar.inc`，**运行期不需要该库**（`CREDITS.txt` 已加署名） |
| 采样与插值 | 48 kHz；方位每 15°、仰角 −40…+40° 每 20° 采一个方向；方向间双线性插值，块内交叉淡化；每方向左耳 96 点，右耳镜像 |
| 传播与多普勒 | 每辆邻车独立延迟线，静止时 d/343 s；以"声源匀速径向运动、听者静止"近似，延迟取 d/(343−v)、读速取 343/(343−v)；慢校正位置更新的抖动；最大延迟受 450 ms 缓冲限制 |
| 距离 | 10 m 参考距离只限幅振幅，不改变音色本身 |
| **没做** | 墙体遮挡（occlusion） |

**引擎声之外，这一版把三处"该响没响"接上了**：

1. **ERS 啸叫读实时有符号功率**（`VehicleState::ersPowerW`），不再读"车辆参数里的额定值"——回收与部署
   的频率与幅度因此随当帧真实功率走（2025 峰频 7156 Hz / 2026 10495 Hz 由自检打印）。
2. **换挡**：音频线程检测相邻正向挡位变化，高负载升挡触发断火、热机高转速急收油/升挡触发排气脉冲。
3. **涡轮**：泄压与喘振分别衰减；未启用 ERS 的预设不会凭空出现电功率声。

自检（`apex-tests --audio-selftest`）**0 failures**，与本版相关的读数：

| 指标 | 读数 | 判据 |
|---|---|---|
| 邻车左右独立 | `neighbor.left` / `neighbor.right` / `independent_pair` 全 1 | 两侧必须不同（不是单声道复制） |
| 传播延迟差 | 100.08 ms | 由几何算出的 d/343 之差 |
| 多普勒 | 接近 1.1707 / 远离 0.8724 | 方向与量级都断言 |
| 距离衰减 / 低通 | 30 m −22.38 dB、80 m −37.08 dB（差 14.70 dB）；质心 1384 → 802 Hz | 衰减与"远处更闷"都要成立 |
| 事件延迟 | 1.3125 ms | < 20 ms |
| 末级真峰值 | **−0.2085 dBFS**；直通同一场景 **+4.9177 dBFS / 5796 个削波样本** | 判据的判别力自证 |
| DSP 成本 | 193.8 µs / 128 帧 = **7.27% 一个核** | 随机器与负载变，判据看 `cpu.realtime_pct` |

> 7.27% 比上一版文档里的 5.85% 高：这一版把逐车双耳卷积真的跑起来了（上一版只有声像）。

---

## 3. 悬架与电功率：按轮端目标重标

驾驶侧悬架此前是在"旧模型反推值"上打补丁。这一版按**轮端**目标反解，并把减振器的
高速区做成吹通（blow-off）：

| 赛季 | 前/后轮端刚度 | 前/后阻尼 | 静压缩 | 主行程 / 缓冲块 | 防倾杆 |
|---|---|---|---|---|---|
| 2025 | 179.6 / 215.2 N/mm | 5946 / 7123 N·s/m | 9.94 mm | 55 / 20 mm | 前 16% · 后 12% 轮端刚度 |
| 2026 | 168.7 / 210.3 N/mm | 5583 / 6963 N·s/m | 同上 | 同上 | 同上 |

- 减振器：超过压缩 0.25 m/s、回弹 0.40 m/s 后，新增阻尼力的斜率降到原值 **12%**，最大力 c × 1 m/s。
  同一减速带（40 mm 高、200 mm 宽、150 km/h）的车身加速度峰值从线性阻尼的 **14.21 g** 降到 **3.68 g**。
- 实测垂向模态：**4.40281 / 4.46686 Hz**，阻尼比 **0.543887 / 0.541486**（2025 / 2026）——
  与标定记录（Linux Release 记的 4.40 / 4.47 Hz、0.544 / 0.541）在本版 Windows 构建上复现。
- **2025 的 MGU-K 部署按 FIA 规则从 129 kW 订正为 120 kW**（`assets/cars/2025.csv`），
  圈速因此从 1:29.874 变到 **1:30.007**（+0.13 s，仍在杆位窗口内）。

这些是"能感觉到的"变化，代价写在读数里：路肩工况的峰值压缩从 0.2197 m 掉到 **0.0611 m**
（极限行程的 23%，不再吃满缓冲块），而车身加速度峰值反而上升（2026 在 220 km/h / 200 mm 到 **9.32 g**），
并且**九个路肩工况全部出现探针轮离地**。见 §8 第 1 条。

手感基线因此按发布构建**重记**（两季各 205 项，104 / 102 项越过 2% 线；2% 线一位没动）。
逐组归因、机制与"哪些组没被牵连"（`SweepSteer` 0/19、`SweepSteerRaw` 0/27）都在
`docs/feel-metrics.md` 末尾的「v3.2.0：悬架与 ERS 标定后的基线重记」。

---

## 4. 输入与流程：鼠标、异步加载、计圈守卫

| 位置 | 行为 |
|---|---|
| 菜单 | 移动鼠标选择、左键确认、右键返回；参数行滚轮调节，也可以点左右半行减/增；局域网房间码点选数字 + 滚动 |
| 驾驶 | **按住左键加速、右键刹车**，同时水平移动鼠标转向（窗口中心 = 直行）；松开双键回到键盘 |
| 加载 | 桌面版**确认比赛之后**才构建赛道：加载页显示当前阶段，`Esc` 或鼠标右键取消；后台清理期间活动指示条仍在动（UI 不再卡住） |
| 计圈 | 从发车格**首次**越过计时线不计完圈，第一圈从绿灯开始计时；倒回计时线再正向通过**不会重复计圈**；重开会清计时并重新武装起点 |
| HUD | 小地图上的车与真实位置对齐；新增世界坐标锚定的 HUD 标记 |
| 引擎 | 比赛资源走共享图形上下文流式加载（`rush-engine` 的 `fix/paceborne-ui` 线） |

计圈与鼠标这两块第一次进**门禁**（此前只有人工试玩）：`game_tests` 里新增
`laps: launch crossing emits no lap or record`、`laps: reverse and re-cross cannot score`、
`laps: exactly one result per full circuit`、`laps: restart clears timing and re-arms start`、
`mouse pedals, steering and release`、`threaded: UI pumps while building`、
`threaded: cancel drains resources`；`ui_tests` 里补了"菜单阶段不许已经建好世界"与纹理金字塔。

> **如实交代**：鼠标/加载页是**脚本化输入**在自检里验的（STUB 后端），本会话没有真人用鼠标试玩。
> 视觉上只验到无头固定帧截图（§6）。这是 AP-06 意义上的"缺可无头验证的替代判据"。

---

## 5. 圈速：两条独立代码路径，两季都在窗口里

| 车 | C++ `--lap-sim` | 独立 Python 标尺 | 真实杆位 | 窗口 |
|---|---|---|---|---|
| 2025 | **1:30.007**（S1 30.335 / S2 30.608 / S3 29.063） | 1:29.982 | 1:30.641（Piastri, 2025-03-22） | [1:29.5, 1:32.5] ✓ |
| 2026 | **1:31.983**（31.193 / 31.299 / 29.492） | 1:31.977 | 1:32.064（Antonelli, 2026-03-14） | [1:31.0, 1:34.0] ✓ |

2025 的 +0.13 s 全部来自 ERS 部署功率的订正（129 → 120 kW）；2026 的读数与上一版逐字相同
（它的 CSV 没动）。读数按**发布树重烧的 `.rushmap`** 记录（G-02 的口径：只认这份烘焙）。
末速 314.7 / 330.0 km/h、最低速 61.5 / 61.6 km/h、刹车点 16 个。

---

## 6. 门禁状态

`python tools/verify.py` **全量 28/28 PASS**（工作树干净），`--quick` **20/20 PASS**：

| 门 | 结果 |
|---|---|
| `build` / `build tools` | 零警告 |
| `mapconv --verify` + 烘焙 × 2 | OK |
| `drive-test` × 3 张图 | **0 / 0 / 0 failures** |
| **`package runtime data`（新）** | 打包产物按玩家看到的样子跑一次音频自检：**通过** |
| `lap-sim shanghai_intl` / `lap-sim script` | 两季都在真实杆位窗口内；车数据与引擎逐字一致 |
| `feel vs baseline (2025)` / `(2026)` | 205 项 ×2 季 **0 项超差**（超差线 2%，本版重记） |
| `balance (T-04 三判据)` | **3/3**（2025 车 2 g 档余量 31.45%）；自证 6/6 |
| `doc numbers vs baseline` | 文档引用逐字等于基线；自证 12/12 |
| `net/ui/audio-selftest` | 全 OK（音频 `gate.failures 0`） |
| 视觉签名 × 3 | 白 0% / 黑 ≤1% / 色 309–440；另出 3 张离线俯视图 |

**新门 `package runtime data` 的判别力自证是真事故**：把打包脚本里的
`Copy-Asset "assets\audio"` 去掉重新打包，同一条命令报
`cannot open audio data file 'assets/audio/tuning.csv'`、`gate.failures 1`、退出码 1。
换句话说，这条门在 v3.1.0 发布那天就会红——**v3.1.0 的包是静音的**。
`docs/review-protocol.md` §5.1 的门禁清单已补上这一行。

---

## 7. 这一版对"记录树 ≠ 发布树"的处置

上一版收版时抓到两起同类事故（G-01 基线平台相关、G-02 圈速依赖烘焙）。这一版把口径固定成三条：

1. **基线只在发布构建上记**：`apex-tests.exe` 必须比全部 `src/**` 与 `rush-engine/**` 新，
   两季同一构建连跑两次逐字节相同（本版 SHA256 前 8 位 `DBB9F53B` / `CA2BA529`）。
2. **圈速只在发布树重烧的 `.rushmap` 上记**，并且 `feel-metrics.md` §1.1 与引擎实测由
   `check_doc_numbers.py --with-engine` 逐字比对（本版这一条抓到了 1:29.990 vs 1:30.007 的漂移）。
3. **交付物本身进检查**：不只是"仓库里跑得通"，而是"包里的布局跑得通"（新门 §6）。

---

## 8. 明确没做 / 已知问题

1. **路肩工况的探针轮离地 + 9.32 g 车身加速度峰值没有实测对照**（本版新增的读数，也必须如实说）。
   探针模型没有独立非簧载质量；这一层要么在加轮体碰撞时一起换掉（`never-again.md` AP-04），
   要么先补一条"路肩冲击上限"的设计判据——现在是**记录在案、没有判据**的状态。
2. **上赛维修区相对真实世界仍是镜像的**。`PIT_SIDE` 这个几何翻面没落地，要同时翻维修道偏移 /
   主赛道加宽侧 / `PROPS` 符号，会动路面几何与门禁基线，单独一轮做（`track-orientation.md` §5）。
3. **车辆 CSV 仍有 10 列在驾驶侧没有对应参数**，启动时打一行 WARN 点名：`width_mm`、
   `tyre_mu_lon_ratio`、`aero_cla_straight_ratio`、`aero_cda_straight_ratio`、`aero_active`、
   `aero_drs`、`aero_actuator_ms`、`aero_straight_radius_m`、`ers_recover_mj`、`ers_continuous`。
   即开 2026 车时 **X 模式在驾驶侧仍不改变气动系数**（lap-sim 侧按 CSV 算）。
4. **轮胎温度与损伤仍是工程假设**：有效热容 2400 J/K、热量分配 50%、损伤按接触时间积分并以
   240 Hz 标定为参考。**没有**真人盲测，也**没有**实车轮胎/差速器/温度遥测对照。
5. **240 Hz 在本机无法证明**：远程会话、无 GPU 硬件计数器。物理定步长是 240 Hz，渲染另有帧率上限，两者不绑定。
6. **HRTF 没有实听校准**：KEMAR 是通用人工头数据，不是本作任何一名玩家的头；没有做个性化（那要采样库）。
   遮挡、卷积混响、样本库、绝对 dB SPL 标定都明确不做，理由在 `docs/audio.md` §7。
7. **无头截图的固定帧**（`--shot` 取第 90 帧 ≈1.5 s，还在倒计时），比赛进行中的 HUD 形态
   （真实圈速、差距数字）仍无法用无头截图验证。
8. **2026 "下压力 −30%" 的字面值**仍是未定项（两个解写在 `docs/lap-sim-model.md` §6.2），
   等 2026 实测遥测才能判定。
9. 上一版登记的 G-01 / G-02 仍是待办（本版只把口径固定下来，没有把窗口改成"按步数"计数）。

---

## 9. 数据来源与授权

- 赛道中心线：**© OpenStreetMap contributors，ODbL 1.0**（衍生数据库按 ODbL 署名）。
- 车模：两台 CC BY 4.0（作者 Granty231 / Nimaxo）；上赛建筑：本仓原创可分发。
- 贴图：**Poly Haven，CC0**。
- 双耳滤波器：MIT KEMAR normal pinna，Bill Gardner / Keith Martin，
  Copyright 1994 MIT Media Laboratory；由 libmysofa 生成，运行期不依赖该库。
- 引擎/库：raylib (zlib)、ENet (MIT)、miniaudio (public domain / MIT-0)、KVRec / exSTL / rush-physics-core（自有）。

完整署名在包内 `CREDITS.txt`。

---

## 10. 从哪里读细节

| 想知道什么 | 读哪个 |
|---|---|
| 音频分层、数据文件、空间化与限制 | `docs/audio.md`（§7.1 双耳定位、§4 数据文件与交付限制） |
| 悬架轮端标定与实测模态 | `docs/physics-v3.md` 的「驾驶侧悬架标定」 |
| 基线重记的逐组归因 | `docs/feel-metrics.md` 末尾「v3.2.0：悬架与 ERS 标定后的基线重记」 |
| 轮胎模型现状与残留 | `docs/tyre-model-v2.md` |
| 上赛剩余欠账（含 `PIT_SIDE`） | `docs/shanghai-intl-status.md` |
| 防再犯禁则（AP-01…AP-16） | `docs/never-again.md` |
| 放行条件（四维审核 + DoD，含新门） | `docs/review-protocol.md` §5.1 |
| 跨会话交接 | `docs/agent-bus.md`（#1…，本版见 #31） |
