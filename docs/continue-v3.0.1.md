# 续作：v3.0.1（地面着色收尾 + 其余欠账）

写给"重启之后接手这个仓库的 agent"。读完这一篇就能直接开工，不必回溯上一轮的对话。

## 0. 三件立刻要知道的事

1. **v3.0.0 是已封存的试玩版，不要覆盖它。**
   - 主仓 `91b61c4`、引擎子模块 `8b85952`，工作区当时干净。
   - 发行包：`dist/apex-rush-3.0.0-win64-avx2-static.zip`（10.03 MB，exe 3,352,576 B）。
     **未打 tag、未 push**——用户裁定"保留留给我的试玩版"，所以远端一律不动。
   - 后续修复在 `91b61c4` 之上继续走，将来若要发包，另起 3.0.1 的包名与目录。

2. **当前工作树有未提交改动**（`m rush-engine`，引擎侧 5 个文件，见 §2）。
   最后一次 `cmake --build build-static-avx2 --target apex-rush` **成功**，可编译；
   但地面着色这一项处于"改到一半的有意中间态"，§2 的三条待办不做完就发包会掉画质。

3. **用户不需要赶工**（原话"这次不需要赶工"）。宁可多测一次，也不要先交半成品。
   动远端（push/tag）、覆盖 `dist/`、删除既有文件之前一律先问。

## 1. 环境备忘

- 仓库：`C:\Users\ethan\Codes\Apex Rush Online`（win32 / **PowerShell 5.1**）。
- **不支持 `&&`**：命令串行用 `;` 或 `if ($?) { }`。
- **内联 python 会被吃引号**：一律先写 `.py` 文件再跑；Python 用 `$env:MIMO_PYTHON`，
  ripgrep 用 `$env:MIMO_RIPGREP_PATH`。
- `rush-engine` 是 **git 子模块**：引擎改动要在子模块里单独提交，再回主仓提指针。
- 构建目录按主题分散，**v3 的权威构建是 `build-static-avx2`**（`apex-rush.exe` +
  `apex-tests.exe`）。旧的 `build/`、`build-avx2/`、`build-gfx/` 等是各轮实验产物，不要拿来判定。
- `CMakeLists.txt` **先落文件再改构建**，反过来全仓配置会挂。
- 改地图 CSV 后必须重烧 `.rushmap`：`build-tools/tools/mapconv/mapconv.exe <dir> <map>.rushmap`。

## 2. T17 地面着色：已完成部分 / 待完成

### 2.1 已完成（有价值，保留）

- **`unlit` 原本是个死参数**，这是上一轮的真正病根：
  - `raylib_impl.cpp::DrawMesh` 只要 `texture != kInvalidTexture` 就固定绑 `litShader`，
    `unlit` 形参一次都没被读；`kTexUnlitFrag` 编了、加载了、从没被用。
  - `headless_impl.cpp::DrawMesh` 无条件 `st.lit = true`。
  - 已修：raylib 按 `unlit` 选 `texUnlitShader` / `litShader`；headless 改成
    `st.lit = !unlit`；`BeginScene` 里给 `texUnlitShader` 推 `viewPos`/`fogColor`/`fogDensity`
    （否则远处地面不跟着雾走，天与地接缝会露硬边）。
- `modules/track.cppm`：`Draw` 增 `bool unlit`。
- `geometry.cpp`：`upload(chunker, texture, unlit)`；条带贴图桶、地形桶传 `true`；
  props / 树 / 标线 / 护栏传 `false`（贴图 props 必须留在 lit，它们的颜色没烘光）。
- `LightBake` 结构（把原先 props 段里的 `shade` lambda 提成具名类型）+
  `PushQuadNColors`（四角各一色的发顶点函数，`PushQuadN`/`PushQuadColors` 都改走它）。

### 2.2 关键测量（别重复踩）

- A/B 基线：`dist/apex-rush-3.0.0-win64-avx2-static/apex-rush.exe`（v3.0.0，19:49）
  vs 新构建。两次渲染的 **SHA256 不同、字节数完全相同**（3,687,468 B）——
  **不要用文件大小判等**。
