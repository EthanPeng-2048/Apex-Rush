# PACEBORNE: Formula（《以速为生：方程式》）

Windows / Linux 局域网多人 F1 风格竞速游戏。纯本地、零外部运行时依赖、双击即玩；主机权威联机，客户端经 UDP 自动发现并用房间码加入。

**技术栈**：C++23 · Raylib · ENet · 自写 4 轮轮子探针悬挂 Simcade 车辆动力学 · 自有碰撞后端 Rush Physics Core（`rpc*`）· Rush Engine（异步运行时）· KVRec 落盘。

---

## 鼠标操作与计圈

- 菜单中移动鼠标选择，左键确认，右键返回。参数行可用滚轮调节，也可以点击左半行减小、右半行增大。局域网房间码可点选数字并滚动调整，点击标题确认。
- 驾驶时按住左键加速、右键刹车，同时水平移动鼠标转向，窗口中心为直行。松开双键后由键盘控制。
- 桌面版确认比赛后才构建赛道。加载页显示当前阶段，按 Esc 或鼠标右键取消。后台清理期间仍可看到活动指示条。
- 从发车格首次越过计时线不计完圈，第一圈从绿灯开始计时。倒回计时线再正向通过不会重复计圈。

## 构建

前置：CMake ≥ 3.28 + Ninja + 支持 C++23 named modules 的 Clang（Web 另需 emsdk）。

```powershell
# 游戏（Release，不构建工具）
cmake --preset release
cmake --build --preset release

# 发布/外发用（CRT 静态链接：目标机不需要 VC++ 运行库）
cmake --preset release-static
cmake --build --preset release-static

# 开发工具（mapconv：v4 CSV → .rushmap，含 v3 → v4 作者源升级；mapimport：GeoJSON/KML → 作者源）
cmake --preset debug-tools
cmake --build --preset debug-tools

# 门禁 / 基准（测试在独立的 apex-tests.exe 里，游戏二进制不含测试入口）
build\apex-tests.exe --drive-test   # 物理/赛道回归，0 failures 才算过
build\apex-tests.exe --bench 100    # 百车分段计时

# Web / WASM（先 source emsdk_env）
cmake --preset web
cmake --build --preset web

# 单文件离线 HTML（SINGLE_FILE + 内嵌 data/FileSaver → dist/apex-rush-single.html）
cmake --preset web-single
cmake --build --preset web-single
```

### Linux

桌面版在 Linux 上同样可构建，无 PowerShell 依赖（raylib 的补丁由 CMake 脚本
`cmake/patch_raylib.cmake` 完成，Windows / Linux 共用）。

```bash
# 外发用（静态 libstdc++/libgcc：目标机不会报 GLIBCXX_x.y.z not found）
CC=clang-24 CXX=clang++-24 cmake --preset release-linux-static-avx2
cmake --build --preset release-linux-static-avx2    # → build-linux-static-avx2/apex-rush

sudo apt install clang lld ninja-build cmake git pkg-config \
    libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev \
    libgl1-mesa-dev                 # Vulkan 后端另加 libvulkan-dev

# 编译器名因发行版而异：Debian/Ubuntu 常见 clang++-20 / clang++-24（无裸 clang++ 软链）
CC=clang-24 CXX=clang++-24 cmake --preset release-linux
cmake --build --preset release-linux     # → build-linux/apex-rush
ctest --preset release-linux             # rpc-* 物理测试，无需显示器
./build-linux/apex-tests --rc1-selftest   # RC1 协议/会话自检（无头）
./build-linux/apex-tests --net-selftest   # v4 网络自检
```

- 静态运行时在 Linux 上表示 `-static-libstdc++ -static-libgcc`（preset
  `release-linux-static` / `release-linux-static-avx2`）。libc / X11 / OpenGL 仍是动态：
  全静态二进制没法 dlopen 目标机真正装着的 GL 驱动。
- `linux` presets 不写死编译器，取 `CC` / `CXX`（缺省即系统 `cc` / `c++`）；
  装了多版本 clang 时用 `CC=clang-24 CXX=clang++-24`。
