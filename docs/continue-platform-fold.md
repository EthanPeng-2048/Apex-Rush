# 续作：上赛平台翻面（唯一阻塞发布的一项）

写给"重启之后接手这个仓库的 agent"。读完这一篇直接开工，不必回溯上一轮对话。
每一个数值都是 `build-static-avx2` 上实测的；照做即可，不需要重新诊断。

## 0. 三件立刻要知道的事

1. **`dist/apex-rush-3.0.0-win64-avx2-static.zip` 是用户的试玩版，不要覆盖它。**
   仓库**未打 tag、未 push**。动远端（push/tag）、覆盖 `dist/`、删除既有文件，一律先问。
2. 现在 `tools/verify.py --quick` = **13/14 PASS**，唯一红是 `drive-test shanghai_intl`
   的 7 条。根因已定位、零容差门已立。**不要改这 7 条的任何阈值**（见 §7 禁止清单）。
3. 用户口径（历次明确要求，违反就当这一轮白做）：阈值必须能**推导**；不许"改测试凑绿"；
   不许"两个都不对就凑一个看着对的"；范围外的事写"明确不做 + 理由"，不留悬挂 TODO；
   手感基线只允许"增列 + 重记 + 文档写 before/after"，不许"改到与实现一致"。

## 1. 环境备忘（照抄，别自己发明）

- 仓库：`C:\Users\ethan\Codes\Apex Rush Online`，win32 / **PowerShell 5.1**。
  **不支持 `&&`**，也不支持 heredoc。串行用 `;`，有依赖用 `if ($?) { ... }`。
- **内联 python 会被吃引号**：一律先落 `.py` 文件再跑。解释器 `$env:MIMO_PYTHON`
  （`& $env:MIMO_PYTHON x.py`），**不许 pip 装东西**。
- ripgrep：`& $env:MIMO_RIPGREP_PATH -n pattern path`；`--glob` 要写 `-g`；
  **不要用 `-r`**（那是 replace，不是 recursive）。
- **权威构建是 `build-static-avx2`**：`cmake --build build-static-avx2 -j 10`，
  或 `--target apex-tests`。门禁**只认这个目录**；`debug-tools` / 其它 `build-*` 的
  数值不可用于判定（它们与权威构建数值不同）。
- `rush-engine` 是 **git 子模块**：引擎改动先在子模块提交，再回主仓提指针；
  主仓与子模块**分开提交**。
- **绝不 `git add -A`**：按显式路径 stage。
- `core.autocrlf = true`：用 `write` / `Set-Content` 写的文件是 LF，会触发
  `LF will be replaced by CRLF` 警告。**改完统一转 CRLF**：
  读全文 → `\r\n`→`\n` → `\n`→`\r\n` → 写回。
- 提交信息长的话写成 `.txt` 用 `git commit -F`；写 `.txt` **必须**用
  `[System.IO.File]::WriteAllText($path, $text, (New-Object System.Text.UTF8Encoding($false)))`，
  否则 BOM 会跑进提交标题。
- 改地图 CSV 后必须重烧 `.rushmap`。`verify.py` 每次都会重烧；手动烧法：
  `build-tools\tools\mapconv\mapconv.exe assets\maps\shanghai_intl assets\maps\shanghai_intl.rushmap`
  （`.rushmap` 是 gitignored，**不许提交**）。
- 地图数据由 `tools/make_shanghai_intl.py` 生成：
  `& $env:MIMO_PYTHON tools/make_shanghai_intl.py`。
  它**是幂等的**：不改脚本连跑两次，`git status` 必须干净。若生成后
  `git diff -- assets/maps` 非空，说明你改了脚本或脚本不再幂等，先查清楚再往下走。

## 2. 现状快照

### 2.1 提交

- 主仓 HEAD `4eda9f6`，引擎子模块 HEAD `b85bb77`，工作树干净。
- 相关历史（旧 → 新）：
  - `4232987` 采样步长地板 0.5 m → 0.1 m（地面误差 0.90 m → 0.064 m）
  - `87936d0` 立零容差门 `profile: platform never folds over itself` + 收根因
  - `4eda9f6` 现场打印补位置 + 记两条被实测否决的修法（§4）

### 2.2 一条命令看全貌

```powershell
cd "C:\Users\ethan\Codes\Apex Rush Online"
cmake --build build-static-avx2 -j 10
& $env:MIMO_PYTHON tools/verify.py --quick
```

预期最后两行：

```
==== 13/14 PASS ====
  FAIL drive-test shanghai_intl  7 failures
```

单跑一张图、看现场打印：

```powershell
.\build-static-avx2\apex-tests.exe --drive-test --map shanghai_intl
.\build-static-avx2\apex-tests.exe --drive-test --map test_circuit
.\build-static-avx2\apex-tests.exe --drive-test --map shanghai_p0
```

### 2.3 七条红 —— 这一轮的全部待办

| # | 门禁（原文） | 现在 | 阈值 | 根因 |
|---|---|---|---|---|
| 1 | `ride: the contact surface has no height steps at cell seams` | 0.0004 | 0.00015 | 同一 (x,z) 有两层路面（翻面） |
| 2 | `ride: the contact surface is the tessellation (chord budget)` | 0.0137 | 0.005 | 同上 |
| 3 | `ride: bumps per 100 m at 250 km/h` | 0.0097 | 0 | 同上 + 可能的 pit 汇入（§5.D） |
| 4 | `profile: platform never folds over itself` | **−4.1462** | 0 | **根因本身** |
| 5 | `ground: follows the analytic terrain` | 0.0625 | 0.05 | 2 m 地面网格 × R=8.2 m 外沿（§5.C） |
| 6 | `ground: never pokes above the drivable surface` | 1 | 0 | 翻面（另一层平台高出 13 mm） |
| 7 | `terrain: apron meets the platform edge (no step)` | 0.385 | 0.06 | 翻面（外沿外 1 m 落在另一片平台的深壳上） |