- 把光烘进地面顶点色后实测 `[bake-debug] upFactor=(1.0000,1.0000,1.0000)`：
  **8 位顶点色存不下 ×1.39 的增益**，`LightBake::Apply` 里的 `Clampf(…,0,1)` 把增益整段裁掉，
  地面等于裸反照率。实测路面 mean 54.08 → 41.52、草地 181 → 132。
  "烘了却没变化、还更暗"就是这一个夹取造成的。
- **结论（已定，别再反复）**：地面**不烘光**。本作对水平贴地表面（路缘漆 0.77/0.93、
  标线 0.91、缓冲区 0.38）的既有约定是"反照率即显示色、不叠曝光增益"，只有朝向丰富的
  props 才烘 lambert。地面跟这条约定，路面才和它自己的路缘、标线处在同一个亮度体系里，
  视觉上也更像真沥青。对照图：`%TEMP%\unlit_ab\before.png`（v3.0.0，路面发白发蓝）与
  `after.png`（裸反照率 unlit，深灰、层次清楚）。

### 2.3 收尾记录（T17 已完成，2026-12-28 21:0x）

做完了 §2.3 原计划的四条，只差提交：

1. `PushStripQuad` 去掉了 `const LightBake& light` 形参与四色分支，回到单色 `PushQuadN`；
   地形 `colors[i] = light.Apply(kUp, c)` 改回 `colors[i] = c`。
2. `PushQuadNColors` **保留**——它现在是 `PushQuadN` 与 `PushQuadColors` 的共同实现
   （一份发顶点逻辑，两个薄包装），不是死代码。`LightBake` 只留给 props。
3. 实测（`tools/shot_stats.py`，无头同参数同帧）：

   | 区域 | v3.0.0 | 最终 | 说明 |
   |---|---|---|---|
   | 路面-中距 | 76.42 | 57.27 | 回到 materials.csv 的沥青反照率量级 |
   | 左侧草地 | 130.69 | 111.20 | 同上，草 0.46 |
   | 整幅 | 97.12 | 86.40 | 语义：地面不再叠 ×1.39 曝光增益 |

   §2.3 原来写的"路面回到 ~53"是错的方向（当时把 after.png 当成了终点，而 after.png 的
   沥青顶点色其实已被裁成纯白——那是 bug 的产物）。**最终值 57 才是对的**：路面平均亮度
   ≈ 贴图均值 × 反照率，和路缘漆/标线同一量纲。
4. **GPU 通路也验过**（`kTexUnlitFrag` 此前从没被真正用过，等于没验过）：
   带窗口 `--shot` 出图正常，无 shader 编译报错、无黑地面；窗口版 A/B 同样路面 −16、
   草地 −13，方向与无头一致（差异比无头小是 mipmap 把纹理噪声平均掉了）。
5. 门禁：`python tools/verify.py --quick` = **9/10 PASS**，上赛 5 条红数值一字未变
   （0.0129 / 0.0065 / 0.8976 / 1.0000 / 0.372）；`net-selftest` / `ui-selftest` OK；
   三图 drive-test 0 / 0 / 5。

## 3. 命令速查

```powershell
cd "C:\Users\ethan\Codes\Apex Rush Online"

# 构建（游戏 / 测试分两个目标，测试不在游戏 exe 里）
cmake --build build-static-avx2 --target apex-rush
cmake --build build-static-avx2 --target apex-tests

# 无头出图（熄屏、无窗口、要可重复时）
$env:APEX_FORCE_HEADLESS = "1"
.\build-static-avx2\apex-rush.exe --shot "$env:TEMP\x.png" --map shanghai_intl

# A/B 像素统计
& $env:MIMO_PYTHON tools\shot_stats.py "$env:TEMP\before.png" "$env:TEMP\after.png"

# 门禁
python tools/verify.py --quick      # 日常；全量约 10–15 分钟
.\build-static-avx2\apex-tests.exe --drive-test shanghai_intl

# 圈速标尺（物理数据的独立旁证）
.\build-static-avx2\apex-rush.exe --lap-sim 2025     # 1:30.454
.\build-static-avx2\apex-rush.exe --lap-sim 2026     # 1:32.670
```

