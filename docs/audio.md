# 音频子系统（v3.0.1）

本次更新采用四冲程 4π 曲轴相位、逐块转速过渡、点火压力变化、换挡断火与排气反馈。
邻车与本车各自使用单生产者单消费者三缓冲邮箱，音频回调持有读槽直到下次交换。
看台距离由游戏侧缓存的场景位置计算，引擎只接收归一化强度，在限幅前混入
71/103 ms 早期反射与滤波人群声。参数见 tuning.csv 的 trackside 项。以下旧版测量供历史对照。

状态：**现行真源**。声源清单来自 [feel-metrics.md](feel-metrics.md) §4，本文是它的实现文档：
分层、数据字段、指标判据、实测值，以及**明确不做的东西和理由**（§7）。

关联：[architecture.md](architecture.md)（分层）· [never-again.md](never-again.md)（AP-01…AP-10）·
[review-protocol.md](review-protocol.md)（放行条件）

一键判据：

```powershell
cd "C:\Users\ethan\Codes\Apex Rush Online"
cmake --build build-audio --target apex-tests -j 10
.\build-audio\apex-tests.exe --audio-selftest "$env:TEMP\audio_selftest.json"
& $env:MIMO_PYTHON tools\audio_stats.py "$env:TEMP\audio_selftest.json"
& $env:MIMO_PYTHON tools\audio_stats.py --run --update-doc docs/audio.md   # 重出 §5 的表
```

---

## 1. 分层（为什么 DSP 在引擎、设备在游戏）

```
┌──────────────────────────── 游戏层（src/） ─────────────────────────────┐
│  Game.cpp：每帧把 VehicleState 装配成 AudioState（§3）                  │
│      │  IAudio（src/audio/IAudio.h）── 设备层接口，**只管设备**          │
│      ├── MiniaudioAudio（真设备：WASAPI/DirectSound/WinMM/ALSA/…）       │
│      └── CaptureAudio  （离线抓取：不碰声卡、不碰真实时钟，apex-tests 用）│
│      │                                                                    │
│      └── AudioBridge.h：AudioState -> AudioSourceInput 的**唯一**映射点   │
└───────────────────────────────┬──────────────────────────────────────────┘
                                │  import rush.engine.audio
┌───────────────────────────────▼──────────── 引擎层（rush-engine/） ──────┐
│  rush.engine.audio（modules/audio.cppm + src/audio/*.cpp）               │
│    AudioTables   数据表（4 个 CSV）        AudioEngine  混音/总线/事件队列 │
│    ISoundSource  8 个声源                 IBusProcessor 真峰值限幅/直通   │
│    INoiseSource  白噪/粉噪                IReverb       Schroeder/Null   │
│    纯函数：状态 + 采样 -> 采样；不读时钟、没有全局单例                     │
└──────────────────────────────────────────────────────────────────────────┘
```

三条硬约束与它们的理由：

1. **引擎不依赖游戏**。DSP 核心不需要知道"这是什么车"，只吃数值；因此 `--audio-selftest`
   能在无头、无声卡的机器上跑，也能逐采样比对。
2. **设备层不认识声源**。`MiniaudioAudio` 只做三件事：建音频线程、把控制量交给
   `AudioEngine::SetInput`、把 `RenderInterleaved` 出来的 PCM 交给驱动。
   **换设备（真机 / 离线 / 将来的 WebAudio）不改 DSP；换 DSP 不改设备**——两个实现
   都在仓库里，这一条是每轮构建里被证明的，不是口头承诺。
3. **确定性**。DSP 里没有 `std::rand`、没有真实时钟、没有单例；所有随机都是对象私有的
   xorshift/LCG，种子来自数据。判据 §5 的 `determinism.*` 逐位比对两次运行。

## 2. 模块职责

