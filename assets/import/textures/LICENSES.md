# 贴图授权清单（assets/import/textures/）

范围：**只收 CC0**。本目录的四组材质全部来自 **Poly Haven**（`polyhaven.com`），
站方授权页明确写着「Our assets are all licensed as CC0」——见 https://polyhaven.com/license 。
CC0 不要求署名，但作者与来源仍然逐条记录，方便日后换图/追溯。

- 下载日期：**2026-12-28**
- 下载方式：`api.polyhaven.com/files/<id>` 取 1K JPEG 直链，
  **逐文件校验 md5**（与 Poly Haven 自己 manifest 里给出的 md5 一致才算下成功）。
- 分辨率策略：**一律 1K（1024×1024）**。理由见文末「为什么跳过 4K」。

---

## 1. 资产表（一行一个文件）

| # | 文件 | 用途槽位 | 资产 / 源链接 | 作者 | 授权 | 分辨率 | 平铺尺寸 | 文件大小 | md5（Poly Haven 官方值，已校验） |
|---|---|---|---|---|---|---|---|---|---|
| 1 | `asphalt_pit_lane_diff_1k.jpg` | `asphalt`（沥青路面） | Asphalt Pit Lane — https://polyhaven.com/a/asphalt_pit_lane | Dimitrios Savva | **CC0** | 1024×1024 JPEG RGB | 2.0 m × 2.0 m | 1,015,369 B（0.97 MiB） | `4052f5d5ad91124fd3feb855acdb3f89` |
| 2 | `anti_slip_concrete_diff_1k.jpg` | `kerb`（路肩 / 路缘石） | Anti Slip Concrete — https://polyhaven.com/a/anti_slip_concrete | Charlotte Baglioni | **CC0** | 1024×1024 JPEG RGB | 2.5 m × 2.5 m | 1,059,399 B（1.01 MiB） | `14c4c298c0f3d466ce7f5732e5ae190b` |
| 3 | `gravel_floor_02_diff_1k.jpg` | `gravel`（碎石缓冲带） | Gravel Floor 02 — https://polyhaven.com/a/gravel_floor_02 | Jenelle van Heerden（摄影 Dimitrios Savva） | **CC0** | 1024×1024 JPEG RGB | 2.0 m × 2.0 m | 1,240,441 B（1.18 MiB） | `9e420814367b8ee7a25bcfea10ff4b08` |
| 4 | `leafy_grass_diff_1k.jpg` | `grass`（草地） | Leafy Grass — https://polyhaven.com/a/leafy_grass | Charlotte Baglioni | **CC0** | 1024×1024 JPEG RGB | 2.0 m × 2.0 m | 1,195,394 B（1.14 MiB） | `0dbc071e91d6905edfcfbe8eb785a1ab` |

合计 **4 个文件 / 4,510,603 B（约 4.30 MiB）**。

### 实测尺寸（读文件头 + PIL 双向确认，不是看文件名）

```
anti_slip_concrete_diff_1k.jpg     PIL=(1024, 1024) SOF=(1024, 1024) mode=RGB bytes=1059399
asphalt_pit_lane_diff_1k.jpg       PIL=(1024, 1024) SOF=(1024, 1024) mode=RGB bytes=1015369
gravel_floor_02_diff_1k.jpg        PIL=(1024, 1024) SOF=(1024, 1024) mode=RGB bytes=1240441
leafy_grass_diff_1k.jpg            PIL=(1024, 1024) SOF=(1024, 1024) mode=RGB bytes=1195394
```

`SOF` = 直接解 JPEG 的 `SOF0/SOF2` 段读宽高，与 PIL 一致。

### 选型依据：贴图均值 vs `assets/maps/shanghai_intl/materials.csv` 里作者写的颜色

用 64×64 BOX 降采样后求 sRGB 均值（0–1），和 `materials.csv` 的材质色对照着挑，
避免「下回来一片纯黑」：