### 2.4 不许动的绿线（改完逐条对照）

| 门禁 | 现在值 | 阈值 |
|---|---|---|
| `section: collision matches ProfileAt` | 0.0109 | 0.02 |
| `section: polyline is smooth enough (no kerb sawtooth)` | 2.709 | 4 |
| `surface: collision passes through every render vertex` | **0.0004** | 0.0005（余量极小） |
| `surface: vertex normals match the analytic surface` | 0.0280 | 0.1 |
| `tessellate: every band of every segment is a cell` | 75311 | 1000 |
| `surface: no zero-area cells` | 0.0010 | 0.0001 |
| `profile: half width is continuous` | 0.0953 | 0.30 |
| `profile: kerb width is continuous` | 0.0947 | 0.20 |
| `profile: band edges never cross` | 0 | 0 |
| `ground: every point outside the platform has a floor` | 0 | 0 |
| `terrain: the mesh never rises above the road` | 0 | 0 |
| `terrain: keeps a gap under the road` | ≥ 0.02（读 `kTerrainApronDroop`） | 同左 |
| `laps: the checker band is painted on the lap line` | 0.72 | 3 |
| `laps: the declared lap line is inside the loop` | got 5133.63, **target 5451.16 = `TotalLength()`** | — |
| `lap-sim 2025` | 1:30.610（`length=5451.16 m`） | 窗口 1:29.500–1:32.500（**余量只剩 0.45 s**） |
| `lap-sim 2026` | 1:32.814 | 窗口 1:31.000–1:34.000（余量 1.19 s） |
| `feel vs baseline (2025)` | 0 项超差 / 0 项只在一侧 | 0 / 0 |
| `drive-test test_circuit` / `shanghai_p0` | 0 failures | 0 |

> **读建出圈长有两条现成路径**，别自己另造：
> ① `apex-rush --lap-sim --map shanghai_intl` 的第一行 `length=<L> m`（推荐，最干净）；
> ② `laps: the declared lap line is inside the loop` 的 `target`（就是 `TotalLength()`）。

## 3. 根因（已确证，不要重新怀疑）

一句话：**平台的横向偏移超过了该处的曲率半径，偏移曲线自交（翻面）**——
相距几米的两片平台叠在同一块地面上。

判据（已作为门禁，零容差）：world = 中线 + `right`·L；偏移映射 (s, L) → (x, z) 的
雅可比 `1 + L·(dRight/ds · T)` 必须 > 0。0 是数学奇点，没有可调的量。

现场（`--drive-test --map shanghai_intl` 会打印）：

```
[info] fold: ci=0 side=0 d=528.8  lat=-22.63 jacobian=-0.674 radius=13.5 ds=0.520 spacing=0.260/0.260 turn=2.20deg
[info] fold: ci=0 side=0 d=529.1  lat=-22.63 jacobian=-3.006 radius=5.6  ...
[info] fold: ci=0 side=0 d=2321.4 lat=-9.24  jacobian=-0.135 radius=8.1  ...
[info] fold: ci=0 side=0 d=2805.3 lat=-13.47 jacobian=-4.146 radius=2.6  ...
[info] profile: 偏移雅可比最小 -4.146（ci=0 side=0 d=2805.3 lat=-13.47，该处半径 2.6 m），翻面的样品 75 个 / 共 8633 个
```

三处，**全在左侧缓冲带**：d ≈ 529、d ≈ 2321、d ≈ 2805。

**为什么这一个根因会让 7 条门禁一起红**（每条都有实测）：

- `ride chord 13.7 mm` / `deck poke` / `bumps 0.0097`：同一个 (x, z) 上有两层路面
  （沿竖线连打三层：9.8869 / 9.8733 / 9.5994），轮子与射线踩在**另一层**上，
  比本层高 13.6 mm。枚举覆盖该点的格子：`band=0` 的 d=528.6、528.8、**532.3** 三段。
- `terrain: apron 0.385`：`TerrainHeightAt` 在"外沿外 1 m"取到了**另一片平台**的
  深壳（`signedEdge=+0.015`，但另一个样品仍把这点判成平台内）。`CorridorIdAt` 报 −1，
  因为它按中线投影查，看不见"另一片平台"。
- `ground: follows 0.064`：外延面跟着发夹弯（R≈8.2 m）转过 ~180°，而碰撞地面是
  2 m 规则网格，直边弦高 κ·h²/8 = 4/(8×8.2) = **0.061**（与实测 0.0625 吻合）。

### 3.1 已经修好、**不要回退**的三处引擎缺陷（`b85bb77`）

1. `TerrainHeightAt` 原来在平台外沿是**硬切换**（外沿外 2 cm / 平台内 28 cm），
   跳变正好落在外沿上：门禁在外沿外 1 m 读到深壳，而 2 m 地面网格跨着这道崖插值
   又会在路面上冒头（+13 mm）。现在外沿两侧给同一个高度（`kTerrainApronDroop`），
   降深沿横向在 1.5 m 内完成，全在最外那条带底下。
2. 原来只取"最近样品"的边：相邻样品的外沿横向位置相差 ~1.1 m（d≈2803 实测），
   "外沿外 1 m"会被判成"平台内 7 mm"。现在按弧长**沿边插值**
   （`TerrainRef` 的 `prev/next/prevLen/nextLen`，t 钳到 ±0.5）。
