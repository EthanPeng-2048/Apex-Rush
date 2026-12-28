// Race-rules / season-feature suites: DRS zones, classic-vs-2026 gates.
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
// DRS zone semantics: F only arms inside a map-marked zone (zones.csv),
// DRS stays open through speed and steering changes while in the zone, and
// leaving the zone closes it and resets the latch so re-entry starts
// closed. Regression for "DRS opens anywhere" and "re-entry auto-opens".
int RunDrsZoneTest() {
    NullBackend backend;
    ScriptedInput testInput;
    if (!backend.Init(1280, 720, "drs-zone-test")) {
        std::printf("[FAIL] drs-zone-test backend init\n");
        return 1;
    }

    Config config;
    config.Load(DataPath("config.rushconf"));
    config.SetString("race", "cars", "1");  // player only — no AI traffic
    config.SetString("race", "autostart", "true");
    config.SetString("assists", "steer", "full");
    config.SetString("assists", "esc", "full");
    config.SetString("assists", "tc", "sport");
    config.SetString("assists", "abs", "sport");
    // Pin the classic season so a user's [season] config can't disable DRS
    // and fail these zone assertions (local config, never saved).
    config.SetString("season", "drs", "1");
    config.SetString("season", "active_aero", "0");
    config.SetString("season", "overtake", "0");

    Game game(backend, testInput.system, config);
    if (!game.Init()) {
        std::printf("[FAIL] drs-zone-test game init\n");
        return 1;
    }

    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.2f, target %.2f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    // Drive with a lookahead steer — the grid sits on the final corner, so
    // a straight run would leave the track before reaching the DRS zone.
    // Same formula as the AI (proven by RunAITest).
    auto frame = [&](const InputState& base) {
        InputState in = base;
        const VehicleState& s = game.PlayerState();
        const Track& track = game.GetTrack();
        const float d = track.ProjectDistance(s.transform.position);
        const Vec3 fwd = TransformDirection(s.transform, Vec3{0.f, 0.f, 1.f});
        const Vec3 right = TransformDirection(s.transform, Vec3{-1.f, 0.f, 0.f});
        const float lookahead = std::min(10.f + s.speed * 0.32f, 30.f);
        const Vec3 target = track.PositionAt(d + lookahead);
        const Vec3 toTarget = target - s.transform.position;
        float yawErr = std::atan2(toTarget.x, toTarget.z) - std::atan2(fwd.x, fwd.z);
        while (yawErr > kPi) yawErr -= 2.f * kPi;
        while (yawErr < -kPi) yawErr += 2.f * kPi;
        const float lateralVel = Dot(s.velocity, right);
        in.steer = Clampf(-yawErr * 1.5f - lateralVel * 0.06f, -1.f, 1.f);
        testInput.set(in);
        backend.BeginFrame();
        game.Update();
        game.RenderHUD();
        backend.EndFrame();
    };

    // Wait out the countdown.
    InputState idle;
    for (int i = 0; i < 240; ++i) frame(idle);

    // 1) Off the grid (outside the zone): F must not arm DRS.
    InputState press;
    press.drsToggle = true;
    frame(press);
    {
        const VehicleState& s = game.PlayerState();
        check(!s.drsAvailable && !s.drsActive, "drs: closed outside zone", s.drsActive, 0.f);
        check(!game.PlayerDrsWanted(), "drs: F ignored outside zone",
              game.PlayerDrsWanted() ? 1.f : 0.f, 0.f);
    }

    // 2) Drive into the zone (main straight, just after the start line).
    InputState gas;
    gas.throttle = 1.f;
    int guard = 0;
    while (!game.PlayerState().drsAvailable && guard++ < 1200) frame(gas);
    check(game.PlayerState().drsAvailable, "drs: zone entered on main straight",
          game.PlayerState().drsAvailable ? 1.f : 0.f, 1.f);
    {
        const VehicleState& s = game.PlayerState();
        check(!s.drsActive && !game.PlayerDrsWanted(), "drs: closed on entry (no auto-open)",
              s.drsActive ? 1.f : 0.f, 0.f);
    }

    // 3) F inside the zone opens DRS — no speed or steering gate.
    press = InputState{};
    press.drsToggle = true;
    frame(press);
    check(game.PlayerState().drsActive, "drs: F opens in zone",
          game.PlayerState().drsActive ? 1.f : 0.f, 1.f);

    // Still in the zone: DRS must stay open (the old implementation closed
    // it below 55 m/s or off-straight).
    for (int i = 0; i < 60; ++i) frame(gas);
    check(game.PlayerState().drsActive, "drs: stays open in zone",
          game.PlayerState().drsActive ? 1.f : 0.f, 1.f);

    // 4) Drive out of the zone: DRS closes and the latch resets, so the
    //    next entry starts closed (regression: re-entry auto-opened).
    guard = 0;
    while (game.PlayerState().drsAvailable && guard++ < 1200) frame(gas);
    check(!game.PlayerState().drsAvailable, "drs: zone exited",
          game.PlayerState().drsAvailable ? 1.f : 0.f, 0.f);
    {
        const VehicleState& s = game.PlayerState();
        check(!s.drsActive, "drs: closes on zone exit", s.drsActive ? 1.f : 0.f, 0.f);
        check(!game.PlayerDrsWanted(), "drs: latch resets on zone exit",
              game.PlayerDrsWanted() ? 1.f : 0.f, 0.f);
    }

    // 5) F outside the zone still does nothing.
    press = InputState{};
    press.drsToggle = true;
    frame(press);
    check(!game.PlayerDrsWanted(), "drs: cannot re-arm outside zone",
          game.PlayerDrsWanted() ? 1.f : 0.f, 0.f);

    backend.Shutdown();
    return failures;
}

