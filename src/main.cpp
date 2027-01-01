#include <algorithm>
#include <vector>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>

#include <rush/rush.h>

import rush.engine.core;
import rush.engine.job;

#include "audio/MiniaudioAudio.h"
#include "game/Game.h"
#include "game/net/Rc1Cars.h"
#include "game/rules/RuleGates.h"

#include "game/ScriptedInput.h"

import rush.engine.physics;
import rush.engine.render;
import rush.engine.input;
import rush.engine.ui;
import rush.engine.track;
import rush.engine.lapsim;

namespace {

using namespace apex;

// ---------------------------------------------------------------------------
// --lap-sim：圈速标尺（docs/physics-v3.md §4）
//
// 两套车是**同一份实现 + 两份 CarSpec 数据**（assets/cars/*.csv）。这里只做三件
// 事：装数据、跑、按门禁的格式打印。物理全在 rush.engine.lapsim 里，所以"同一
// 个控制器跑两套车"是结构性的，而不是靠自觉。
std::string FmtLap(float t) {
    if (t < 0.f) return "--:--.---";
    const int total = static_cast<int>(t * 1000.f + 0.5f);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%d:%02d.%03d", total / 60000, (total / 1000) % 60,
                  total % 1000);
    return buf;
}

// 圈速标尺（杆位 + 窗口）是**赛道数据**，在 assets/maps/<map>/lap_reference.csv：
// 引擎与 tools/lap_sim.py 都读那一份，所以同一个剖面不会在两边得到不同的 PASS。
// 这里只留"两套车之间的差值"这条纯门禁判定 —— 它不引用任何外部事实。
constexpr float kLapDeltaLo = 0.8f;   // 2026 必须比 2025 慢 0.8–2.5 s
constexpr float kLapDeltaHi = 2.5f;

// --lap-sim-trace：把剖面逐点落成 CSV，让"我们的模型"和真实遥测（OpenF1 / 官方
// 杆位圈）能在同一根弧长轴上对齐。总圈速会互相抵消 —— 一个弯快了、另一个弯慢
// 了，圈速看不出来，逐点表能看出来。
//
//   列           含义
//   d_m          圈内弧长（米，起点 = 计时线 = 地图的 lap_line_m）
//   v_kmh        该点的剖面速度
//   a_ms2        相邻样品的速度平方差算出的**实际**纵向加速度
//   a_avail_ms2  该点引擎全力时的**可用**加速度（已减气动阻力与滚阻）
//   low_drag     低阻位（2026 的 X 模式 / 2025 的 DRS 区）是否启用
//   deploy       MGU-K 在这段是否部署
//
// 注意：
//   1. `a_ms2 / a_avail_ms2` 是**模型内部的推力利用率**，不是踏板开度。准静态
//      剖面里没有踏板这个人造量，别拿它去和真车的 throttle trace 逐点比大小。
//   2. d_m 的零点来自地图的 `lap_line_m`，不是走廊原点。上赛两者差 312 m，
//      旧版直接把剖面弧长写进 d_m，于是和真实遥测总差一个常数（docs/lap-sim-trace.md §2）。
//      样品按圈内弧长重排，所以 d_m 单调递增、在 0 处就是起终点线。
std::string TracePathForCar(const std::string& base, const std::string& car) {
    const size_t sep = base.find_last_of("/\\");
    const size_t dot = base.find_last_of('.');
    if (dot == std::string::npos || (sep != std::string::npos && dot < sep)) {
        return base + "_" + car + ".csv";
    }
    return base.substr(0, dot) + "_" + car + base.substr(dot);
}