3. 天花板（"别的平台底下的地面必须更低"）原来对自己也生效，把外沿那一支又压回低壳。
   现在排除选中的那个样品。

配套 API：`Track::TerrainSampleAt(x, z)`（返回用了哪个样品、点在外沿哪一侧、
`edgeLat/edgeDh/slope/lowDh`）。**门禁与构建器都读它**，不要各自再算一遍期望值。

## 4. 已试过并**撤回**的两个方案（不要再走一遍）

| 假说 | 做法 | 实测结果 |
|---|---|---|
| 样条切线丢了长度权重 | `HermiteCR` 换弦长参数化中心差分 `m = (p2−p0)·\|p2−p1\|/(\|p1−p0\|+\|p2−p1\|)` | **更差**：雅可比 −4.15 → **−4.26**，还打红 `surface: collision passes through every render vertex`（0.0080）与 `ground: follows`（0.064 → **0.891**） |
| 折点太稀（1 m 弯 / 10 m 直） | 把作者 0.5 m dense 折线整圈写进 `centerline.csv`（1870 → 10903 点） | fold **−4.15 → −0.205**、`ride chord`/`cell seams` **两条转绿**（方向对）；但**建出圈长** 5451.16 → **5458.02**，`laps: the checker band` 差 7.18 m，`lap-sim` 1:30.61 → 1:29.95 |

**第二条的结论必须留着**：翻面主要是**样条在"10 m 直道 → 1 m 弯"的折点间距跳变处
切出 R≈2.8 m 的尖折**造成的（源折线自己是 8.22 m，按引擎的 `HermiteCR` 逐字复现
也得到 2.85 m）。所以步骤 A 是"折点加密 **+ 圈长校准**"，两者必须一起做，
只做一半就会把 `laps: the checker band` 打红。

## 5. 待办：按顺序做，每步都有验收

### 步骤 A：折点加密 + 圈长校准（**不改地图形状**）

改 `tools/make_shanghai_intl.py::write_map()` 的折点段。当前锚点：

```python
    # ---- 折点：弯里 4 m、直道 16 m
    knots = []
    d = 0.0
    while d < lap:
        step = KNOT_STEP_CORNER if abs(curvature_at(d)) > CORNER_KAPPA else KNOT_STEP_STRAIGHT
        pos, _, _ = frame_at(dense, d)
        knots.append((d, pos[0], pos[1]))
        d += step
```

改成：

```python
    # ---- 折点：整圈都是 DENSE_STEP（0.5 m）
    #
    # 引擎对折点做弦长限定 Hermite（Track::Resample）。折点间距从 10 m 跳到 1 m
    # （直道 → 弯入口）时，弯入口的切线被 10 m 那个邻居带偏，样条在弯里切出一个
    # R≈2.8 m 的尖折——源折线自己是 8.22 m。平台横向偏移在那一带是 22 m，远超
    # 半径，于是整条带翻面（docs/track-surface-rework.md §H）。
    #
    # 这里本来就有 0.5 m 的 dense 折线（centripetal CR + 16 遍低通），只是落盘时
    # 又抽稀成 1 m/10 m。直接写 dense 点：样条没有可"平滑"的余地，建出来的曲线
    # 与源折线逐点一致。代价是 centerline.csv 从 62 KB 变成 ~350 KB。
    #
    # KNOT_STEP_CORNER/STRAIGHT 保留给维修区折线（那条本来就是直的）。
    knots = []
    d = 0.0
    while d < lap:
        pos, _, _ = frame_at(dense, d)
        knots.append((d, pos[0], pos[1]))
        d += DENSE_STEP
```

然后**必须**校准圈长，否则 `laps: the checker band` 会红（实测差 7.18 m）：

1. `& $env:MIMO_PYTHON tools/make_shanghai_intl.py`
2. 读**建出圈长**，用这一条（比解析门禁输出干净）：
   `.\build-static-avx2\apex-rush.exe --lap-sim --map shanghai_intl`
   看第一行 `[lap-sim] car=2025 map=shanghai_intl length=<L> m`。
   （实测改完折点这一步会得到 ≈ 5458.02；现在是 5451.16。）
3. 把文件顶部的 `LAP_TARGET`（现在是 `5451.24`）改成 `5451.24 * 5451.24 / <L>`
   （实测 `5451.24 × 0.998757 = 5444.47`），重跑第 1、2 步。
4. 迭代到 `|<L> − 5451.24| ≤ 0.5`。实测一次就够，保险起见量两次。

**验收（步骤 A 单独完成时）**：

- `profile: 偏移雅可比最小` 从 −4.146 升到 **≈ −0.205**（还没绿，正常）
- `ride: the contact surface is the tessellation (chord budget)` **转绿**
- `ride: the contact surface has no height steps at cell seams` **转绿**
- `laps: the checker band is painted on the lap line` 回到 ≈ 0.7 m（≤ 3）
- `lap-sim 2025` 回到 **1:30.6** 附近（不是 1:29.9）
- `section: collision matches ProfileAt`、`surface: collision passes through every
  render vertex`、`profile: kerb width is continuous` 仍绿
  —— 上一次这条在密集折点下曾红到 3.52 m/m，若复现，说明 profile.csv 的
  关键帧在某个 0.5 m 跨度内自身就变了 >0.2 m/m，用
  `git diff assets/maps/shanghai_intl/profile.csv` 找出那一行并追 `params(d)`
  的哪一个分支在跳（不要靠放宽阈值）。

### 步骤 B：内侧平台按半径收（**让翻面真正归零**）