// Season feature gates: classic (DRS) and 2026 (active aero + override)
// must not leak into each other — a disabled system ignores its input even
// if the game layer forwards it. Vehicle-level check of the VehicleParams
// flags the game sets from the [season] config at spawn.
int RunSeasonGateTest(IPhysicsWorld& world) {
    world.SetGravity({0.f, -9.81f, 0.f});

    BodyDesc ground;
    ground.transform.position = {0.f, -1.f, 0.f};
    ground.halfExtents = {2000.f, 1.f, 2000.f};
    ground.friction = 0.8f;
    (void)world.CreateBody(ground);

    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.2f, target %.2f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    const float dt = 1.f / 240.f;
    auto spawn = [&](const VehicleParams& params, float x = 0.f) {
        Vehicle car;
        Transform pose;
        pose.position = {x, 0.55f, 0.f};
        car.Spawn(world, pose, params);
        for (int i = 0; i < 60; ++i) {  // settle on the suspension
            car.Update(CarInput{}, dt);
            world.Step(dt);
        }
        return car;
    };
    auto step = [&](Vehicle& car, const CarInput& in, float seconds) {
        const int n = static_cast<int>(seconds / dt + 0.5f);
        for (int i = 0; i < n; ++i) {
            car.Update(in, dt);
            world.Step(dt);
        }
    };

    // Classic season: DRS works, the 2026 systems stay dead.
    {
        VehicleParams params;  // defaults: drs on, aero/override off
        Vehicle car = spawn(params);

        CarInput drs;
        drs.drsZone = true;
        drs.drsRequest = true;
        step(car, drs, 0.05f);
        check(car.State().drsActive, "season: classic DRS works in zone",
              car.State().drsActive ? 1.f : 0.f, 1.f);

        CarInput wing;
        wing.wingToggle = true;
        step(car, wing, 0.05f);
        check(car.State().wingMode == WingMode::ZMode, "season: classic ignores wing toggle",
              static_cast<float>(car.State().wingMode), static_cast<float>(WingMode::ZMode));

        CarInput ovt;
        ovt.overtake = true;
        ovt.throttle = 1.f;
        step(car, ovt, 0.3f);
        check(!car.State().ersDeploying, "season: classic ignores override",
              car.State().ersDeploying ? 1.f : 0.f, 0.f);
    }

    // 2026 season: active aero + override work, DRS stays dead even inside
    // a DRS zone with a stale request.
    {
        VehicleParams params;
        params.capabilities = CapabilityBit(VehicleCapability::ActiveAero) |
                              CapabilityBit(VehicleCapability::Overtake) |
                              CapabilityBit(VehicleCapability::Ers);
        Vehicle car = spawn(params);

        CarInput drs;
        drs.drsZone = true;
        drs.drsRequest = true;
        step(car, drs, 0.05f);
        check(!car.State().drsActive, "season: 2026 ignores DRS",
              car.State().drsActive ? 1.f : 0.f, 0.f);

        CarInput wing;
        wing.wingToggle = true;
        step(car, wing, 0.05f);
        check(car.State().wingMode == WingMode::XMode, "season: 2026 wing toggle works",
              static_cast<float>(car.State().wingMode), static_cast<float>(WingMode::XMode));

        CarInput ovt;
        ovt.overtake = true;
        ovt.throttle = 1.f;
        step(car, ovt, 0.3f);
        check(car.State().ersDeploying, "season: 2026 override deploys",
              car.State().ersDeploying ? 1.f : 0.f, 1.f);
    }

    // ERS is a fitted part, not a rule flag: a car without the Ers bit has no
    // store at all, so braking must leave it empty. A classic-season car used
    // to regrow charge (and a HUD bar) it had no hardware for.
    {
        auto chargeAfterBraking = [&](std::uint8_t caps, float x) {
            VehicleParams params;
            params.capabilities = caps;
            // Clear of the cars spawned above: this world keeps them alive, and
            // a car wedged against another never gets moving (the regen window
            // needs speed).
            Vehicle car = spawn(params, x);
            CarInput gas;
            gas.throttle = 1.f;
            step(car, gas, 4.f);
            const float speed = car.State().speed;
            CarInput brake;
            brake.brake = 0.6f;
            const float before = car.State().ersCharge;
            // Short brake window: regen needs speed > 8 m/s, so a full stop
            // would hide it rather than measure it.
            step(car, brake, 0.4f);
            return std::array<float, 3>{before, car.State().ersCharge, speed};
        };
        const auto bare = chargeAfterBraking(CapabilityBit(VehicleCapability::Drs), 120.f);
        check(bare[0] == 0.f, "ers: car without the Ers part starts empty", bare[0], 0.f);
        check(bare[1] == 0.f, "ers: car without the Ers part never regenerates", bare[1], 0.f);

        const auto fitted = chargeAfterBraking(CapabilityBit(VehicleCapability::Drs) |
                                               CapabilityBit(VehicleCapability::Ers), 160.f);
        check(fitted[2] > 8.f, "ers: regen case reaches the regen speed window", fitted[2], 8.f);
        check(fitted[1] > fitted[0], "ers: fitted car regenerates under braking", fitted[1],
              fitted[0]);
    }

    return failures;
}

}  // namespace apex::tests
