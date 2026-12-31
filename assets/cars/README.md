# CarSpec —— 一套车的物理输入（engine `--lap-sim` 的唯一车源）

两套车是**同一份物理实现 + 两份 CarSpec 数据**，不是两套代码
（`docs/physics-v3.md` §2）。读的人只要改这里的数字，就能看圈速怎么动。

```
apex-rush --lap-sim --map shanghai_intl --car 2025
apex-rush --lap-sim --map shanghai_intl --car 2026
```

## 文件

| 文件 | 车 |
|---|---|
| `2025.csv` | FIA 2025 技术规则（800 kg / 3600 mm / MGU-K 129 kW / DRS） |
| `2026.csv` | FIA 2026 技术规则（768 kg / 3400 mm / MGU-K 350 kW / 主动空力） |

格式：`key,value,unit,source`。`#` 开头是注释，第四列写单位与真实依据。
**标"反推"的字段**是用标定过程定的（依据与过程见 `docs/lap-sim-model.md` §4），
其余是规则或公开数据。

## 字段

| key | 单位 | 含义 | 进模型的位置 |
|---|---|---|---|
| `label` | – | 赛季标签，报告里打印 | – |
| `mass_kg` | kg | 含车手总质量 | N = m·g + q·ClA |
| `wheelbase_mm` | mm | 轴距（只进报告，QSS 不做转向几何） | – |
| `width_mm` | mm | 车宽（只进报告） | – |
| `tyre_mu_peak` | – | 单轮参考载荷处的峰值摩擦系数 | μ = μ0·(Fz/Fz0)^−n |
| `tyre_fz_ref_n` | N | 上式的参考载荷 | 同上 |
| `tyre_load_exp` | – | 载荷敏感指数 n（n>0 表示载荷越大 μ 越低） | 同上 |
| `tyre_mu_lon_ratio` | – | 纵向峰值 / 横向峰值 | 牵引与制动上限 |
| `aero_cla_corner` | m² | Cl·A（Z 模式 / 2025 唯一模式） | 下压力 = q·ClA |
| `aero_cda_corner` | m² | Cd·A（同上） | 阻力 = q·CdA |
| `aero_cla_straight_ratio` | – | 低阻位 ClA 系数（乘 `aero_cla_corner`） | X 模式 / DRS 开 |
| `aero_cda_straight_ratio` | – | 低阻位 CdA 系数 | 同上 |
| `aero_active` | bool | 1 = 按曲率自动 Z↔X | 模式判定 |
| `aero_drs` | bool | 1 = 只有 DRS（且需前车） | 同上；杆位单圈为 0 |
| `aero_actuator_ms` | ms | 模式切换最小驻留时间 | 防止直道上来回翻模式 |
| `aero_straight_radius_m` | m | 低阻位启用半径阈值 | 模式判定 |
| `power_ice_kw` | kW | 内燃峰值功率 | 牵引力上限 P/v |
| `power_ers_deploy_kw` | kW | 电侧部署功率（MGU-K 峰值） | 同上（与本行相加） |
| `power_ers_regen_kw` | kW | 制动回收功率上限 | 回收能量 |
| `ers_energy_mj` | MJ | ES 每圈可部署的电量 | 部署预算 |
| `ers_recover_mj` | MJ | 每圈可回收的电量（规则） | 回收上限 |
| `ers_continuous` | bool | 1 = 有 MGU-H，MGU-K 直供可连续用 | 预算口径 |
| `drive_share` | – | 后轴静态载荷比 | 牵引上限 μ·N·share；**驾驶侧**：`comTargetZ = (0.5 − share)·wheelbase` → 质心（T-07） |
| `brake_decel_cap_g` | g | 制动系统/稳定性减速度上限 | 制动上限 |
| `rolling_resistance` | – | 滚阻系数 | 纵向阻力；**驾驶侧**：轮端等效阻力 `Crr·Fz·tanh(|v|/slipDenomFloor)`，走 `rollResistForce` 独立实参（T-07） |

## 能量账（已实现，不再是"只记录"）

`--lap-sim` 会打印并门禁：

```
[lap-sim] ers car=2025 deploy 11.67 MJ/lap, via ES 4.00 MJ (budget 4.00, recovered 2.00)
[PASS] ers: 2025 ES deploy stays within the per-lap budget (4.00 <= 4.00 MJ)
[lap-sim] ers car=2026 deploy 6.55 MJ/lap, via ES 6.55 MJ (budget 6.55, recovered 6.55)
[PASS] ers: 2026 ES deploy stays within the per-lap budget (6.55 <= 6.55 MJ)
```

- **2025**（`ers_continuous=1`）：MGU-K 129 kW 由 MGU-H 直供，所以整圈部署 11.67 MJ，
  其中只有 **4.00 MJ 过电池**（= 规则），其余走 MGU-H。门禁判的是"过电池"那部分。
- **2026**（`ers_continuous=0`，无 MGU-H）：电全部来自 ES，**能部署的 = 回收到的**，
  上限 8.5 MJ。制动回收 6.55 MJ → 部署 6.55 MJ。
- 部署点位按"低速端优先"分配（同样一焦耳在低速端换来的 Δv 更大），这也复现了
  真车"直道末端没电"的 deployment cliff。

**这份数据只有一个源，两份实现**：除引擎的 `--lap-sim` 外，`tools/lap_sim.py` 也逐字段
读这两份 CSV（它不再自带任何车辆数字），`tools/verify.py` 的 `lap-sim cross-check`
门禁要求两者的圈速/尾速/电量在收敛分辨率内一致。任何一边的模型代码被单独改动，
那道门会红。

## 已知偏差

2026 的 Z 模式下压力取 2025 的 **0.868**（= −13%），**不是** `physics-v3.md` §2 的
−30%：把 −30% 与诚实的电量账同时施加，2026 会跑到 1:35.7（真实杆位 1:32.06），
差值 5.5 s 也超出 0.8–2.5 s。两个解的对照写在 `docs/lap-sim-model.md` §6.2。