在 `build_params_fn()` 里的 `params(d)` 中插入。**插入位置**：`if in_pit:` 那个抑制块的
结尾（锚点 `p[key] = p[key] * (1.0 - wp)`）之后、注释 `# 毫米级的带不是带` 之前。

**B0 —— 先对齐两把尺子（不做这一步，收宽度会乐观）。**
门禁量的是**样品对**：相邻样品间距实测 0.26 m，所以它的"半径"来自 **0.52 m 的跨度**
（`fold: ... ds=0.520 spacing=0.260/0.260`）。而生成器的 `min_radius_at()` 最短跨度是
**2 m**（`for half in (1.0, 2.0, ...)`），曲率集中在 0.5 m 内时它会**乐观 2~4 倍**。
实测：源折线 1 m 跨度最小 8.21 m，而门禁在 d=529.1 量到 **5.6 m**。
所以预算必须取**两者中更小的那个**。先加短跨度半径：

```python
def radius_local(d, lap, half=0.25):
    """0.5 m 跨度的局部半径：与门禁 `profile: platform never folds` 的样品对
    （实测 ds=0.52 m）对齐。min_radius_at 最短跨度是 2 m，曲率集中在半米内时
    会乐观 2~4 倍 —— 预算取了乐观值，收出来的宽度照样翻面。
    """
    t = abs(turn_deg((d - half) % lap, (d + half) % lap))
    return 2.0 * half / math.radians(t) if t > 1e-6 else 1e9


def radius_budget(d, lap, smooth=24.0):
    """设计半径预算：±14 m 滑窗最小（design_radius）再在 ±24 m 上三角平滑。

    为什么不直接用 design_radius：它是**滑窗最小值**，会在窗口切换处跳档；
    宽度直接取 min(需求, 预算) 时，预算的台阶会原样变成宽度的台阶，而门禁
    `profile: half width is continuous ≤0.30 m/m`、`kerb width is continuous
    ≤0.20 m/m` 就在那儿等着。三角核支撑 48 m ⇒ 宽度变化率被压到 ~(带宽/48)。
    """
    k = int(round(smooth))
    acc = 0.0
    wsum = 0.0
    for i in range(-k, k + 1):
        w = 1.0 - abs(i) / (k + 1.0)
        acc += w * design_radius((d + i) % lap, lap)
        wsum += w
    smoothed = acc / wsum if wsum > 0.0 else design_radius(d, lap)
    # 两把尺子里取更小的：平滑设计半径管"预算别跳档"，短跨度局部半径管
    # "别翻面"（门禁用的就是 0.52 m 的样品对）。
    return min(smoothed, radius_local(d, lap))
```

再在 `params(d)` 里插入：

```python
        # 硬约束：**内侧**平台的最外边界必须留在曲率半径以内 —— 偏移量达到半径时
        # 那条带穿过曲率中心翻面，那是几何事实，不是实现 bug（门禁
        # profile: platform never folds over itself，判据 = 偏移映射的雅可比 > 0）。
        #
        # 两个余量的区别（别混用）：
        #   KERB_CLEARANCE = 0.9   —— **硬约束**：平台外沿离曲率中心至少 0.9 m。
        #                            这是"能不能建出来"的界限，门禁要它。
        #   INNER_RADIUS_CLEARANCE = 1.2 —— 设计期望（弯内侧留 1.2 m 空地），
        #                            已经写在弯窗那段代码里，**这里不要用它**：
        #                            拿 1.2 当硬约束会在 R=8.2 的发夹弯上把
        #                            行驶面（7.00 + 0.25 = 7.25 m）也逼窄。
        R = radius_budget(dd, lap)
        # 内外侧符号**照抄生成器自己的既有用法**：见 wide_side 的注释
        # （"T14/T15 加宽段只加宽外侧"，那里写的是 wide_side = "l" if turn_deg(...) < 0）。
        # 即 turn < 0 → 左是外侧 → 内侧是右；turn > 0 → 内侧是左。
        turn = turn_deg(dd - 6.0, dd + 6.0)      # 12 m 窗口的净转角
        inner = "l" if turn > 0.0 else ("r" if turn < 0.0 else None)
        if inner is not None and R < 1e6:
            room = max(0.0, R - KERB_CLEARANCE)
            over = (p[f"half_width_{inner}"] + LINE_W + p["kerb_w"] +
                    p[f"runoff_in_{inner}"] + p[f"runoff_out_{inner}"]) - room
            # 收的顺序：缓冲带外段 → 内段 → 路缘 → **最后才**动半宽（行驶面）。
            # 理由：缓冲带是看不见的地，先收；路缘是赛道本体但很窄，只收宽度、
            # 高度按比例跟着变；半宽一动就是行驶面，只有"连缓冲和路缘都收没了
            # 还不够"时才动，而那意味着 R 已经小于路面自身的宽度 —— 属于地图几何
            # 问题，必须打印警告去查，不能静默收窄（见下面的自检）。
            for key in (f"runoff_out_{inner}", f"runoff_in_{inner}"):
                if over <= 0.0:
                    break
                take = min(p[key], over)
                p[key] -= take
                over -= take
            if over > 0.0:
                take = min(p["kerb_w"], over)
                p["kerb_w"] -= take
                over -= take
                # kerb_h 由 kerb_w 推出来（与文件里另两处同一式子），宽度变了高度跟着变
                p["kerb_h"] = KERB_H * (p["kerb_w"] / KERB_W) if KERB_W > 0 else 0.0
            if over > 0.0:
                # 只在 R < 路面自身半宽时才会走到这里：打印出来去查地图，不要静默收窄
                print(f"[taper] WARNING d={dd:.1f} R={R:.1f} 连半宽都要收 "
                      f"{over:.3f} m（路面自身就超出曲率半径）")
                p[f"half_width_{inner}"] = max(0.0, p[f"half_width_{inner}"] - over)
```