bool WriteLapTrace(const std::string& path, const LapSimResult& res, const Track& track) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr) return false;
    std::fprintf(f, "d_m,v_kmh,a_ms2,a_avail_ms2,low_drag,deploy\n");
    const std::vector<LapSimSegment>& prof = res.profile;
    const size_t n = prof.size();
    // 从"计时线之后的第一个样品"开始，绕一圈写出去：d_m 才是单调的圈内弧长。
    size_t first = 0;
    for (size_t i = 0; i < n; ++i) {
        if (prof[i].distance >= track.LapLine()) {
            first = i;
            break;
        }
    }
    for (size_t k = 0; k < n; ++k) {
        const size_t i = (first + k) % n;
        const size_t j = (i + 1) % n;
        // 间距用剖面自己的弧长差（末点回接到 trackLength，不假设等差）。
        const float ds = (j == 0 || prof[j].distance < prof[i].distance)
                             ? (res.trackLength - prof[i].distance + prof[j].distance)
                             : (prof[j].distance - prof[i].distance);
        const float v0 = prof[i].speed;
        const float v1 = prof[j].speed;
        const float a = ds > 1e-3f ? (v1 * v1 - v0 * v0) / (2.f * ds) : 0.f;
        std::fprintf(f, "%.2f,%.4f,%.4f,%.4f,%d,%d\n",
                     static_cast<double>(track.LapDistance(prof[i].distance)),
                     static_cast<double>(v0 * 3.6f), static_cast<double>(a),
                     static_cast<double>(prof[i].availAccel), prof[i].lowDrag ? 1 : 0,
                     prof[i].deploy ? 1 : 0);
    }
    const bool ok = std::fclose(f) == 0;
    return ok;
}

bool ApplyCarTweak(CarSpec& spec, const std::string& key, float scale) {
    if (key == "mass") spec.mass *= scale;
    else if (key == "power") { spec.icePowerKw *= scale; spec.ersDeployKw *= scale; }
    else if (key == "mu") spec.muPeak *= scale;
    else if (key == "load_exp") spec.loadExp *= scale;
    else if (key == "cla") spec.claCorner *= scale;
    else if (key == "cda") spec.cdaCorner *= scale;
    else if (key == "brake_g") spec.brakeDecelCapG *= scale;
    else if (key == "drive_share") spec.driveShare *= scale;
    else if (key == "rolling") spec.rollingResistance *= scale;
    else return false;
    return true;
}

