# 贴图授权清单（assets/import/textures/）

范围：**只收 CC0**。本目录的四个文件全部来自 **Poly Haven**（`polyhaven.com`），
站方授权页明确写着「Our assets are all licensed as CC0」——见 https://polyhaven.com/license 。
CC0 不要求署名，但作者与来源仍然逐条记录，方便日后换图/追溯。

- 下载日期：**2026-12-28**
- 下载方式：`api.polyhaven.com/files/<id>` 取 1K `Diffuse` 的 jpg 直链，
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

## 2. 为什么只下 `Diffuse`（PBR 的其余贴图一张没下）

渲染器**只吃得下 base color 一张图**：`rush-engine/src/render/raylib_impl.cpp:518-524`
里材质槽只绑了 `MATERIAL_MAP_ALBEDO`，着色器
（`raylib_impl.cpp:102-132`）里也没有 normal / 金属度 / 粗糙度 / AO 的 uniform 或采样。
所以同一资产的 `nor_gl`、`Rough`、`arm`、`AO`、`Displacement` 一个都没下——
**不是省事，是引擎根本读不到**。真要做 PBR，得先改着色器与 `Material` 结构（见第 4 节），
再回来补贴图。

## 3. 为什么没下天空 HDRI / 树 / 看台 / 护栏

| 类别 | 结论 | 依据 |
|---|---|---|
| 天空 HDRI（HDR/RGBE/EXR） | **跳过：引擎吃不了** | 天空是**屏幕空间两色垂直渐变**（`raylib_impl.cpp:331-340` 的 `ClearBackground` + `DrawRectangleGradientV`），没有 skybox 几何、没有 cubemap、没有环境贴图槽。`Environment`（`rush-engine/modules/core.cppm:373-381`）只有 `skyTop/skyBottom/fog/sunDir/sunIntensity/ambient` 六组 float，**没有贴图字段**。上传路径也只支持 2D RGBA8（`render.cppm:124`、`raylib_impl.cpp:476-489`），解码走 `stbi_load_from_memory(..., 4)` 8 位定长通道（`texture_decode.cpp:22-23`），没有 `stbi_loadf`/HDR 分支。 |
| 树 / 看台 / 护栏模型 | **跳过：不需要** | 树是程序化生成（`geometry.cpp:355-405`，六棱柱双环锥，`builtin == 0` 分支），护栏是 `WallSegment` 竖直挤出的条带（`geometry.cpp:184-226`），看台走 `props` 内嵌网格原型。都没有材质贴图需求的缺口，且任务要求「只下贴图」。 |

## 4. 接上去之前必须知道的三个坑（都已核过代码）

1. **贴图会和顶点色相乘，不是替换。**
   着色器 `texColor = texture(texture0, uv) * fragColor * colDiffuse`
   （`raylib_impl.cpp:118`，`fragColor` = 顶点色）。而赛道条带的颜色是按材质**
   烘在顶点里**的（`geometry.cpp:25-32`、`materials.csv` 的 `r,g,b,a`）。所以直接挂贴图会
   **暗两次**（0.23 × 0.26 ≈ 0.06）。要么把这些材质的顶点色改成白，要么把贴图均值
   除以顶点色——前者更干净。
2. **顶点 UV 存在但是退化映射，不可平铺。**
   条带 quad 的 UV 是 `(u = 该格在整圈上的归一化弧长区间 u0..u1, v = 弧长米数 d0..d1)`
   （`geometry.cpp:117-122`，调用点 `geometry.cpp:177-178` 传的是 `cell.u0/u1`）。
   横跨路面方向的 `u` 跨度只有整圈的万分之几 ⇒ 贴图横向被拉平；沿弧长的 `v` 是**米**，
   1 m 一循环 ⇒ 2 m 的沥青图会密一倍。要贴图必须**同时改 UV 生成**，不是只塞个句柄。
   另外这些条带现在明确用 `kInvalidTexture` 上传（`geometry.cpp:227-228`）。
3. **现在是点采样、无 mipmap。**
   `CreateTexture` 传 `img.mipmaps = 1`（`raylib_impl.cpp:482`），raylib 在只有一层时把
   min/mag 都设成 `GL_NEAREST`（`raylib-src/src/rlgl.h:3366-3367`），且全仓没有
   `SetTextureFilter`/`GenTextureMipmaps` 调用。1K 贴图在赛道上高速掠地会**闪**，
   必须先补 `GenTextureMipmaps` + `TEXTURE_FILTER_TRILINEAR`（`raylib-src/src/rlgl.h:3370-3378`
   在有 mipmap 时会自动切三线性）。

## 5. 为什么跳过 4K

`240 Hz` 下每帧 4.17 ms。4K RGBA8 单张 = 64 MiB 显存、8 张就是 512 MiB，且
`CreateTexture` 的 CPU 侧解码是 `stbi_load` 全量 8 位 RGBA（4K = 67 MB 堆），
加载卡顿会直接进第一帧。1K 在 2 m 平铺 = 512 px/m，1.5 m 视距内足够；真需要近景细节，
正确的做法是先修第 4 节的 UV 与 mipmap，再单点换 2K，而不是全量 4K。

## 6. 署名

CC0 不强制署名。若游戏内仍想给 Poly Haven 加一行体面文字：

> Surface textures: Poly Haven (https://polyhaven.com) — CC0.
> "Asphalt Pit Lane" by Dimitrios Savva · "Anti Slip Concrete" & "Leafy Grass" by Charlotte Baglioni ·
> "Gravel Floor 02" by Jenelle van Heerden / Dimitrios Savva.