| 文件 | 职责 |
|---|---|
| `rush-engine/modules/audio.cppm` | 接口与数据结构（本表唯一真源，所有实现都藏在工厂后面） |
| `src/audio/audio_tables.cpp` | 读 4 个 CSV；缺键/坏数值一律硬错误（不静默） |
| `src/audio/dsp.cpp` | Biquad、一阶跟随器、4 倍真峰值插值、白噪/粉噪 |
| `src/audio/engine_voice.cpp` | 发动机：点火谐波 + 燃烧粗糙感 + 转速抖动 |
| `src/audio/turbo_voice.cpp` | 涡轮：转速迟滞 + 窄带啸叫 + 收油喘振 |
| `src/audio/ers_voice.cpp` | MGU-K 窄带啸叫（2025/2026 两套数据前缀） |
| `src/audio/tyre_voice.cpp` | 轮胎：滚动底噪 + 连续滑移尖叫 + 锁死尖叫 |
| `src/audio/wind_voice.cpp` | 风噪：v² 定律 + 速度相关低通 + 湍流起伏 |
| `src/audio/gearbox_voice.cpp` | 传动直齿啸叫：车轮转速 × 主减 × 挡位比 × 齿数 |
| `src/audio/event_voice.cpp` | 一次性事件（路肩/触底/碰撞/换挡/UI），10 声部复音 |
| `src/audio/neighbor_voice.cpp` | 邻车：真延迟线多普勒 + 距离衰减 + 空气吸收 |
| `src/audio/limiter.cpp` | 真峰值限幅器 / 直通（可替换部件 #3） |
| `src/audio/reverb.cpp` | Schroeder 轻混响 / 无混响（可替换部件 #4） |
| `src/audio/audio_engine.cpp` | 混音核心：总线、事件队列、三缓冲控制量、表计 |
| `src/audio/IAudio.h` | 设备接口（游戏层） |
| `src/audio/MiniaudioAudio.cpp` | 真设备实现 |
| `src/audio/CaptureAudio.{h,cpp}` | 离线抓取实现（**只进 apex-tests**，不进游戏二进制） |
| `src/audio/AudioBridge.h` | `AudioState -> AudioSourceInput` 的唯一映射点 |
| `src/tests/audio_tests.cpp` | `RunAudioSuite`：§5 的全部指标 |
| `tools/audio_stats.py` | 把指标渲染成 markdown（`--update-doc` 写回本文 §5） |

### 2.1 可替换部件（接口先行，每件两个实现）

| 接口 | 实现 A（真用） | 实现 B（真用，不是摆设） |
|---|---|---|
| `IAudio`（设备） | `MiniaudioAudio` | `CaptureAudio`（无头判据） |
| `INoiseSource` | 白噪（`MakeWhiteNoise`：发动机粗糙感/轮胎/事件） | 粉噪（`MakePinkNoise`：风噪底/滚动噪声） |
| `ISoundSource` | 8 个声源 | —— 每个声源本身就是这套接口的一个实现 |
| `IBusProcessor` | `MakeTruePeakLimiter` | `MakeBypassProcessor`（`mix.limiter.enabled=0` 与 A/B 判据） |
| `IReverb` | `MakeSchroederReverb` | `MakeNullReverb`（`mix.reverb.wet=0`） |

## 3. 接线：游戏状态怎么变成声音

`Game.cpp` 里只有两处音频接线点（线程化快照路径 / 内联路径），共用
`Game::MakeAudioState()`，所以两条路径听到的是同一套声音：

| `AudioState` 字段 | 来源 | 用在哪 |
|---|---|---|
| `engineRpm` / `engineLoad` | `VehicleState::rpm` / `throttle` | 点火频率 = rpm/60 × 缸数/2；音色随负载 |
| `speed` / `gear` | `VehicleState::speed` / `gear` | 风噪、滚动底噪、直齿啸叫 |
| `brake` | `VehicleState::brake` | 锁死判据、ERS 回收 |
| `slipRatio`（最负值）/ `slipAngleDeg`（最大绝对值） | 四轮极值 | 轮胎滑移噪声 |
| `lockup` | `brake > 0.5 && slipRatio < -0.35 && speed > 8 m/s` | 锁死尖叫（-0.35 与 `tyre.slip_ratio_ref` 同量级） |
| `ersKw` | `VehicleState::ersPowerW`（实时有符号功率） | MGU-K 啸叫频率与幅度 |
| 邻车（`SetNeighbor`） | `Game::PushNeighborAudio`：最近的 6 辆、120 m 内，给距离/径向速度/方位 | 多普勒 + 距离衰减 + 声像 |

事件（`AudioEventKind`）目前只接了**碰撞**：`Game::ProcessCollisionEvents` 里
`impactSpeed > 1.5 m/s` 的接触事件 -> `PlayImpact`（内部即 `Collision`）。
路肩/触底/换挡三个事件的 DSP 与数据都已就绪、判据也覆盖了延迟（§5），但**游戏内没接**，
理由见 §7.2。

