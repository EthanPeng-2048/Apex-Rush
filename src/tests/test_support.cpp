// Shared harness for every apex-tests suite (no game entry point here).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#include <rush/rush.h>

import rush.engine.core;

#include "audio/MiniaudioAudio.h"
#include "game/AssistLevels.h"
#include "game/PlayerControls.h"
#include "game/Game.h"
#include "game/ScriptedInput.h"
#include "game/net/Rc1Cars.h"
#include "game/rules/RuleGates.h"
#include "net/net_selftest.h"
#include "net/rc1/rc1_selftest.h"
import rush.engine.physics;
import rush.engine.render;
import rush.engine.input;
import rush.engine.ui;
import rush.engine.track;
import rush.engine.lapsim;

#include "tests/tests.h"

namespace apex::tests {
// The one collision backend (docs/track-surface-rework.md §4.1). Every gate and
// every scripted scene below runs on it; there is no backend matrix any more.
std::unique_ptr<IPhysicsWorld> MakeWorld() { return std::make_unique<RushPhysicsCore>(); }

std::unique_ptr<IPhysicsWorld> MakeTestWorld(float stepDt) {
    return std::make_unique<RushPhysicsCore>(stepDt);
}

TestWorld MakeFeelWorld(const VehicleParams& car, float stepDt) {
    TestWorld out;
    out.world = std::make_unique<RushPhysicsCore>(stepDt);
    out.car = car;
    return out;
}

// 玩家这一季实际开的那台车。这里**不实现任何物理决策**，只把游戏的两步照抄一遍：
//   1. 赛季名由主动空力闸门决定（Game.cpp:275 `cfg.seasonAero ? "2026" : "2025"`），
//      再由 VehicleParamsForSeason() 读 assets/cars/<season>.csv；
//   2. 系统位由四个赛季闸门拼（Game.cpp:314-318）。
// 少了第 2 步，2026 车会带着 2025 的 Drs 位、没有 Ers/ActiveAero，就不是同一台车了。
VehicleParams SeasonCarParams(const Config& config, float dt) {
    Config cfg = config;   // 覆盖只作用于本地副本，不动调用方的配置
    if (const char* overrideSeason = std::getenv("APEX_FEEL_SEASON")) {
        const bool want2026 = std::strcmp(overrideSeason, "2026") == 0;
        cfg.SetString("season", "drs", want2026 ? "0" : "1");
        cfg.SetString("season", "active_aero", want2026 ? "1" : "0");
        cfg.SetString("season", "overtake", want2026 ? "1" : "0");
        cfg.SetString("season", "ers", want2026 ? "1" : "0");
        std::printf("[car-data] feel: APEX_FEEL_SEASON=%s overrides the season\n", overrideSeason);
    }

    const bool activeAero = cfg.GetBool("season", "active_aero", false);
    const bool overtake = cfg.GetBool("season", "overtake", false);
    const std::string season = activeAero ? "2026" : "2025";
    VehicleParams params = VehicleParamsForSeason(season, VehicleParams{});
    TunePlayerControls(params.controls, dt);

    params.capabilities = 0u;
    if (cfg.GetBool("season", "drs", true)) params.capabilities |= VehicleCapability::Drs;
    if (activeAero) params.capabilities |= VehicleCapability::ActiveAero;
    if (overtake) params.capabilities |= VehicleCapability::Overtake;
    if (cfg.GetBool("season", "ers", overtake)) params.capabilities |= VehicleCapability::Ers;

    // 辅助档：与游戏**同一个**解析器（game/AssistLevels.h），默认档写进配置再解析，
    // 于是 --feel 不受本机 config.rushconf 影响（drive-test 出于同样的理由也固定它）。
    // 这里原来手写了一份只认 off/sport/full 的解析器 —— 那是 AP-01 的双源：
    // 配置写 `abs=full` 时游戏跑 Full、测试跑 Sport，而门禁验的是测试那份。
    for (const char* key : {"abs", "tc", "esc", "steer"}) {
        cfg.SetString("assists", key, AssistLevelName(DefaultAssistLevel(key)));
    }
    // APEX_FEEL_ABS=off|sport|full：只改制动辅助档，别的都不动。存在的理由是把
    // "ABS 吃掉多少制动"变成一个可复现的对照实验（docs/feel-metrics.md §6 O-2）：
    // 同一套七组激励跑两遍，再用 tools/feel_diff.py 对着看。真实 F1 没有 ABS，
    // 所以"默认档该是什么"必须由数字回答，不能由印象回答。
    if (const char* overrideAbs = std::getenv("APEX_FEEL_ABS")) {
        cfg.SetString("assists", "abs", overrideAbs);
        std::printf("[car-data] feel: APEX_FEEL_ABS=%s overrides the abs assist\n", overrideAbs);
    }
    // APEX_FEEL_STEER=off|sport|full：同上，只改转向辅助档。默认档从 Full 改成 Sport
    // 之后（docs/feel-metrics.md §6 O-2 补正四），"改前那台车"必须还能重跑出来，
    // 否则那一次 A/B 就成了不可复现的历史数字。
    if (const char* overrideSteer = std::getenv("APEX_FEEL_STEER")) {
        cfg.SetString("assists", "steer", overrideSteer);
        std::printf("[car-data] feel: APEX_FEEL_STEER=%s overrides the steer assist\n",
                    overrideSteer);
    }
    // APEX_FEEL_ARB_R=<乘数>：只缩放后防倾杆刚度，别的都不动。存在的理由是
    // docs/never-again.md AP-09：一条"平衡"门禁必须能证明自己会报警，而最容易
    // 讲清楚的已知缺陷就是"后防倾杆过硬 → 后轴外侧轮载荷转移过多 → 转向过度"。
    // 它只给自证用（tools/check_balance.py --self-test 会带着它跑一遍），默认 1.0，
    // 不在任何正式门禁的路径上。
    if (const char* overrideArb = std::getenv("APEX_FEEL_ARB_R")) {
        const float k = std::strtof(overrideArb, nullptr);
        if (k > 0.f) {
            params.suspension.kArbR *= k;
            std::printf("[car-data] feel: APEX_FEEL_ARB_R=%g -> kArbR %.0f N/m\n",
                        static_cast<double>(k), static_cast<double>(params.suspension.kArbR));
        }
    }
    // Test-only negative control: loss of rear grip, independent of roll stiffness.
    if (const char* rear = std::getenv("APEX_FEEL_REAR_GRIP")) {
        const float factor = std::strtof(rear, nullptr);
        if (factor > 0.f) params.rearTire.D0 *= factor;
    }
    params.assists.absLevel = ParseAssistLevel(cfg, "abs", DefaultAssistLevel("abs"));
    params.assists.tcLevel = ParseAssistLevel(cfg, "tc", DefaultAssistLevel("tc"));
    params.assists.escLevel = ParseAssistLevel(cfg, "esc", DefaultAssistLevel("esc"));
    params.controls.steerLevel = ParseAssistLevel(cfg, "steer", DefaultAssistLevel("steer"));

    std::printf("[car-data] feel car = season %s (assets/cars/%s.csv), systems 0x%02x\n",
                season.c_str(), season.c_str(), static_cast<unsigned>(params.capabilities));
    return params;
}

}  // namespace apex::tests