**收完的尾巴交给既有逻辑**：`MIN_BAND_WIDTH`（5 cm）归零与 `runoff_drop_*` 重算都在
**这段之后**（`# 毫米级的带不是带` 那一段），所以"收出 1~5 cm 的针"会被归零、
"收出 7 cm 的路缘"也会被归零。**不要**自己再写一遍归零。

**硬性自检（符号反了这条必失败）**：翻面现场三处全在 `side=0`（左）——
d≈529、d≈2321、d≈2805。所以收宽度必须**打在这三处的左侧**。做法：在插入段里
临时 `print(f"[taper] d={dd:.1f} turn={turn:.1f} R={R:.1f} inner={inner} over={over:.2f}")`，
确认这三处 `inner == "l"`；符号反了会去收右侧，`profile: platform never folds`
纹丝不动甚至更差。确认后删掉临时 print。

**第二个自检**：`[taper] WARNING` 那行**在最终结果里必须一行都不出现**。步骤 A 之后
源折线最小半径是 8.22 m，而路面自身半宽 7.00 + 边线 0.25 = 7.25 m < 8.22 − 0.9，
所以收宽度只会把缓冲与路缘收没，永远轮不到半宽。真出现 WARNING，说明步骤 A 没生效
或某处曲率仍然比 8.22 m 更紧 —— 去查那处，不要把那行删掉。

**顺序与理由**（写进注释，别省）：缓冲带是"看不见的地"，先收；路缘是赛道本体但很窄，
只收宽度、高度按比例跟着变；半宽是行驶面，最后才动。`MIN_BAND_WIDTH`（5 cm）归零与
落差重算都在**后面**，所以收完留下的 1~5 cm 针会被那段既有逻辑归零——**不要**自己再写一遍。

**验收**：

- `profile: platform never folds over itself` **> 0**（实测期望 ≥ 0.05）
- `profile: half width is continuous` ≤ 0.30、`profile: kerb width is continuous` ≤ 0.20
- `profile: band edges never cross` = 0、`no invalid cross profile` = 0
- 步骤 A 转绿的两条 ride 门禁**仍绿**
- `laps: the checker band` 仍 ≤ 3；`lap-sim 2025` 仍在窗口内
- 顺手看 `terrain: apron`、`ground: never pokes`、`ride: bumps` 应随之转绿
  （它们都是翻面的下游症状）；若没转绿，走步骤 C / D。

### 步骤 C：地面网格分辨率（唯一还需要单独决定的一条）

`ground: follows the analytic terrain` 0.0625 的来源已确证：外沿跟着 R≈8.2 m 的发夹
弯转，而碰撞地面是 `kGroundMeshStep = 2 m` 的**规则网格**（`rush-engine/src/track/collision.cpp`，
文件顶部常量），弦高 = h²/(8R) = 4/65.6 = **0.061**。这不是实现 bug，是"2 m 直边逼近
8 m 半径"的几何下限。**两条路，都不许改阈值**：

- **首选**：`kGroundMeshStep` 2.0 → **1.5**，弦高 → 1.5²/65.6 = 0.034 ≤ 0.05 ✓。
  代价：地面四边形 368945 → ≈656k（三角形 1.3 M，静态体重建一次）。看
  `[info] ground mesh: N triangles (M quads)` 与启动耗时；内存 ≈ 1.3M×3×12 B ≈ 47 MB。
- 备选：1.25（弦高 0.019，三角形 ≈1.9 M），只在 1.5 仍红时用。

**验收**：`ground: follows` ≤ 0.05；同时
`ground: every point outside the platform has a floor` = 0、
`terrain: the mesh never rises above the road` = 0、
`ground: never pokes above the drivable surface` = 0、
`ride: no wheel contact ever reaches the safety plane` = 0。

### 步骤 D：pit 汇入处（步骤 A–C 之后仍红才做）

若 `ride: bumps per 100 m at 250 km/h` 还红，先看现场打印（每次只打前 12 个峰）：

```
[info] bump: ci=1 f=0.14 d=707 m  a=21.11 g  residual=0.0000 m
[info] bump: ci=1 f=0.14 d=712 m  a=-0.91 g  residual=0.2819 m
```

0.2819 m 在 **ci=1（维修区走廊）**、d≈710：维修区汇入主赛道，轮子踩在**主赛道那张面**上。
这可能是"踩在别人的面上"的合法重叠，而门禁的剔除器要求"连续 ≥ `kOtherRun`(=20) 个样本
超 2 mm"（`src/tests/physics_tests.cpp`）。**先量清楚再改**：

1. 在 `RunRideSweepTest` 的 `sweep()` 里，对 `ci == 1` 且 `d ∈ [690, 730]` 打印逐样本的
   `residual` 与连续长度；
2. 用 `track.CorridorIdAt(Vec3{x, y, z}, 2.0f)` 判断这个 (x, z) **真正归属**哪条走廊。
   若归属主赛道（合法重叠）→ 把剔除判据从"长度"改成"归属"（半空间归属比长度更本质）；
   若归属 pit → 说明 pit 剖面在汇入段自己错了，去查 `pit_suppress_span` / `PIT_EDGE_DH` / `PIT_DROP` 的衔接。
3. **不许**直接放宽 `kOtherRun` 或把阈值改大。改判据必须同时写清楚"为什么长度不是
   正确判据"。