**测量前先看 exe 的 mtime**：并发跑 `--drive-test` 占住 exe 时 `lld-link: permission denied`
会让 ninja **不替换二进制**，于是"源码改了、量到的还是旧值"。这个坑真实吃过一次。

## 4. 剩余欠账（T18–T22）

按"玩家能感知 → 只是架构债"排序。逐条做完再打包。

### T18　补 `assets/maps/shanghai_intl/limits.csv`

14 条判罚阈值目前全部落到 v5 默认值，因为上赛这张图没有 `limits.csv`
（`test_circuit`、`shanghai_p0` 都有）。列格式照抄 `assets/maps/shanghai_p0/limits.csv`，
数值按上赛实际配平（5.451 km、16 弯、维修区限速 60 km/h 等国标）。
配套把 `src/game/rules/RuleGates.cpp:1278` 的断言从 `authorFiles >= 1` 收紧到
**每张图都必须自带 limits.csv**——现在是"至少有一张有"就放行，等于给缺数据开了后门。

### T19　2026 车的 aero / X 模式接线（最显眼的赶工缺口）

启动就会打印一行现成的清单：

```
[car-data] WARN assets/cars/2025.csv: 这些字段在驾驶侧没有对应参数，未生效：
width_mm, tyre_mu_lon_ratio, aero_cla_straight_ratio, aero_cda_straight_ratio,
aero_active, aero_drs, aero_actuator_ms, aero_straight_radius_m, ers_recover_mj,
ers_continuous
```

最要紧的是 `aero_active` / `aero_*_straight_ratio` / `aero_actuator_ms`：
**开 2026 车时 X 模式根本不存在**（数据里有、驾驶侧没接）。桥在
`rush-engine/src/lapsim/lapsim.cpp`，接线点在 `src/game/Game.cpp:288` 附近的
`VehicleParamsForSeason(...)`。2025 的 DRS 已有对应物，2026 的低阻模式要按同样的
"能力位 + 副翼状态"路径补，别新开一套。
~~`drive_share`（动力分配）与 `rolling_resistance`（滚阻）次之。~~
**这两列已于 T-07 接线**（2026-12-31）：`drive_share → comTargetZ → 质心偏移`、
`rolling_resistance → rollResistForce`（独立实参，别并进 `brakeForce`），
门禁在 `src/tests/physics_tests.cpp` 的 `RunStaticLoadShareTest` /
`RunRollingResistanceTest` / `RunCoastNoLockTest`，读数见 `docs/feel-metrics.md` §5.8。
上面那行 WARN 里已经不含这两列了。

### T20　两处数据严谨性

- `rush-engine/src/lapsim/lapsim.cpp:171-172`：`strtof` 忽略了 `endptr`，
  `loadExp=5`、负数功率这类坏值会被静静接受。补 endptr 检查 + 物理范围校验，
  失败要**说出来**（AP-10：不许静默失效）。
- 2026 车 `tyre_fz_ref_n = 2000`，与真实静态轮载 1884 N 不符，等于多给约 1.6% 抓地。
  按 `assets/cars/2026.csv` 的轴荷与车重反算后改正，并在 `docs/physics-v3.md` 记来源。

### T21　HUD 最后三处下沉

- `src/game/Game.cpp:1660-1700`（黄/蓝旗横幅）、`:2336-2348`（RACE SETUP 面板）、
  `src/net/LanGame.cpp:840-850`：仍由游戏层直接画矩形/文本。
- `rush-engine/modules/hud.cppm:147-164` 把 `detail::*` 整片导出——应收窄到真正需要的
  几个符号，否则下沉等于没下沉（游戏层仍能碰实现细节）。