- **raylib 源码种子**：配置期优先用 `.deps/raylib-src/`，否则用仓库根
  `raylib-src/`（已检出的本地树）；两者都没有才会走 GitHub `FetchContent`
  克隆——无网或克隆极慢时会像“卡死”。Linux/WSL 请先保证二者之一存在。
- ThinLTO 需要 lld。配置期自动探测（含 Debian/Ubuntu 只有带版本号
  `ld.lld-20`、没有 `lld` 软链的情况）；找不到就只用 `-O3`，不报错。
  `-DAPEX_THIN_LTO=OFF` 可强制关闭。
- raylib 内嵌的 GLFW 默认只编 X11 后端（Wayland 会话走 XWayland）；需要原生
  Wayland 时加 `-DAPEX_GLFW_WAYLAND=ON`（另需 wayland/xkbcommon 开发包）。
- `--drive-test`、`--net-selftest`、`--rc1-selftest` 与 `rpc-*` 测试都是无头的
  （`--drive-test` 跑在 `NullBackend` 上），Linux 上不需要 X11/Wayland。只有
  `--shot` / `--menu` / `--settings` 这类截图路径要真实窗口。
- `web-single` 的最后一步打包仍用 PowerShell（要把多 MB 的 `.data` 做 base64），
  该 preset 需要 `pwsh`；普通桌面构建不需要。

### CPU 指令集（x86-64 / AVX2）

默认目标是 **x86-64 基线（SSE2）**：任何 x86-64 CPU 都能跑，包括支持 AVX2 的机器。

```bash
cmake --preset release-avx2         # Windows
cmake --preset release-linux-avx2   # Linux
```

`-DAPEX_NATIVE_ARCH=ON`（即上面两个 preset）把基线抬到 **AVX2 + FMA**：
clang/gcc 用 `-march=x86-64-v3`，MSVC 用 `/arch:AVX2`。它**不会**用
`-march=native`，所以产物仍然是可分发的——只要 CPU 支持 AVX2（Intel Haswell
2013+ / AMD Excavator 2015+）就能跑，不需要和构建机同款 CPU。代码里没有任何
AVX-512 路径，v3 就是硬上限。

注意该选项会让二进制在 **不支持 AVX2 的老 CPU 上直接崩**（非法指令），对外分发
用默认的 `release` / `release-linux`。非 x86-64 架构上该选项会被忽略并给出警告。

实测（`objdump`，x86-64 Linux，clang 24）：基线产物 `ymm` 引用 0 条；avx2 preset
产物 10k+ 条 `ymm` / 1.7k 条 `vfmadd`、**0** 条 `zmm`（即确实没有越过 AVX2）。

产物：`build/apex-rush.exe`（`release-static` 出到 `build-static/apex-rush.exe`，只依赖 Windows 自带 DLL；Linux 出到 `build-linux/apex-rush`）。配置与本机设置写在 EXE 同级 `config.rushconf`（KVRec；`config.ini` 已废弃）。Web 多文件在 `build-web/`；单文件离线包在 `dist/apex-rush-single.html`（构建后自动调用 `tools/pack-single-html.ps1`）。

---

## 目录结构

```
Apex Rush Online/
├── CMakeLists.txt / CMakePresets.json
├── config.rushconf          # 本机配置（gitignore）
├── assets/
│   ├── maps/                # v4 作者源 CSV（centerline/profile/bands/walls…）+ *.rushmap
│   └── models/              # 低模车辆等资源
├── src/                     # L3 游戏层
│   ├── main.cpp             # CLI 入口（--bench / --drive-test / 正常菜单）
│   ├── game/                # Game、Track、比赛循环
│   ├── audio/               # miniaudio 封装
│   └── ...
├── rush-engine/             # L2 引擎子模块（C++20 named modules）
│   ├── modules/             # rush.engine.{core,physics,render,input,events,job,runtime}
│   ├── src/                 # 实现（含 IPhysicsWorld 的 RPC 实现、input 线程）
│   └── third_party/         # L1 扁平：exstl · kvrec · rush-physics-core
├── third_party/enet/        # 局域网可靠 UDP
├── tools/                   # mapconv / mapimport、赛道/模型生成脚本
└── docs/                    # 活动文档（见下）
```

