# 车模外观（assets/models/cars/）

游戏里跑的两台车是**两份离线烘好的资产**，不是两套代码：

| 文件 | 车 | 三角面 | 渲染尺寸（长 × 宽 × 高） |
|---|---|---|---|
| `f1_2025.cvb` | 2025 技术规则外观（默认） | 43,570 | 5.300 × 1.909 × 1.018 m |
| `f1_2026.cvb` | 2026 规则概念车 | 205,876 | 5.300 × 1.933 × 1.178 m |

源模型在 `assets/import/`（CC BY 4.0，署名与授权见 `assets/import/LICENSES.md`），
本目录的东西是它们的派生品：**重导出、缩放、转向、并按本项目渲染器的能力重排顶点**。
CC BY 4.0 要求的「说明做过修改」由这一段承担。

## 怎么重新生成

```
python tools/make_car_visuals.py            # 两台都烘，覆盖本目录
python tools/make_car_visuals.py --check    # 只量不写
```

脚本会自检并**在写盘前**拦住这几类错误：渲染长度不是 5.300 m、轮胎接地面不在 y=0、
车轮局部跨距超过轮胎直径（说明悬挂臂被误切进轮子）、单个部件超过 65535 顶点。

## 为什么是离线烘的

引擎没有 PBR，`IRenderer::DrawMesh` 给一个 mesh 只有一张 albedo 贴图和一份 tint，
默认通路是 `texture × 顶点色 × tint`。源模型的颜色分别存在 `baseColorFactor`
（2025：8 个纯色材质，无贴图）和 `baseColorTexture`（2026：4 张内嵌 PNG）里：

- 直接把贴图塞进来会**暗两次**（约 0.23 × 0.26 ≈ 0.06），因为顶点色和 tint 还要各乘一次；
- 只读 `baseColorFactor` 又会让 2026 变成一台白车。

所以颜色在离线阶段烘进**顶点色**：`baseColorFactor`（线性）→ **sRGB** 写进 8 位顶点色
（线性 0.381 若直接乘 255 会得到 97 的暗红；按 sRGB 编码才是 169 的正常 F1 红）；
2026 再在顶点 UV 处采样 livery 贴图并乘上 `baseColorFactor`，涂装因此仍成条带而不是一块白。
运行时挂一张 **1×1 纯白贴图**让 lit 着色器分支生效，从而拿到方向光与高光——
白贴图不改变颜色，但把车身从「塑料平涂」救回「有明暗」的漆面。

## 二进制格式 `.cvb`（小端）

```
char[4] "CVB1"
u32 version = 1
u32 partCount
u32 wheelCount = 4
f32 bodyDropRadius, f32 lengthX(Z), f32 widthZ(X), f32 heightY
wheelCount × { f32 hubX, hubY, hubZ, radius }
partCount  × { u32 role, u32 vertexCount, u32 indexCount,
               f32 position[3*vc], f32 normal[3*vc],
               u8 color[4*vc], u16 index[ic] }
```

- `role`：`0` = 车身 slab，`1..4` = 第 (role−1) 个车轮（0=前左 1=前右 2=后左 3=后右）。
- 车身 slab 之间唯一的分界是 **`unsigned short` 索引上限**：raylib 后端只上传
  `unsigned short` 索引，一个 mesh 最多 65535 顶点。2026 有 12.6 万顶点，所以按车身长度
  顺序切成若干 slab——**不抽稀、不减面**，细节一个不丢。
- 车轮顶点**相对自己的轮心**存，运行时叠转向与滚动旋转即可绕自己的轴转。

## 坐标约定（与 `Vehicle::RenderPose` 一致）

- Y 向上，**+Z 车头**，原点在**轴距中点**、**地面平面 y = 0**（= 轮胎接地面）。
- 2025 源模型车头已朝 +Z；2026 源模型车头朝 −X，烘的时候绕 Y 转 +90°。
- 车轮（2025）：左右轮被一起放在「前轴 / 后轴」两个节点组里（节点缩放 0.2206 / 0.2166 标出这两组，
  排气节点是 0.0248，所以按区间而不是精确值选），组里还混着悬挂臂与刹车鼓——所以按
  「外侧 + 到轴心距离 ≤ 轮胎半径」再切出左右两轮，剩下的留在车身（悬挂不该跟着轮子转）。
  轮胎枢纽与半径取自轮胎自己的子网格，不能取整组（否则刹车鼓会把轮心往内拉）。
- 车轮（2026）：轮胎 `Wheels_Wheels_0` 与轮辋 `WheelCovers_WheelCovers_0` 本来就是独立 mesh，
  按象限（x 前/后、z 左/右）切即可，切完四轮三角面数完全相同（16,896）。

## 怎么切换外观

外观**跟着车走**，不跟全局开关走：2026 规则的车装了主动空力（`VehicleCapability::ActiveAero`），
2025 没有，所以 `Vehicle::RenderPose` 直接按这个能力位选资产。设置页里换 SEASON 预设
（`season.preset` = 2025 → 2026）就能同时换物理与车壳，不会出现「2026 物理配 2025 壳」。
默认是 2025。

资产缺失或版本不认时，渲染层会在 stderr 说明原因并退回内建低模车（`DrawBuiltInCar`），
**不会静默画出一台看不见的车**。