## 4. 数据文件（`assets/audio/`）

四份 CSV，全部走同一套解析规则：`#` 注释、第一行表头、`,` 分列、两侧空白忽略。
**缺键 = 加载期硬错误**（错误里带键名），没有"默认音色"兜底（never-again AP-10）。
`sources.csv` 之外的三个文件由 `AudioTables::Load` 一次读入，DSP 里没有任何音色数字。

**交付限制（v3.2.0 补记）**：这四份表是**运行时**数据，`tools/package_win.ps1` 必须把它们
拷进发行包。v3.0.0 / v3.1.0 的包里没有 `assets/audio/`，DSP 核心在玩家机器上起不来
（`cannot open audio data file 'assets/audio/tuning.csv'`），而仓库侧的 `--audio-selftest`
一直全绿——它跑的是工作树。`tools/verify.py` 现在有一条 `package runtime data` 门：
把打包脚本的产物按玩家看到的样子跑一次音频自检，缺表即红。

### 4.1 `tuning.csv`（标量键，`key,value,unit,source`）

字符串前缀是**数据**不是分支：`ers.<赛季>.deploy_kw` 两套规则同一套代码，
`SetSeason("2026")` 只换前缀。

| 前缀 | 键 | 含义 |
|---|---|---|
| `engine.` | `cylinders` `strokes` | 点火频率 = rpm/60 × 缸数 × 2 / 冲程数（V6 四冲程 = 每转 3 次） |
| | `gain` `level_gain` `rpm_lag_s` | 总幅度 / 曲线倍数 / 转速跟随平滑（去拉链，不是物理迟滞） |
| | `rough_gain` `rough_order` `rough_q` | 燃烧粗糙感：噪声带中心 = `rough_order` × 点火频率 |
| | `jitter` | 逐点火循环频率微扰（±jitter），听感上的"喘" |
| | `harmonics_max_hz_frac` | 高于该分数 × 采样率的谐波不生成（抗混叠） |
| `turbo.` | `spool_tau_up_s` `spool_tau_down_s` | 起压/落压时间常数（**物理迟滞**） |
| | `flow_idle` `rpm_gain` | 零油门残余流量 / 转速贡献 |
| | `whistle_hz_min/max` `whistle_curve` `whistle_gain` `whistle_q` `whistle_tone` | 啸叫频段/幂次/幅度/Q/正弦-噪声混合 |
| | `surge_gain` `surge_hz` `surge_q` `surge_decay_s` `surge_threshold` `surge_drop_rate` `chuff_hz` | 收油喘振的幅度、频带、衰减、触发条件 |
| `ers.` | `gain` `q` `harm2` `tone_blend` `attack_s` `recover_ratio` `recover_gain` | 窄带啸叫的通用量 |
| | `2025.deploy_kw` `2025.freq_base_hz` `2025.freq_span_hz` | 2025：120 kW，3.0 kHz → 7.5 kHz |
| | `2026.deploy_kw` `2026.freq_base_hz` `2026.freq_span_hz` | 2026：350 kW，3.8 kHz → 11 kHz |
| `tyre.` | `slip_ratio_ref` `slip_angle_ref_deg` | 滑移归一化参考（0.35 / 12°） |
| | `roll_gain` `roll_hz_per_ms` `roll_hz_max` | 滚动底噪与随速低通 |
| | `screech_gain` `center_hz_min/max` `q_min/max` `slip_curve` | 滑移尖叫：中心/Q 随滑移连续上移，幅度 ∝ 滑移^curve |
| | `lock_hz` `lock_gain` `lock_q` `lock_wobble_hz` `lock_wobble_depth` `lock_attack_s` | 锁死尖叫（单独一条窄带） |
| `wind.` | `gain` `speed_ref_ms` `power_law` `cut_hz_min/max` `turbulence_hz` `turbulence_depth` `highpass_hz` | v² 定律、随速低通、湍流、过低切 |
| `gearbox.` | `gears` `wheel_radius_m` `final_drive` `teeth` `ratio.1..8` | 啮合频率 = 车轮转/秒 × 主减 × 挡位比 × 齿数 |
| | `gain` `q` `tone_blend` `hz_min` `hz_max` `mesh_noise_gain` | 幅度/Q/混合/可听窄带窗口 |
| `neighbor.` | `speed_of_sound` `ref_distance_m` `max_distance_m` | 343 m/s；10 m 参考；120 m 上限 |
| | `atten_exponent` `air_cut_ref_hz` `air_cut_min_hz` `air_curve` | 距离衰减与空气吸收（截止 ∝ (参考/距离)^curve） |
| | `gain` `harmonic_orders` `tyre_gain` `wind_gain` `doppler_tau_s` `max_delay_s` | 幅度、谐波数、胎噪/风噪分量、多普勒平滑、延迟线长度 |
| `mix.` | `master` | 主音量（游戏里被 `[audio] volume` 覆盖） |
| | `bus.engine/tyre/wind/events/neighbor` `pan.engine/tyre/wind/events` | 总线增益与声像（邻车声像由方位算，不在这里） |
| | `limiter.enabled/ceiling_db/attack_ms/release_ms/lookahead_ms` | 真峰值限幅器 |
| | `reverb.wet/comb_ms_1..4/ap_ms_1..2/decay_s/damping/width` | 轻混响 |