分层硬约束：

| 层 | 职责 | 禁止 |
|----|------|------|
| L3 游戏 | 玩法、UI、网络会话 | 不 include KVRec/exSTL/rpc.h；只 `import rush.engine.*` |
| L2 引擎 | 地图/配置、物理编排、渲染、输入事件、Job、仿真线程 | 车体只在此层；错误用 `rush::Result` |
| L1 物理/存储 | 碰撞内核、KVRec、exSTL | 无车体下沉；无异常控制业务流；符号 `rpc*` |

详见 [docs/architecture.md](docs/architecture.md)。

---

## 运行参数（摘要）

| 参数 | 说明 |
|------|------|
| （无） | 正常启动菜单 |
| `--drive-test` | 无头回归：物理稳定性 + 赛道 + 联机回滚，失败则非 0 退出 |
| `--bench [cars]` | 分段计时（默认 100 车），对照异步引擎性能 |
| `--map <name>` | 门禁/截图换地图（`assets/maps/<name>.rushmap`） |
| `--version` | 打印版本（`apex-rush 2.0.0 (rush-engine 0.1.0)`）后退出，不需要窗口/资源 |
| `--ui-selftest` / `--net-selftest` / `--rc1-selftest` | 无头自检（UI / 网络 v4 / 网络 RC1），失败非 0 退出 |
| `--shot <png>` `--menu` `--settings` `--dump-scene <obj>` | 截图 / 场景导出（QA 视觉） |
| `--game-port <n>` `--net-host <code>` `--net-join <code> [ip] [port]` `--player <name>` | 联机自动化 |

联机端口是**端口段**：游戏 `51230..51237`、发现 `51238..51245`，同一台机器开两个实例互不干扰；
Windows 的动态保留段随开机重掷，整段被占时自动退到固定回退段（`39780` / `39788` 起），公告里写的是
真正绑到的端口，启动日志会打 `[net] udp 51230 taken or closed, bound 39780 instead`。

物理后端只有一个：Rush Physics Core（`rpc*`，本仓 tree 内的第一方 fork）。`IPhysicsWorld` 仍是抽象接口，但**不再为不存在的实现写兼容分支**——qu3e 与 nudge 已按 [docs/track-surface-rework.md](docs/track-surface-rework.md) §4 整体删除。

---

## 文档索引

| 文档 | 状态 | 内容 |
|------|------|------|
| [docs/track-v4.md](docs/track-v4.md) | 现行 | 赛道与地图模型 v4：参数场 + 固定带表 + 单一横断面几何（P0 已交付） |
| [docs/release-v3.2.0.md](docs/release-v3.2.0.md) | 现行 | **v3.2.0 发行说明**：交付物、门禁、已知欠账（v3.1.0 / v3.0.0 / v2.0.0 的发行说明留在同一目录作历史） |
| [docs/architecture.md](docs/architecture.md) | 现行 | 系统分层、模块、异步运行时、物理后端 |
| [docs/input.md](docs/input.md) | 已实施 | 统一输入：input 线程、注册表、纯事件总线（无回调） |
| [docs/rpc-refactor.md](docs/rpc-refactor.md) | P0+P1 已实施；P2 设计稿 | Rush Physics Core 重构与性能 |
| [docs/rpc-optimization.md](docs/rpc-optimization.md) | 现行方案 | RPC 内核深度优化：算法 / 硬件 / 现代 C++ 三层清单与路线图 |
| [docs/perf-async-engine.md](docs/perf-async-engine.md) | 现行报告 | 百车同步 → 全异步引擎对比 |
| [docs/history/](docs/history/) | 归档 | 原始设计、KVRec 迁移方案（已完成） |

历史文档不再作为实现依据；行为以代码与上表现行文档为准。

---

## 许可与资源

- 车辆模型等资源许可见 `assets/models/racecar/License.txt`。
- 第三方库各自保留许可证（见各 `third_party` / `rush-engine/third_party` 下 LICENSE）。