### T22　上赛 5 条红门禁（工作量最大）

其中 3 条卡在 `TerrainHeightAt` 的覆盖判据上。**上一轮的正确方向已经查明但没走完**：
软最小（`1/E^p` 平滑）**只作用在外延项**，`ceiling` 与 `lowDh − 0.20` 必须保持
`min` 的硬语义。整段套软最小会把硬下限平均掉，实测 `ceiling` / `mesh never rises`
从 0 变 5，所以那次改动已回滚。动手前先读 `docs/shanghai-intl-status.md`
和 `docs/never-again.md` 的 AP-03（不许用容差常量圆几何差异）。

## 5. 不许做的事

- **绝对不许**用 PowerShell 批量替换 `.cpp/.h`（`-NoNewline` / `Set-Content`）：
  曾把 `Game.cpp`(4000 行)、`main.cpp`(5900 行) 抹成单行报废。只用编辑器级精确替换，
  或写 `.py` 做花括号匹配的拼接。
- **整帧逐像素相等不能当门禁**（3D 背景按时间动，同 exe 连跑两次能差 42–94%）。
  用 `tools/shot_stats.py` 的区域统计，或"不透明主题色像素集合"。
- 不许留死参数/死函数（`unlit` 就是活例子：声明了、文档写了、没人读）。
- 不许把 `docs/never-again.md` 的 AP-01…AP-10 当建议：命中即驳回，门禁全绿也不行。
- `dist/apex-rush-3.0.0-win64-avx2-static*` 是用户的试玩版，不要覆盖、不要重打包进同目录。

## 6. 会话开场该做的三件事

1. 读这个文件 + `docs/agent-bus.md`（最新的 `#N` 条目）。
2. `git log --oneline -3`、`git status`、`git -C rush-engine status`：确认工作树还是 §2 那个状态。
3. `cmake --build build-static-avx2 --target apex-rush` 先建一次，确认接手的树是可编译的，
   再动任何代码。

## 7. 音频子系统（v3-audio 那条线，2026-12-29 完工）

**一句话**：`rush.engine.audio` 是新的引擎模块（DSP 核心），游戏层只留设备；
`apex-tests --audio-selftest` 是它的门禁，八类声源全部由物理状态驱动。
细节与字段表全在 **[audio.md](audio.md)**，这里只记交接要点。

1. 新增文件：引擎 `rush-engine/modules/audio.cppm` + `rush-engine/src/audio/*.cpp`（13 个），
   游戏层 `src/audio/CaptureAudio.{h,cpp}`（离线设备，只进 `apex-tests`），
   数据 `assets/audio/*.csv`（4 个），工具 `tools/audio_stats.py`，文档 `docs/audio.md`。
2. 构建：`rush-engine/CMakeLists.txt` 加了模块与源文件；根 `CMakeLists.txt` 只在
   `apex-tests` 源清单加了一行 `src/audio/CaptureAudio.cpp`（游戏二进制不含离线设备）。
   **`build-audio` 是本条线的构建目录**（不要用 `build-static-avx2` 判它，那个目录归 v3 主线）。
3. 接线只在 `Game.cpp` 的两处音频块 + 三个新私有成员/方法（`MakeAudioState` /
   `PushNeighborAudio` / `LoadSettings` 里一行 `SetSeason`）。物理、规则、渲染一行没动。
4. 实测（`build-audio\apex-tests.exe --audio-selftest`）：**0 failures**；事件延迟 1.31 ms；
   末级真峰值 −0.20 dBFS（直通同一场景 +5.32 dBFS、3156 个削波样本 -> 判据的判别力自证）；
   确定性（逐声源 + 整总线 + 跨实例）全绿；DSP 114 µs / 128 帧 = **4.3% 一个核**。
5. `tools/verify.py` 的 `check_selftests()` 加了 `--audio-selftest`（判据取退出码，阈值一条没改）。
   **接手的人注意**：这会让日常门在没有重建 `apex-tests` 时先红一条，属正常。