int RunLapSimCommand(Config& config, const std::string& carFilter,
                     const std::vector<std::pair<std::string, float>>& tweaks,
                     float curvatureHalfWindow, const std::string& tracePath) {
    const std::string mapName = config.GetString("race", "map", "test_circuit");
    const MapData map = LoadMapData(DataPath("assets/maps"), mapName);
    if (!map.ok) {
        std::printf("[lap-sim] FAIL map '%s' failed to load\n", mapName.c_str());
        return 1;
    }
    // 只要中线几何：BuildTessellation 只做重采样，不造物理世界也不出网格。
    Track track;
    track.BuildTessellation(map);

    const std::string refPath =
        DataPath("assets/maps/" + mapName + "/lap_reference.csv");
    auto refs = LoadLapReference(refPath);
    if (!refs) {
        std::printf("[lap-sim] FAIL lap reference: %s\n",
                    refs.error().message.c_str());
        return 1;
    }
    const std::vector<LapReference> windows = *refs;

    int failures = 0;
    int ran = 0;
    std::unordered_map<std::string, float> lapBySeason;
    for (const LapReference& win : windows) {
        if (!carFilter.empty() && carFilter != win.season) continue;
        ++ran;

        const std::string specPath = DataPath(std::string("assets/cars/") + win.season + ".csv");
        auto loaded = LoadCarSpec(specPath);
        if (!loaded) {
            std::printf("[lap-sim] FAIL car=%s spec: %s\n", win.season.c_str(),
                        loaded.error().message.c_str());
            ++failures;
            continue;
        }
        CarSpec spec = *loaded;
        for (const auto& tw : tweaks) {
            if (!ApplyCarTweak(spec, tw.first, tw.second)) {
                std::printf("[lap-sim] FAIL unknown tweak '%s'\n", tw.first.c_str());
                return 1;
            }
        }
        LapSimResult res = SimulateLap(track, spec, 2.f, curvatureHalfWindow);
        if (!res.ok) {
            std::printf("[lap-sim] FAIL car=%s: %s\n", win.season.c_str(), res.error.c_str());
            ++failures;
            continue;
        }
        lapBySeason[win.season] = res.lapTime;

        std::printf("[lap-sim] car=%s map=%s length=%.2f m  mass=%.0f kg  ClA=%.2f CdA=%.2f "
                    "P=%.0f kW\n",
                    win.season.c_str(), mapName.c_str(), static_cast<double>(res.trackLength),
                    static_cast<double>(spec.mass), static_cast<double>(spec.claCorner),
                    static_cast<double>(spec.cdaCorner),
                    static_cast<double>(spec.PowerW() * 1e-3f));
        std::printf("[lap-sim] lap 1 %s  S1 %.3f  S2 %.3f  S3 %.3f\n",
                    FmtLap(res.lapTime).c_str(), static_cast<double>(res.sector[0]),
                    static_cast<double>(res.sector[1]), static_cast<double>(res.sector[2]));
        std::printf("[lap-sim] top %.1f km/h @ %.0f m   min %.1f km/h @ %.0f m   "
                    "brake/pts %d\n",
                    static_cast<double>(res.topSpeedKmh), static_cast<double>(res.topSpeedAt),
                    static_cast<double>(res.minSpeedKmh), static_cast<double>(res.minSpeedAt),
                    static_cast<int>(res.corners.size()));
        std::printf("[lap-sim] corners %zu (candidates %d):", res.corners.size(),
                    res.cornerCandidates);
        for (const LapSimCorner& c : res.corners) {
            std::printf("  T%d %.0f/%.0fkm/h", c.index, static_cast<double>(c.apexDistance),
                        static_cast<double>(c.apexSpeedKmh));
        }
        std::printf("\n");
        std::printf("[lap-sim] splits:");
        for (const LapSimCorner& c : res.corners) {
            std::printf("  T%d %.3f", c.index, static_cast<double>(c.timeFromPrev));
        }
        std::printf("\n");

        if (!tracePath.empty()) {
            const std::string p = TracePathForCar(tracePath, win.season);
            if (!WriteLapTrace(p, res, track)) {
                std::printf("[lap-sim] FAIL trace car=%s: cannot write '%s'\n", win.season.c_str(),
                            p.c_str());
                ++failures;
            } else {
                std::printf("[lap-sim] trace car=%s -> %s (%zu samples)\n", win.season.c_str(), p.c_str(),
                            res.profile.size());
            }
        }

        // 电侧能量账（docs/lap-sim-model.md §3.6）。门禁要对的是**过电池**的那部分：
        //   · 2025 有 MGU-H：MGU-K 直供，整圈部署 11.67 MJ 里只有 4.00 MJ 走电池；
        //   · 2026 无 MGU-H：电全部来自 ES，预算 = 回收到的电量。
        // 以前这里拿"整圈部署总量"和 ES 规则值比，于是 2025 恒打一条
        // "11.67 > 4.00 (duty limit not modelled)" 的 WARN —— 模型明明算了，注释
        // 却说没算，README 还写着一条并不存在的 [PASS] ers 门禁。同一件事两份口径。
        const bool ersOk = res.deployFromEsMJ <= res.deployBudgetMJ * 1.02f;
        std::printf("[lap-sim] ers car=%s deploy %.2f MJ/lap, via ES %.2f MJ "
                    "(budget %.2f, recovered %.2f)\n",
                    win.season.c_str(), static_cast<double>(res.deployEnergyMJ),
                    static_cast<double>(res.deployFromEsMJ),
                    static_cast<double>(res.deployBudgetMJ),
                    static_cast<double>(res.recoverEnergyMJ));
        std::printf("[%s] ers: %s ES deploy stays within the per-lap budget "
                    "(%.2f <= %.2f MJ)\n",
                    ersOk ? "PASS" : "FAIL", win.season.c_str(),
                    static_cast<double>(res.deployFromEsMJ),
                    static_cast<double>(res.deployBudgetMJ));
        if (!ersOk) ++failures;

        const bool inWindow = res.lapTime >= win.windowLo && res.lapTime <= win.windowHi;
        std::printf("[%s] lap: %s car matches the real pole window "
                    "(got %s, window [%s, %s], pole %s, err %+.3f s)\n",
                    inWindow ? "PASS" : "FAIL", win.season.c_str(), FmtLap(res.lapTime).c_str(),
                    FmtLap(win.windowLo).c_str(), FmtLap(win.windowHi).c_str(),
                    FmtLap(win.pole).c_str(), static_cast<double>(res.lapTime - win.pole));
        if (!inWindow) ++failures;
    }

    // --car 指定了一个标尺里没有的赛季：那不是"跳过"，是数据/参数对不上。
    if (ran == 0) {
        std::printf("[lap-sim] FAIL no lap reference row matches --car '%s' in %s\n",
                    carFilter.c_str(), refPath.c_str());
        ++failures;
    }

    // 差值门禁只在两套车都跑了的时候判：它抓的是"空力没接上"（两车同圈速）。
    const auto lap2025 = lapBySeason.find("2025");
    const auto lap2026 = lapBySeason.find("2026");
    if (lap2025 != lapBySeason.end() && lap2026 != lapBySeason.end()) {
        const float delta = lap2026->second - lap2025->second;
        const bool ok = delta >= kLapDeltaLo && delta <= kLapDeltaHi;
        std::printf("[%s] lap: 2026 is slower than 2025 by %.1f-%.1f s (got %+.3f s)\n",
                    ok ? "PASS" : "FAIL", static_cast<double>(kLapDeltaLo),
                    static_cast<double>(kLapDeltaHi), static_cast<double>(delta));
        if (!ok) ++failures;
    }
    std::printf("[lap-sim] %s (%d failures)\n", failures == 0 ? "OK" : "FAILED", failures);
    return failures;
}

}  // namespace

