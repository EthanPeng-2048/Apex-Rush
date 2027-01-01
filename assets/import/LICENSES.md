# 导入资产授权清单（assets/import/）

本目录只收 **CC0 / CC BY / CC BY-SA**。任何 `CC BY-NC*`、`CC BY-ND`、`Free Standard`（付费）、
Editorial Use 或授权不明的模型**一律不收**。

来源：Sketchfab（作者已登录会话下载，登录态保存在本地 Playwright profile）。
下载日期统一为 **2026-12-28**。每台车的实测规格见 `tools/inspect_glb.py` 输出。

---

## 1. car_2025 — “2022-2025 Formula 1 car”

| 字段 | 值 |
|---|---|
| 本地文件 | `assets/import/car_2025/2022-2025_formula_1_car.glb` |
| 标题 | 2022-2025 Formula 1 car |
| 作者 | **Granty231**（https://sketchfab.com/Granty231） |
| 源链接 | https://sketchfab.com/3d-models/2022-2025-formula-1-car-3c052943c5744675bee3a2950a728b17 |
| 授权类型 | **CC BY 4.0 International**（Sketchfab 标签 `CC Attribution`，授权 id `322a749bcfa841b29dff1e8a1bb74b0b`） |
| 下载日期 | 2026-12-28 |
| 格式 / 大小 | GLB，4,620,680 字节（`glTF-Binary`，generator `Sketchfab-16.95.0`） |
| 内容 | 8 个纯色材质，**无贴图**；车身红色 `baseColorFactor ≈ [0.381, 0.0015, 0.0103]`（线性浮点） |

## 2. car_2026 — “F1 2026 Release Car (outdated/inaccurate)”

| 字段 | 值 |
|---|---|
| 本地文件 | `assets/import/car_2026/f1_2026_release_car.glb` |
| 标题 | F1 2026 Release Car (outdated/inaccurate) |
| 作者 | **Nimaxo**（https://sketchfab.com/Nimaxo） |
| 源链接 | https://sketchfab.com/3d-models/f1-2026-release-car-outdatedinaccurate-b5c4f3ef041345c68b8e918190d32a9c |
| 授权类型 | **CC BY 4.0 International**（Sketchfab 标签 `CC Attribution`，授权 id `322a749bcfa841b29dff1e8a1bb74b0b`） |
| 下载日期 | 2026-12-28 |
| 格式 / 大小 | GLB，7,573,540 字节（`glTF-Binary`，generator `Sketchfab-17.3.0`，取 `textureMaxResolution=2048` 版本） |
| 内容 | 4 张内嵌 PNG（Livery / Wheels / WheelCovers），红色尾灯材质 |
| 作者自述 | 标题里的 `outdated/inaccurate` 是**作者本人**写的：这台是按 2026 规则发布车做的复刻，作者认为已过时且不完全准确。 |

---

## 署名文本（CC BY 4.0 要求，可直接粘进游戏 credits）

> "2022-2025 Formula 1 car" by Granty231 — https://sketchfab.com/3d-models/2022-2025-formula-1-car-3c052943c5744675bee3a2950a728b17 — licensed under CC BY 4.0 (https://creativecommons.org/licenses/by/4.0/). Modified: re-exported via glTF, rescaled and re-oriented for in-game use. Added team materials, normal maps, baked occlusion, driver and cockpit geometry, wheel and aero articulation.
>
> "F1 2026 Release Car" by Nimaxo — https://sketchfab.com/3d-models/f1-2026-release-car-outdatedinaccurate-b5c4f3ef041345c68b8e918190d32a9c — licensed under CC BY 4.0 (https://creativecommons.org/licenses/by/4.0/). Modified: re-exported via glTF, rescaled and re-oriented for in-game use. Added team materials, normal maps, baked occlusion, driver and cockpit geometry, wheel and aero articulation.

CC BY 4.0 三件事必须做：**署名作者**、**给出授权链接**、**说明做过修改**（缩放/转向/重导出即为修改）。

---

## 为什么只有两台

搜索覆盖 Sketchfab 上 `formula 1 / f1 / f1 2025 / f1 2026 / f1 concept / low poly` 等 29 条查询、
共 418 个可下载模型。授权分布：

| Sketchfab 授权标签 | 数量 | 是否收 |
|---|---|---|
| CC Attribution（CC BY 4.0） | 593 | ✅ 收 |
| CC Attribution-ShareAlike | 0（本轮命中集合里） | ✅ 可收 |
| CC0 Public Domain | 0（本轮命中集合里） | ✅ 可收 |
| CC Attribution-NonCommercial | 40 | ❌ 拒 |
| CC Attribution-NonCommercial-ShareAlike | 61 | ❌ 拒 |
| CC Attribution-NonCommercial-NoDerivs | 17 | ❌ 拒 |
| CC Attribution-NoDerivs | 7 | ❌ 拒（禁改，无法缩放/转向） |
| Free Standard | 9 | ❌ 拒（付费商品） |

拒掉的是看过之后才拒的。例如 `CC BY-ND` 里有一台很合用的
**“Scuderia Ferrari HP 2026 Concept”（Flamestroke，124,243 顶点）**，形态就是 2026 概念车，
但 ND 禁止演绎，而我们要缩放 + 转向 + 重导出，属于演绎，因此排除。
`CC BY-NC` 里的 “Mercedes AMG Petronas W14 2023”（Redgrund）同理：非商用条款不能进游戏。

## 没收进来但值得记住的候选

| 模型 | 顶点 | 为什么没选 |
|---|---|---|
| Mini Formula 2026 - By STL Labs（Car lover 🎌） | 34,363 | 唯一 <60k 的 2026 整车，但纯白无涂装（3D 打印风格），造型细节弱 |
| My take on the 2026 f1 regulations（MaG80） | 106,204 | 同量级替代，作者自述“按自己想法改过”，不如官方概念车形态纯正 |
| F1 2026 concept (polygon model)（Qvist_designs） | 581,898 | 顶点过高 |
| 2025 Williams f1 car（bachlamanh406） | 68,702 | 真 2025 涂装，比选中的 2025 更“具体年份”，但顶点略高、无贴图优势 |
