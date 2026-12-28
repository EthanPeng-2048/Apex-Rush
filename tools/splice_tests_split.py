"""One-shot split of the pre-split src/main.cpp: 30 test suites -> src/tests/**.

ALREADY RUN (2026-12-28 16:3x). The line ranges below refer to the *pre-split*
6020-line main.cpp, which no longer exists — they are kept only as the record of
which range went where. Never point it at the current src/main.cpp and never let
it write its own input; pass the pre-split copy explicitly:

    python tools/splice_tests_split.py <presplit main.cpp> --no-main

    python tools/splice_tests_split.py [<source>] [--no-main] [--write-main <out>]
"""
import io
import os
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
_argv = [a for a in sys.argv[1:] if not a.startswith("--")]
SRC = _argv[0] if _argv else os.path.join(REPO, "src", "main.cpp")
if os.path.abspath(SRC) == os.path.abspath(os.path.join(REPO, "src", "main.cpp")):
    sys.exit("refusing to read the already-split src/main.cpp - pass the "
             "pre-split copy as the first argument")

raw = open(SRC, encoding="utf-8").read().split("\n")


def block(a, b, trim=True):
    """1-based inclusive line range -> text (trailing newline stripped).
    With trim, the range grows upwards over the contiguous `//` doc comment
    block so the comment travels with its function, and shrinks over trailing
    blank/comment lines (which belong to the *next* function, and are picked up
    by that range's own upward extension).
    """
    if trim:
        while a > 1 and raw[a - 2].strip().startswith("//"):
            a -= 1
        while b > a and (raw[b - 1].strip() == "" or raw[b - 1].strip().startswith("//")):
            b -= 1
    return "\n".join(raw[a - 1:b]).rstrip("\n")


TESTS_HEADER = """\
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
"""

TU_HEAD = """\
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
#include <unordered_map>
#include <vector>

#include <rush/rush.h>

import rush.engine.core;

#include "audio/MiniaudioAudio.h"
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
"""


def tu(path, title, ranges):
    body = "\n\n".join(block(a, b) for a, b in ranges)
    text = "// " + title + "\n" + TU_HEAD + body + "\n\n}  // namespace apex::tests\n"
    with io.open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


os.makedirs(os.path.join(REPO, "src", "tests"), exist_ok=True)

# --- src/game/ScriptedInput.h ------------------------------------------------
scripted_h = """\
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>

import rush.engine.core;
import rush.engine.input;

namespace apex {

""" + block(40, 96) + """

}  // namespace apex
"""
with io.open(os.path.join(REPO, "src", "game", "ScriptedInput.h"), "w",
             encoding="utf-8", newline="\n") as f:
    f.write(scripted_h)

# --- src/tests/tests.h -------------------------------------------------------
with io.open(os.path.join(REPO, "src", "tests", "tests.h"), "w", encoding="utf-8",
             newline="\n") as f:
    f.write(TESTS_HEADER)

# --- test TUs ---------------------------------------------------------------
tu(os.path.join(REPO, "src", "tests", "test_support.cpp"),
   "Shared harness for every apex-tests suite (no game entry point here).",
   [(36, 38), (4813, 4816)])

tu(os.path.join(REPO, "src", "tests", "physics_tests.cpp"),
   "Vehicle physics suites: stability, differential, tire align, aero, ride "
   "sweep,\n// contact, wall, part collision, suspension limits.",
   [(105, 226), (227, 337), (338, 388), (389, 446), (2172, 2523), (3392, 3447),
    (3448, 3503), (3504, 3627), (3761, 3910)])

tu(os.path.join(REPO, "src", "tests", "track_tests.cpp"),
   "Track geometry suites: profile field, section continuity, terrain cover, "
   "winding,\n// pit corridor, corridor stack, polyline turn excess.",
   [(1412, 1524), (1525, 1597), (897, 1411), (1598, 2171), (2524, 2845),
    (2846, 3044), (3045, 3289), (3290, 3391)])

tu(os.path.join(REPO, "src", "tests", "rules_tests.cpp"),
   "Race-rules / season-feature suites: DRS zones, classic-vs-2026 gates.",
   [(620, 746), (3628, 3760)])

tu(os.path.join(REPO, "src", "tests", "net_tests.cpp"),
   "Network suites: LAN build signature, name entry, RC1 remotes, client "
   "rollback.",
   [(4779, 4785), (4786, 4812), (4712, 4778), (4817, 4964), (4965, 5132)])

tu(os.path.join(REPO, "src", "tests", "ui_tests.cpp"),
   "UI suites: menu navigation, raw-key menu path, input recognizers, the "
   "engine\n// control layer self-test.",
   [(447, 548), (549, 619), (4505, 4711), (5426, 5551)])

tu(os.path.join(REPO, "src", "tests", "game_tests.cpp"),
   "Game-level suites: AI, grid identity, the drive-test aggregate, threaded "
   "smoke,\n// --bench and --stress workloads.",
   [(747, 826), (827, 896), (3911, 3989), (3990, 4350), (4351, 4504),
    (5271, 5298), (5304, 5417), (5557, 5652)])

# --- src/main.cpp (product only) ---------------------------------------------
# NOT written by this script any more. The product entry was assembled from
# these ranges once, then edited by hand (flag removal + the "moved to
# apex-tests" refusal), so re-running it against a current main.cpp would
# destroy that work. The ranges are kept as the record of the split:
#   1..22 includes · 24 ScriptedInput.h · 25..30 engine imports ·
#   5127..5269 --lap-sim command · 5654..6020 main()
print("split done (test files regenerated; src/main.cpp untouched)")