### 4.2 `engine_harmonics.csv`（`order,amplitude,phase_deg,load_slope,roughness,note`）

| 列 | 含义 |
|---|---|
| `order` | 点火频率的倍数（0.5 = V6 半阶轰鸣；整数阶 = 活塞/排气脉冲） |
| `amplitude` | 相对幅度（绝对量级由 `engine.gain` 定） |
| `phase_deg` | 相位：错开相位才形成"排气脉冲"的粗糙波形（同相位 = 纯哨音） |
| `load_slope` | 幅度对节气门的斜率（音色随负载变化，不是单纯变音高） |
| `roughness` | 该阶的燃烧噪声权重（噪声带幅度 = 权重和 × 油门） |

### 4.3 `engine_level.csv`（`rpm,gain_db,note`）

转速 -> 发动机总线响度，分段线性。**必须单调不减**：排气能量随转速单调上升，
非单调的曲线会让"给油"听起来像"松油"。门禁 `engine.spl_monotonic` 查这个（并自证判别力）。

### 4.4 `events.csv`（`kind,gain,noise_hz,noise_q,tone_hz,tone_decay_s,decay_s,attack_s,note`）

| 列 | 含义 |
|---|---|
| `kind` | `kerb` / `bottom_out` / `collision` / `gearshift` / `ui_click`（缺任何一个都是硬错误） |
| `noise_hz` `noise_q` | 带通噪声的中心/Q（"什么材质在响"） |
| `tone_hz` `tone_decay_s` | 低频闷响分量与其衰减 |
| `decay_s` | 噪声包络衰减常数 |
| `attack_s` | 起振斜坡（避免第一采样跳变造成咔嗒） |

## 5. 指标定义、判据与实测

**"声压级"在本作的定义**：`20·log10(RMS)`，单位 dBFS（相对满量程），因为绝对声压级
需要设备增益与用户音量，不在无头判据能测的范围（见 §7.4）。

