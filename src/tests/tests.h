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
std::unique_ptr<IPhysicsWorld> MakeWorld();
std::unique_ptr<IPhysicsWorld> MakeTestWorld(float stepDt);

// --- physics_tests.cpp -------------------------------------------------------
int RunFlatStabilityTest(IPhysicsWorld& world);
int RunDifferentialTest();
int RunTireAlignTest();
int RunAeroTest();
int RunRideSweepTest(IPhysicsWorld& world, const Config& config);
int RunFrictionRaycastTest(IPhysicsWorld& world);
int RunWallCrashTest(IPhysicsWorld& world);
int RunPartCollisionTest(IPhysicsWorld& world);
int RunSuspensionLimitTest(IPhysicsWorld& world);

// --- track_tests.cpp ---------------------------------------------------------
float PolylineTurnExcess(const std::vector<TrackSample>& samples,
                         const std::vector<CorridorPoint>& points, bool closed);
int RunPolylineExcessSelfProof();
int RunProfileFieldTest(IPhysicsWorld& world, const Config& config);
int RunTrackSectionTest(IPhysicsWorld& world, const Config& config);
int RunTerrainCoverTest(IPhysicsWorld& world, const Config& config);
int RunTrackWindingTest(IPhysicsWorld& world);
int RunPitCorridorTest(IPhysicsWorld& world, const Config& config);
int RunCorridorStackTest(IPhysicsWorld& world);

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
