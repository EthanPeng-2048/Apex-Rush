// apex-tests: the headless suites that used to live in the game binary.
//
// Flag names are unchanged — tools/verify.py has always driven them, and the
// gates keep calling exactly the same commands, only against this exe:
//
//   --drive-test [--map <name>]        physics / track / rules gate
//   --ui-selftest                      engine control layer
//   --net-selftest                     protocol + session checks
//   --rc1-selftest                     RC1 wire coder/decoder checks
//   --net-disco-probe [seconds] [room] LAN discovery probe
//   --bench [cars] [hz]                headless performance snapshot
//   --stress [cars hz] [seconds]       pile-up soak
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <rush/rush.h>

import rush.engine.core;

#include "game/Game.h"
#include "net/net_selftest.h"
#include "net/rc1/rc1_selftest.h"
import rush.engine.physics;
import rush.engine.job;

#include "tests/tests.h"

namespace {

using namespace apex;
using namespace apex::tests;

int Usage() {
    std::fprintf(stderr,
                 "apex-tests: pick a suite\n"
                 "  --drive-test [--map <name>]\n"
                 "  --ui-selftest | --net-selftest | --rc1-selftest\n"
                 "  --net-disco-probe [seconds] [room]\n"
                 "  --bench [cars] [hz] | --stress [cars hz] [seconds]\n"
                 "  --feel [out.json] | --audio-selftest [out.json]\n");
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    // 无缓冲：门禁输出经常被管道接走（verify.py），而全缓冲会把崩溃前打印的
    // 现场全部丢掉——只剩一个 0xC0000005 退出码，什么也定位不了。
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    bool driveTest = false;
    std::string mapOverride;   // --map <name>: 门禁换地图
    bool netSelfTest = false;
    bool rc1SelfTest = false;
    bool feel = false;
    std::string feelJson;      // --feel <out.json>：给 tools/feel_diff.py 吃
    bool audioTest = false;
    std::string audioJson;     // --audio-selftest <out.json>
    int discoProbeSeconds = -1;
    int discoProbeRoom = 0;
    bool uiSelfTest = false;
    bool bench = false;
    int benchCars = 16;
    int benchHz = 0;  // 0 = use the configured rate
    bool stress = false;
    int stressCars = 120;
    int stressHz = 480;
    double stressSeconds = 20.0;
    bool showVersion = false;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--version") == 0) {
            showVersion = true;
        } else if (std::strcmp(argv[i], "--net-selftest") == 0) {
            netSelfTest = true;
        } else if (std::strcmp(argv[i], "--rc1-selftest") == 0) {
            rc1SelfTest = true;
        } else if (std::strcmp(argv[i], "--net-disco-probe") == 0) {
            discoProbeSeconds = 10;
            if (i + 1 < argc && argv[i + 1][0] != '-') discoProbeSeconds = std::atoi(argv[++i]);
            if (i + 1 < argc && argv[i + 1][0] != '-') discoProbeRoom = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--ui-selftest") == 0) {
            uiSelfTest = true;
        } else if (std::strcmp(argv[i], "--map") == 0 && i + 1 < argc) {
            mapOverride = argv[++i];
        } else if (std::strcmp(argv[i], "--drive-test") == 0) {
            driveTest = true;
        } else if (std::strcmp(argv[i], "--feel") == 0) {
            feel = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') feelJson = argv[++i];
        } else if (std::strcmp(argv[i], "--audio-selftest") == 0) {
            audioTest = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') audioJson = argv[++i];
        } else if (std::strcmp(argv[i], "--stress") == 0) {
            stress = true;
            if (i + 2 < argc && argv[i + 1][0] != '-' && argv[i + 2][0] != '-') {
                stressCars = std::clamp(std::atoi(argv[i + 1]), 1, 120);
                stressHz = std::max(60, std::atoi(argv[i + 2]));
                i += 2;
            }
            if (i + 1 < argc && argv[i + 1][0] != '-' && std::atof(argv[i + 1]) > 0.0) {
                stressSeconds = std::atof(argv[++i]);
            }
        } else if (std::strcmp(argv[i], "--bench") == 0) {
            bench = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                benchCars = std::atoi(argv[++i]);
                if (benchCars < 1) benchCars = 1;
                if (benchCars > 120) benchCars = 120;
            }
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                benchHz = std::max(60, std::atoi(argv[++i]));
            }
        } else {
            std::fprintf(stderr, "apex-tests: unknown option '%s'\n", argv[i]);
            return Usage();
        }
    }

    if (showVersion) {
        std::printf("apex-tests %s (rush-engine %s)\n", APEX_VERSION_STRING,
                    rush::VersionString());
        return 0;
    }

    // Test mode: never read or write config.rushconf. Tests pin their
    // environment in memory; the user's settings must survive untouched.
    Config::SetTestMode(true);

    Config config;
    config.Load(DataPath("config.rushconf"));
    std::printf("apex-tests %s\n", APEX_VERSION_STRING);
    // Prove the rush-engine link is live (static libs drop unreferenced TUs).
    std::printf("rush-engine %s\n", rush::VersionString());
    if (driveTest || bench || stress) config.SetString("race", "autostart", "true");
    if (!mapOverride.empty()) config.SetString("race", "map", mapOverride);

    if (rc1SelfTest) {
        return RunRc1SelfTest();
    }
    if (netSelfTest) {
        return RunNetSelfTest();
    }
    if (discoProbeSeconds >= 0) {
        return RunDiscoveryProbe(discoProbeSeconds, discoProbeRoom);
    }
    if (uiSelfTest) {
        return RunUiSelfTest();
    }
    if (audioTest) {
        return RunAudioSuite(config, audioJson);
    }
    if (feel) {
        auto world = MakeWorld();
        return RunFeelSuite(*world, config, feelJson);
    }
    if (driveTest) {
        rush::JobSystem::Get().Configure(0);
        return RunDriveTest(config);
    }
    if (bench || stress) {
        // Bench / soak want the async pool; Emscripten has no pthreads here.
#if defined(__EMSCRIPTEN__)
        rush::JobSystem::Get().Configure(0);
#else
        rush::JobSystem::Get().Configure(std::thread::hardware_concurrency());
#endif
        if (bench) return RunBench(config, benchCars, 10.0, benchHz);
        return RunStress(config, stressCars, stressHz, stressSeconds);
    }
    return Usage();
}