| 指标 | 定义 | 判据 | 自证方式（AP-09） |
|---|---|---|---|
| `engine.level_db_<rpm>` | 只留发动机，稳态 0.34 s 的 RMS | `engine.spl_monotonic` = 1 | 把同一串实测值反向喂给同一检查函数，必须报非单调 |
| `engine.firing_hz_at_6000rpm` | 谱峰（抛物线插值到亚 bin） | 300 Hz ±2%（V6 四冲程 6000 rpm） | 理论值来自点火公式，不是实测 |
| `engine.harmonic2/4_db` | 2 阶/4 阶频带能量占比 | > −30 dB / > −45 dB | 纯正弦会两项都掉到噪声底 |
| `octave.<fc>_db` | 倍频程带能量相对峰值 | 至少 6 个带在 40 dB 内 | 单哨音场景只有 1–2 个带 |
| `octave.high_band_db` | 3–12 kHz 能量占比 | > −40 dB | 关掉 ERS/涡轮就掉下去 |
| `event.latency_ms` | 推入事件到第一个非零采样的时间 | < 20 ms | 直通/A-B 不适用；它量的是队列+块长（详见下） |
| `turbo.lag_ms` | 涡轮转速到"起点→终值 63%"的时间 | 150–900 ms | 数据 tau = 0.40 s；判据是两倍量级，不是实测值 |
| `turbo.whistle_hz` | 涡轮窄带谱峰 | 1.5–8 kHz | 数据给定频段 |
| `ers.peak_hz_2025/2026` | ERS 谱峰 | 2.5–8.5 kHz / 3.4–12 kHz | 两套规则的功率不同 -> 频率必须不同 |
| `tyre.level_db_slip*` | 轮胎总线 RMS 随滑移 | 单调不减且总量 > +6 dB | 开关式实现会有跳变，"连续"就过不了单调性检查 |
| `tyre.centroid_hz_slip*` | 谱质心随滑移 | 单调不减 | —— |
| `tyre.lock_peak_hz` | 锁死尖叫谱峰 | 0.9–1.4 kHz | 数据 `lock_hz = 1150` |
| `wind.power_law_measured` | 由 40/80/160 m/s 三点算出的指数 | 1.8–2.2 | 物理是动压 ∝ v² |
| `gearbox.peak_hz_gear3/8` | 直齿啸叫谱峰 | 8 挡落在 1–4 kHz；低挡必须更高 | 比值来自挡位比 2.55/1.48 |
| `neighbor.doppler_ratio_*` | 接近/远离时的谱峰比 | > 1.10 / < 0.92 | 理论 1/(1∓50/343) = 1.17 / 0.87 |
| `neighbor.distance_atten_db` | 30 m 与 80 m 的 RMS 差 | 6–26 dB | 几何扩散 8.5 dB + 空气吸收 |
| `mix.true_peak_on_db` | 末级真峰值（4 倍插值） | ≤ 0 dBFS | **直通**同一场景必须 > 0 dBFS 且削波样本 > 0 |
| `determinism.*` | 两次运行逐位比较（逐声源 + 整总线 + 跨实例） | 全 1 | 故意不清状态就会红（本项目真踩过三处） |
| `cpu.us_per_128frames` | 渲染 128 帧的 DSP 墙钟时间 | `cpu.realtime_pct < 25%` | 128 帧 @48 kHz 的实时预算 = 2666 µs |

### 5.1 事件延迟为什么是 1.31 ms 而不是 0

推入事件 -> 渲染块边界被取走（块长 128 采样 = 2.67 ms，最坏情况 2.67 ms）-> 事件包络的
起振斜坡。实测 1.31 ms（块内相位好）。**上限由块长决定，不由实现细节决定**：
把 `blockFrames` 调大，延迟线性变大（这也是"事件到出声 < 20 ms"这条判据在 240 Hz
物理步长下仍然成立的原因：块 2.67 ms + 一帧游戏时间）。

### 5.2 实测（机器生成，别手改）

`& $env:MIMO_PYTHON tools\audio_stats.py --run --update-doc docs/audio.md` 会重写下面这段。

<!-- audio-stats:begin -->
判据结果：**PASS**