int main(int argc, char** argv) {
    using namespace apex;

    // `apex-rush --shot <path>`: run 90 frames, save a screenshot, exit.
    // `apex-rush --dump-scene <path.obj>`: headless, export the composed scene
    // (track + cars with draw transforms) for offline inspection.
    const char* shotPath = nullptr;
    CameraDesc shotCamera;
    bool fixedShot = false;
    int shotFrames = 90;
    int mountedView = 0;
    const char* dumpPath = nullptr;
    std::string mapOverride;   // --map <name>: 截图/圈速标尺换地图
    bool lapSim = false;             // --lap-sim：圈速标尺（docs/physics-v3.md §4）
    std::string lapSimCar;           // --car 2025|2026（缺省 = 两套都跑）
    std::vector<std::pair<std::string, float>> lapSimTweaks;  // --lap-sim-tweak k=scale
    int lapSimLaps = 1;              // --laps N（QSS 确定性：N>1 与 N=1 相同）
    float lapSimChordM = 6.f;        // --lap-sim-chord <m>：求曲率的半基线（诊断用）
    std::string lapSimTrace;         // --lap-sim-trace <path>：逐点剖面 CSV
    bool menuShot = false;
    bool settingsShot = false;
    // Test entry points moved to apex-tests.exe. Accepting one here and then
    // opening a window would make a stale gate command look like a hang, so the
    // flag is named and refused instead of being silently dropped.
    const char* movedTestFlag = nullptr;
    bool netAuto = false;
    int netSeconds = 0;
    int netHostCode = -1;
    int netJoinCode = -1;
    const char* netJoinIp = nullptr;
    int netJoinPort = 0;  // optional host port for dual-instance loopback
    // --game-port: override net.game_port/discovery_port. Needed when the
    // default falls inside a Windows excluded UDP range (Hyper-V/WSL shift
    // these ranges; bind then fails with WSA error 0).
    int gamePort = 0;
    // --version: print the release string and exit.
    bool showVersion = false;
    // --player <name>: explicit identity for LAN play and automation. Highest
    // priority name source (see Game::ChosenPlayerName).
    const char* playerName = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--version") == 0) {
            showVersion = true;
        } else if (std::strcmp(argv[i], "--player") == 0 && i + 1 < argc) {
            playerName = argv[++i];
        } else if (std::strcmp(argv[i], "--net-auto") == 0) {
            netAuto = true;
        } else if (std::strcmp(argv[i], "--net-seconds") == 0 && i + 1 < argc) {
            netSeconds = std::max(1, std::atoi(argv[++i]));
        } else if (std::strcmp(argv[i], "--game-port") == 0 && i + 1 < argc) {
            gamePort = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--net-host") == 0) {
            netHostCode = 0;
            if (i + 1 < argc && argv[i + 1][0] != '-') netHostCode = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--net-join") == 0) {
            netJoinCode = 0;
            if (i + 1 < argc && argv[i + 1][0] != '-') netJoinCode = std::atoi(argv[++i]);
            if (i + 1 < argc && argv[i + 1][0] != '-') netJoinIp = argv[++i];
            if (i + 1 < argc && argv[i + 1][0] != '-') netJoinPort = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--map") == 0 && i + 1 < argc) {
            mapOverride = argv[++i];
        } else if (std::strcmp(argv[i], "--lap-sim") == 0) {
            // 圈速标尺：不带 --car 时两套车都跑，并判 2026-比-2025 的差值门禁。
            lapSim = true;
        } else if (std::strcmp(argv[i], "--car") == 0 && i + 1 < argc) {
            lapSimCar = argv[++i];
        } else if (std::strcmp(argv[i], "--laps") == 0 && i + 1 < argc) {
            lapSimLaps = std::max(1, std::atoi(argv[++i]));
        } else if (std::strcmp(argv[i], "--lap-sim-chord") == 0 && i + 1 < argc) {
            // 曲率半基线 [m]：这是本模型最大的未核项（docs/lap-sim-model.md §5.2），
            // 所以必须能一键扫出来，而不是写死在一个常量里等人猜。
            lapSimChordM = std::max(1.f, std::strtof(argv[++i], nullptr));
        } else if (std::strcmp(argv[i], "--lap-sim-trace") == 0 && i + 1 < argc) {
            // 逐点剖面 CSV：车名会插在扩展名前（两个车各一份）。
            lapSimTrace = argv[++i];
        } else if (std::strcmp(argv[i], "--lap-sim-tweak") == 0 && i + 1 < argc) {
            // key=scale：只给标定的敏感度表用（docs/lap-sim-model.md §5），
            // 不是运行时功能。未知名报错，不许静默忽略。
            const std::string kv = argv[++i];
            const size_t eq = kv.find('=');
            if (eq == std::string::npos) {
                std::fprintf(stderr, "[lap-sim] --lap-sim-tweak needs key=scale, got '%s'\n",
                             kv.c_str());
                return 2;
            }
            lapSimTweaks.emplace_back(kv.substr(0, eq), std::strtof(kv.c_str() + eq + 1, nullptr));
        } else if (std::strcmp(argv[i], "--drive-test") == 0 ||
                   std::strcmp(argv[i], "--ui-selftest") == 0 ||
                   std::strcmp(argv[i], "--net-selftest") == 0 ||
                   std::strcmp(argv[i], "--rc1-selftest") == 0 ||
                   std::strcmp(argv[i], "--net-disco-probe") == 0 ||
                   std::strcmp(argv[i], "--bench") == 0 ||
                   std::strcmp(argv[i], "--stress") == 0) {
            movedTestFlag = argv[i];
        } else if (std::strcmp(argv[i], "--shot") == 0 && i + 1 < argc) {
            shotPath = argv[++i];
        } else if (std::strcmp(argv[i], "--cockpit") == 0) {
            mountedView = 2;
        } else if (std::strcmp(argv[i], "--tcam") == 0) {
            mountedView = 3;
        } else if (std::strcmp(argv[i], "--shot-camera") == 0 && i + 1 < argc) {
            auto& eye = shotCamera.position;
            auto& at = shotCamera.target;
            if (std::sscanf(argv[++i], "%f,%f,%f,%f,%f,%f", &eye.x, &eye.y, &eye.z,
                            &at.x, &at.y, &at.z) != 6 ||
                !std::isfinite(LengthSq(eye - at)) || LengthSq(Cross(eye - at, shotCamera.up)) == 0.f) {
                std::fprintf(stderr, "expected --shot-camera x,y,z,targetX,targetY,targetZ\n");
                return 1;
            }
            fixedShot = true;
        } else if (std::strcmp(argv[i], "--shot-frames") == 0 && i + 1 < argc) {
            shotFrames = std::max(1, std::atoi(argv[++i]));
        } else if (std::strcmp(argv[i], "--menu") == 0) {
            menuShot = true;  // keep the main menu up for --shot (QA visual)
        } else if (std::strcmp(argv[i], "--settings") == 0) {
            settingsShot = true;  // open the settings screen for --shot (QA visual)
        } else if (std::strcmp(argv[i], "--dump-scene") == 0 && i + 1 < argc) {
            dumpPath = argv[++i];
        } else {
            std::fprintf(stderr, "apex-rush: unknown option '%s' (ignored)\n", argv[i]);
        }
    }

    // Test entry points live in apex-tests.exe now (docs/architecture.md).
    if (movedTestFlag) {
        std::fprintf(stderr,
                     "apex-rush: '%s' is a test entry point; the game binary no longer "
                     "carries the suites - run 'apex-tests %s'\n",
                     movedTestFlag, movedTestFlag);
        return 2;
    }

    // Answers before anything is loaded: a release binary has to be able to say
    // what it is without assets, a window or a config file.
    if (showVersion) {
        std::printf("apex-rush %s (rush-engine %s)\n", APEX_VERSION_STRING, rush::VersionString());
        return 0;
    }

    // Automation mode: never read or write config.rushconf. Scripted captures
    // pin their environment in memory; the user's settings must survive
    // untouched (a settings/race-setup Save from a capture would leak
    // automation overrides like race.autostart=true into the user's config).
    if (dumpPath || shotPath || menuShot || settingsShot) {
        Config::SetTestMode(true);
    }

    Config config;
    config.Load(DataPath("config.rushconf"));
    std::printf("apex-rush %s\n", APEX_VERSION_STRING);
    // Prove the rush-engine link is live (static libs drop unreferenced TUs).
    std::printf("rush-engine %s\n", rush::VersionString());
    // LAN enters the lobby first. Only direct scene captures need a grid.
    if ((dumpPath || shotPath) && !menuShot && !settingsShot) {
        config.SetString("race", "autostart", "true");
    }
    if (mountedView) config.SetString("video","camera",std::to_string(mountedView));
    if (settingsShot) config.SetString("race", "settings_qa", "true");
    if (!mapOverride.empty()) config.SetString("race", "map", mapOverride);
    if (netAuto) config.SetString("net", "autostart_race", "true");
    if (gamePort > 0 && gamePort < 65535) {
        // Two blocks have to fit above the requested base; half a layout is
        // worse than the default one.
        if (gamePort + 2 * net::kGamePortSpan > 65535) {
            std::fprintf(stderr, "[net] --game-port %d leaves no room for the discovery "
                                 "block (needs %d ports), keeping the default layout\n",
                         gamePort, 2 * net::kGamePortSpan);
        } else {
            config.SetString("net", "game_port", std::to_string(gamePort));
            config.SetString("net", "discovery_port",
                             std::to_string(gamePort + net::kGamePortSpan));
        }
    }

    // JobSystem width: deterministic serial for scripted captures (--shot /
    // --dump-scene), native parallel pool for interactive play. Emscripten has
    // no pthreads in our build (no COOP/COEP) — always serial there.
    if (lapSim) {
        rush::JobSystem::Get().Configure(0);
        if (lapSimLaps > 1) {
            std::printf("[lap-sim] --laps %d: QSS 是确定性剖面，第 2 圈起与第 1 圈逐位相同\n",
                        lapSimLaps);
        }
        return RunLapSimCommand(config, lapSimCar, lapSimTweaks, lapSimChordM, lapSimTrace);
    }