6. 明确没做（理由在 audio.md §7）：路肩/触底的**游戏内接线**（等物理层把 `SurfaceClass`
   带进 `ContactEvent`，DSP 已就绪）、HRTF/遮挡、样本库、卷积混响、绝对 dB SPL 标定。


## 8. 展示名已改（2026-12-30，只动展示层）

1. 对外显示名改为 **PACEBORNE: Formula**（中文《以速为生：方程式》）。品牌设计稿在 `docs/brand.md`，
   检索记录与迁移进度在 `docs/series-plan.md` 的品牌迁移段。
2. 改到的位置只有五处：窗口标题（`src/main.cpp` 的 `raylibBackend.Init`）、主菜单标题
   （`Game.cpp` 的 `BuildMenuScreen`，`APEX RUSH` → `PACEBORNE`；都是 9 个字符，但实测标题宽
   415 px，旧注释里写的"≈ 390 px"只是估算）、`README.md` 首行、
   `CREDITS.txt` 首行、发行包名（`tools/package_win.ps1` → `paceborne-formula-<ver>-win64-avx2-static.zip`）。
3. 顺带修了主菜单暗底：它按"居中于按钮列"算，而标题是从 `s.x` 左对齐，旧名凑巧没露头，
   新名越界 —— 实测左右留白 80/5 px → 37/37 px。改动在 `Game.cpp` 的 `RenderMenu`。
4. **源码标识一律没动**：`project(ApexRushOnline)`、`apex-rush.exe`、`apex-tests.exe`、`APEX_*` 宏、
   `config.rushconf`、`Fnv1a("apex-rush-lan-v1")` 协议盐、`--version` 输出、仓库目录名与 remote。
   因此**包名与 exe 名暂不一致**（`paceborne-formula-*.zip` 里仍是 `apex-rush.exe`），这是有意的取舍。
5. 商标仍未核：WIPO / USPTO / TMview 三个入口在本机被反爬拦下，发布前必须人工在浏览器完成。
6. 门禁：`python tools/verify.py --quick` 14/14 PASS（三张图 drive-test 全 0 failures）。

## 9. 建筑摆放（2026-12-30 重排 + 新增门禁）

一句话：**上赛的 props 从来没人管过和路面的关系**，15 栋外包建筑里有 4~6 栋直接站在
沥青上（玩家原话"建筑物全跑赛道上了，都没法开"）。本轮把 `PROPS` 整表按真实建筑
重排，并补上零容差门禁。

1. 改 `tools/make_shanghai_intl.py` 的 `PROPS`（规则写在表头上）→ 重生成
   `assets/maps/shanghai_intl/props.csv` → 重烧 `.rushmap`。**其它 CSV 逐字未变**
   （`git diff --stat assets/maps/shanghai_intl/` 只有 props.csv）。
2. 新门禁 `props: no footprint on the racing surface` / `... on the pit lane`：
   `src/tests/track_tests.cpp` 的 `RunPropPlacementTest`，三张图都跑，带 AP-09 判别力自证。
   A/B 已验证：旧 `props.csv` 报 4 栋压主赛道 + 1 栋压维修道，现行报 0。
3. 摆放表、规则、OSM 锚点与门禁细节：**`docs/buildings-shanghai.md` §4.2 / §4.3**。
   根因与实测：**`docs/shanghai-intl-status.md` §9**。
4. **留给下一轮的头号欠账**：本图**维修区相对真实世界是镜像的**（OSM
   `building=garages` 在 `rgt` 负号侧，本图维修道在正号侧）。就是
   `docs/track-orientation.md` §5 那条 `PIT_SIDE` 常量，一直没落地。修它要同时翻
   维修道偏移 / 主赛道加宽侧 / `PROPS` 符号，会动路面几何与 5 条门禁基线 ——
   单独一轮做，别顺手改。修好之后 `start_gantry` 在维修道沥青上的那个例外要删掉。
5. 门禁现状：三张图 `--drive-test` 0/0/0，`python tools/verify.py --quick` 14/14 PASS。