| 组 | 指标 | 实测 | 门禁 | 判据 |
|---|---|---|---|---|
| engine | `sample_rate` | 48000 | — | 点火频率 / 转速-响度曲线 / 谐波结构 |
|  | `block_frames` | 128 | — |  |
|  | `level_db_1000` | -34.75 | — |  |
|  | `level_db_2000` | -30.89 | — |  |
|  | `level_db_3000` | -27.77 | — |  |
|  | `level_db_4000` | -24.28 | — |  |
|  | `level_db_5000` | -22.05 | — |  |
|  | `level_db_6000` | -19.75 | — |  |
|  | `level_db_7000` | -17.70 | — |  |
|  | `level_db_8000` | -16.20 | — |  |
|  | `level_db_9000` | -14.73 | — |  |
|  | `level_db_10000` | -13.64 | — |  |
|  | `level_db_11000` | -12.87 | — |  |
|  | `level_db_12000` | -12.10 | — |  |
|  | `level_db_13000` | -11.31 | — |  |
|  | `spl_monotonic` | 1 | PASS |  |
|  | `spl_monotonic_selfproof` | 1 | PASS |  |
|  | `spl_rise_db` | 23.44 | PASS |  |
|  | `spl_idle_db` | -34.75 | PASS |  |
|  | `firing_hz_at_6000rpm` | 299.80 | PASS |  |
|  | `harmonic2_db` | -7.05 | — |  |
|  | `harmonic4_db` | -11.61 | — |  |
| octave | `31_db` | -33.19 | — | 倍频程能量分布（全场混音） |
|  | `63_db` | -32.72 | — |  |
|  | `125_db` | -31.28 | — |  |
|  | `250_db` | -32.73 | — |  |
|  | `500_db` | -4.61 | — |  |
|  | `1000_db` | -6.96 | — |  |
|  | `2000_db` | -6.36 | — |  |
|  | `4000_db` | -11.07 | — |  |
|  | `8000_db` | -17.17 | — |  |
|  | `16000_db` | -28.31 | — |  |
|  | `bands_within_40db` | 10 | PASS |  |
|  | `high_band_db` | -10.49 | PASS |  |
| event | `latency_ms_kerb` | 1.31 | — | 事件 -> 出声延迟与包络 |
|  | `latency_ms_bottom_out` | 1.31 | — |  |
|  | `latency_ms_collision` | 1.31 | — |  |
|  | `latency_ms_gearshift` | 1.31 | — |  |
|  | `latency_ms_ui_click` | 1.31 | — |  |
|  | `latency_ms` | 1.31 | PASS |  |
|  | `decay_db` | 33.15 | PASS |  |
| turbo | `start_speed` | 0.130 | — | 涡轮迟滞 / 啸叫频段 / 收油喘振 |
|  | `full_speed` | 0.699 | — |  |
|  | `lag_ms` | 397.33 | PASS |  |
|  | `whistle_hz` | 6383.3 | PASS |  |
|  | `surge_after_lift_db` | -43.25 | PASS |  |
| ers | `peak_hz_2025` | 7500.0 | PASS | MGU-K 啸叫：2025 与 2026 两套规则 |
|  | `peak_hz_2026` | 11000.1 | PASS |  |
| tyre | `level_db_slip0` | -43.22 | — | 滑移连续噪声 / 越滑越亮 / 锁死尖叫 |
|  | `centroid_hz_slip0` | 174.68 | — |  |
|  | `level_db_slip5` | -42.91 | — |  |
|  | `centroid_hz_slip5` | 237.35 | — |  |
|  | `level_db_slip10` | -41.70 | — |  |
|  | `centroid_hz_slip10` | 524.63 | — |  |
|  | `level_db_slip20` | -37.62 | — |  |
|  | `centroid_hz_slip20` | 1446.9 | — |  |
|  | `level_db_slip35` | -32.81 | — |  |
|  | `centroid_hz_slip35` | 2339.6 | — |  |
|  | `level_slope_db` | 10.41 | PASS |  |
|  | `lock_peak_hz` | 1209.8 | PASS |  |
| wind | `level_db_40ms` | -53.93 | — | 风噪 v² 定律 |
|  | `level_db_80ms` | -41.08 | — |  |
|  | `level_db_160ms` | -28.91 | — |  |
|  | `power_law_measured` | 2.08 | PASS |  |
| gearbox | `peak_hz_gear3` | 3718.9 | — | 直齿啸叫与挡位比 |
|  | `peak_hz_gear8` | 2158.6 | PASS |  |
| neighbor | `doppler_ratio_approach` | 1.15 | PASS | 邻车多普勒 / 距离衰减 / 距离低通 |
|  | `doppler_ratio_recede` | 0.854 | PASS |  |
|  | `level_db_30m` | -23.85 | — |  |
|  | `level_db_80m` | -33.92 | — |  |
|  | `distance_atten_db` | 10.07 | PASS |  |
|  | `centroid_hz_30m` | 815.43 | — |  |
|  | `centroid_hz_80m` | 566.86 | — |  |
|  | `sweep_level_db_10m` | -14.14 | — |  |
|  | `sweep_peak_hz_10m` | 450.13 | — |  |
|  | `sweep_centroid_hz_10m` | 867.77 | — |  |
|  | `sweep_level_db_20m` | -20.20 | — |  |
|  | `sweep_peak_hz_20m` | 450.13 | — |  |
|  | `sweep_centroid_hz_20m` | 853.46 | — |  |
|  | `sweep_level_db_40m` | -26.57 | — |  |
|  | `sweep_peak_hz_40m` | 450.12 | — |  |
|  | `sweep_centroid_hz_40m` | 764.34 | — |  |
|  | `sweep_level_db_80m` | -33.92 | — |  |
|  | `sweep_peak_hz_80m` | 450.13 | — |  |
|  | `sweep_centroid_hz_80m` | 566.86 | — |  |
|  | `sweep_level_db_120m` | -38.78 | — |  |
|  | `sweep_peak_hz_120m` | 450.12 | — |  |
|  | `sweep_centroid_hz_120m` | 431.87 | — |  |
| mix | `true_peak_on_db` | -0.197 | PASS | 总线末级：真峰值与限幅器 |
|  | `true_peak_off_db` | 5.31 | — |  |
|  | `limiter_gr_db` | 1.75 | PASS |  |
|  | `clipped_on` | 0 | PASS |  |
|  | `clipped_off` | 3156 | — |  |
|  | `rms_on_db` | -10.18 | — |  |
| determinism | `identical_engine` | 1 | — | 确定性（逐位相同） |
|  | `identical_turbo` | 1 | — |  |
|  | `identical_ers` | 1 | — |  |
|  | `identical_tyre` | 1 | — |  |
|  | `identical_wind` | 1 | — |  |
|  | `identical_gearbox` | 1 | — |  |
|  | `identical_events` | 1 | — |  |
|  | `identical_neighbor` | 1 | — |  |
|  | `samples` | 23936 | — |  |
|  | `first_diff_sample` | -1 | — |  |
|  | `reset_identical` | 1 | PASS |  |
|  | `cross_instance_identical` | 1 | PASS |  |
| cpu | `us_per_128frames` | 113.50 | — | DSP 的 CPU 预算 |
|  | `realtime_pct` | 4.26 | PASS |  |
|  | `blocks` | 750 | — |  |

