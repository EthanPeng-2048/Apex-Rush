// Shared harness for every apex-tests suite (no game entry point here).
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
// The one collision backend (docs/track-surface-rework.md §4.1). Every gate and
// every scripted scene below runs on it; there is no backend matrix any more.
std::unique_ptr<IPhysicsWorld> MakeWorld() { return std::make_unique<RushPhysicsCore>(); }

static std::unique_ptr<IPhysicsWorld> MakeTestWorld(float stepDt) {
    return std::make_unique<RushPhysicsCore>(stepDt);
}

}  // namespace apex::tests
