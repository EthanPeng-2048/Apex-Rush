# Apex Rush Online v2.0.0

发布于 2026-12-20。Windows / Linux / Web 同一份源码、同一套无头门禁。

**一句话**：这一版把"路面"和"联机"两件从根上重做过——行驶面是**唯一一份三角网格**（渲染和碰撞同源），
联机端口不再是固定值而是**端口段 + 固定回退段**；物理后端只剩一个（qu3e / nudge 已删）。

---

## 1. 交付物

| 包 | 内容 | 说明 |
|---|---|---|
| `apex-rush-2.0.0-win64-avx2-static.zip` | `apex-rush.exe` + `assets/` | Windows x64，**静态 CRT**（目标机不需要 VC++ 运行库），x86-64-v3 基线（AVX2+FMA，Intel Haswell 2013+/AMD Excavator 2015+） |
| `apex-rush-2.0.0-linux-x64-avx2-static.tar.gz` | `apex-rush` + `assets/` | Linux x86-64，**静态 libstdc++/libgcc**（不会报 `GLIBCXX_x.y.z not found`），X11/OpenGL/glibc 动态 |
| `apex-rush-2.0.0-web.html` | 单文件离线 HTML（4.5 MB） | 内嵌 wasm + 地图数据 + FileSaver，双击即玩，需要 WebGL2 的浏览器 |

解压即玩，不需要安装器、不需要联网、不写注册表。配置写在可执行文件同级的 `config.rushconf`（KVRec）。

校验和（SHA-256，同时写在 `dist/SHA256SUMS-2.0.0.txt`）：

```
244166a2e8b4cebedb4ea02305554c0b9b9c5926568be9a7ac47038f976db9c0  apex-rush-2.0.0-win64-avx2-static.zip
b3f64b9c10c646c275dacea6e7f50ce0bf4b1596b28e7b33f616e2c53c9b4e86  apex-rush-2.0.0-linux-x64-avx2-static.tar.gz
d3d00fa5447bc85b2790e65a456b87a37fcfa4318d86461c2657dacce37e0eba  apex-rush-2.0.0-web.html
```

> AVX2 构建在不支持 AVX2 的老 CPU 上会以非法指令崩溃。需要更老的机器请自己用
> `cmake --preset release-static`（x86-64 基线）/ `release-linux-static` 编一份，见 §5。

---

## 2. 这一版做了什么

### 2.1 行驶面重做（R1–R4，详见 [track-surface-rework.md](track-surface-rework.md)）

- **一份几何**：路面碰撞体就是渲染用的那张三角网格（`rpcTriMesh`），不再有"合并平板 + 补偿常量"。
  接缝高度残差从**毫米级台阶**降到 0.03 mm（实测 seam step 0.00003 m）。
- **轮子是查询，不是刚体**：`IPhysicsWorld::ProbeWheel` 每轮 2 个球体探针取最深接触；压缩量由碰撞给出，
  静态压缩 = `mg/(4k)` = 0.048 m（门禁 `suspension: static compression`）。弃用射线（"射线打空 = 腾空"）
  和"挂在车身上的轮子碰撞体"（会给同一个自由度两套力律）。
- **出赛道有地面**：地形碰撞网格按 2 m 采样覆盖走廊外 40 m，严格低于路面，骑上草地不再追地板。
- **后端收口**：qu3e 与 nudge 整体删除（代码/目录/CMake/CLI/配置项/菜单行/探针），只剩 Rush Physics Core。

### 2.2 联机端口（v2.0.0 修掉的**产品级缺陷**）

旧版本把游戏端口写死成 51230、发现端口 51231。Windows 的动态保留段随开机重掷，某些机器上
`51174–51273` 整段被系统占掉（`netsh int ipv4 show excludedportrange protocol=udp` 可查），于是：

- 主机 `bind` 失败 → 根本没开成房，界面却进了大厅（现在：立刻报 `COULD NOT OPEN A UDP PORT`）；
- 发现的"优雅回退"退到**临时端口**，而广播扇出照旧打向固定段 → 两个实例在同一台机器上互相看不见，
  现象与"没人在开局"完全一样。

现在：

| 服务 | 首选段 | 回退段 |
|---|---|---|
| 游戏 | `51230..51237` | `39780..39787` |
| 发现 | `51238..51245` | `39788..39795` |

