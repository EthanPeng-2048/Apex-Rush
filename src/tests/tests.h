// Test suite declarations for apex-tests. The product entry (src/main.cpp) has
// no test entry points any more: everything here links into the test binary
// only (docs/architecture.md, "游戏二进制不含测试").
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

import rush.engine.core;
import rush.engine.physics;
import rush.engine.track;

namespace apex::tests {

// --- shared harness (test_support.cpp) ---------------------------------------
// The one collision backend (docs/track-surface-rework.md §4.1). Every gate and
// every scripted scene runs on it; there is no backend matrix any more.
// Unchanged on purpose: --drive-test 的三张图共用它，换语义会让门禁数值一起动。
std::unique_ptr<IPhysicsWorld> MakeWorld();
std::unique_ptr<IPhysicsWorld> MakeTestWorld(float stepDt);

// 手感/探针类场景要的是"**一台具体的车**跑在一个具体的世界上"，光有世界不够：
// 调用方只拿到世界就会顺手用 VehicleParams{} 去 Spawn，量出来的是一台游戏里不存在
// 的原型车（--feel 第一版就是这个错误）。所以这个入口把世界与它的 VehicleParams
// **成对**返回，而且必须给参数——签名里没有默认值，少传就编译不过。
// 步长也一起给：Step(dt) 的 dt 是被忽略的，步长只在构造时生效。
struct TestWorld {
    std::unique_ptr<IPhysicsWorld> world;
    VehicleParams car;   // 场景里 Spawn 的唯一参数集，不许再另传 VehicleParams{}
};
TestWorld MakeFeelWorld(const VehicleParams& car, float stepDt = 1.f / 240.f);

// 玩家这一季**实际开的那台车**：与游戏同一条链路（VehicleParamsForSeason 读
// assets/cars/<season>.csv，系统位按赛季闸门拼），不引入任何新的默认值。
// 链路见 src/game/Game.cpp:274-318。APEX_FEEL_SEASON=2025|2026 可覆盖配置。
VehicleParams SeasonCarParams(const Config& config, float dt);

// --- physics_tests.cpp -------------------------------------------------------
int RunFlatStabilityTest(IPhysicsWorld& world);
int RunDifferentialTest();
int RunTireAlignTest();
int RunTireSlipReportTest();
// 轮胎律单一真源自证（physics.cppm 的 TireLaw）：两种读法一致（8 ULP 判据）加
// 两个工厂逐位一致加 AP-09 自证（指数少了 +1 时必须变红）。
int RunTireLawTest();
int RunAeroTest();
int RunRideSweepTest(IPhysicsWorld& world, const Config& config);
int RunFrictionRaycastTest(IPhysicsWorld& world);
int RunWallCrashTest(IPhysicsWorld& world);
int RunPartCollisionTest(IPhysicsWorld& world);
int RunSuspensionLimitTest(IPhysicsWorld& world);
// assets/cars/*.csv 的两列接线：静态轴荷比（drive_share → 质心）与滚阻
// （rolling_resistance → 轮端等效阻力）。三者都带判别力自证。
int RunStaticLoadShareTest(IPhysicsWorld& world);
int RunRollingResistanceTest(IPhysicsWorld& world);
// 滚阻走独立实参，不许污染"刹车握住轮子"的谓词：纯滑行不许锁死。
int RunCoastNoLockTest(IPhysicsWorld& world);
int RunStandstillHoldTest(IPhysicsWorld& world);

// --- track_tests.cpp ---------------------------------------------------------
float PolylineTurnExcess(const std::vector<TrackSample>& samples,
                         const std::vector<CorridorPoint>& points, bool closed);
int RunPolylineExcessSelfProof();
int RunProfileFieldTest(IPhysicsWorld& world, const Config& config);
int RunTrackSectionTest(IPhysicsWorld& world, const Config& config);
int RunTerrainCoverTest(IPhysicsWorld& world, const Config& config);
int RunTrackWindingTest(IPhysicsWorld& world);
int RunPitCorridorTest(IPhysicsWorld& world, const Config& config);
// 建筑摆放：props 的贴地足迹不许压在行驶面上（零容差，含判别力自证）。
int RunPropPlacementTest(IPhysicsWorld& world, const Config& config);
int RunCorridorStackTest(IPhysicsWorld& world);
// 计时线语义：越线/圈内弧长/发车格读地图的 lap_line，不读走廊原点（T25）。
int RunLapLineTest(IPhysicsWorld& world);

// --- rules_tests.cpp ---------------------------------------------------------
int RunDrsZoneTest();
int RunSeasonGateTest(IPhysicsWorld& world);

// --- net_tests.cpp -----------------------------------------------------------
std::uint32_t DigestFromDirtyFrame(std::uint32_t seed, int depth);
int RunParamsDigestTest();
int RunLanNameEntryTest(Config& base);
int RunRc1RemoteTest();
int RunRollbackTest();

// --- feel_tests.cpp ----------------------------------------------------------
// 响应品质：七组确定性激励 -> 标量（docs/feel-metrics.md §2）。返回值非 0 表示
// 激励本身没跑起来（例如世界没起来），不是"手感不好"。
int RunFeelSuite(IPhysicsWorld& world, const Config& config, const std::string& outJson);

// --- audio_tests.cpp ---------------------------------------------------------
// DSP 核心的无头判据（docs/audio.md）。同样只判"有没有跑起来"，不设手感阈值。
int RunAudioSuite(const Config& config, const std::string& outJson);

// --- ui_tests.cpp ------------------------------------------------------------
int RunMenuTest();
int RunMenuRealKeysTest();
int RunInputTest();
int RunUiSelfTest();

// --- game_tests.cpp ----------------------------------------------------------
int RunAITest();
int RunAIDifficultyIsolationTest();
int RunGridResetTest(Config& base);
int RunDriveTestBody(Config& config);
int RunThreadedSmokeTest(Config& config);
int RunDriveTest(Config& config);
int RunBench(Config& config, int cars, double raceSeconds, int hz);
int RunStress(Config& config, int cars, int hz, double seconds);

}  // namespace apex::tests
