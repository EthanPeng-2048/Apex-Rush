# Apex Rush Online — 仓库内 agent 约定

任何 agent 在本仓库动手之前，先读这三个文件（按顺序）：

1. **`docs/agent-bus.md`** — 跨会话/跨项目信箱。**会话开始、每个里程碑结束、
   以及要动别人正在改的文件之前，都读一遍**；要发言就追加一条 #N（格式见文件开头），
   并用 `report_event`（source=`agent-bus`，subject=`#N`）通知一次。
2. **`docs/review-protocol.md`** — 放行条件：四维审核（视觉 / 数据 / 代码 / 门禁）+
   Definition of Done。日常门是 `python tools/verify.py --quick`，**三张地图都要 0 failures**。
3. **`docs/never-again.md`** — AP-01…AP-10 禁则（同一张曲面不许多份表示、不许用容差常量
   圆几何差异、门禁必须自证判别力、不许静默失效……）。命中即驳回，门禁全绿也不行。

## 硬性交接点

| 事项 | 位置 |
|---|---|
| v3 纲领与阶段 | `docs/v3-plan.md` |
| **v3.0.1 续作清单（重启/换手后从这里接）** | `docs/continue-v3.0.1.md` |
| 物理拟真规格（两套车真实参数 + 圈速标尺） | `docs/physics-v3.md` |
| 判罚规则（14 条 + 21 条门禁） | `docs/rules-v3.md` |
| 赛道现状与门禁诊断 | `docs/shanghai-intl-status.md` |
| 建筑原型与尺寸来源 | `docs/buildings-shanghai.md` |
| 一键审核 | `tools/verify.py` |
| 独立圈速标尺 | `tools/lap_sim.py` |

## 三条最容易踩的坑（都在本项目真实发生过）

- `materials.csv` 颜色是 **0–1 浮点**；写 0–255 会被截成 1.0 → 整条赛道纯白，
  而当时 `--drive-test` 与 `mapconv --verify` 全绿，**只有截图能发现**。
- `props.csv` 的 `y` 是**地形之上的偏移**（引擎 `position.y + TerrainHeightAt`），
  不是绝对标高；`yaw` 在赛道 +X 侧要 +90、−X 侧要 −90。
- 地图生成脚本里"用索引 × 步长当弧长"是错的（样条采样有累积漂移，实测把维修道
  中心线挪出赛道 158 m）。按真实弧长二分。