- 每段 8 个端口，同一台机器开两个实例各绑一个，不用改配置。
- 回退段是**固定的第二段**（不是临时端口），对手能独立算出来，广播/组播会同时覆盖两段。
- 公告里的 `gamePort` 现在是 `ITransport::BoundPort()`——**真正绑到的端口**；客户端照它连。
- 启动日志会直说：`[net] udp 51230 taken or closed, bound 39780 instead`、`[disco] udp 39788 (fallback block)`。

### 2.3 联机（RC1 主机权威）

- **修掉"房间永远不出现在列表里"**：`Advertise()` 只给定时器上弦，数据报由 `Poll()` 发出，而游戏只在
  房间列表那一屏 `Poll` 发现层——主机停在 Lobby，一个字节都不发。现在会话层自己 Poll，游戏也不再按屏幕条件 Poll。
- 协议版本 v4 = 3、RC1 = 0x12：`RulesPacket` 删掉了没人读的 `physicsEngine`（它一直在对外宣告一个已删除的后端）。
  旧版本对端会被版本检查干净拒掉，不会误解析。
- 每秒一次的会话统计日志改成 `[net] verbose=true` 才打。

### 2.4 其它

- `--version`（`apex-rush 2.0.0 (rush-engine 0.1.0)`），不需要窗口/资源。
- Web：修掉**网页版从来没出过声**的 bug（miniaudio 的 WebAudio glue 读了 `Module.HEAPF32`，新版 Emscripten
  已不再把 HEAP 视图挂上去 → 每次点击后音频回调每帧抛异常）。
- 三平台**零编译警告**（vendored enet / miniaudio 的第三方告警按 target / TU 定向关掉，并写明原因）。
- 构建系统：新增 `release-linux-static` / `release-linux-static-avx2`；`debug` 不再和 `release` 共用 `build/`；
  `cmakeMinimumRequired` 提到 3.28（与 `CMakeLists.txt` 一致）。

---

## 3. 怎么玩

**Windows**：解压，双击 `apex-rush.exe`。`W/S` 选择，`Enter` 确认。
**Linux**：`tar xzf ...; cd apex-rush-2.0.0-linux-x64-avx2-static; ./apex-rush`。
**Web**：浏览器打开 `apex-rush-2.0.0-web.html`（WebGL2）。**必须先点一下画面**——浏览器要求用户手势才允许出声。

联机（局域网）：菜单 → `LAN RACE` → 输名字 → `HOST RACE` 开房 / `JOIN RACE` 搜房。
两台机器要在同一网段；房间列表为空时先看屏幕下沿那行诊断（`UDP 39788 MCAST TX/RX`），
它会告诉你"没有房间"还是"发现 socket 没起来"。

命令行（自动化 / 无窗口）：

```bash
apex-rush --drive-test              # 无头回归：物理 + 赛道 + 联机回滚，失败非 0 退出
apex-rush --drive-test --map shanghai_p0
apex-rush --net-selftest           # 网络自检（协议 + 会话 + 真 socket）
apex-rush --rc1-selftest           # RC1 协议/会话自检
apex-rush --ui-selftest            # UI 事件层自检
apex-rush --bench 8                # 分段计时
apex-rush --version
```

---

## 4. 本版的验证证据

三个平台都是**同一份源码**，全部门禁由设计给出期望值（不是"量出来多少填多少"）。

| 门禁 | Windows | Linux (WSL, clang 24) | Web |
|---|---|---|---|
| `--drive-test`（test_circuit） | 0 failures | 需要显示（本机无 xvfb），靠 rpc 单测覆盖同一内核 | — |
| `--drive-test --map shanghai_p0` | 0 failures | 同上 | — |
| `ctest`（rpc 物理内核） | 5/5 | 4/4（`drive-test` 需显示） | — |
| `--net-selftest` | OK | OK | — |
| `--rc1-selftest` | OK | OK | — |
| `--ui-selftest` | OK | — | — |
| 真实浏览器加载 | — | — | 0 console error，可键盘操作，画面正常 |
| 编译警告 | 0 | 0 | 0 |

行驶面关键实测（test_circuit / shanghai_p0）：