| 纯门禁 | 结果 |
|---|---|
| `determinism.per_source` | PASS |
| `engine.harmonics_present` | PASS |
| `ers.seasons_differ` | PASS |
| `failures` | **FAIL** |
| `gearbox.ratio_shifts_pitch` | PASS |
| `mix.bypass_overloads` | PASS |
| `neighbor.distance_lowpass` | PASS |
| `tyre.centroid_monotonic` | PASS |
| `tyre.level_monotonic` | PASS |
<!-- audio-stats:end -->

## 6. 数值标定依据

本作的音色是**程序化合成**，不含任何第三方录音或采样（授权风险：CREDITS 只收 CC0/CC-BY/原创）。
所以"像不像"只能靠公开参数 + 听感标定，逐条记录：

| 数值 | 依据 |
|---|---|
| 点火频率 | rpm/60 × 缸数/2：1.6 L V6 四冲程 = 每转 3 次熄火顺序点火（FIA 动力单元规则 5.2） |
| 转速上限 13000 | `engine_level.csv` 的归一化上界与 `assets/cars/*.csv` 一致（规则 12000 + 超转余量） |
| ERS 功率 120 / 350 kW | 2025 规则 MGU-K 120 kW；2026 规则 350 kW（取消 MGU-H） |
| 齿轮齿数 12、主减 3.6、轮半径 0.33 m | 直齿啸叫量级标定：8 挡 70 m/s -> ~2.2 kHz（落在 F1 车载录音里最明显的那个"嗡"） |
| 声速 343 m/s | 20 °C 干空气 |
| 衰减 1/d（`atten_exponent = 1`） | 自由场球面扩散（点源） |
| 空气吸收截止 ∝ 参考距离/距离 | 大气吸收随频率与距离上升的一阶近似（真值 ∝ f²·d，用一阶低通近似并写在这里） |
| 限幅门限 −0.3 dBFS + 4 倍真峰值检测 | 采样间峰值余量；判据仍然是"末级真峰值 ≤ 0 dBFS"，不是把门限调成 0 再夹 |

**没核过的就不要写成核过**：上表里只有"ERS 功率""声速""点火公式""挡位比"是从规则/数据来的，
其余是听感标定值，改它们只影响音色，不影响任何判据（除了 §5 里写明的量级判据）。

## 7. 空间化与限制

### 7.1 邻车双耳定位

监听坐标系跟随车身。每辆邻车独立写入传播延迟线，静止时延迟为 d/343 秒。
10 m 参考距离只限制振幅。以声源做匀速径向运动、听者静止为近似，
延迟取 d/(343−v)，读速取 343/(343−v)，v 为接近速度。缓慢校正
位置更新的抖动。最大延迟受 450 ms 缓冲限制。未模拟墙体遮挡。