| 槽位 | `materials.csv` 颜色 | 本文件实测均值 | 说明 |
|---|---|---|---|
| `asphalt` | 0.23, 0.23, 0.24 | 0.259, 0.233, 0.209 | 最接近；且出自 Poly Haven 的 *Race Tracks* 分类（pit lane 实拍） |
| `kerb` | 0.77, 0.16, 0.15（红白交替由 `altColor` 给） | 0.436, 0.391, 0.334 | 选**中性浅灰混凝土**，红/白由顶点色调制——不能选带颜色的贴图，否则漆色被污染 |
| `gravel` | 0.69, 0.63, 0.50 | 0.668, 0.653, 0.61 | 接近；2 m 平铺 / 1024 px ⇒ 石子约 1–2 cm，正是砂石缓冲带颗粒尺度 |
| `grass` | 0.24, 0.46, 0.23 | 0.592, 0.515, 0.35 | **偏黄**：Poly Haven 的 *Grass & Vegetation* 类目一共只有 4 张（`grass_ground` / `leafy_grass` / `sparse_grass` / `withered_grass`），全是干草/枯草调，没有饱和绿草坪。这是可选项里最绿的一张，如实记录 |

---

## 2. 表面材质与着色

每组包含漫反射、OpenGL 法线和 ARM。贴图从 CPU 端解码为 RGBA8，经
`TextureData` 一次提交。Raylib 为每个通道生成 mip 并用三线性过滤。
赛道使用米制 UV，地面以顶点色校正漫反射均值，路肩用中性白底保留红白分段。
路肩的混凝土只贡献法线与 ARM。天空采用地图天光参数，不随包附带 HDRI。

## 3. 几何与版权

赛道、树和看台的几何没有从这四组纹理派生。车模署名另见项目根目录
`CREDITS.txt`。

## 4. 降级行为

缺失漫反射时退回顶点色。缺失伴随贴图或尺寸不符时，引擎报告路径并分别
使用平坦法线或无金属、无遮挡的中性材质。CPU 光栅仅使用漫反射。

## 5. 为什么跳过 4K

`240 Hz` 下每帧 4.17 ms。4K RGBA8 单张 = 64 MiB 显存、8 张就是 512 MiB，且
`CreateTexture` 的 CPU 侧解码是 `stbi_load` 全量 8 位 RGBA（4K = 67 MB 堆），
加载卡顿会直接进第一帧。1K 在 2 m 平铺 = 512 px/m，1.5 m 视距内足够；真需要近景细节，
可按材质单独评估 2K 版本。

## 6. 署名

CC0 不强制署名。若游戏内仍想给 Poly Haven 加一行体面文字：

> Surface textures: Poly Haven (https://polyhaven.com) — CC0.
> "Asphalt Pit Lane" by Dimitrios Savva · "Anti Slip Concrete" & "Leafy Grass" by Charlotte Baglioni ·
> "Gravel Floor 02" by Jenelle van Heerden / Dimitrios Savva.

## 配套表面材质

下列文件与上表同名资产的作者、来源和 CC0 授权相同。来自
`https://api.polyhaven.com/files/<id>` 的 1K JPEG 版本。按清单核验 MD5。
`nor_gl` 采用 OpenGL 切线空间，`arm` 按 RGB 存遮蔽、粗糙度和金属度。

- asphalt_pit_lane_nor_gl_1k.jpg 714a48991ba60f76b5414e654797d935
- asphalt_pit_lane_arm_1k.jpg efcd9ac550f1fd2a6db93a6a32b3b619
- leafy_grass_nor_gl_1k.jpg 8279e096e204ea326d57a318869f99df
- leafy_grass_arm_1k.jpg 44fb4e40ef0f3425a7d1a14bc328e4d8
- anti_slip_concrete_nor_gl_1k.jpg 3c55f6f198e75dd6fcb20c4e2e10f9cc
- anti_slip_concrete_arm_1k.jpg a3a3f9ff75cd5bc38af11d74b04d490e
- gravel_floor_02_nor_gl_1k.jpg ed3da750848a3e05faff98bc5b08c491
- gravel_floor_02_arm_1k.jpg 985dce4fb099a723dc083286d2ed757a