### 步骤 E：重记基线 + 文档

A–D 全绿之后：

1. 手感（目录不存在会失败，先建）：
   `New-Item -ItemType Directory -Force -Path .verify\shots`
   `.uild-static-avx2\apex-tests.exe --feel .verify\shots\feel_now.json`
   `& $env:MIMO_PYTHON tools\feel_diff.py tools\baselines\feel-baseline-2025.json .verify\shots\feel_now.json --only-changed`
   若确有超差且确认是几何改变的正当后果 → **同时**提交基线文件与
   `docs/feel-metrics.md` 的 before/after 表；否则回去查物理。
2. `docs/track-surface-rework.md`：§G 的 **G-09 状态改成"已修"+ 最终数值**；
   §H 末尾补"最终修法"（哪一步解决了哪一条）；**§H.1 保留**（负结果有价值）。
3. `docs/shanghai-intl-status.md` 更新赛道数据段（圈长、折点数、profile.csv 行数）。
4. 提交：引擎（若动了 `kGroundMeshStep`）先在子模块提交，再回主仓提指针；
   主仓显式 stage：`assets/maps/shanghai_intl/*.csv`、`tools/make_shanghai_intl.py`、
   `docs/*.md`、（必要时）`src/tests/*`。

## 6. 定义完成

```powershell
& $env:MIMO_PYTHON tools/verify.py --quick
# ==== 14/14 PASS ====
```

再逐条确认：三张图 `drive-test` 全 0 failures；`lap-sim` 两季都在窗口；
`feel` 0 项超差 / 0 项只在一侧；`git status` 干净；`.rushmap` 没被提交；
§2.4 表里的每一条绿线都对得上。

## 7. 禁止清单（违反任何一条，这一轮就当没做）

- ❌ 改 §2.3 那 7 条的阈值 / 容差 / 采样密度 / 剔除条件（**唯一例外**：步骤 D 里
  "先量后改"的归属判据，且要写清理由）。
- ❌ 动 `dist/`；`git push`；打 tag；`git add -A`；`--amend` 已发布的提交。
- ❌ 用 `debug-tools` 或其它 `build-*` 的数值做判定。
- ❌ 把 §3.1 的三处引擎修复改回去。
- ❌ 重试 §4 的两个方案。
- ❌ 为了绿而把基线 JSON 改成"与实现一致"。
- ❌ 在地图里"把发夹弯滤波到更松"来消翻面：T14 的 R=8.2 m 是真实值（官方 10.07 m，
  OSM 折线更紧），改它就是伪造地图。

## 8. 文件与函数索引

| 位置 | 作用 |
|---|---|
| `tools/make_shanghai_intl.py` | 地图生成器（唯一数据源）。`build_geometry()` 造 0.5 m dense；`geom()` 缓存弧长与曲率；`design_radius(d, lap)` 是 ±14 m 滑窗**最小**半径；`build_params_fn(lap).params(d)` 产出每个 keyframe 的剖面参数；`write_map()` 落盘 centerline/profile/markings/terrain/... |
| `rush-engine/modules/track.cppm` | `Track` 公开面：`BandsAt` / `ProfileAt` / `TerrainHeightAt` / **`TerrainSampleAt`** / `SurfacePointAt` / `CorridorIdAt` / `Cells()` / `Cells()` 之上的 `TrackCell`；常量 `kChordError=0.005`、`kTerrainMeshStep=10`、`kTerrainApronDroop=0.02` |
| `rush-engine/src/core/profile.cpp` | `EvaluateProfile()`：剖面 → `lateral[11]`/`dh[11]`/`material[9]` 的**唯一**生成点 |
| `rush-engine/src/track/track_model.cpp` | `Resample`（作者折点 → `HermiteCR` 24 细分 → 自适应重采样，采样步长地板 `kMinSampleStep = 0.1`）、`Tessellate`（`kMinCellWidth = 0.01`、`kSliceLadder`）、`TerrainSampleAt`（沿边插值 + 外沿同高 + 天花板）、`ApronDh`、`LocateGround` |
| `rush-engine/src/track/collision.cpp` | 布局：行驶面三角网格（读 `cells_`）+ 出赛道地面网格（`kGroundMeshStep = 2`，高度全读 `TerrainHeightAt`）+ 安全平面 |
| `src/tests/track_tests.cpp` | `profile: platform never folds`（§G-09）、`section:`、`tessellate:`、`surface:`、`ride: cell seams / chord budget`（含最坏 sag/接缝现场打印）、`terrain:`、`ground:`、`deck:`、`apron` |
| `src/tests/physics_tests.cpp` | `RunRideSweepTest`：轮子扫面（`kOtherResidual=0.002`、`kOtherRun=20`、bump 计数） |
| `src/tests/game_tests.cpp` | `laps:` 一族（含 checker band 与 `TotalLength()` 的打印） |
| `tools/verify.py` | 一键门禁：`check_gates`(drive-test) / `check_lapsim` / `check_lapsim_script` / `check_feel` / selftests / `check_maps`(mapconv `--verify` + 烧图) / 仓库卫生 |
| `docs/track-surface-rework.md` | §G 阈值账本（G-01…G-09）、§H 本次根因与证据、§H.1 两条被否决的修法 |
| `docs/never-again.md` | AP-01…AP-12（AP-11 = 限幅器，AP-12 = 不许"两个都不对凑一个"）+ §3 复查清单 |

## 9. 交接时的实况（照抄，便于对齐）

### 9.0 终局 — 2026-12-30（定义完成，§6 全过）