48 kHz 下使用 MIT KEMAR normal pinna 双耳响应。方位每 15° 采样，
仰角 −40° 至 +40° 每 20° 采样，方向间双线性插值，块内交叉淡化。
每个方向保留 96 点左耳，右耳镜像。引擎目录下执行
`python3 src/audio/generate_hrtf.py > src/audio/kemar.inc` 可用 Debian
libmysofa 数据重建。运行时无需该库。作者 Bill Gardner、Keith Martin，
Copyright 1994 MIT Media Laboratory。

换挡由音频线程检测相邻正向挡位变化。高负载升挡触发断火，热机高转速
急收油或升挡触发排气脉冲。涡轮泄压与喘振分别衰减，电机声读取实际
部署与回收功率。未启用 ERS 的预设没有电功率声。

### 7.2 路肩 / 触底的游戏内接线没做（DSP 与判据已就绪）

`AudioEventKind::Kerb` / `BottomOut` 的数据、DSP、延迟判据都在（§5 实测 1.3 ms），
但 `Game.cpp` **没有**触发它们，理由是现有 `ContactEvent` 里没有表面类别：
- 在 Game 里自己查一遍赛道带表 = 同一张曲面两份表示（AP-01，明令禁止）；
- 在物理层的 `ContactEvent` 上加 `SurfaceClass` 字段才是正路，但那是物理模块的改动，
  超出"音频接线"的最小范围，且会动到别人正在改的文件。


**入口写在这里**：物理层把 `SurfaceClass` 带进 `ContactEvent`（或复用规则层的
`wheelOut`/路肩带判定）之后，`ProcessCollisionEvents` 里加两个 `PlayEvent` 即可，DSP 不用改。

### 7.3 不做样本库 / 不做卷积混响

样本库有授权风险（用户要求"不要下载任何第三方音频"）；卷积混响需要 IR 素材，同理。
混响用 Schroeder（4 梳状 + 2 全通），`mix.reverb.*` 可调、`wet = 0` 时走 `NullReverb`。

### 7.4 不测绝对声压级（dB SPL）

要测 dB SPL 需要设备增益与用户音量的校准表，每个声卡不同。本作测的是 dBFS（相对满量程），
它足以支撑"单调性/动态范围/不削波"这三类判据（§5），而绝对响度由用户音量决定。

### 7.5 不做音频的设备热插拔 / 独占模式切换

`SetBackend` 只是重建设备（与旧版一致）。WASAPI 独占、设备热插拔、频道布局切换都没做：
miniaudio 的设备枚举是异步的，接进来要一套设备状态机，而玩家能感知的收益只有"换耳机不用重启"。
现有行为：后端不可用时回退到默认顺序（不静默——`main.cpp` 会打印失败并静音运行）。

### 7.6 不把音频跑在独立的高优先级线程/不上 WASAPI 低延迟之外的花招

音频线程由 miniaudio 自己管（`ma_performance_profile_low_latency`，周期 = 2 块）。
DSP 实测 4.3% 一个核（§5），所以没有理由再引入一个线程模型；块长 128 已经让事件延迟
的下限压在 2.67 ms，比人耳可感知的时序误差（~10 ms）小一个量级。

## 8. 命令速查

```powershell
cd "C:\Users\ethan\Codes\Apex Rush Online"

# 构建（audio 主题的构建目录）
cmake -S . -B build-audio -G Ninja -DCMAKE_BUILD_TYPE=Release -DAPEX_BUILD_TOOLS=OFF `
      -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DAPEX_STATIC_RUNTIME=ON -DAPEX_NATIVE_ARCH=ON
cmake --build build-audio --target apex-tests -j 10
cmake --build build-audio --target apex-rush  -j 10

# 判据（工作目录必须是仓库根：数据文件按 DataPath 找）
.\build-audio\apex-tests.exe --audio-selftest
.\build-audio\apex-tests.exe --audio-selftest "$env:TEMP\audio_selftest.json"
& $env:MIMO_PYTHON tools\audio_stats.py "$env:TEMP\audio_selftest.json"

# 只跑某个心算不过的判据？看名字就知道是哪条，分组前缀即声源
.\build-audio\apex-tests.exe --audio-selftest | Select-String "AUDIO neighbor"
```