#if defined(__EMSCRIPTEN__)
    rush::JobSystem::Get().Configure(0);
#else
    if (!menuShot && !settingsShot && !dumpPath && !shotPath) {
        rush::JobSystem::Get().Configure(std::thread::hardware_concurrency());
    } else {
        rush::JobSystem::Get().Configure(0);
    }
#endif

    if (dumpPath) {
        NullBackend backend;
        ScriptedInput testInput;
        backend.captureDraws = true;
        backend.Init(1280, 720, "dump-scene");
        config.SetString("race", "cars", "2");
        Game game(backend, testInput.system, config);
        if (!game.Init()) return 1;
        for (int i = 0; i < 260; ++i) {  // settle past the countdown
            backend.BeginFrame();
            game.Update();
            backend.EndFrame();
        }
        game.Render3D();
        backend.DumpObj(dumpPath);
        backend.Shutdown();
        std::printf("scene dumped to %s\n", dumpPath);
        return 0;
    }

    // Headless LAN run (no window): used by the automated two-process check and
    // on machines where a second window cannot be opened.
    if ((netHostCode >= 0 || netJoinCode >= 0) &&
        std::getenv("APEX_NET_HEADLESS") != nullptr) {
        NullBackend backend;
        ScriptedInput testInput;
        backend.Init(1280, 720, "lan-headless");
        Game game(backend, testInput.system, config);
        if (playerName) game.SetPlayerName(playerName);
        game.SetThreadedSim(false);
        if (!game.Init()) return 1;
        if (netHostCode >= 0) {
            if (!game.AutoHost(static_cast<std::uint16_t>(netHostCode))) return 1;
        } else if (!game.AutoJoin(static_cast<std::uint16_t>(netJoinCode),
                                  netJoinIp ? netJoinIp : "",
                                  static_cast<std::uint16_t>(netJoinPort))) {
            return 1;
        }
        const int frames = (netSeconds > 0 ? netSeconds : 10) * 60;
        auto nextFrame = std::chrono::steady_clock::now();
        for (int i = 0; i < frames; ++i) {
            // Both seats drive: the host's car from this script, the client's car
            // through the wire. A stationary client car would make the rollback
            // look perfect no matter how broken it is.
            InputState drive;
            drive.throttle = 0.9f;
            drive.steer = 0.25f * std::sin(static_cast<float>(i) * 0.02f);
            testInput.set(drive);
            backend.BeginFrame();
            game.Update();
            backend.BeginScene();
            game.Render3D();
            backend.EndScene();
            game.RenderHUD();
            backend.EndFrame();
            // Pace to 60 Hz: a handshake needs wall-clock time to complete.
            nextFrame += std::chrono::milliseconds(16);
            const auto now = std::chrono::steady_clock::now();
            if (nextFrame > now) {
                std::this_thread::sleep_until(nextFrame);
            } else {
                nextFrame = now;
            }
        }
        std::printf("[net] headless done frames=%d role=%d\n", frames,
                    static_cast<int>(game.Role()));
        backend.Shutdown();
        return 0;
    }

    // Default to a size that fits small laptop work areas (e.g. 1366x768).
    const int width = config.GetInt("video", "width", 1280);
    const int height = config.GetInt("video", "height", 720);

    // 交互与截图都用同一条代码路径，只有后端不同（IRenderer 是契约）：
    // 优先真窗口；窗口建不起来（远程会话断开、无显示器）时**只有截图类入口**
    // 退到软件光栅后端。以前这种情况 --shot 直接废掉，视觉验证会整段停摆。
    RaylibBackend raylibBackend;
    HeadlessBackend headlessBackend;
    const bool wantsCapture = shotPath != nullptr || menuShot || settingsShot;
    // QA 开关：强制走软件后端，用来在**有**显示器的机器上验证无头回退真的能出图
    // （否则这条路径只有断屏时才会被走到，等于没有门禁）。
    const bool forceHeadless = std::getenv("APEX_FORCE_HEADLESS") != nullptr;
    IRenderer* backendPtr = nullptr;
    if (!forceHeadless && raylibBackend.Init(width, height, "PACEBORNE: Formula")) {
        backendPtr = &raylibBackend;
    } else if (wantsCapture && headlessBackend.Init(width, height, "headless")) {
        std::fprintf(stderr,
                     "[render] window unavailable - using the software headless backend\n");
        backendPtr = &headlessBackend;
    }
    if (backendPtr == nullptr) {
        std::fprintf(stderr, "Failed to create window\n");
        return 1;
    }
    IRenderer& backend = *backendPtr;

    // Input runs on its own thread: RaylibInputSource samples the device,
    // InputSystem recognizes gestures and publishes to InputBus; the game
    // drains on the main thread. Tests/WASM keep PumpOnce inline instead.
    RaylibInputSource inputSource;
    InputSystem inputSystem(inputSource);
    // Interactive runs get sound (miniaudio: WASAPI/DirectSound on Windows).
    // Tests and CLI capture paths stay silent and headless.
    MiniaudioAudio audio;
    if (!audio.Init(config.GetString("audio", "backend", "auto").c_str())) {
        std::fprintf(stderr, "audio: device init failed, running silent\n");
    }

    {
        Game game(backend, inputSystem, config, &audio);
        if (playerName) game.SetPlayerName(playerName);
        // Native play: race stages run on the sim worker; menus stay on main.
        // Headless tests / --bench keep inline (deterministic pump).
#if !defined(__EMSCRIPTEN__)
        game.SetThreadedSim(true);
#endif
        if (!game.Init()) {
            backend.Shutdown();
            return 1;
        }
        // Headless LAN automation: --net-host <code> / --net-join <code> [ip].
        if (netHostCode >= 0) {
            if (!game.AutoHost(static_cast<std::uint16_t>(netHostCode))) {
                std::fprintf(stderr, "net-host: failed to open room %d\n", netHostCode);
                backend.Shutdown();
                return 1;
            }
        } else if (netJoinCode >= 0) {
            if (!game.AutoJoin(static_cast<std::uint16_t>(netJoinCode),
                               netJoinIp ? netJoinIp : "",
                               static_cast<std::uint16_t>(netJoinPort))) {
                std::fprintf(stderr, "net-join: failed to connect to room %d\n", netJoinCode);
                backend.Shutdown();
                return 1;
            }
        }
#if !defined(__EMSCRIPTEN__)
        // Recognition may only read the registry after Init installs bindings.
        inputSystem.Start();
#endif
        int frame = 0;
        while (!backend.ShouldClose() && !game.WantsQuit()) {
            game.Update();
            if (game.HasScene()) {
                backend.BeginFrame();
                if (shotPath && fixedShot) backend.SetCamera(shotCamera);
                backend.BeginScene();
                game.Render3D();
                backend.EndScene();
            } else {
                backend.BeginUiFrame();
            }
            if (!shotPath || !fixedShot) game.RenderHUD();
            backend.EndFrame();
            if (shotPath && ++frame >= shotFrames) {
                backend.CaptureScreenshot(shotPath);
                break;
            }
        }
        // A --shot/--settings run injects automation overrides; saving the config
        // then would leak autostart=true / settings_qa into the user's config.rushconf
        // and the main menu would silently disappear on the next launch.
        if (!shotPath && !settingsShot) config.Save(DataPath("config.rushconf"));
    }  // stop game workers before the graphics context is destroyed
    inputSystem.Stop();
    backend.Shutdown();
    return 0;
}