```
verify --quick    14/14 PASS
drive-test        test_circuit 0 / shanghai_p0 0 / shanghai_intl 0
fold              雅可比最小 +0.092，翻面样品 0 / 21306（起点 −4.15 / 75）
half width / kerb 连续性 PASS；band edges never cross = 0
ground: follows   0.011 m @ (−130.9, 230.2)（起点 0.73 / 更早 0.0625）
apron             0 台阶（8060 采样）· pit seam 0 咬不住 · deck 0 poke
lap-sim 2025      1:29.874（窗口 1:29.500–1:32.500）
lap-sim 2026      1:31.977（窗口 1:31.000–1:34.000）
feel              0 项超差 / 0 项只在一侧（基线未动）
profile keys      4524（<4800 崩溃线）· centerline 11010 · tessellate 178470 格
```

本轮相对 9.1 落地的增量（细节在 `docs/track-surface-rework.md` §H「最终修法」）：

1. **fold 收绿**：恢复「缓冲带不够收半宽」（旧 0.55 m 崩溃真因是物理堆 20 MB，
   不是半宽）；pit 让出区间 ±FOLD_RAMP 内豁免右半宽（保咬合缝）。
2. **物理堆 20 → 128 MB**（`rpcMemory.h`，dense 墙段 ~41k body+box ≈21 MB 打崩
   placement-new）；`CreateBody`/`AddBox` 空指针显式失败 + `EmitWall` 失败计数。
3. **ground: follows 0.73 → 0.011**，两处：
   - `BLEND` 30 → 10：内场等距脊（e≥21.15）整个交还作者地形，两段 y 差 4 m 的
     外延不再打架；
   - `TerrainSampleAt` `!near` 退到桶内中心最近样品（cover 缝里候选全灭时不再
     掉纯网格）；cover 地板试过 2 会把别的平台天花板引进 apron（0.307 红），已回退。
4. 门禁失败现场增强（`track_tests.cpp` ground worst 三函数并排 + 四顶点高度）——
   是失败输出的一部分，保留。

**未做（明确不做）**：改 §2.3 七条阈值（零改动）；`kGroundMeshStep` 保持 2.0
（步骤 C 的 1.5 方案不再需要——0.73 的真因是归属跳变不是弦高）；feel 基线未动
（0 超差）；§4 两个否决方案未重试。

**保留的备份**（已声明、非匿名临时脚本）：`.verify/make_shanghai_intl.wip-fold.py`
（fold 机器的恢复源）、`.verify/make_shanghai_intl.flip.py`（朝向翻转实验）、
`.verify/maps-shanghai-fold-wip/`（同批地图数据）。

### 9.1 本轮（步骤 A–D）之后 — 2026-12-29 晚

```
verify --quick    13/14 PASS  （唯一红：ground: follows）
drive-test        test_circuit 0 / shanghai_p0 0 / shanghai_intl 1
                  仅剩 ground: follows the analytic terrain (1.1734 / 0.05)
fold              雅可比最小 +0.092，翻面样品 0（原 −0.14 / 11 个）
half width        0.284 ≤ 0.30  绿
kerb width        0.177 ≤ 0.20  绿
ride cell seams   绿；chord budget 绿；bumps 绿；apron 绿
lap-sim 2025      1:29.876（窗口内；比官方杆位快 0.79 s，dense 折点的固有形状差）
LAP_TARGET        5445.37→最终 5444.90 区间迭代；ENGINE_TOTAL=5450.78（lap_line 米制）
折点              10890（整圈 0.5 m dense）
profile 关键帧    ~4500–4600（FOLD_RAMP=98；>4800 会把引擎打崩，见下）
```

**本轮落地（主仓 `tools/make_shanghai_intl.py` + 引擎两处）**：

1. 步骤 A：dense 折点 + `LAP_TARGET` 圈长校准 + `ENGINE_TOTAL` 换算 `lap_line`
   （修 checker band 6.34 m）；pit 抑制改连续 `weight()`（修 kerb 2.4 m/m）。
2. 步骤 B：`radius_local` = Hermite shear + 外接圆取小；`radius_budget` 平滑；
   **窗常量 `fold_room` + `FOLD_RAMP=98` 权重混入**（逐点 room 会把台阶写进宽度）。
   `FOLD_R_DERATE=0.78` 来自 T14 fold-worst（门禁 R 6.4 / 复现 8.2）。
3. 步骤 D：bumps 随几何修复自动转绿，未改剔除判据。
4. 步骤 C：`kGroundMeshStep` 试 1.5 反而 0.15→1.74（见 §9.2），已回退 2.0。

### 9.2 唯一残留：`ground: follows` @ (188.7, 140.2)

- 现象：`SurfacePointAt().height=10.174`（corridor=0、onProfile=0 → 走
  `TerrainHeightAt`），射线 `hit=9.001`，err=1.173；`body=0`。
- 同点 `TerrainSampleAt` 曾打印 `grid=7.608, covering=0` —— **与 10.174 对不上**，
  优先查 `SurfacePointAt` 2b 路径与 `TerrainSampleAt` 是否在不同状态下调用
  （terrainRefs_ / 桶索引），或 apron 分支返回了比 grid 高的值被谁盖掉。
- 试过并**撤回**：`kGroundMeshStep=1.5`（更差）；天花板软边界（apron 门禁 2.0 m 台阶）。
- 点位在中线左侧 ~23 m、左平台外（ext_l≈10 m），附近 `near.edge` 一会儿 29 m
  一会儿 10 m —— 与带宽沿弧长变化有关，但 covering=0 时天花板不参与。