| 指标 | 值 |
|---|---|
| 接缝高度台阶 | 0.00003 m / 0.00004 m（门槛 0.2 mm） |
| 顶点法线偏差 | 0.052° / 0.028°（门槛 0.1°） |
| 250 km/h 每 100 m 垂向脉冲 | 0 / 0（门槛 0） |
| 300 km/h 丢面 / 穿透 | 0 / 0 |
| 静态压缩 | 0.048 m（门禁 `suspension: static compression`） |
| 探针把 vehicle 段 | 0.0594 → 0.1421 ms/step（8 车 240 Hz，见 §6 F-07） |

---

## 5. 自己构建

```bash
# Windows（静态 CRT + AVX2；目标机不需要 VC++ 运行库）
cmake --preset release-static-avx2 && cmake --build --preset release-static-avx2

# Linux（静态 libstdc++/libgcc + AVX2）
CC=clang-24 CXX=clang++-24 cmake --preset release-linux-static-avx2
cmake --build --preset release-linux-static-avx2

# Web 单文件
source emsdk_env.sh && cmake --preset web-single && cmake --build --preset web-single
```

打包（本版就是这么做出来的）：

```powershell
$ver = "2.0.0"
New-Item -ItemType Directory dist\apex-rush-$ver-win64-avx2-static
Copy-Item build-static-avx2\apex-rush.exe dist\apex-rush-$ver-win64-avx2-static\
Copy-Item -Recurse assets dist\apex-rush-$ver-win64-avx2-static\assets
Compress-Archive dist\apex-rush-$ver-win64-avx2-static dist\apex-rush-$ver-win64-avx2-static.zip

tar -czf dist/apex-rush-$ver-linux-x64-avx2-static.tar.gz -C dist apex-rush-$ver-linux-x64-avx2-static
```

---

## 6. 已知欠账（诚实清单，源文档见 [track-surface-rework.md](track-surface-rework.md) §8）

本版**没有**解决、且明确记录在案的问题：

| 项 | 影响 | 为什么这版不做 |
|---|---|---|
| 车轮用圆柱/凸包窄相 + 胎宽上 3 球以上的接触面片（A-05 余项） | 2 球在板边上来回取最深会给出 3 cm 级压缩跳变；探针球横向够到 0.48 m，能"隔空"爬上旁边 0.33 m 的路肩 | 要把"单一压缩量"改成"支撑面"，属悬挂模型改动，得单独一轮 |
| 探针 `kMaxSink = 0.5 m` 这条悬崖没有断言看着（F-08） | 沉得比 0.5 m 深就不再算接触（安全平面兜底） | 正确做法是位置级修正，不是更大的力 |
| 行程比杆还长：`CompressionLimit()` 0.27 > `suspensionRestLength` 0.16（F-13） | 重砸路肩时轮子会被画到轮心之上 | 改它要动静态高度与已入文档的一组数 |
| 棱边接触按"球心投影落在三角形内"判（F-15）与面法线 | 压过路缘 90° 棱边时可能提前腾空；法线在三角形边界上有量化台阶 | 换成标准"球心到最近点"会在相邻三角形边上引入斜法线噪声，正是重做要消掉的东西 |
| 出赛道地面代理盒是整图一个盒（F-05） | 地图超过约 4 km 时静态射线网格会顶到 1024 格/轴上限（当前 1050625 格，约 4 MB） | 不是缺陷，未到痛点 |
| 探针让 vehicle 段贵 2.4 倍（F-07） | 8 车 240 Hz 下 0.142 ms/step，`step` 总量没变 | 可优化点已记录（网格已给深接触时跳过盒查询、按车缓存附近网格） |
| `docs/track-surface-rework.md` §5 的 Jolt/PhysX/Bullet 源码核对（F-06） | 设计依据是仓内推导，没有抄它们的实现 | 没核过就**不许**写成核过 |
| 联机 `MaxPlayers` 满员时的排队/观战、pit 限速规则（D-02）、天空盒贴图（D-03） | 内容侧缺失 | 属赛道 v4 遗留，与本次重做无关 |
| 真机验收 E-01…E-05 | 250 km/h 过 T1/T4 的手感、压路肩、上草地、倾斜弯视觉、GUI 大厅流程 | **必须人工**；每条都有对应的无头判据（G-02…G-06），但"看起来对不对"只有人能判 |

另外两条**明确不做**：`[physics] engine` 之类"多后端"开关不会回来（AP-07）；
`nudge`/`qu3e` 不会再被打补丁（两者都删了）。