### 9.3 引擎崩溃阈值（别再踩）

profile 关键帧 **> ~4800** 时 `--dump-scene` / `--drive-test` 直接
`0xC0000005`（`FOLD_RAMP=110` → 4811 键崩；`FOLD_RAMP=98` → 4559 键正常）。
`FOLD_RAMP` 目前钉在 **98**。加长 ramp 会增键数，动它先数 `profile.csv` 行数。

### 9.4 旧交接快照（步骤 A 之前，留档）

```
主仓 HEAD         4eda9f6  chore(track,docs): 现场打印补位置 + 记两条被实测否决的修法
引擎 HEAD         b85bb77  fix(track): 地形外沿改成连续（沿边插值 + 外沿两侧同高 + 天花板只管别的平台）
verify --quick    13/14 PASS
drive-test        test_circuit 0 / shanghai_p0 0 / shanghai_intl 7
lap-sim 2025      1:30.610（窗口 1:29.500–1:32.500）
lap-sim 2026      1:32.814（窗口 1:31.000–1:34.000）
TotalLength()     5451.16（作者源 LAP_TARGET 5451.24）
折点数            1870（弯里 1 m / 直道 10 m）→ 目标 10903（整圈 0.5 m）
centerline.csv    1992 行 → 步骤 A 后 ≈11000 行
profile.csv       776 行 → 步骤 A 后 ≈4200 行（关键帧，引擎在帧间线性插值）
行驶面格数        75311（shanghai_intl）
地面网格          737890 三角形 / 368945 四边形
```

## 10. 世界朝向（上赛"做反了"）：已修 + 留下的一个点

### 10.1 根因与修法

`project()` 原来是 `(x, z) = (east, north)`。引擎 up = +y，右手代数里 x×y=z，于是
真实世界的"东×北 = 上"被映射成 "x×z = −y" —— **一次反射**。整张地图是真实赛道的
镜像：上赛被跑成逆时针、T1 变左手弯。这种状态**几何完全自洽**，除了一条以外所有门禁
都绿，只有玩家一眼看得出。

修法两处（都在 `tools/make_shanghai_intl.py`）：

1. `project()` 返回 `(east, −north)`：`east×north ↦ x×(−z) = +y`，嵌入保定向。
2. `environment.csv` 的 `sun_dir` 的 z 分量反号（`0.62, +0.32` → `0.62, −0.32`），
   否则影子朝向仍留在镜像里。

外加一条**出锅前的断言** `assert_world_orientation(lap, lap_line)`：从计时线往后扫，
第一个"12 m 内转角 > 3°"的位置必须**向右**（真上赛 T1 是右手"蜗牛"弯，外部事实）。
判据只用引擎自己的代数（车辆几何右 = forward × up，见 `game_tests.cpp:404`、
`track_tests.cpp:2204`），不依赖任何 heading 符号约定。镜像的图现在**落不了盘**。

同一批还加了两条工程修正：
- `src/tests/main_tests.cpp` 开头 `setvbuf(stdout, nullptr, _IONBF, 0)`：门禁输出常被
  管道接走（`verify.py`），全缓冲会把崩溃前的现场全部丢掉，只剩一个 0xC0000005。
- **改完 CSV 一定要重烧 `.rushmap`**。`apex-tests --drive-test` 读的是
  `assets/maps/<map>.rushmap`（存在时），不是 CSV。这一轮有一次把"过期 rushmap +
  新 CSV"混着跑，地面网格从 368945 四边形涨到 367728×? 的错配状态，
  `AddTriMesh` 直接 0xC0000005,定位耗费了很久。`verify.py` 每次都会重烧，
  **手动跑 `apex-tests` 之前要自己烧一次**：
  `build-tools\tools\mapconv\mapconv.exe assets\maps\shanghai_intl assets\maps\shanghai_intl.rushmap`

### 10.2 留下的一个点（下一个要做的事）

翻面修好之后（`shanghai_intl` 7 红里 5 条已被宽度收敛那套消掉，见 §9/agent-bus #12），
翻转世界后只剩一处新的地面误差：

```
[info] ground: 1378 chart probes (8 covered above, 286 edge cells), worst 1.687 m at -191.9/138.9
```

即 `ground: follows the analytic terrain` 从 0.0625 m 变成 **1.687 m**（一个点）。
位置在 (−191.9, 138.9)、维修区那一带。下一步：

1. 在那一点打 `track.SurfacePointAt(x,0,z)` 与 `track.TerrainSampleAt(x,z)`，
   看 `onProfile / signedEdge / lowDh` 分别是谁（大概率是"主赛道与维修道两层平台
   在同一 (x,z) 上"的归属判断）；
2. 这属于 §3.1 的 `TerrainSampleAt` 多层归属问题，不是翻转本身 —— 反射是等距变换，
   它只是把原来的采样网格错开了半格，让那个一直存在的病点落进了探针。

### 10.3 建筑穿模：还没有门禁（下一轮第一件事）

`props.csv` 的摆放（`tools/make_shanghai_intl.py` 的 `PROPS`）**没有任何门禁**检查
"建筑压到路面/互相重叠"，所以它从来没被抓过。做法：
在 `track_tests.cpp` 里加一条零容差门 —— 对每个 `PropInstance`，用 `PropProto.positions`
算世界 AABB（位置 + yaw + scale，y 取 `TerrainHeightAt` 叠加），再与
`cells_`（或按走廊 `ProfileAt` 的横向范围）做 2D 足迹相交判定；相交即红。
先让它红，再修 `PROPS` 的 lateral / d 直到绿 —— 与"先让门变成真的"一致。
