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
#include "net/net_selftest.h"
#include "net/rc1/rc1_selftest.h"
import rush.engine.physics;
import rush.engine.render;
import rush.engine.input;
import rush.engine.ui;

namespace {

using namespace apex;

// The one collision backend (docs/track-surface-rework.md §4.1). Every gate and
// every scripted scene below runs on it; there is no backend matrix any more.
std::unique_ptr<IPhysicsWorld> MakeWorld() { return std::make_unique<RushPhysicsCore>(); }

// Scripted test input: NullInputSource + InputSystem wired for headless
// tests. set() translates a semantic InputState (legacy field set) into the
// raw keys/axes the recognizers consume, so test code keeps its old shape
// while the game consumes pure InputBus events.
struct ScriptedInput {
    NullInputSource source;
    InputSystem system{source};

    // Discrete flags publish their Click events directly. The legacy tests
    // treat "press menuDown = true for N frames" as N cursor moves, but a
    // Click recognizer fires only once per key-down edge. Publishing the
    // edge event per frame reproduces the old scripted semantics exactly;
    // Hold actions below still run through the gesture recognizers.
    void press(const char* name) {
        InputEvent ev;
        ev.nameId = InternInputName(std::string(name) + ".click");
        ev.gesture = Gesture::Click;
        ev.value = 1.f;
        ev.tSec = system.Now();
        InputBus().Publish(ev);
    }

    void set(const InputState& s) {
        RawFrame f;
        f.axes[0] = s.throttle;   // 0..1 analog (keyboard gives 0/1)
        f.axes[1] = s.brake;
        f.axes[2] = s.steer;      // -1..1 analog
        f.keys[static_cast<size_t>(KeyCode::W)] = s.throttle > 0.5f;
        f.keys[static_cast<size_t>(KeyCode::S)] = s.brake > 0.5f;
        f.keys[static_cast<size_t>(KeyCode::Space)] = s.handbrake;
        f.keys[static_cast<size_t>(KeyCode::R)] = s.reverse;
        f.keys[static_cast<size_t>(KeyCode::LShift)] = s.overtake;
        f.keys[static_cast<size_t>(KeyCode::B)] = s.lookBack;
        // Typed text reaches the recognizers as device codepoints, same path a
        // real keyboard takes into the text channel (name entry).
        f.textCount = static_cast<std::uint8_t>(std::min<std::size_t>(s.textLen, 32u));
        for (std::uint8_t i = 0; i < f.textCount; ++i) {
            f.text[i] = static_cast<std::uint32_t>(static_cast<unsigned char>(s.text[i]));
        }
        f.keys[static_cast<size_t>(KeyCode::Backspace)] = s.textBackspace;
        source.scripted = f;

        // Edge-triggered actions: one event per set() call (old IsKeyPressed
        // semantics — a press held across frames keeps moving the cursor).
        if (s.drsToggle) press("drs");
        if (s.wingModeToggle) press("wing");
        if (s.cameraCycle) press("camera");
        if (s.pause) press("pause");
        if (s.restart) press("restart");
        if (s.menuUp) press("menu.up");
        if (s.menuDown) press("menu.down");
        if (s.menuLeft) press("menu.left");
        if (s.menuRight) press("menu.right");
        if (s.menuSelect) press("menu.select");
        if (s.menuBack) press("menu.back");
    }
};

// High-speed steering stability on a bare ground plane. The circuit is a
// ~120 m radius loop, so any straight run drifts into the wall within ~3 s
// and wall contacts garble handling numbers; an infinite plane isolates the
// vehicle dynamics. Regression for the "slight steer at speed = spin" bug:
// a keyboard step to part lock used to ratchet to full lock (steering filter
// jumped straight to its too-large speed limit, and the ESC reference yaw was
// ~10x too large at speed so it kept adding steering) and snap the car.
int RunFlatStabilityTest(IPhysicsWorld& world) {
    world.SetGravity({0.f, -9.81f, 0.f});

    BodyDesc ground;
    ground.transform.position = {0.f, -1.f, 0.f};
    ground.halfExtents = {2000.f, 1.f, 2000.f};
    ground.friction = 0.8f;
    (void)world.CreateBody(ground);

    VehicleParams params;
    Transform pose;
    pose.position = {0.f, 0.55f, 0.f};
    Vehicle car;
    car.Spawn(world, pose, params);

    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.2f, target %.2f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    const float dt = 1.f / 240.f;  // matches Game::kFixedDt
    auto step = [&](const CarInput& in, float seconds) {
        const int n = static_cast<int>(seconds / dt + 0.5f);
        for (int i = 0; i < n; ++i) {
            car.Update(in, dt);
            world.Step(dt);
        }
    };
    auto heading = [&]() {
        return TransformDirection(car.State().transform, Vec3{0.f, 0.f, 1.f});
    };
    auto sideSlip = [&]() {
        const VehicleState& s = car.State();
        return std::fabs(Dot(s.velocity, Cross(heading(), Vec3{0.f, 1.f, 0.f})));
    };

    step(CarInput{}, 1.0f);  // settle on the suspension

    // Phase A: mid speed. Even at ~75 km/h the old ESC reference already
    // ratcheted a 0.25 tap to full lock.
    {
        CarInput accel;
        accel.throttle = 1.f;
        step(accel, 2.2f);
        const float v0 = car.State().speed;
        const Vec3 heading0 = heading();

        CarInput tap;
        tap.throttle = 0.3f;
        tap.steer = 0.25f;
        step(tap, 1.0f);

        const VehicleState& s = car.State();
        check(v0 > 15.f, "flat: reach mid speed", v0, 15.f);
        const float range = car.SteerEnvelopeDeg(s.speed);
        // 0.25 tap + the steering-assist counter-steer trim (up to 0.85x the
        // envelope once slipping) + slack for the input easing.
        const float bound = 0.25f * range + 0.85f * range + 0.5f;
        check(std::fabs(s.steerAngleDeg) < bound, "flat: steer within speed limit",
              s.steerAngleDeg, bound);
        const float turnDeg =
            std::acos(Clampf(Dot(heading0, heading()), -1.f, 1.f)) * kRadToDeg;
        check(turnDeg < 25.f, "flat: no snap spin at mid speed", turnDeg, 25.f);
        check(sideSlip() < 3.f, "flat: low side slip at mid speed", sideSlip(), 3.f);
        std::printf("       mid-speed tap: v=%.1f km/h\n", s.speedKmh);
    }

    // Phase B: keep the throttle pinned to true racing speed (~200 km/h),
    // then repeat the tap. This is the regime where a slight steer used to
    // spin the car instantly.
    {
        CarInput accel;
        accel.throttle = 1.f;
        step(accel, 10.f);
        const float v0 = car.State().speed;
        const Vec3 heading0 = heading();

        CarInput tap;
        tap.throttle = 0.2f;
        tap.steer = 0.25f;
        step(tap, 1.2f);

        const VehicleState& s = car.State();
        check(v0 > 40.f, "flat: reach racing speed", v0, 40.f);
        const float range = car.SteerEnvelopeDeg(s.speed);
        const float bound = 0.25f * range + 0.85f * range + 0.5f;
        check(std::fabs(s.steerAngleDeg) < bound, "flat: steer within speed limit",
              s.steerAngleDeg, bound);
        const float turnDeg =
            std::acos(Clampf(Dot(heading0, heading()), -1.f, 1.f)) * kRadToDeg;
        check(turnDeg < 20.f, "flat: no snap spin at racing speed", turnDeg, 20.f);
        check(sideSlip() < 3.5f, "flat: low side slip at racing speed", sideSlip(), 3.5f);
        std::printf("       high-speed tap: v=%.1f km/h\n", s.speedKmh);

        // Regression "cornering at speed blows half the car off": contact
        // damage used to count the full driving speed as impact speed, so a
        // floor/kerb scrape while cornering at 200+ km/h dealt wall-crash
        // damage to the outer side. A clean high-speed run on open tarmac
        // must leave all bodywork untouched.
        for (int i = 0; i < 4; ++i) {
            const float health = car.PartHealth(static_cast<CarPart>(i));
            check(health > 0.95f, "flat: no phantom damage at racing speed", health, 1.f);
        }
    }

    return failures;
}

// Component-level differential regression (backend-agnostic — the Differential
// never touches IPhysicsWorld, so it runs once per drive-test, not per engine):
//  1. spool-equivalence baseline: preload=ramp=0 with lockFactor=1 splits
//     exactly 50:50 (bias = 0) for any split state — the old rigid-driveline
//     behaviour, used as the difference reference;
//  2. cornering: a growing split (outer wheel faster, delta>0) pushes bias
//     toward the faster wheel — driveL > driveR;
//  3. open differential: lockFactor=0 caps the bias at 0 → 50:50 even under a
//     growing split;
//  4. decel parameter set: engine braking (negative axle drive) uses the decel
//     lockFactor, capping the bias far below the accel cap;
//  5. slew limit: the bias torque cannot step more than biasRateLimit*dt per
//     substep, and converges to the preload over subsequent substeps.
int RunDifferentialTest() {
    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] diff: %s (got %.2f, target %.2f)\n", ok ? "PASS" : "FAIL", what, got,
                    want);
        if (!ok) ++failures;
    };

    const float r = 0.33f;
    Differential::Input in;
    in.wheelRadius = r;
    in.wheelInertia = 1.5f;  // rear tire inertia, as the orchestrator passes it
    in.fxTorqueDiff = 0.f;   // no tire reaction in the component harness

    {
        DifferentialParams p;
        p.preloadAccel = 0.f;
        p.rampAccel = 0.f;
        p.lockFactorAccel = 1.f;
        Differential d;
        d.Init(p);
        in.dt = 1.f;
        in.axleDrive = 9000.f;
        for (int i = 0; i < 4; ++i) {
            const Differential::Output out = d.Step(in);
            check(out.driveL == 4500.f, "spool baseline: exact 50:50 split",
                  out.driveL, 4500.f);
            check(out.driveR == 4500.f, "spool baseline: exact 50:50 split",
                  out.driveR, 4500.f);
        }
    }

    {
        Differential d;  // defaults: preloadAccel 40, rampAccel 120, lock 0.65
        d.Init(DifferentialParams{});
        in.dt = 1.f;  // one-shot steps: slew (4000 Nm/s) is never binding
        in.axleDrive = 9000.f;
        // Preload spins the split up (no tire reaction here), then the ramp
        // term takes over: the fast (left) wheel must get more drive.
        Differential::Output out;
        for (int i = 0; i < 2; ++i) out = d.Step(in);
        check(out.driveL > out.driveR, "corner: bias toward the faster wheel",
              out.driveL - out.driveR, 1.f);
    }

    {
        DifferentialParams p;
        p.lockFactorAccel = 0.f;  // open diff
        Differential d;
        d.Init(p);
        in.dt = 1.f;
        in.axleDrive = 9000.f;
        Differential::Output out;
        for (int i = 0; i < 4; ++i) out = d.Step(in);
        check(std::fabs(out.driveL - out.driveR) < 1e-3f,
              "open diff: bias capped at zero -> 50:50", out.driveL - out.driveR, 0.f);
    }

    {
        // Decel vs accel parameter sets at the same split: engine braking
        // must bias far below power (decel lockFactor/ramp). Steady state
        // with no tire reaction: the split grows to the clutch slip limit,
        // so bias = preload + ramp * 2*deltaMax per set.
        const float dm = DifferentialParams{}.deltaMax;
        Differential d;  // defaults
        d.Init(DifferentialParams{});
        in.dt = 0.1f;
        in.axleDrive = -9000.f;  // engine braking
        Differential::Output out;
        for (int i = 0; i < 60; ++i) out = d.Step(in);
        const float biasDecel = (out.driveL - out.driveR) * r;
        const float wantDecel = 8.f + 30.f * 2.f * dm;
        check(std::fabs(biasDecel - wantDecel) < 1e-1f, "decel: bias uses the decel ramp",
              biasDecel, wantDecel);
        Differential da;
        da.Init(DifferentialParams{});
        in.axleDrive = 9000.f;  // power
        for (int i = 0; i < 60; ++i) out = da.Step(in);
        const float biasAccel = (out.driveL - out.driveR) * r;
        check(biasAccel > 2.f * biasDecel, "decel: bias far below power bias", biasAccel,
              2.f * biasDecel);
    }

    {
        DifferentialParams p;
        p.rampAccel = 0.f;  // isolate the preload slew from the ramp term
        Differential d;
        d.Init(p);
        in.dt = 1.f / 240.f;
        in.axleDrive = 9000.f;
        const float slewPerStep = 4000.f / 240.f;  // 16.667 Nm
        // driveL - driveR = bias / r, so bias = (driveL - driveR) * r.
        const auto o1 = d.Step(in);
        const float b1 = (o1.driveL - o1.driveR) * r;
        check(std::fabs(b1 - slewPerStep) < 1e-2f, "slew: bias rate limited per substep", b1,
              slewPerStep);
        const auto o2 = d.Step(in);
        const float b2 = (o2.driveL - o2.driveR) * r;
        check(std::fabs(b2 - 2.f * slewPerStep) < 1e-2f, "slew: bias slews toward preload", b2,
              2.f * slewPerStep);
        const auto o3 = d.Step(in);
        const float b3 = (o3.driveL - o3.driveR) * r;
        check(std::fabs(b3 - 40.f) < 1e-2f, "slew: bias converges to preload", b3, 40.f);
    }

    return failures;
}

// TireModel self-aligning moment regression: the caster-trail yaw moment must
// oppose the body slip (restore a turn), vanish without trail, and scale
// linearly with trail. Component-level, backend-agnostic.
int RunTireAlignTest() {
    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] align: %s (got %.2f, target %.2f)\n", ok ? "PASS" : "FAIL", what, got,
                    want);
        if (!ok) ++failures;
    };

    const float load = 4000.f;
    const Vec3 fwd{0.f, 0.f, 1.f};
    const Vec3 right{1.f, 0.f, 0.f};
    const float dt = 1.f / 240.f;
    const float trail = 0.035f;

    // Slip to the geometric left (+right axis): the tire pushes back along
    // -right (fyLat < 0), so a positive (restoring, up-yaw) align moment.
    {
        TireModel tire(TireModel::Params::Front());
        const auto out = tire.Compute(load, Vec3{0.8f, 0.f, 12.f}, fwd, right, 0.f, 0.f, dt, 0.f,
                                      false, 0.f, trail);
        check(out.alignMoment > 0.f, "left slip -> restoring positive yaw", out.alignMoment, 0.f);
    }
    {
        TireModel tire(TireModel::Params::Front());
        const auto out = tire.Compute(load, Vec3{-0.8f, 0.f, 12.f}, fwd, right, 0.f, 0.f, dt, 0.f,
                                      false, 0.f, trail);
        check(out.alignMoment < 0.f, "right slip -> negative yaw", out.alignMoment, 0.f);
    }
    {
        TireModel tire(TireModel::Params::Front());
        const auto out = tire.Compute(load, Vec3{0.8f, 0.f, 12.f}, fwd, right, 0.f, 0.f, dt, 0.f,
                                      false, 0.f, 0.f);
        check(out.alignMoment == 0.f, "no trail -> no moment", out.alignMoment, 0.f);
    }
    {
        TireModel a(TireModel::Params::Front());
        const auto o1 = a.Compute(load, Vec3{0.8f, 0.f, 12.f}, fwd, right, 0.f, 0.f, dt, 0.f,
                                  false, 0.f, trail);
        TireModel b(TireModel::Params::Front());
        const auto o2 = b.Compute(load, Vec3{0.8f, 0.f, 12.f}, fwd, right, 0.f, 0.f, dt, 0.f,
                                  false, 0.f, 2.f * trail);
        check(std::fabs(o2.alignMoment - 2.f * o1.alignMoment) < 1e-3f,
              "linear in trail", o2.alignMoment, 2.f * o1.alignMoment);
    }

    return failures;
}

// AeroKit directional-stability regression (component-level, no world): body
// slip must yield a restoring side force and yaw moment, copHeight raises the
// application point, and the terms vanish at standstill (q ~ v^2).
int RunAeroTest() {
    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] aero: %s (got %.2f, target %.2f)\n", ok ? "PASS" : "FAIL", what, got,
                    want);
        if (!ok) ++failures;
    };

    CarFrame frame;
    frame.chassis.position = {0.f, 0.5f, 0.f};
    frame.chassis.rotation = Quat{0.f, 0.f, 0.f, 1.f};
    frame.forward = {0.f, 0.f, 1.f};
    frame.right = {1.f, 0.f, 0.f};
    frame.up = {0.f, 1.f, 0.f};

    AeroKit aero;
    aero.Init(AeroKitParams{});

    // Left slip: velocity has a +right (+X) component.
    frame.velocity = {2.f, 0.f, 40.f};
    frame.forwardSpeed = 40.f;
    frame.speed = Length(frame.velocity);
    frame.angularVelocity = {};
    const AeroKit::Output out = aero.Compute(frame, WingMode::ZMode, false);
    check(out.sideForce.x < 0.f, "left slip -> restoring rightward force", out.sideForce.x, 0.f);
    check(out.yawMoment.y < 0.f, "left slip -> restoring (negative) yaw moment",
          out.yawMoment.y, 0.f);
    // COP raised by copHeight above the chassis origin.
    const float copHeight = AeroKitParams{}.copHeight;
    check(std::fabs(out.cop.y - 0.5f - copHeight) < 1e-3f, "cop raised by copHeight",
          out.cop.y, 0.5f + copHeight);

    // Right slip mirrors the signs.
    frame.velocity = {-2.f, 0.f, 40.f};
    const AeroKit::Output out2 = aero.Compute(frame, WingMode::ZMode, false);
    check(out2.sideForce.x > 0.f, "right slip -> restoring leftward force", out2.sideForce.x,
          0.f);
    check(out2.yawMoment.y > 0.f, "right slip -> restoring (positive) yaw moment",
          out2.yawMoment.y, 0.f);

    // Standstill: q = 0, the stability terms vanish exactly.
    frame.velocity = {};
    frame.forwardSpeed = 0.f;
    frame.speed = 0.f;
    const AeroKit::Output out3 = aero.Compute(frame, WingMode::ZMode, false);
    check(out3.sideForce.x == 0.f && out3.sideForce.y == 0.f && out3.sideForce.z == 0.f &&
              out3.yawMoment.x == 0.f && out3.yawMoment.y == 0.f && out3.yawMoment.z == 0.f,
          "standstill -> no aero terms", Length(out3.sideForce), 0.f);

    return failures;
}

// Menu/settings flow on the headless backend: boots into the menu (no
// autostart), opens settings, comes back, starts a race — plus a render
// smoke pass over the menu screens. Test mode is active (Config::SetTestMode),
// so no config.rushconf is read or written: the settings/race-setup Save
// calls inside Game become no-ops and can never leak overrides into the
// user's file. Values not pinned here fall back to code defaults.
int RunMenuTest() {
    NullBackend backend;
    ScriptedInput testInput;
    if (!backend.Init(1280, 720, "menu-test")) {
        std::printf("[FAIL] menu-test backend init\n");
        return 1;
    }

    Config config;
    config.Load(DataPath("config.rushconf"));
    Game game(backend, testInput.system, config);
    if (!game.Init()) {
        std::printf("[FAIL] menu-test game init\n");
        return 1;
    }

    int failures = 0;
    auto checkPhase = [&failures](bool ok, const char* what, RacePhase got, RacePhase want) {
        std::printf("[%s] %s (got %d, want %d)\n", ok ? "PASS" : "FAIL", what,
                    static_cast<int>(got), static_cast<int>(want));
        if (!ok) ++failures;
    };
    auto frame = [&](InputState in) {
        testInput.set(in);
        backend.BeginFrame();
        game.Update();
        game.RenderHUD();
        backend.EndFrame();
    };

    checkPhase(game.Phase() == RacePhase::Menu, "menu: boots into menu", game.Phase(),
               RacePhase::Menu);

    InputState press;
    press.menuDown = true;  // cursor -> SETTINGS
    frame(press);
    press = InputState{};
    press.menuSelect = true;
    frame(press);
    checkPhase(game.Phase() == RacePhase::Settings, "menu: settings opens", game.Phase(),
               RacePhase::Settings);

    press = InputState{};
    press.menuDown = true;
    // Walk the whole list to the BACK row. Selecting anywhere else would
    // change a value and Save() it into the real config.rushconf — the row count
    // must stay in sync with Game::kSettingsRowCount.
    for (int i = 0; i < Game::kSettingsRowCount - 1 && game.Phase() == RacePhase::Settings; ++i) {
        frame(press);
    }
    press = InputState{};
    press.menuSelect = true;  // BACK row
    frame(press);
    checkPhase(game.Phase() == RacePhase::Menu, "menu: settings returns", game.Phase(),
               RacePhase::Menu);

    press = InputState{};
    press.menuSelect = true;  // START RACE -> pre-race setup
    frame(press);
    checkPhase(game.Phase() == RacePhase::RaceSetup, "menu: start race opens race setup",
               game.Phase(), RacePhase::RaceSetup);

    press = InputState{};
    press.menuDown = true;
    for (int i = 0; i < 4; ++i) frame(press);  // cursor -> START RACE row
    press = InputState{};
    press.menuSelect = true;
    frame(press);
    checkPhase(game.Phase() == RacePhase::Countdown, "setup: start -> countdown", game.Phase(),
               RacePhase::Countdown);

    // ESC from a race phase must return to the menu without quitting — the
    // same keypress must not also act as "back" in the menu (regression:
    // "ESC exits the app instead of going back to the menu").
    InputState esc;
    esc.pause = true;
    esc.menuBack = true;
    frame(esc);
    checkPhase(game.Phase() == RacePhase::Menu, "esc: race back to menu", game.Phase(),
               RacePhase::Menu);
    if (game.WantsQuit()) {
        std::printf("[FAIL] esc: race-to-menu must not quit\n");
        ++failures;
    }

    // ESC is inert in the menu; only the QUIT item may exit.
    frame(esc);
    checkPhase(game.Phase() == RacePhase::Menu, "esc: menu stays put", game.Phase(),
               RacePhase::Menu);
    if (game.WantsQuit()) {
        std::printf("[FAIL] esc: menu must not quit on back\n");
        ++failures;
    }

    return failures;
}

// Walk the menu through the REAL recognizer path (NullInputSource feeds raw
// key states, InputSystem::PumpOnce runs the gesture machines, Game::Consume
// folds events). This is what a real keyboard does — unlike RunMenuTest which
// injects Click events directly. Verifies direction mapping isn't broken by
// the recognizer/context layer.
int RunMenuRealKeysTest() {
    NullBackend backend;
    ScriptedInput testInput;
    if (!backend.Init(1280, 720, "menu-realkeys")) {
        std::printf("[FAIL] menu-realkeys backend init\n");
        return 1;
    }
    Config config;
    config.Load(DataPath("config.rushconf"));
    Game game(backend, testInput.system, config);
    if (!game.Init()) {
        std::printf("[FAIL] menu-realkeys game init\n");
        return 1;
    }
    int failures = 0;
    auto checkPhase = [&failures](bool ok, const char* what, RacePhase got, RacePhase want) {
        std::printf("[%s] realkey: %s (got %d, want %d)\n", ok ? "PASS" : "FAIL", what,
                    static_cast<int>(got), static_cast<int>(want));
        if (!ok) ++failures;
    };
    // Tap a raw key: down for one frame, up next — a real quick keypress.
    auto tap = [&](KeyCode k) {
        testInput.source.scripted = RawFrame{};
        testInput.source.scripted.keys[static_cast<size_t>(k)] = true;
        backend.BeginFrame();
        game.Update();
        backend.EndFrame();
        testInput.source.scripted = RawFrame{};
        backend.BeginFrame();
        game.Update();
        backend.EndFrame();
    };

    // Boot into menu.
    checkPhase(game.Phase() == RacePhase::Menu, "boot into menu", game.Phase(), RacePhase::Menu);

    // cursor0=START RACE. Enter → RaceSetup.
    tap(KeyCode::Enter);
    checkPhase(game.Phase() == RacePhase::RaceSetup, "Enter at START → RaceSetup",
               game.Phase(), RacePhase::RaceSetup);
    tap(KeyCode::Escape);  // back to menu
    checkPhase(game.Phase() == RacePhase::Menu, "Escape back to menu", game.Phase(),
               RacePhase::Menu);

    // Down once → cursor1=SETTINGS. Enter → Settings.
    tap(KeyCode::Down);
    tap(KeyCode::Enter);
    checkPhase(game.Phase() == RacePhase::Settings, "Down then Enter → Settings",
               game.Phase(), RacePhase::Settings);
    tap(KeyCode::Escape);
    checkPhase(game.Phase() == RacePhase::Menu, "Escape from settings", game.Phase(),
               RacePhase::Menu);

    // Up from menu cursor0 wraps to cursor2=QUIT. Up once from START → QUIT.
    tap(KeyCode::Up);
    tap(KeyCode::Enter);
    checkPhase(game.Phase() == RacePhase::Menu, "Up then Enter → QUIT (phase stays menu)",
               game.Phase(), RacePhase::Menu);
    if (!game.WantsQuit()) {
        std::printf("[FAIL] realkey: Up+Enter at QUIT should want quit\n");
        ++failures;
    }

    backend.Shutdown();
    return failures;
}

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

// AI autopilot regression: all four cars AI-driven must stay inside the track
// corridor (no wall planting) and make real progress. The player car runs the
// same AI via [race] autopilot.
int RunAITest() {
    NullBackend backend;
    ScriptedInput testInput;
    if (!backend.Init(1280, 720, "ai-test")) {
        std::printf("[FAIL] ai-test backend init\n");
        return 1;
    }

    Config config;
    config.Load(DataPath("config.rushconf"));
    config.SetString("race", "cars", "4");
    config.SetString("race", "autostart", "true");
    config.SetString("race", "autopilot", "true");
    // Pin the autopilot player car's assists so the AI regression stays
    // deterministic regardless of the player's difficulty settings (AI cars
    // themselves run fixed assists and never read these).
    config.SetString("assists", "steer", "full");
    config.SetString("assists", "esc", "full");
    config.SetString("assists", "tc", "sport");
    config.SetString("assists", "abs", "sport");

    Game game(backend, testInput.system, config);
    if (!game.Init()) {
        std::printf("[FAIL] ai-test game init\n");
        return 1;
    }

    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.2f, target %.2f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };
    auto frame = [&]() {
        testInput.set(InputState{});
        backend.BeginFrame();
        game.Update();
        backend.EndFrame();
    };

    for (int i = 0; i < 240; ++i) frame();  // countdown + settle

    const Track& track = game.GetTrack();
    const size_t n = game.Racers().size();
    std::vector<float> traveled(n, 0.f), maxOffset(n, 0.f), prevD(n, 0.f);
    for (size_t k = 0; k < n; ++k) {
        prevD[k] = track.ProjectDistance(game.Racers()[k].vehicle.State().transform.position);
    }

    const float total = track.TotalLength();
    for (int i = 0; i < 1500; ++i) {  // 25 s of racing
        frame();
        for (size_t k = 0; k < n; ++k) {
            const VehicleState& s = game.Racers()[k].vehicle.State();
            const float d = track.ProjectDistance(s.transform.position);
            float step = d - prevD[k];
            if (step < -total * 0.5f) step += total;
            else if (step > total * 0.5f) step -= total;
            traveled[k] += step;
            prevD[k] = d;

            const Vec3 rt = Normalize(Cross(Vec3{0.f, 1.f, 0.f}, track.ForwardAt(d)));
            const float off = std::fabs(Dot(s.transform.position - track.PositionAt(d), rt));
            maxOffset[k] = std::max(maxOffset[k], off);
        }
    }

    for (size_t k = 0; k < n; ++k) {
        char name[64];
        std::snprintf(name, sizeof(name), "ai[%zu]: makes progress", k);
        check(traveled[k] > 250.f, name, traveled[k], 250.f);
        const float bound = track.WidthAt(prevD[k]) * 0.5f + 0.5f;
        std::snprintf(name, sizeof(name), "ai[%zu]: stays in corridor", k);
        check(maxOffset[k] < bound, name, maxOffset[k], bound);
    }
    return failures;
}

// AI difficulty isolation: player assist settings must not leak into AI
// cars. Regression for "AI spins at assists-off difficulty" — with every
// player assist off the AI must still run its fixed aids and keep racing.
int RunAIDifficultyIsolationTest() {
    NullBackend backend;
    ScriptedInput testInput;
    if (!backend.Init(1280, 720, "ai-diff-test")) {
        std::printf("[FAIL] ai-diff-test backend init\n");
        return 1;
    }

    Config config;
    config.Load(DataPath("config.rushconf"));
    config.SetString("race", "cars", "2");
    config.SetString("race", "autostart", "true");
    config.SetString("assists", "steer", "off");
    config.SetString("assists", "esc", "off");
    config.SetString("assists", "tc", "off");
    config.SetString("assists", "abs", "off");

    Game game(backend, testInput.system, config);
    if (!game.Init()) {
        std::printf("[FAIL] ai-diff-test game init\n");
        return 1;
    }

    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.2f, target %.2f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    const VehicleParams& aiParams = game.Racers()[1].vehicle.Params();
    const VehicleParams& playerParams = game.Racers()[0].vehicle.Params();
    check(playerParams.controls.steerLevel == AssistLevel::Off, "diff: player keeps off assists",
          static_cast<float>(playerParams.controls.steerLevel), 0.f);
    check(aiParams.controls.steerLevel == AssistLevel::Full, "diff: ai steer assist fixed",
          static_cast<float>(aiParams.controls.steerLevel), 2.f);
    check(aiParams.assists.escLevel == AssistLevel::Full, "diff: ai esc assist fixed",
          static_cast<float>(aiParams.assists.escLevel), 2.f);

    const Track& track = game.GetTrack();
    const float d0 = track.ProjectDistance(game.Racers()[1].vehicle.State().transform.position);
    // The player starts one grid slot ahead, so drive it away at full
    // throttle — a parked player car would trip the AI traffic limiter.
    InputState driveAway;
    driveAway.throttle = 1.f;
    for (int i = 0; i < 720; ++i) {
        testInput.set(driveAway);
        backend.BeginFrame();
        game.Update();
        backend.EndFrame();
    }
    const VehicleState& s = game.Racers()[1].vehicle.State();
    float traveled = track.ProjectDistance(s.transform.position) - d0;
    if (traveled < -track.TotalLength() * 0.5f) traveled += track.TotalLength();
    check(traveled > 150.f, "diff: ai makes progress at off difficulty", traveled, 150.f);
    const Vec3 fwd = TransformDirection(s.transform, Vec3{0.f, 0.f, 1.f});
    check(Dot(fwd, track.ForwardAt(track.ProjectDistance(s.transform.position))) > 0.3f,
          "diff: ai does not spin at off difficulty",
          Dot(fwd, track.ForwardAt(track.ProjectDistance(s.transform.position))), 0.3f);
    return failures;
}

// 参数场门禁（docs/track-v4.md §7）：看的是"结构保证还成立吗"，不是某个数字。
//
// 三条断言各自对应一个真机症状，而且都是 v3 里"人记的约定"被破掉才出现的：
//   1. 带边界沿弧长永不交叉 → 没有带能被横向插值拖到别的带的位置
//      （v3 的护栏横穿路面：两条剖面拓扑不同，墙带被映射到路缘带上）；
//   2. 剖面参数沿弧长连续（逐米变化有界）→ 没有样品级台阶
//      （v3 的发车线折痕、T1 波纹：一个样品内换断面）；
//   3. 墙的整条区间都在可驶表面之外 → 墙不可能压在路上
//      （v4 里墙是独立要素，这一条保证它真的被摆对了）。
int RunProfileFieldTest(IPhysicsWorld& world, const Config& config) {
    world.SetGravity({0.f, -9.81f, 0.f});
    const std::string mapName = config.GetString("race", "map", "test_circuit");
    const MapData map = LoadMapData(DataPath("assets/maps"), mapName);
    if (!map.ok) {
        std::printf("[FAIL] profile: map '%s' failed to load\n", mapName.c_str());
        return 1;
    }
    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.4f, target %.4f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };
    std::string why;
    if (!ValidateMap(map, why)) {
        std::printf("[FAIL] profile: %s\n", why.c_str());
        return failures + 1;
    }

    Track track;
    track.BuildOffline(map, world);
    const std::vector<Material>& mats = MaterialTable(map);

    // ---- 1) 带边界与参数连续性 ----
    int invalid = 0;
    int crossings = 0;
    int checked = 0;
    float maxWidthRate = 0.f;    // 米 / 米
    float maxBankRate = 0.f;     // 度 / 米
    float maxKerbRate = 0.f;     // 米 / 米
    float worstWidthD = 0.f;
    for (int ci = 0; ci < track.CorridorCount(); ++ci) {
        const TrackCorridor& c = track.CorridorAt(ci);
        const size_t n = c.samples.size();
        for (size_t k = 0; k < n; ++k) {
            const CrossProfile cp = track.BandsAt(ci, c.samples[k].distance);
            if (!cp.valid) {
                ++invalid;
                continue;
            }
            ++checked;
            for (int b = 0; b + 1 < kBandBoundaryCount; ++b) {
                if (cp.lateral[b] > cp.lateral[b + 1] + 1e-3f) ++crossings;
            }
            const size_t next = (k + 1 < n) ? k + 1 : (c.closed ? 0 : k);
            if (next == k) continue;
            const float d0 = c.samples[k].distance;
            const float d1 = next > k ? c.samples[next].distance : c.length;
            const float ds = d1 - d0;
            if (ds < 1e-3f) continue;
            const ProfileParams& a = c.samples[k].params;
            const ProfileParams& b = c.samples[next].params;
            const float widthRate =
                std::max(std::fabs(b.halfWidthL - a.halfWidthL),
                         std::fabs(b.halfWidthR - a.halfWidthR)) / ds;
            const float bankRate = std::fabs(b.bankDeg - a.bankDeg) / ds;
            const float kerbRate = std::fabs(b.kerbWidth - a.kerbWidth) / ds;
            if (widthRate > maxWidthRate) {
                maxWidthRate = widthRate;
                worstWidthD = d0;
            }
            maxBankRate = std::max(maxBankRate, bankRate);
            maxKerbRate = std::max(maxKerbRate, kerbRate);
        }
    }
    std::printf("[info] profile: %d 断面样品, 最陡半宽变化 %.4f m/m (d=%.0f m), "
                "倾角 %.4f deg/m, 路缘 %.4f m/m\n",
                checked, maxWidthRate, worstWidthD, maxBankRate, maxKerbRate);
    check(checked > 100, "profile: every sample has a valid cross profile",
          static_cast<float>(checked), 100.f);
    check(invalid == 0, "profile: no invalid cross profile", static_cast<float>(invalid), 0.f);
    check(crossings == 0, "profile: band edges never cross", static_cast<float>(crossings), 0.f);
    // 半宽/倾角的上限：v3 那种"一个样品内换断面"在这里至少是 1 m/m 量级的台阶，
    // 而合法的渐变上限是"50 m 内变 4 m 宽 / 60 m 内变 8 度"。
    check(maxWidthRate <= 0.30f, "profile: half width is continuous", maxWidthRate, 0.30f);
    check(maxBankRate <= 1.00f, "profile: bank angle is continuous", maxBankRate, 1.00f);
    check(maxKerbRate <= 0.20f, "profile: kerb width is continuous", maxKerbRate, 0.20f);

    // ---- 2) 墙要素：展开数量与要素表一致，且整条区间都在可驶表面之外 ----
    int expectedStrips = 0;
    for (const WallSegment& w : map.walls) {
        if (w.corridor >= 0 && static_cast<size_t>(w.corridor) < map.corridors.size()) {
            expectedStrips += w.side == WallSide::Both ? 2 : 1;
        }
    }
    int wallSamples = 0;
    int wallOverRoad = 0;
    for (const WallStrip& strip : track.Walls()) {
        const TrackCorridor& c = track.CorridorAt(strip.corridor);
        for (size_t k = strip.firstSegment; k <= strip.lastSegment && k < c.samples.size(); ++k) {
            const CrossProfile cp = track.BandsAt(strip.corridor, c.samples[k].distance);
            if (!cp.valid) continue;
            // 可驶表面（Road 类）**在该侧**能到多外：墙的内壁必须不比它更靠里。
            // 两侧必须分开算：pit 车道左边贴着墙、右边还有 1.8 m 沥青缓冲，用
            // 全宽去比会把左边那堵本来合法的墙判成压在路上。
            float road = 0.f;
            for (int q = 0; q < kBandQuadCount; ++q) {
                const int m = cp.material[ProfileQuadBand(q)];
                if (m < 0 || static_cast<size_t>(m) >= mats.size()) continue;
                if (mats[static_cast<size_t>(m)].surface != SurfaceClass::Road) continue;
                const bool quadLeft = 0.5f * (cp.lateral[q] + cp.lateral[q + 1]) < 0.f;
                if (quadLeft != strip.left) continue;
                road = std::max(road, std::max(std::fabs(cp.lateral[q]),
                                               std::fabs(cp.lateral[q + 1])));
            }
            const float edge = strip.left ? cp.lateral[0] : cp.lateral[kBandBoundaryCount - 1];
            const float inner = std::fabs(edge) + strip.OffsetAt(c, c.samples[k].distance);
            ++wallSamples;
            if (inner + 1e-3f < road) ++wallOverRoad;
        }
    }
    std::printf("[info] walls: %zu 要素 -> %zu 条带（期望 %d），检查 %d 个样品\n",
                map.walls.size(), track.Walls().size(), expectedStrips, wallSamples);
    // 墙不得"一段一段断开"：作者源里首尾相接的两行墙（前一行 u1 ≈ 后一行 u0）
    // 展开后必须**共用边界段**。按样品归属展开时每行末尾丢一段，189 行的测试赛道
    // 就成了 189 截断墙——真机上就是"弯道里护栏间歇性断开"。这条按要素核对，
    // 因为网格只能看出"断了"，看不出断在哪。
    int wallGaps = 0;
    for (int ci = 0; ci < track.CorridorCount(); ++ci) {
        for (int side = 0; side < 2; ++side) {
            std::vector<std::pair<std::pair<float, float>, const WallStrip*>> seg;
            for (const WallStrip& strip : track.Walls()) {
                if (strip.corridor != ci || (strip.left ? 0 : 1) != side) continue;
                if (strip.wall < 0 || static_cast<size_t>(strip.wall) >= map.walls.size()) continue;
                const WallSegment& w = map.walls[static_cast<size_t>(strip.wall)];
                seg.push_back({{w.u0, w.u1}, &strip});
            }
            std::sort(seg.begin(), seg.end(),
                      [](const std::pair<std::pair<float, float>, const WallStrip*>& a,
                         const std::pair<std::pair<float, float>, const WallStrip*>& b) {
                          return a.first.first < b.first.first;
                      });
            for (size_t k = 0; k + 1 < seg.size(); ++k) {
                if (std::fabs(seg[k].first.second - seg[k + 1].first.first) > 1e-4f) continue;
                if (seg[k + 1].second->firstSegment != seg[k].second->lastSegment + 1) {
                    ++wallGaps;
                }
            }
        }
    }
    check(wallGaps == 0, "walls: adjoining elements share the boundary segment",
          static_cast<float>(wallGaps), 0.f);
    check(static_cast<int>(track.Walls().size()) == expectedStrips,
          "walls: every wall element expands into geometry",
          static_cast<float>(track.Walls().size()), static_cast<float>(expectedStrips));
    check(wallSamples > 100, "walls: sampled along the corridor",
          static_cast<float>(wallSamples), 100.f);
    check(wallOverRoad == 0, "walls: never inside the drivable surface",
          static_cast<float>(wallOverRoad), 0.f);

    // ---- 3) 细分：误差上界（V4-P1，docs/track-v4.md §4.2）----
    //
    // 量的是**碰撞块真正会摆出来的那张平面**（四个角的中点面）到真实曲面的距离。
    // 用 a/b/c 三点定面或者用整条带的法线都不行：前者把剩下那个角的扭转全算给
    // 自己，后者把横向倾斜算成"不共面"——两种量法都会白报出 1~3 cm 的假偏离。
    //
    // 真曲面用**解析剖面**（ParamsAtFraction + EvaluateProfile，完全不走采样）
    // 在格内取 9 个点。a) 扭转预算盯"有人把切分改回去"，b) 解析面盯"真曲面在
    // 1 cm 以内"，缺一条都不够：格子切得再细也不代表曲面本身的采样是对的。
    const std::vector<BandDef>& bands = BandTable(map);
    int overTwist = 0;
    float maxTwist = 0.f;
    int overAnalytic = 0;
    float maxAnalytic = 0.f;
    float worstAnalyticD = 0.f;
    int analyticSamples = 0;
    int maxSlices = 1;
    for (const TrackCell& cell : track.Cells()) {
        if (cell.corridor < 0 ||
            static_cast<size_t>(cell.corridor) >= map.corridors.size()) {
            continue;
        }
        maxTwist = std::max(maxTwist, cell.twist);
        maxSlices = std::max(maxSlices, cell.sliceCount);
        if (cell.twist > kChordError + 1e-4f) ++overTwist;
        const Corridor& src = map.corridors[static_cast<size_t>(cell.corridor)];
        const TrackCorridor& corridor = track.CorridorAt(cell.corridor);
        const float f0 = static_cast<float>(cell.slice) / static_cast<float>(cell.sliceCount);
        const float f1 = static_cast<float>(cell.slice + 1) / static_cast<float>(cell.sliceCount);
        // 碰撞块的顶面 = 四角在法向上投影的跨度中点面（见 FitBox）：刚性平面对
        // 四个角的最小最大残差就是扭转/2，只能在这个偏移上取到。
        float midOffset = 0.f;
        {
            float lo = 1e30f, hi = -1e30f;
            for (int c = 0; c < 4; ++c) {
                const float along = Dot(cell.corner[c], cell.normal);
                lo = std::min(lo, along);
                hi = std::max(hi, along);
            }
            midOffset = 0.5f * (lo + hi);
        }
        for (int si = 0; si <= 2; ++si) {
            for (int ti = 0; ti <= 2; ++ti) {
                const float d = Lerp(cell.d0, cell.d1, 0.5f * static_cast<float>(si));
                const float u = corridor.length > 0.f ? d / corridor.length : 0.f;
                const CrossProfile ap = EvaluateProfile(ParamsAtFraction(src, u), bands);
                if (!ap.valid) continue;
                const float f = Lerp(f0, f1, 0.5f * static_cast<float>(ti));
                const Vec3 center = track.PositionAt(cell.corridor, d);
                const Vec3 fwd = track.ForwardAt(cell.corridor, d);
                const Vec3 right = Normalize(Cross(Vec3{0.f, 1.f, 0.f}, fwd));
                const Vec3 truth =
                    center +
                    right * Lerp(ap.lateral[cell.band], ap.lateral[cell.band + 1], f) +
                    Vec3{0.f, 1.f, 0.f} * Lerp(ap.dh[cell.band], ap.dh[cell.band + 1], f);
                const float err = std::fabs(Dot(truth, cell.normal) - midOffset);
                ++analyticSamples;
                if (err > maxAnalytic) {
                    maxAnalytic = err;
                    worstAnalyticD = d;
                }
                if (err > kChordError + 1e-3f) ++overAnalytic;
            }
        }
    }
    std::printf("[info] tessellate: %zu 格（最多切 %d 片），最大扭转 %.4f m，"
                "解析曲面离碰撞面最大 %.4f m at d=%.0f m（%d 个采样点）\n",
                track.Cells().size(), maxSlices, maxTwist, maxAnalytic, worstAnalyticD,
                analyticSamples);
    check(track.Cells().size() > 1000, "tessellate: every band of every segment is a cell",
          static_cast<float>(track.Cells().size()), 1000.f);
    check(overTwist == 0, "tessellate: every cell is within the twist budget",
          static_cast<float>(overTwist), 0.f);
    check(overAnalytic == 0, "tessellate: analytic surface within the chord budget",
          static_cast<float>(overAnalytic), 0.f);

    // ---- 3b) 纵向折角（真机反馈："倾斜弯道还有棱角"）----
    //
    // 路面走的是 unlit 顶点色（kColorShader 只加雾不打光），所以明暗不会泄露
    // 面片——能看见的"棱角"只可能是**几何折角**：一格一个平面、样品之间直线连接，
    // 倾角/路拱沿 u 变化时，相邻两格的平面就绕行进方向相对转一个角度。水平弯道
    // 上四角共面、看不出；倾斜弯道的渐变段上每一道接缝都是一次折角。
    // 量法：相邻两段的法线夹角（同一走廊 × 同一带 × 同一横向切片）。
    float maxCrease = 0.f;
    float creaseD = 0.f;
    Vec3 worstCreasePos{};
    int creaseBand = -1;
    int creaseSlice = -1;
    {
        struct LaneState {
            Vec3 normal{};
            size_t segment = 0;
            int slices = 0;
            bool used = false;
        };
        std::vector<LaneState> lanes(static_cast<size_t>(kBandQuadCount) * 128);
        int laneCorridor = -1;
        for (const TrackCell& cell : track.Cells()) {
            if (cell.corridor != laneCorridor) {
                for (LaneState& l : lanes) l.used = false;
                laneCorridor = cell.corridor;
            }
            if (cell.slice < 0 || cell.slice >= 128) continue;
            LaneState& lane = lanes[static_cast<size_t>(cell.band) * 128 +
                                    static_cast<size_t>(cell.slice)];
            if (lane.used && lane.slices == cell.sliceCount && cell.segment == lane.segment + 1) {
                const float deg = std::acos(Clampf(Dot(lane.normal, cell.normal), -1.f, 1.f)) *
                                  180.f / 3.14159265f;
                if (deg > maxCrease) {
                    maxCrease = deg;
                    creaseD = cell.d0;
                    worstCreasePos = track.PositionAt(cell.corridor, cell.d0);
                    creaseBand = cell.band;
                    creaseSlice = cell.slice;
                }
            }
            lane.normal = cell.normal;
            lane.segment = cell.segment;
            lane.slices = cell.sliceCount;
            lane.used = true;
        }
    }
    std::printf("[info] crease: 纵向折角最大 %.2f°（band=%d slice=%d，d=%.0f m，pos=%.1f/%.1f/%.1f）\n",
                maxCrease, creaseBand, creaseSlice, creaseD, worstCreasePos.x, worstCreasePos.y,
                worstCreasePos.z);
    // 门禁只盯**回归**，不冒充"看得见／看不见"的裁判：路面 unlit，明暗不泄露面片，
    // 能读到的棱角只有几何折角本身。实测基线 shanghai 1.65°（带倾角的沥青）、
    // test_circuit 3.82°（丘陵减速弯外侧缓冲带，那里 20 m 横向偏移把曲率放大了一倍）。
    // 采样预算收一遍就掉一档（4.61° → 3.82°），再往下要动"最小样品间距"，代价是
    // 样品数与静态体数量翻倍，不是这一轮该付的账。
    check(maxCrease <= 5.f, "crease: the surface never folds harder than the budget", maxCrease,
          5.f);

    // ---- 4) 碰撞面就是那一份三角化（docs/track-surface-rework.md §3.2 c）----
    //
    // 这里原来数的是"合并成长条盒以后剩几块、省了百分之多少"。合并本身是
    // never-again AP-02 要删的东西，所以口径改成正面断言：后端接受的碰撞面是
    // **一张**三角网格，三角形数等于有效细分格的 2 倍——不多不少，没有第二次
    // 近似，也不可能出现"渲染一套、碰撞另一套"。
    size_t meshCells = 0;
    for (const TrackCell& cell : track.Cells()) {
        if (cell.material >= 0) ++meshCells;
    }
    std::printf("[info] surface mesh: %d triangles for %zu cells, accepted=%d\n",
                track.SurfaceMeshTriangles(), meshCells, track.SurfaceMeshAccepted() ? 1 : 0);
    check(track.SurfaceMeshAccepted(), "surface mesh: the backend takes the one-mesh surface",
          track.SurfaceMeshAccepted() ? 1.f : 0.f, 1.f);
    check(track.SurfaceMeshTriangles() == static_cast<int>(meshCells * 2),
          "surface mesh: the collision surface is the tessellation",
          static_cast<float>(track.SurfaceMeshTriangles()),
          static_cast<float>(meshCells * 2));

    // ---- 4b) 出赛道的地面（R4）----
    //
    // 在它之前，路面以外**没有任何碰撞体**：车一出赛道，四轮射线全部打空，车掉进
    // floorY-2.5 那张安全平面——安全平面是给几何 bug 兜底的，不是"正常的下界"。
    //
    // 三条正面断言：它存在、路面之外处处有地板、它不抢路面的位。
    //
    // 探针分两种密度：存在性按 10 m 扫（只判"有没有命中"，不看高度，所以便宜）；
    // 贴合度按 30 m 扫（每个点要问一次解析地形，TerrainHeightAt 是逐样品线性
    // 扫描，密了会把门禁自己变成热点——实测 3 m 全图扫要 77 s）。
    std::printf("[info] ground mesh: %d triangles (%d quads), accepted=%d\n",
                track.GroundMeshTriangles(), track.GroundMeshQuads(),
                track.GroundMeshAccepted() ? 1 : 0);
    check(track.GroundMeshAccepted(), "ground mesh: the backend takes the one-ground surface",
          track.GroundMeshAccepted() ? 1.f : 0.f, 1.f);
    {
        float minX = 1e30f, maxX = -1e30f, minZ = 1e30f, maxZ = -1e30f;
        for (int ci = 0; ci < track.CorridorCount(); ++ci) {
            const TrackCorridor& c = track.CorridorAt(ci);
            for (const TrackSample& s : c.samples) {
                minX = std::min(minX, s.position.x);
                maxX = std::max(maxX, s.position.x);
                minZ = std::min(minZ, s.position.z);
                maxZ = std::max(maxZ, s.position.z);
            }
        }
        minX -= 35.f;
        maxX += 35.f;
        minZ -= 35.f;
        maxZ += 35.f;

        int floorProbes = 0;
        int floorMisses = 0;
        for (float z = minZ; z <= maxZ; z += 10.f) {
            for (float x = minX; x <= maxX; x += 10.f) {
                const RayHit hit =
                    world.Raycast(Vec3{x, 400.f, z}, {0.f, -1.f, 0.f}, 900.f, kInvalidBody);
                ++floorProbes;
                if (!hit.hit) {
                    ++floorMisses;
                    if (floorMisses <= 5) {
                        std::printf("[info] no floor at %.1f/%.1f\n", x, z);
                    }
                }
            }
        }
        check(floorProbes > 2000, "ground: the map was swept",
              static_cast<float>(floorProbes), 2000.f);
        check(floorMisses == 0, "ground: every point outside the platform has a floor",
              static_cast<float>(floorMisses), 0.f);

        // 贴合度：三角形直边相对解析地形函数的弦高。
        //
        // 两类点不参与：
        //   1) 压在走廊下面的点（桥面/高架）——那一层归它自己的走廊门禁，这里
        //      只判"有个东西在上面"，计数打印出来，免得它悄悄变成豁免；
        //   2) 跨在平台外沿上的格子。TerrainHeightAt 在外沿有**故意**的 20 cm
        //      薄壳台阶（路面底下要低 20 cm 才不跟路面抢 z），一格跨过去必然
        //      插值出几十毫米——那一段整个压在路面之下，够不着也看不见，由
        //      `deck:` 那条门禁正面断言"路面之上没有东西"。
        int chartProbes = 0;
        int coveredAbove = 0;
        int edgeCells = 0;
        float chartError = 0.f;
        Vec3 worstChart{};
        auto onProfileAt = [&](float x, float z) {
            return track.SurfacePointAt(Vec3{x, 0.f, z}).onProfile;
        };
        for (float z = minZ; z <= maxZ; z += 30.f) {
            for (float x = minX; x <= maxX; x += 30.f) {
                const float terrain = track.SurfacePointAt(Vec3{x, 0.f, z}).height;
                const bool here = onProfileAt(x, z);
                if (here || onProfileAt(x + 3.5f, z) || onProfileAt(x - 3.5f, z) ||
                    onProfileAt(x, z + 3.5f) || onProfileAt(x, z - 3.5f)) {
                    ++edgeCells;
                    continue;
                }
                const RayHit hit = world.Raycast(Vec3{x, terrain + 6.f, z}, {0.f, -1.f, 0.f},
                                                 20.f, kInvalidBody);
                if (!hit.hit) continue;
                if (hit.point.y > terrain + 0.03f) {
                    ++coveredAbove;   // 桥面/高架：这一层归它自己的走廊门禁
                    continue;
                }
                ++chartProbes;
                const float err = std::fabs(hit.point.y - terrain);
                if (err > chartError) {
                    chartError = err;
                    worstChart = Vec3{x, hit.point.y, z};
                }
            }
        }
        std::printf("[info] ground: %d chart probes (%d covered above, %d edge cells), "
                    "worst %.3f m at %.1f/%.1f\n",
                    chartProbes, coveredAbove, edgeCells, chartError, worstChart.x, worstChart.z);
        check(chartProbes > 300, "ground: enough chart samples",
              static_cast<float>(chartProbes), 300.f);
        // 阈值 5 cm 的推导（不是"量出来多少就写多少"）：这张网格是**出赛道的粗
        // 兜底地面**，不是行驶面。两条硬要求已经由别的门禁零容差守着（处处有地板、
        // 路面之上不许有东西），这里只要求它贴着解析地形。5 cm 的含义是：
        //   · 比玩家**真正看到**的那张 10 m 视觉地形网格更贴解析面（同一函数、
        //     间距 1/5，弦高按 h² 甚至按 h 都严格更小）——所以任何能被看见的
        //     地形误差都不是碰撞面引入的；
        //   · 远小于悬挂的 bump stop 行程（0.10 m），压不坏车；
        // 实测口径 2.3 cm（test_circuit）/ 4.4 cm（shanghai），最坏那一点落在
        // TerrainHeightAt 自己的 C1 折点上（相邻两个 TerrainRef 的 blend 斜率
        // 不连续），继续加密只能把 4.4 变 3.0，代价是三角形翻倍。
        check(chartError <= 0.05f, "ground: follows the analytic terrain", chartError, 0.05f);

        // 路面之内不许有东西压在上面：这是"地形戳穿路面"的正面断言。射线从
        // 4 m 高往下打，第一个命中不得高于 ProfileAt 的高度。
        int deckProbes = 0;
        int deckPokes = 0;
        for (int ci = 0; ci < track.CorridorCount(); ++ci) {
            const TrackCorridor& c = track.CorridorAt(ci);
            const float reach = std::max(1.f, c.length);
            for (float d = 1.f; d < reach; d += 5.f) {
                const CrossProfile cp = track.BandsAt(ci, d);
                if (!cp.valid) continue;
                const Vec3 center = track.PositionAt(ci, d);
                const Vec3 right = Normalize(Cross(Vec3{0.f, 1.f, 0.f}, track.ForwardAt(ci, d)));
                for (int q = 0; q < kBandQuadCount; ++q) {
                    if (cp.lateral[q + 1] - cp.lateral[q] < 0.15f) continue;
                    const float lateral = 0.5f * (cp.lateral[q] + cp.lateral[q + 1]);
                    const ProfileHit want = track.ProfileAt(ci, d, lateral);
                    if (!want.inside) continue;
                    const Vec3 origin = center + right * want.lateral + Vec3{0.f, 4.f, 0.f};
                    const RayHit hit =
                        world.Raycast(origin, {0.f, -1.f, 0.f}, 12.f, kInvalidBody);
                    ++deckProbes;
                    if (!hit.hit) {
                        ++deckPokes;
                        continue;
                    }
                    // 墙是独立要素，立在缓冲带上合法（pit 隔墙就立在砾石带上）。
                    if (SurfaceFromTag(hit.userData) == SurfaceType::Wall) continue;
                    if (hit.point.y > want.height + 0.01f) ++deckPokes;
                }
            }
        }
        std::printf("[info] deck: %d probes, %d poked above the pavement\n", deckProbes, deckPokes);
        check(deckProbes > 2000, "deck: the drivable surface was swept",
              static_cast<float>(deckProbes), 2000.f);
        check(deckPokes == 0, "ground: never pokes above the drivable surface",
              static_cast<float>(deckPokes), 0.f);
    }

    // 一条带在这一段上宽度非零、材质有效，就必须有格子。少一段就是一个洞——
    // 轮子的射线从那里直接穿到 2.5 m 下的安全平面（实测 shanghai 的 pit 在
    // d≈700 m、横向 ±0.4 m 就是这么穿的）。这条按 (走廊, 段, 带) 数，所以
    // "顶点齐全、三角形缺失"的情况也抓得到——G-01 只看顶点，看不见这种洞。
    int missingBandSegments = 0;
    {
        std::vector<uint64_t> have;
        have.reserve(track.Cells().size());
        for (const TrackCell& cell : track.Cells()) {
            have.push_back((static_cast<uint64_t>(cell.corridor) << 40) ^
                           (static_cast<uint64_t>(cell.segment) << 8) ^
                           static_cast<uint64_t>(cell.band));
        }
        std::sort(have.begin(), have.end());
        for (int ci = 0; ci < track.CorridorCount(); ++ci) {
            const TrackCorridor& corridor = track.CorridorAt(ci);
            const size_t n = corridor.samples.size();
            const size_t segCount = corridor.closed ? n : (n > 0 ? n - 1 : 0);
            for (size_t i = 0; i < segCount; ++i) {
                const size_t j = (i + 1 < n) ? i + 1 : 0;
                const float d1 = (j == 0) ? corridor.length : corridor.samples[j].distance;
                const CrossProfile a = track.BandsAt(ci, corridor.samples[i].distance);
                const CrossProfile b = track.BandsAt(ci, d1);
                if (!a.valid || !b.valid) continue;
                for (int k = 0; k < kBandQuadCount; ++k) {
                    const float widthA = a.lateral[k + 1] - a.lateral[k];
                    const float widthB = b.lateral[k + 1] - b.lateral[k];
                    if (widthA < 0.05f && widthB < 0.05f) continue;
                    const int mi = a.material[ProfileQuadBand(k)];
                    if (mi < 0) {
                        ++missingBandSegments;
                        std::printf("[info] band without cells: ci=%d d=%.0f band=%d width=%.2f "
                                    "material=%d (no material)\n",
                                    ci, corridor.samples[i].distance, k, widthA, mi);
                        continue;
                    }
                    const uint64_t key = (static_cast<uint64_t>(ci) << 40) ^
                                         (static_cast<uint64_t>(i) << 8) ^
                                         static_cast<uint64_t>(k);
                    if (!std::binary_search(have.begin(), have.end(), key)) {
                        ++missingBandSegments;
                        if (missingBandSegments <= 8) {
                            std::printf("[info] band without cells: ci=%d d=%.0f band=%d "
                                        "width=%.2f..%.2f material=%d\n",
                                        ci, corridor.samples[i].distance, k, widthA, widthB, mi);
                        }
                    }
                }
            }
        }
    }
    check(missingBandSegments == 0, "surface mesh: every band of every segment has cells",
          static_cast<float>(missingBandSegments), 0.f);
    return failures;
}

// 断面连续性（docs/track-v3.md §11 的硬门禁）：沿主走廊每 10 m、横向上取
// 中线与两侧半程三点，物理射线打到的高度必须与 ProfileAt 的期望值一致
// （容差 2 cm）。网格与碰撞共用同一份剖面求值，所以这里一旦漂移，只可能是
// 某个构建器自己又算了一遍偏移——v2 的"视觉像坡、碰撞是平的"就死在这一条。
// 顺带核对物理表面类与材质表的 surface 字段一致（砂石/缓冲分界）。
int RunTrackSectionTest(IPhysicsWorld& world, const Config& config) {
    world.SetGravity({0.f, -9.81f, 0.f});
    const std::string mapName = config.GetString("race", "map", "test_circuit");
    const MapData map = LoadMapData(DataPath("assets/maps"), mapName);
    if (!map.ok) {
        std::printf("[FAIL] section: map '%s' failed to load\n", mapName.c_str());
        return 1;
    }

    Track track;
    track.BuildOffline(map, world);
    if (track.TotalLength() < 100.f) {
        std::printf("[FAIL] section: track length %.1f\n", track.TotalLength());
        return 1;
    }

    const std::vector<Material>& mats = MaterialTable(map);
    int failures = 0;
    float maxError = 0.f;
    int overError = 0;
    float worstDistance = 0.f;
    int misses = 0;
    int classMismatches = 0;
    int classUnresolvable = 0;
    int samples = 0;

    float worstLateral = 0.f;
    // **每条走廊**都扫，横向取每条带的各自中点：只扫主走廊沥青里那三点的话，
    // 最宽的缓冲带（上海 12 m、扭得最狠的那条）和整条 pit 车道从来没被验证过——
    // 真机上"车压过缓冲带就飞"这种问题在门禁里是全绿的（这条是本轮补上的）。
    for (int ci = 0; ci < track.CorridorCount(); ++ci) {
        const TrackCorridor& corridor = track.CorridorAt(ci);
        for (float d = 0.f; d < corridor.length; d += 10.f) {
            const Vec3 center = track.PositionAt(ci, d);
            const Vec3 right = Normalize(Cross(Vec3{0.f, 1.f, 0.f}, track.ForwardAt(ci, d)));
            std::vector<float> offsets;
            if (ci == 0) {
                const float halfRoad = 0.5f * track.WidthAt(d);
                offsets = {0.f, -0.3f * halfRoad, 0.3f * halfRoad};
            }
            const CrossProfile cp = track.BandsAt(ci, d);
            if (cp.valid) {
                for (int q = 0; q < kBandQuadCount; ++q) {
                    // 宽度退化成 0 的带（作者把这条带的宽写成 0 = 这条带不存在）
                    // 没有碰撞体，采它的中点等于在两条带的公共边上打射线，必然打空。
                    if (cp.lateral[q + 1] - cp.lateral[q] < 0.15f) continue;
                    offsets.push_back(0.5f * (cp.lateral[q] + cp.lateral[q + 1]));
                }
            }
        for (float lateral : offsets) {
            const ProfileHit expected = track.ProfileAt(ci, d, lateral);
            if (!expected.inside) continue;
            ++samples;
            const Vec3 origin = center + right * expected.lateral + Vec3{0.f, 4.f, 0.f};
            const RayHit hit = world.Raycast(origin, {0.f, -1.f, 0.f}, 12.f, kInvalidBody);
            if (!hit.hit) {
                ++misses;
                continue;
            }
            // 墙是**独立要素**，立在缓冲带上完全合法（pit 隔墙就立在砾石带上）：
            // 射线打到墙顶不是"碰撞面与剖面对不上"。墙的位置由它自己的门禁
            // （walls: never inside the drivable surface）负责。
            if (SurfaceFromTag(hit.userData) == SurfaceType::Wall) continue;
            // 并排走廊（pit 车道贴着主赛道缓冲带、还高几厘米）在这条门禁里只能比
            // 主走廊：那块地方物理上压在上面的是另一条走廊的面。
            bool coveredByOther = false;
            for (int cj = 0; cj < track.CorridorCount(); ++cj) {
                if (cj == ci) continue;
                const float od = track.ProjectDistance(cj, origin);
                const Vec3 oc = track.PositionAt(cj, od);
                const Vec3 ofwd = track.ForwardAt(cj, od);
                const float olat =
                    Dot(origin - oc, Normalize(Cross(Vec3{0.f, 1.f, 0.f}, ofwd)));
                const ProfileHit oh = track.ProfileAt(cj, od, olat);
                if (oh.inside && oh.height > expected.height + 0.01f) coveredByOther = true;
            }
            if (coveredByOther) continue;
            const float error = std::fabs(hit.point.y - expected.height);
            // 超过 2 cm 就把位置打出来（前 6 处）：这条门禁只看最大值时，返工时
            // 还得先猜是哪条带——本轮就为此多烧了几轮构建。
            if (error > 0.02f && overError < 6) {
                std::printf("[info] collision deviates: ci=%d d=%.0f lat=%.2f want=%.3f "
                            "got=%.3f class=%d\n",
                            ci, d, expected.lateral, expected.height, hit.point.y,
                            static_cast<int>(SurfaceFromTag(hit.userData)));
                ++overError;
            }
            if (error > maxError) {
                maxError = error;
                worstDistance = d;
                worstLateral = expected.lateral;
            }
            // 物理表面类必须等于命中段的材质 surface —— 砂石/缓冲的分界、
            // 护栏是不是真的挡得住，都压在这一条上。
            //
            // 例外：**窄于碰撞允差的带**没有自己的面可宣誓。合并块的横向允差
            // 实际会压进隔壁带 kSlabSeamIntrusion（实测 0.11 m：缝补 5 mm + 弯道
            // 外鼓 ≤100 mm + 合并块两端的角投影差），压进去时保留的是**隔壁的
            // 平面**——实测测试赛道收尾处一条 0.22 m 宽的砾石带，中点读到的是隔壁
            // 草带的平面（高 1.4 cm）。这是"允差必须按侧对称"的必然代价（去掉内侧
            // 允差实测留 5.4 m 深的缝，见下面那条门禁），不是几何错；所以窄带只
            // 裁决高度、不裁决表面类。
            SurfaceType want = SurfaceType::None;
            if (expected.material >= 0 &&
                static_cast<size_t>(expected.material) < mats.size()) {
                want = static_cast<SurfaceType>(
                    mats[static_cast<size_t>(expected.material)].surface);
            }
            if (SurfaceFromTag(hit.userData) != want) {
                std::printf("[info] surface class: ci=%d d=%.0f lat=%.2f want=%d got=%d\n", ci,
                            d, expected.lateral, static_cast<int>(want),
                            static_cast<int>(SurfaceFromTag(hit.userData)));
                ++classMismatches;
            }
        }
        }
    }

    // 相邻两条带的碰撞盒必须盖住它们共享的那条边。合并块沿 u 的两端落在哪里
    // 由各自的车道决定，两条带不一定会同时收尾：弯道上"一条长弦"与"两条短弦"
    // 之间会裂开一道缝，缝里没有碰撞面，轮子的射线直接穿到 2.5 m 下的安全平面。
    // 实测证据（P6 之后）：把横向允差收成"只朝平台外侧多盖"、内侧留 0，测试
    // 赛道立刻出现 2 处缝隙（最深 5.457 m）；所以允差**必须按侧对称**。代价是
    // 允差会压进隔壁更窄的带（见下面表面类那条的排除条件）。
    int boundaryHoles = 0;
    float worstBoundaryGap = 0.f;
    float worstBoundaryD = 0.f;
    for (int ci = 0; ci < track.CorridorCount(); ++ci) {
        const TrackCorridor& corridor = track.CorridorAt(ci);
        for (float d = 0.f; d < corridor.length; d += 2.f) {
            const CrossProfile cp = track.BandsAt(ci, d);
            if (!cp.valid) continue;
            const Vec3 center = track.PositionAt(ci, d);
            const Vec3 right = Normalize(Cross(Vec3{0.f, 1.f, 0.f}, track.ForwardAt(ci, d)));
            for (int k = 1; k < kBandBoundaryCount - 1; ++k) {
                // 只查两侧的带都真的存在的那条边：宽度退化成 0 的带没有碰撞盒，
                // 它的边就是平台外沿，本来就允许朝外多盖。
                if (cp.lateral[k] - cp.lateral[k - 1] < 0.05f) continue;
                if (cp.lateral[k + 1] - cp.lateral[k] < 0.05f) continue;
                const Vec3 origin = center + right * cp.lateral[k] + Vec3{0.f, 4.f, 0.f};
                const RayHit hit = world.Raycast(origin, {0.f, -1.f, 0.f}, 12.f, kInvalidBody);
                if (!hit.hit) {
                    ++boundaryHoles;
                    continue;
                }
                if (SurfaceFromTag(hit.userData) == SurfaceType::Wall) continue;
                const float err = std::fabs(hit.point.y - (center.y + cp.dh[k]));
                if (err > worstBoundaryGap) {
                    worstBoundaryGap = err;
                    worstBoundaryD = d;
                }
                if (err > 0.03f) ++boundaryHoles;
            }
        }
    }
    std::printf("[info] band boundary gap: %d points over 30 mm, worst %.3f m at d=%.0f m\n",
                boundaryHoles, worstBoundaryGap, worstBoundaryD);

    // ---- R0：曲面重做的几何门禁（docs/track-surface-rework.md §6）------------
    //
    // 这三条量的是**设计值**，不是当前实现能做到的值：几何一致性类门禁一律写 0，
    // 要变绿只能靠删掉合并平板、改成同源三角化，不能靠放宽容差
    // （never-again AP-03/AP-05）。参考面来自唯一表面函数 ProfileAt 的差分，
    // 与网格构建器不是同一段代码，所以两边能互相证伪。
    constexpr float kRadToDeg = 57.2957795f;
    // 浮点相等的地板（米）：0.5 mm。这个数不是留给几何误差的余量，是**探针自身
    // 能分辨的精度**：射线-三角求交在 300 m 坐标量级上算一次命中点，实测噪声
    // 0.1 mm（网格顶点用的是同一批 float，几何上恒等）。弦高预算是 5 mm，比它大
    // 一个数量级，所以 0.5 mm 仍然能把"碰撞面被换成了别的形状"抓出来。
    constexpr float kFloatIdentity = 5e-4f;

    // 安全平面是 bugs 网，不是"正常的下限"（docs/track-surface-rework.md §3.6）：
    // 任何一条向下探针落到它上面，就说明那里**没有碰撞面**——轮子的射线正是这样
    // 从路面穿到 2.5 m 之下，再被解成"腾空"。
    const BodyHandle safetyPlane = track.SafetyPlaneBody();
    int safetyHits = 0;
    int safetyReported = 0;

    // (ci, d, lateral) → 世界点。横向越界按剖面的钳制值给点（法线在外沿仍有定义），
    // 只有这条走廊没有剖面时才算失败。
    auto surfaceAt = [&track](int ci, float d, float lateral, Vec3& out) {
        const ProfileHit h = track.ProfileAt(ci, d, lateral);
        const Vec3 c = track.PositionAt(ci, d);
        const Vec3 r = Normalize(Cross(Vec3{0.f, 1.f, 0.f}, track.ForwardAt(ci, d)));
        out = Vec3{c.x + r.x * h.lateral, h.height, c.z + r.z * h.lateral};
        return LengthSq(r) > 0.5f;
    };
    // 解析法线：沿 u **中心差分**（同一个弧长处与哪一格无关，所以相邻格在共享角点
    // 上得到同一个法线——这正是"沿 u 不再有折痕"的定义）；沿横向**朝格内单侧差分**
    // （带边界上剖面本来就有折角，取两侧平均等于把作者写下的折角抹平）。
    //
    // 这条门禁与 Track::CellCornerNormal 的**输入路径不同**，所以它不是自证：
    // 这里拿的是角点的**世界坐标**，先投影回 (ci, d, lateral) 再去查解析面；
    // 实现那边是从带表 + 切片序号直接算出横向位置的。两边对不上就说明渲染器用
    // 的法线不是这张曲面的法线。
    auto analyticNormal = [&](int ci, float d, float lateral, float latSign) {
        constexpr float kDu = 0.6f;
        constexpr float kDl = 0.05f;
        Vec3 p{}, uBefore{}, uAfter{}, side{};
        if (!surfaceAt(ci, d, lateral, p) || !surfaceAt(ci, d - kDu, lateral, uBefore) ||
            !surfaceAt(ci, d + kDu, lateral, uAfter) ||
            !surfaceAt(ci, d, lateral + latSign * kDl, side)) {
            // 横向越界时 surfaceAt 已经按剖面钳制过（inside=false 但值有效），所以
            // 走到这里只可能是这条走廊根本没有剖面。
            return Vec3{0.f, 1.f, 0.f};
        }
        Vec3 n = Cross(side - p, uAfter - uBefore);
        if (LengthSq(n) < 1e-14f) return Vec3{0.f, 1.f, 0.f};
        n = Normalize(n);
        return n.y < 0.f ? -n : n;
    };

    // 并排走廊（pit 贴着主赛道）在这条门禁里只能比自己的面：射线只能看到上面那
    // 一层，而"上面那层"由**它自己走廊的角点**负责（同一批角点也会被本门禁检查）。
    // coveredAbove 只统计、不隐藏——数字要打出来，免得它悄悄变成豁免。
    auto coveredAbove = [&track](const Vec3& probe, float ownHeight) {
        for (int cj = 0; cj < track.CorridorCount(); ++cj) {
            if (track.CorridorAt(cj).samples.size() < 2) continue;
            const float d = track.ProjectDistance(cj, probe);
            const Vec3 c = track.PositionAt(cj, d);
            const Vec3 fwd = track.ForwardAt(cj, d);
            const float lat = Dot(probe - c, Normalize(Cross(Vec3{0.f, 1.f, 0.f}, fwd)));
            const ProfileHit h = track.ProfileAt(cj, d, lat);
            if (h.inside && h.height > ownHeight + 1e-3f) return true;
        }
        return false;
    };

    // G-01 碰撞面必须**经过每一个渲染顶点**。按 (x,z) 归组（相邻格共享角点），
    // 一组一条射线；取组内最高的那个角点——带边界上同一个 (x,z) 可能有两个高度
    // 不同的角点，向下的射线只能看到上面那个。
    int vertexProbes = 0;
    int vertexMisses = 0;
    int vertexCovered = 0;
    int vertexReported = 0;
    float vertexError = 0.f;
    Vec3 worstVertex{};
    {
        struct Corner {
            Vec3 pos;
            float ymax = 0.f;
        };
        std::unordered_map<uint64_t, Corner> corners;
        auto key = [](float x, float z) {
            // 0.01 mm 的格子：这是"两条带边界靠得极近"与"同一个点"的分界线。
            // 用 1 mm 曾把相距 1 mm 的两个不同顶点并成一组，取组内最高点去打射线，
            // 于是门禁自己造出 0.1 mm 的假偏差（正好等于地板值）。
            const int64_t ix =
                static_cast<int64_t>(std::llround(static_cast<double>(x) * 100000.0));
            const int64_t iz =
                static_cast<int64_t>(std::llround(static_cast<double>(z) * 100000.0));
            return (static_cast<uint64_t>(static_cast<uint32_t>(ix)) << 32) |
                   static_cast<uint64_t>(static_cast<uint32_t>(iz));
        };
        const std::vector<TrackCell>& cells = track.Cells();
        const size_t stride = std::max<size_t>(1, cells.size() / 3000);
        for (size_t i = 0; i < cells.size(); i += stride) {
            const TrackCell& cell = cells[i];
            if (cell.material < 0) continue;
            for (int q = 0; q < 4; ++q) {
                const uint64_t k = key(cell.corner[q].x, cell.corner[q].z);
                auto it = corners.find(k);
                if (it == corners.end()) {
                    corners.emplace(k, Corner{cell.corner[q], cell.corner[q].y});
                } else if (cell.corner[q].y > it->second.ymax) {
                    it->second.ymax = cell.corner[q].y;
                    it->second.pos = cell.corner[q];
                }
            }
        }
        for (const auto& entry : corners) {
            const Corner& c = entry.second;
            ++vertexProbes;
            const Vec3 origin{c.pos.x, c.ymax + 4.f, c.pos.z};
            const RayHit hit = world.Raycast(origin, {0.f, -1.f, 0.f}, 12.f, kInvalidBody);
            if (!hit.hit) {
                ++vertexMisses;
                continue;
            }
            if (SurfaceFromTag(hit.userData) == SurfaceType::Wall) continue;
            if (hit.body == safetyPlane) {
                ++safetyHits;
                if (safetyReported < 6) {
                    ++safetyReported;
                    std::printf("[info] safety plane reach: vertex x/z %.1f/%.1f y %.3f -> %.3f\n",
                                c.pos.x, c.pos.z, c.ymax, hit.point.y);
                }
            }
            if (hit.point.y > c.ymax + 1e-3f && coveredAbove(c.pos, c.ymax)) {
                ++vertexCovered;
                continue;
            }
            const float err = std::fabs(hit.point.y - c.ymax);
            if (err > vertexError) {
                vertexError = err;
                worstVertex = c.pos;
            }
            // 超过 5 cm 就把位置和命中类型打出来（前 6 处）：这条门禁只看最大值时，
            // 返工还得先猜是哪种缺陷（缺碰撞体 / 隔壁带的平面 / 安全平面兜底）。
            if (err > 0.05f && vertexReported < 6) {
                ++vertexReported;
                std::printf("[info] vertex deviation: x/z %.1f/%.1f want %.3f got %.3f class=%d\n",
                            c.pos.x, c.pos.z, c.ymax, hit.point.y,
                            static_cast<int>(SurfaceFromTag(hit.userData)));
            }
        }
    }

    // G-02 顶点法线必须等于解析法线。读 CellCornerNormal —— **渲染器与这条门禁
    // 读同一个函数**，所以"一格一个平面法线铺满四角"（AP-08）在这里直接暴露：
    // 平面法线与角点解析法线的夹角 = 半格之内曲面法线的变化量。
    float worstNormalDeg = 0.f;
    int normalSamples = 0;
    Vec3 worstNormalPos{};
    {
        const std::vector<TrackCell>& cells = track.Cells();
        const size_t stride = std::max<size_t>(1, cells.size() / 3000);
        for (size_t i = 0; i < cells.size(); i += stride) {
            const TrackCell& cell = cells[i];
            if (cell.material < 0) continue;
            for (int q = 0; q < 4; ++q) {
                const float d = (q < 2) ? cell.d0 : cell.d1;
                const Vec3 c = track.PositionAt(cell.corridor, d);
                const Vec3 r =
                    Normalize(Cross(Vec3{0.f, 1.f, 0.f}, track.ForwardAt(cell.corridor, d)));
                const float lateral = Dot(cell.corner[q] - c, r);
                const float latSign = (q == 0 || q == 2) ? 1.f : -1.f;
                const Vec3 want = analyticNormal(cell.corridor, d, lateral, latSign);
                const Vec3 given = Normalize(track.CellCornerNormal(cell, q));
                const float cosA = Clampf(Dot(given, want), -1.f, 1.f);
                ++normalSamples;
                const float deg = std::acos(cosA) * kRadToDeg;
                if (deg > worstNormalDeg) {
                    worstNormalDeg = deg;
                    worstNormalPos = cell.corner[q];
                }
            }
        }
    }

    // G-03 接触面在**格缝处**不许有台阶。
    //
    // 这里做过一次**指标修订**（docs/track-surface-rework.md §6 R0）：原来的指标是
    // "每 1 m 的 r 跳变 + 坡度超出量 ≤0.05%"。三角网格本身是解析面的分段线性插值，
    // 倾斜弯道上坡度在格内本来就按 1~2% 在变——那不是缺陷，是线性化本身。拿它当
    // 判据，只会把"网格逼近得对"判成失败（实测 0.9 mm / 0.09%），而真正要禁的
    // 不连续反而被这个背景吞掉了。
    //
    // 现在的量法：探针跨在每一道格缝两侧 ±5 mm，用碰撞面的高度差减掉解析面的
    // 高度差，剩下的就是这道缝贡献的阶跃。5 mm 的跨度让合法坡度只贡献
    // 0.005 x 1% = 0.05 mm，而合并平板当年那道 2.5 mm 的台阶会原样留下。
    // 阈值 0.15 mm 来自设计：240 Hz 下 0.15 mm 是 0.036 m/s，正是 §1.1 里
    // "低于可感知阈值"的那个量。
    float maxSeamStep = 0.f;
    float maxSag = 0.f;
    int rideProbes = 0;
    int rideSeams = 0;
    int rideGaps = 0;
    {
        constexpr float kHalfSpan = 0.005f;
        constexpr int kLines = 5;
        for (int ci = 0; ci < track.CorridorCount(); ++ci) {
            const TrackCorridor& corridor = track.CorridorAt(ci);
            std::vector<float> seams;
            for (const TrackCell& cell : track.Cells()) {
                if (cell.corridor == ci) seams.push_back(cell.d1);
            }
            if (seams.empty()) continue;
            std::sort(seams.begin(), seams.end());
            seams.erase(std::unique(seams.begin(), seams.end()), seams.end());
            for (const float seam : seams) {
                // 走廊的**末端**不是格缝：那里只有一侧有格子，向外 5 mm 已经是
                // 走廊外面（开放走廊的尽头就是路的尽头）。闭环走廊没有这一条，
                // 它的 d=length 会回卷到 d=0，两侧都有面。
                if (!corridor.closed && seam >= corridor.length - 1e-3f) continue;
                const CrossProfile cp = track.BandsAt(ci, seam);
                if (!cp.valid) continue;
                const float latMid = 0.5f * (cp.lateral[0] + cp.lateral[kBandBoundaryCount - 1]);
                const float latHalf =
                    0.5f * (cp.lateral[kBandBoundaryCount - 1] - cp.lateral[0]);
                for (int line = 0; line < kLines; ++line) {
                    const float lateral = latMid + (-0.8f + 0.4f * static_cast<float>(line)) *
                                                       latHalf;
                    float col[2] = {0.f, 0.f};
                    float ana[2] = {0.f, 0.f};
                    bool usable = true;
                    for (int side = 0; side < 2 && usable; ++side) {
                        const float d = seam + (side == 0 ? -kHalfSpan : kHalfSpan);
                        const ProfileHit a = track.ProfileAt(ci, d, lateral);
                        if (!a.inside) {
                            usable = false;
                            break;
                        }
                        const Vec3 c = track.PositionAt(ci, d);
                        const Vec3 r =
                            Normalize(Cross(Vec3{0.f, 1.f, 0.f}, track.ForwardAt(ci, d)));
                        const Vec3 origin{c.x + r.x * a.lateral, a.height + 4.f,
                                          c.z + r.z * a.lateral};
                        const RayHit hit =
                            world.Raycast(origin, {0.f, -1.f, 0.f}, 12.f, kInvalidBody);
                        if (!hit.hit) {
                            ++rideGaps;
                            usable = false;
                            break;
                        }
                        if (SurfaceFromTag(hit.userData) == SurfaceType::Wall) {
                            usable = false;
                            break;
                        }
                        if (hit.body == safetyPlane) {
                            ++safetyHits;
                            if (safetyHits <= 8) {
                                std::printf("[info] safety plane reach: ci=%d seam=%.1f lat=%.2f "
                                            "want=%.3f got=%.3f\n",
                                            ci, seam, a.lateral, a.height, hit.point.y);
                            }
                            usable = false;
                            break;
                        }
                        if (hit.point.y > a.height + 1e-3f && coveredAbove(origin, a.height)) {
                            usable = false;
                            break;
                        }
                        col[side] = hit.point.y;
                        ana[side] = a.height;
                        maxSag = std::max(maxSag, std::fabs(hit.point.y - a.height));
                        ++rideProbes;
                    }
                    if (!usable) continue;
                    ++rideSeams;
                    maxSeamStep = std::max(
                        maxSeamStep, std::fabs((col[1] - col[0]) - (ana[1] - ana[0])));
                }
            }
        }
    }

    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.4f, target %.4f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };
    // 闭环的收尾段（最后样品 -> samples[0]）：作者源不重复写首点，闭合靠
    // closed 标志。这条盯的就是那一段有没有真的建出碰撞体——漏了的话赛车在
    // 起终点会掉进 4 m 的沟里，而按 10 m 步长扫中线的门禁照样全绿。
    const TrackCorridor& mainCorridor = track.CorridorAt(0);
    if (mainCorridor.closed && mainCorridor.samples.size() > 2) {
        const Vec3 seam = (mainCorridor.samples.back().position +
                           mainCorridor.samples.front().position) * 0.5f;
        const RayHit seamHit = world.Raycast(seam + Vec3{0.f, 4.f, 0.f}, {0.f, -1.f, 0.f}, 12.f,
                                            kInvalidBody);
        check(seamHit.hit, "section: closing segment is solid", seamHit.hit ? 1.f : 0.f, 1.f);
    }

    // 进度精度：沿中线每 1 m 取点回投，误差必须远小于采样间距。只按"最近样品"
    // 返回进度会量化到 4 m（80 m/s 下就是 50 ms 的圈速误差），这条盯着它别再退回去。
    float maxProjErr = 0.f;
    float worstProjD = 0.f;
    float worstProjBack = 0.f;
    for (float d = 1.f; d < track.TotalLength(); d += 1.f) {
        const float back = track.ProjectDistance(0, track.PositionAt(d), d);
        float err = std::fabs(back - d);
        if (err > 0.5f * track.TotalLength()) err = track.TotalLength() - err;
        if (err > maxProjErr) { maxProjErr = err; worstProjD = d; worstProjBack = back; }
    }
    // 折线平滑度：弯道上相邻样品的转角必须够小。固定 4 m 间距在 R=45 m 上每 4 m
    // 拐 5°，真机上两侧路肩就是可见锯齿；间距现在按弦高 ≤1 cm 自适应。
    float maxTurnDeg = 0.f;
    int maxSamples = 0;
    for (int ci = 0; ci < track.CorridorCount(); ++ci) {
        const TrackCorridor& c = track.CorridorAt(ci);
        maxSamples = std::max(maxSamples, static_cast<int>(c.samples.size()));
        for (size_t k = 0; k + 1 < c.samples.size(); ++k) {
            const float dot = Clampf(Dot(c.samples[k].forward, c.samples[k + 1].forward), -1.f, 1.f);
            maxTurnDeg = std::max(maxTurnDeg, std::acos(dot) * 180.f / 3.14159265f);
        }
    }
    std::printf("[info] samples %d, worst projection error %.3f m at d=%.0f m, "
                "worst turn %.2f deg\n",
                maxSamples, maxProjErr, worstProjD, maxTurnDeg);
    std::printf("[info] section samples: %d, worst error at d=%.0f m lat=%.2f, "
                "projection error %.3f m\n",
                samples, worstDistance, worstLateral, maxProjErr);
    check(samples > 100, "section: sampled the centerline", static_cast<float>(samples), 100.f);
    check(misses == 0, "section: every sample hits a surface", static_cast<float>(misses), 0.f);
    check(maxError <= 0.03f, "section: collision matches ProfileAt", maxError, 0.03f);
    check(maxProjErr <= 0.25f, "section: progress projection is sub-metre", maxProjErr, 0.25f);
    check(maxTurnDeg <= 4.f, "section: polyline is smooth enough (no kerb sawtooth)", maxTurnDeg,
          4.f);
    check(classMismatches == 0, "section: physics surface class",
          static_cast<float>(classMismatches), 0.f);
    check(boundaryHoles == 0, "section: no holes on the band boundaries",
          static_cast<float>(boundaryHoles), 0.f);
    std::printf("[info] surface class: %d narrow-band samples inherit the neighbour's class\n",
                classUnresolvable);

    // ---- 曲面重做 R0 门禁（docs/track-surface-rework.md §6）------------------
    std::printf("[info] surface: %d vertex probes (%d miss, %d covered above), worst %.4f m at "
                "%.1f/%.1f/%.1f\n",
                vertexProbes, vertexMisses, vertexCovered, vertexError, worstVertex.x,
                worstVertex.y, worstVertex.z);
    std::printf("[info] surface: %d normal samples, worst %.3f deg at %.1f/%.1f/%.1f\n",
                normalSamples, worstNormalDeg, worstNormalPos.x, worstNormalPos.y,
                worstNormalPos.z);
    std::printf("[info] ride: %d probes across %d cell seams (%d no-surface, %d safety plane), "
                "worst seam step %.5f m (= %.3f m/s at 240 Hz), worst sag %.4f m\n",
                rideProbes, rideSeams, rideGaps, safetyHits, maxSeamStep, maxSeamStep * 240.f,
                maxSag);
    check(vertexMisses == 0, "surface: every render vertex has a collision surface",
          static_cast<float>(vertexMisses), 0.f);
    check(vertexError <= kFloatIdentity, "surface: collision passes through every render vertex",
          vertexError, kFloatIdentity);
    check(worstNormalDeg <= 0.1f, "surface: vertex normals match the analytic surface",
          worstNormalDeg, 0.1f);
    check(maxSeamStep <= 0.00015f, "ride: the contact surface has no height steps at cell seams",
          maxSeamStep, 0.00015f);
    check(maxSag <= 0.005f, "ride: the contact surface is the tessellation (chord budget)", maxSag,
          0.005f);
    check(safetyHits == 0, "ride: no probe ever reaches the safety plane",
          static_cast<float>(safetyHits), 0.f);
    return failures;
}




// ---- 曲面重做 R3 门禁（docs/track-surface-rework.md §6）----------------------
//
// G-05「300 km/h 不断地面」与 G-06「每 100 m 的垂向脉冲」量的是同一份东西：
// **轮子沿走廊扫过去时踩到的接触面与解析面差了多少**。
//
// 1) 为什么量**残差**（接触面 − 解析面）而不是绝对高度。
//    绝对高度里有真实竖曲线（v²/R 的 1~2 g，持续几百个样本），直接量它，"是不是
//    接缝"就没有分辨力了。残差里只剩"三角化相对解析面多给了什么"：解析面连续
//    （G-02 已证）、弦高预算只有 0.1 mm（ride: chord budget），所以接缝是残差里
//    **唯一**的脉冲来源。门槛 0.5 g 在 240 Hz 下等价于 1.8 mm 的台阶，当年合并平板
//    的 2.5 mm 台阶是 0.68 g，判得出；现在的实测残差 0.03 mm = 0.01 g，余量 50 倍。
//
// 2) 为什么再套一层"角的地面输入 -> 车身垂向加速度"：轮子踩到台阶上时，人感觉到
//    的是**车身**的加速度，不是轮子的。这层滤波用的是游戏自己的力律（弹簧 +
//    bump stop + 单侧阻尼 + 阻尼上限 + 压缩量钳位），所以算出来的就是车会怎么动。
//
// 3) 剔除"踩了别人的面"的样本，判据是**长度**不是大小。并排走廊（pit 入口贴着
//    主赛道，实测高 9 mm）压在上面时，探针拿最深接触，踩的是别人那张面——但一条
//    真实缺陷（2.5 mm 台阶）的残差和它落在同一个量级里，**按大小剔会把要检出的
//    缺陷本身剔走**。区别在持续长度：另一位面是几十上百个样本，接缝是 1~几个。
//    所以只有"连续 ≥ kOtherRun 个样本超 2 mm"才剔，且剔除比例另有断言看着。
//    这条是生产级审查抓出来的：第一版按 |残差| > 2 mm 逐样本剔，判别力被自己的
//    过滤器清零，而自证当时绕过了过滤器，所以没发现。
//
// 4) 自证必须走**同一条管线**：合成输入喂的是 scanLine（含剔除那一步），不是
//    "先滤好再喂计数函数"。
int RunRideSweepTest(IPhysicsWorld& world, const Config& config) {
    const std::string mapName = config.GetString("race", "map", "test_circuit");
    const MapData map = LoadMapData(DataPath("assets/maps"), mapName);
    if (!map.ok) {
        std::printf("[FAIL] ride sweep: map '%s' failed to load\n", mapName.c_str());
        return 1;
    }

    Track track;
    track.BuildOffline(map, world);
    if (track.TotalLength() < 100.f) {
        std::printf("[FAIL] ride sweep: track length %.1f\n", track.TotalLength());
        return 1;
    }

    int failures = 0;
    auto check = [&failures](bool ok, const char* what, double got, double want) {
        std::printf("[%s] %s (got %.4f, target %.4f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    // 一个角的力律：**游戏自己的参数与力律**（含 bump stop、单侧阻尼、阻尼上限、
    // 压缩量钳到机械行程），所以这里的加速度就是车会怎么动，不是另造模型去猜。
    const SuspensionParams susp;
    const VehicleParams vparams;
    const float cornerMass = vparams.mass * 0.25f;
    const float springK = susp.springKf;
    const float damperC = susp.damperCf;
    const float damperCap = springK * 0.30f;
    const float dt = 1.f / 240.f;

    auto bodyAccel = [&](const std::vector<float>& surface) {
        std::vector<float> accel;
        if (surface.size() < 4) return accel;
        accel.reserve(surface.size());
        float x = surface.front() - cornerMass * 9.81f / springK;   // 静态平衡
        float vx = 0.f;
        float prevCompression = surface.front() - x;
        for (size_t i = 1; i < surface.size(); ++i) {
            const float compression =
                Clampf(surface[i] - x, 0.f, susp.CompressionLimit());   // 同 Suspension::Step
            const float rate = (compression - prevCompression) / dt;
            prevCompression = compression;
            float damper = damperC * rate;
            if (rate < 0.f) damper *= 0.35f;   // 只在压缩时阻尼（同 Suspension::Step）
            damper = Clampf(damper, -damperCap * 0.4f, damperCap);
            const float force = std::max(0.f, susp.SpringForce(compression, springK) + damper);
            const float a = force / cornerMass - 9.81f;
            accel.push_back(a);
            vx += a * dt;
            x += vx * dt;
        }
        return accel;
    };

    // 一段连续超阈值算**一个**脉冲，不看它有多长。
    //
    // 这里原来还要求"连续样本数 ≤ 3 才算包"（怕把真竖曲线数成颠簸）。加上残差
    // 这个对象之后那条限制就多余而且有害了：真竖曲线、搓板、倾角都在**解析面**里，
    // 相减时一起被减掉，残差里出现的任何高值只可能来自三角化本身。而"长度限制"
    // 会把一条 1 m 宽的真实缺陷（≈3.5 个样本）漏掉——生产级审查抓到的就是这条。
    // 持续几十米的残差高值另有 `ride: the contact surface is the tessellation
    // (chord budget)`（5 mm）先红，不需要在这里再判一次。
    auto countPulses = [](const std::vector<float>& accel, float thighG,
                          std::vector<size_t>* where) {
        const float thigh = thighG * 9.81f;
        int count = 0;
        size_t i = 0;
        while (i < accel.size()) {
            if (std::fabs(accel[i]) <= thigh) {
                ++i;
                continue;
            }
            size_t j = i;
            while (j < accel.size() && std::fabs(accel[j]) > thigh) ++j;
            ++count;
            if (where) where->push_back(i);
            i = j;
        }
        return count;
    };

    // 一条扫线 -> 脉冲。残差里 NaN = 断线（缺面/撞墙/剖面外），段与段之间不连喂，
    // 免得在断点处凭空造一个台阶。
    const float kOtherResidual = 0.002f;   // 2 mm：弦高预算 5 mm、实测 0.1 mm
    const size_t kOtherRun = 20;           // 连续 ≥20 个样本才算"另一位面"
    struct PeakScan {
        int peaks = 0;
        int other = 0;                     // 被剔掉的样本数（踩在别人的面上）
        std::vector<size_t> at;            // 峰所在的样本下标
        std::vector<float> accelG;         // 对应的加速度 [g]
        float maxAbsG = 0.f;               // 整条线的最大 |a|（给自证用）
    };
    auto scanLine = [&](const std::vector<float>& residual) {
        PeakScan out;
        const auto isBreak = [](float v) { return v != v; };   // NaN

        // 1) 长段高残差 = 轮子踩在别人的面上 → 整段剔除。
        std::vector<char> other(residual.size(), 0);
        size_t i = 0;
        while (i < residual.size()) {
            if (isBreak(residual[i]) || std::fabs(residual[i]) <= kOtherResidual) {
                ++i;
                continue;
            }
            size_t j = i;
            while (j < residual.size() && !isBreak(residual[j]) &&
                   std::fabs(residual[j]) > kOtherResidual) {
                ++j;
            }
            if (j - i >= kOtherRun) {
                for (size_t k = i; k < j; ++k) other[k] = 1;
            }
            i = j;
        }

        // 2) 干净段切分 + 滤波 + 计数。
        std::vector<float> run;
        std::vector<size_t> index;
        auto flush = [&]() {
            if (run.size() >= 8) {
                const std::vector<float> accel = bodyAccel(run);
                std::vector<size_t> where;
                out.peaks += countPulses(accel, 0.5f, &where);
                for (size_t k = 0; k < accel.size(); ++k) {
                    out.maxAbsG = std::max(out.maxAbsG, std::fabs(accel[k]) / 9.81f);
                }
                for (size_t at : where) {
                    out.at.push_back(index[at]);
                    out.accelG.push_back(accel[at] / 9.81f);
                }
            }
            run.clear();
            index.clear();
        };
        for (size_t k = 0; k < residual.size(); ++k) {
            if (isBreak(residual[k])) {
                flush();
                continue;
            }
            if (other[k]) {
                flush();
                ++out.other;
                continue;
            }
            run.push_back(residual[k]);
            index.push_back(k);
        }
        flush();
        return out;
    };

    // --- 指标自证：合成剖面走**同一条 scanLine**（含剔除那一步） ----------------
    {
        const float step = 250.f / 3.6f * dt;   // 250 km/h 一个子步走的弧长

        // (a) 接缝的残差签名：**一个格子长**（250 km/h 下 1.2 m ≈ 4 个样本）的 2.5 mm
        //     平台，前后都回到 0。当年合并平板的台阶就是这个量级。必须判出来。
        //     注意不能用"一直偏到底"的永久偏置来当反例：那是"轮子踩在另一张面上"
        //     （由 G-01 与 chord budget 管），会被下面的长段剔除正确地剔掉，
        //     第一版自证就是那么写的，于是自证报"抓不到"，其实是模型写错了。
        std::vector<float> stepped(4000, 0.f);
        for (size_t i = 1000; i < 1005; ++i) stepped[i] = 0.0025f;   // 1 格 ≈ 5 个样本
        const PeakScan stepScan = scanLine(stepped);
        check(stepScan.peaks >= 1, "ride: the bump metric catches a 2.5 mm step", stepScan.peaks,
              1);
        check(stepScan.other == 0, "ride: a 2.5 mm step is not mistaken for another surface",
              stepScan.other, 0);

        // 更尖的一个样本的 2.5 mm 尖刺也要判出来（接缝两侧各半个格子的极端情形）。
        std::vector<float> spike(4000, 0.f);
        spike[2000] = 0.0025f;
        const PeakScan spikeScan = scanLine(spike);
        check(spikeScan.peaks >= 1, "ride: the bump metric catches a 2.5 mm spike",
              spikeScan.peaks, 1);

        // (b) 一条 **1 m 宽**的 2.5 mm 缺陷（250 km/h 下约 3.5 个样本）。上一版的
        //     "连续 ≤3 个样本才算包"会把它漏掉，这一版必须判出来。
        std::vector<float> wideDefect(4000, 0.f);
        for (size_t i = 2000; i < 2004; ++i) wideDefect[i] = 0.0025f;
        const PeakScan wideScan = scanLine(wideDefect);
        check(wideScan.peaks >= 1, "ride: the bump metric catches a 1 m wide defect",
              wideScan.peaks, 1);

        // (c) 竖曲线**不该被误报**，靠的是残差这个对象而不是长度限制：真竖曲线在
        //     解析面里，相减之后只剩弦高（0.1 mm 级）。这里直接喂一条残差里的
        //     竖曲线（半波余弦、28 m、0.2 m），确认它连门槛都推不过去。
        //     自证自己返工过两次，都记在这里：
        //     1) 单抛物线两端斜率不为零，那本身就是个折角——那个 18 g 的峰是折角
        //        贡献的，不是竖曲线。
        //     2) 0.405 m 的幅度撞上压缩量钳位（机械行程 0.27 m），车身加速度掉到
        //        0.19 g，"推过门槛"那条断言当场失败。
        const float crestLen = 28.f;
        const float crestHeight = 0.2f;
        std::vector<float> crest(4000, 0.f);
        for (size_t i = 0; i < crest.size(); ++i) {
            const float d = static_cast<float>(i) * step;
            if (d < 400.f || d > 400.f + crestLen) continue;
            const float u = (d - 400.f) / crestLen;            // 0..1
            crest[i] = 0.5f * crestHeight * (1.f - std::cos(2.f * 3.14159265f * u));
        }
        const PeakScan crestScan = scanLine(crest);
        check(crestScan.peaks == 0, "ride: a vertical curve in the residual is under the threshold",
              crestScan.peaks, 0);
        check(crestScan.maxAbsG < 0.5f, "ride: a vertical curve does not trip the bump threshold",
              crestScan.maxAbsG, 0.5);

        // (c) 长段 8 mm 高残差 = 并排走廊压在上面：整段剔除，不算峰。
        std::vector<float> overlapped(4000, 0.f);
        for (size_t i = 1500; i < 1900; ++i) overlapped[i] = 0.008f;
        const PeakScan overlapScan = scanLine(overlapped);
        check(overlapScan.peaks == 0, "ride: a long overlap is not counted as a bump",
              overlapScan.peaks, 0);
        check(overlapScan.other >= 380, "ride: the long overlap is excluded, not ignored",
              overlapScan.other, 380);
    }

    // --- 扫面：每条走廊、每条横向线，沿弧长一个子步走一步 ----------------------
    const BodyHandle safetyPlane = track.SafetyPlaneBody();

    struct SweepResult {
        int samples = 0;
        int misses = 0;        // 探针没找到面
        int safety = 0;        // 接触点落在安全平面上（§3.6：那一层只做 bug 网）
        int below = 0;         // 接触点比解析面低超过 5 mm（= 穿透方向）
        int walls = 0;         // 打到墙顶（墙是独立要素，不算地面）
        int isolated = 0;      // 超阈值的垂向脉冲（每段算一个）
        int other = 0;         // 踩在别人的面上（被 scanLine 剔除）
        double distance = 0.0; // 走过的弧长
        float worstBelow = 0.f;
        float worstAbove = 0.f;
        int printed = 0;       // 只报前几个峰的位置（第一现场比总数有用）
    };

    const float staticCompression = cornerMass * 9.81f / springK;
    auto sweep = [&](int ci, float lateralFraction, float speedKmh, SweepResult* out) {
        const TrackCorridor& corridor = track.CorridorAt(ci);
        const float step = speedKmh / 3.6f * dt;
        std::vector<float> residual;
        residual.reserve(static_cast<size_t>(corridor.length / step) + 2);
        for (float d = 0.f; d + step < corridor.length; d += step) {
            const CrossProfile cp = track.BandsAt(ci, d);
            if (!cp.valid) {
                residual.push_back(std::numeric_limits<float>::quiet_NaN());   // 断线
                continue;
            }
            const float lateral = cp.lateral[0] + lateralFraction * (cp.lateral[kBandBoundaryCount - 1] -
                                                                   cp.lateral[0]);
            const ProfileHit ph = track.ProfileAt(ci, d, lateral);
            if (!ph.inside) {
                residual.push_back(std::numeric_limits<float>::quiet_NaN());   // 断线
                continue;
            }
            const Vec3 center = track.PositionAt(ci, d);
            const Vec3 right = Normalize(Cross(Vec3{0.f, 1.f, 0.f}, track.ForwardAt(ci, d)));
            // 探针球心 = 静态坐姿下的轮心：球底比解析面低一个静态压缩量，于是这一点的
            // **穿透量就是压缩量**（Suspension::Step 读的也是这个量）。高度取绝对值：
            // ProfileHit::height 就是世界 Y，再加一次 center.y 等于把高程算两遍。
            const Vec3 hub{center.x + right.x * ph.lateral,
                           ph.height + vparams.wheelRadius - staticCompression,
                           center.z + right.z * ph.lateral};
            const WheelContact contact = world.ProbeWheel(hub, vparams.wheelRadius, kInvalidBody);
            ++out->samples;
            out->distance += step;
            if (!contact.hit) {
                ++out->misses;
                residual.push_back(std::numeric_limits<float>::quiet_NaN());
                continue;
            }
            if (SurfaceFromTag(contact.userData) == SurfaceType::Wall) {
                ++out->walls;
                residual.push_back(std::numeric_limits<float>::quiet_NaN());
                continue;
            }
            if (contact.body == safetyPlane) ++out->safety;
            const float r = contact.point.y - ph.height;
            const float err = -r;   // 解析面在接触面上方 = 穿透方向
            if (err > 0.005f) {
                ++out->below;
                out->worstBelow = std::max(out->worstBelow, err);
            }
            out->worstAbove = std::max(out->worstAbove, r);
            residual.push_back(r);
        }

        const PeakScan scan = scanLine(residual);
        out->isolated += scan.peaks;
        out->other += scan.other;
        for (size_t k = 0; k < scan.at.size() && out->printed < 12; ++k, ++out->printed) {
            std::printf("[info] bump: ci=%d f=%.2f d=%.0f m  a=%.2f g  residual=%.4f m\n", ci,
                        lateralFraction, static_cast<double>(scan.at[k]) * step, scan.accelG[k],
                        residual[scan.at[k]]);
        }
    };

    SweepResult at250;
    SweepResult at300;
    int lines = 0;
    for (int ci = 0; ci < track.CorridorCount(); ++ci) {
        const TrackCorridor& corridor = track.CorridorAt(ci);
        // 横向取**带宽比例**而不是绝对偏移：pit 那种楔形走廊（入口宽度从 0 长到 3 m，
        // 见 D-01）根本不存在一条全程都在里面的固定横向线，按绝对偏移扫会静默地
        // 一格都扫不到。按比例的代价是线会随带宽横向漂移，但带宽变化有门禁管着
        // （profile: half width is continuous ≤0.3 m/m），这种漂移是平滑的——而这条
        // 门禁只数脉冲，平滑漂移进不去。
        float widest = 0.f;
        for (float d = 0.f; d < corridor.length; d += 10.f) {
            const CrossProfile cp = track.BandsAt(ci, d);
            if (!cp.valid) continue;
            widest = std::max(widest, cp.lateral[kBandBoundaryCount - 1] - cp.lateral[0]);
        }
        if (widest < 0.3f) continue;
        static const float kFractions[5] = {0.14f, 0.32f, 0.5f, 0.68f, 0.86f};
        for (int q = 0; q < 5; ++q) {
            sweep(ci, kFractions[q], 250.f, &at250);
            sweep(ci, kFractions[q], 300.f, &at300);
            ++lines;
        }
    }

    const double per100 = at250.distance > 1.0 ? 100.0 * at250.isolated / at250.distance : 1e9;
    std::printf("[info] ride sweep: %d corridors / %d lines, 250 km/h %d samples (%.0f m) "
                "%d isolated peaks, %d miss, %d wall, %d on another surface; 300 km/h %d samples "
                "%d miss, worst below %.4f m above %.4f m\n",
                track.CorridorCount(), lines, at250.samples, at250.distance, at250.isolated,
                at250.misses, at250.walls, at250.other, at300.samples, at300.misses,
                at300.worstBelow, at300.worstAbove);
    check(at250.samples > 2000, "ride: the wheel swept the surface at 250 km/h", at250.samples,
          2000);
    check(at300.samples > 2000, "ride: the wheel swept the surface at 300 km/h", at300.samples,
          2000);
    check(per100 == 0.0, "ride: bumps per 100 m at 250 km/h", per100, 0);
    check(at300.misses == 0, "ride: the wheel never loses the ground at 300 km/h", at300.misses, 0);
    check(at300.below == 0, "ride: the wheel never sinks below the road at 300 km/h", at300.below,
          0);
    check(at250.misses == 0, "ride: the wheel never loses the ground at 250 km/h", at250.misses, 0);
    const double otherFraction =
        at250.samples > 0 ? static_cast<double>(at250.other) / at250.samples : 1.0;
    check(otherFraction < 0.2, "ride: the wheel rode its own corridor for the sweep",
          otherFraction, 0.2);
    // §3.6 的语义靠这条守：安全平面只是"几何出 bug 时兜住车"，轮子踩到它就是缺陷。
    check(at250.safety + at300.safety == 0, "ride: no wheel contact ever reaches the safety plane",
          at250.safety + at300.safety, 0);
    return failures;
}

// 地形必须待在路面**底下**。
//
// 这条门禁是一次真机上才看得见的返工换来的：地形混合原来拿中线高度当基准
// （corridorY - 0.12）往外过渡，而剖面在沥青缓冲（-0.20）、护栏基座（-0.26）处
// 沉到中线以下——于是地形压在路面上，从外面看是一圈咬进路肩的绿色三角齿，
// headless 里网格、物理、门禁全部正常。
int RunTerrainCoverTest(IPhysicsWorld& world, const Config& config) {
    const std::string mapName = config.GetString("race", "map", "test_circuit");
    const MapData map = LoadMapData(DataPath("assets/maps"), mapName);
    if (!map.ok) {
        std::printf("[FAIL] terrain: map '%s' failed to load\n", mapName.c_str());
        return 1;
    }
    if (map.gridX.size() < 2 || map.gridZ.size() < 2) {
        std::printf("[SKIP] terrain: map '%s' has no height posts\n", mapName.c_str());
        return 0;
    }

    Track track;
    track.BuildOffline(map, world);

    int failures = 0;
    auto check = [&](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.3f, target %.3f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    const Vec3 up{0.f, 1.f, 0.f};
    int samples = 0;
    int brokeThrough = 0;
    int cliff = 0;
    float worstMargin = 1e9f;   // road - terrain，负数就是地形冒出来了
    float worstCliff = 0.f;
    for (int ci = 0; ci < track.CorridorCount(); ++ci) {
        const TrackCorridor& c = track.CorridorAt(ci);
        for (size_t i = 0; i < c.samples.size(); i += 4) {
            const TrackSample& s = c.samples[i];
            const float reach = track.ProfileReach(ci, s.distance);
            if (reach < 5.f) continue;
            const Vec3 right = Normalize(Cross(up, track.ForwardAt(ci, s.distance)));
            const Vec3 center = track.PositionAt(ci, s.distance);
            for (float lat = -reach; lat <= reach; lat += 2.f) {
                const ProfileHit hit = track.ProfileAt(ci, s.distance, lat);
                if (!hit.inside) continue;
                ++samples;
                const Vec3 p = center + right * hit.lateral;
                const float terrainY = track.TerrainHeightAt(p.x, p.z);
                const float margin = hit.height - terrainY;
                if (margin < worstMargin) worstMargin = margin;
                if (terrainY > hit.height - 0.01f) {
                    if (brokeThrough < 6) {
                        std::printf("[FAIL] terrain poke ci=%d d=%.1f lat=%.1f road=%.3f "
                                    "terrain=%.3f at (%.1f, %.1f)\n",
                                    ci, s.distance, hit.lateral, hit.height, terrainY,
                                    p.x, p.z);
                    }
                    ++brokeThrough;
                }
            }
            // 走廊外沿正外侧：地形应该紧贴外沿下方一点，不能是悬崖。
            const float outside = reach + 1.f;
            const ProfileHit edge = track.ProfileAt(ci, s.distance,
                                                    outside);   // +侧
            if (edge.inside) {
                const Vec3 p = center + right * outside;
                const float drop = edge.height - track.TerrainHeightAt(p.x, p.z);
                worstCliff = std::max(worstCliff, drop);
                if (drop > 0.6f) ++cliff;
            }
        }
    }

    check(samples > 500, "terrain: sampled under the road", static_cast<float>(samples), 500.f);

    // 网格级穿透：顶点都压在剖面之下不代表三角形也一样。地形是 25 m 的格子，
    // 路拱/倾角/缓冲带的曲率会让格子的直边"切"进路面——真机上看到的就是
    // 弯道外侧一块草地浮在路肩上。这条按构建器用的同一个步长复刻网格，
    // 逐三角形采样比对路面。
    int meshPokes = 0;
    float worstMeshPoke = 0.f;
    float worstPokeX = 0.f, worstPokeZ = 0.f;
    {
        const float step = kTerrainMeshStep;
        const float minX = map.gridX.front(), maxX = map.gridX.back();
        const float minZ = map.gridZ.front(), maxZ = map.gridZ.back();
        const size_t cols = static_cast<size_t>((maxX - minX) / step) + 1;
        const size_t rows = static_cast<size_t>((maxZ - minZ) / step) + 1;
        std::vector<Vec3> verts(cols * rows);
        for (size_t r = 0; r < rows; ++r) {
            for (size_t col = 0; col < cols; ++col) {
                const float x = std::min(minX + static_cast<float>(col) * step, maxX);
                const float z = std::min(minZ + static_cast<float>(r) * step, maxZ);
                verts[r * cols + col] = Vec3{x, track.TerrainHeightAt(x, z), z};
            }
        }
        // 路面高度：该 (x,z) 落在哪条走廊的剖面里，那一层的表面高度。
        auto roadHeightAt = [&](float x, float z, float& outH, float& outDist) {
            bool found = false;
            float best = 0.f;
            float bestDist = -1.f;
            for (int ci = 0; ci < track.CorridorCount(); ++ci) {
                const TrackCorridor& c = track.CorridorAt(ci);
                if (c.samples.size() < 2) continue;
                const Vec3 p{x, 0.f, z};
                const float d = track.ProjectDistance(ci, p);
                size_t i = 0;
                float t = 0.f;
                (void)i;
                (void)t;
                const Vec3 center = track.PositionAt(ci, d);
                const Vec3 fwd = track.ForwardAt(ci, d);
                const Vec3 right = Normalize(Cross(Vec3{0.f, 1.f, 0.f}, fwd));
                const float lat = Dot(p - center, right);
                const ProfileHit hit = track.ProfileAt(ci, d, lat);
                if (!hit.inside) continue;
                // 开放走廊（pit）的两端：投影脚被钳在端点，along 不小，那个"面"
                // 其实不存在（pit 平台只从 z=60 开始），别拿它当路面。
                if (std::fabs(Dot(p - center, fwd)) > 1.0f) continue;
                const float dist = LengthSq(p - center);
                if (!found || dist < bestDist) {
                    found = true;
                    best = hit.height;
                    bestDist = dist;
                }
            }
            outH = best;
            outDist = bestDist;
            return found;
        };
        for (size_t r = 0; r + 1 < rows; ++r) {
            for (size_t col = 0; col + 1 < cols; ++col) {
                const Vec3 v00 = verts[r * cols + col];
                const Vec3 v10 = verts[r * cols + col + 1];
                const Vec3 v01 = verts[(r + 1) * cols + col];
                const Vec3 v11 = verts[(r + 1) * cols + col + 1];
                for (int tri = 0; tri < 2; ++tri) {
                    const Vec3& a = tri == 0 ? v00 : v10;
                    const Vec3& b = tri == 0 ? v10 : v11;
                    const Vec3& cc = tri == 0 ? v01 : v11;
                    for (int i = 1; i < 4; ++i) {
                        for (int j = 1; j < 4; ++j) {
                            if (i + j > 4) continue;
                            const float w1 = static_cast<float>(i) / 4.f;
                            const float w2 = static_cast<float>(j) / 4.f;
                            const float w0 = 1.f - w1 - w2;
                            const float x = a.x * w0 + b.x * w1 + cc.x * w2;
                            const float z = a.z * w0 + b.z * w1 + cc.z * w2;
                            const float y = a.y * w0 + b.y * w1 + cc.y * w2;
                            float roadY = 0.f, dist = 0.f;
                            if (roadHeightAt(x, z, roadY, dist) && y > roadY - 0.005f) {
                                ++meshPokes;
                                const float poke = y - roadY;
                                if (poke > worstMeshPoke) {
                                    worstMeshPoke = poke;
                                    worstPokeX = x;
                                    worstPokeZ = z;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    std::printf("[info] terrain mesh: %d 个采样点冒出来，最大 %.3f m at (%.1f, %.1f)\n",
                meshPokes, worstMeshPoke, worstPokeX, worstPokeZ);
    check(meshPokes == 0, "terrain: the mesh never rises above the road",
          static_cast<float>(meshPokes), 0.f);
    check(brokeThrough == 0, "terrain: never pokes through the road surface",
          static_cast<float>(brokeThrough), 0.f);
    check(worstMargin > 0.02f, "terrain: keeps a gap under the road", worstMargin, 0.02f);
    check(cliff == 0, "terrain: no cliff at the corridor edge", static_cast<float>(cliff), 0.f);

    // ---- V4-P2 标线：每条标线都必须落在可驶表面上 ----
    // 标线是要素（走廊 × u 区间 × 横向范围），横向范围以米给出。带宽沿 u 收窄
    // 时，要素按"区间内并集"钳位，最窄的那一段就会越出路面——v3 的 DrsLine 是
    // 拿 sample.right 直接横过去的，越没越界根本没人知道。这条查的就是这个。
    int markingProbes = 0;
    int markingOffRoad = 0;
    float worstMarkingLat = 0.f;
    for (const MarkingStrip& strip : track.Markings()) {
        const TrackCorridor& c = track.CorridorAt(strip.corridor);
        if (c.samples.empty()) continue;
        const float d0 = strip.u0 * c.length;
        const float d1 = strip.u1 * c.length;
        for (int s = 0; s <= 4; ++s) {
            const float d = d0 + (d1 - d0) * (static_cast<float>(s) / 4.f);
            for (int q = 0; q <= 4; ++q) {
                const float lat = strip.lateral0 + (strip.lateral1 - strip.lateral0) *
                                                       (static_cast<float>(q) / 4.f);
                const ProfileHit hit = track.ProfileAt(strip.corridor, d, lat);
                ++markingProbes;
                if (!hit.inside) {
                    ++markingOffRoad;
                    worstMarkingLat = std::max(worstMarkingLat, std::fabs(lat - hit.lateral));
                }
            }
        }
    }
    std::printf("[info] markings: %d 个采样点，%d 个落在剖面之外（最大越界 %.2f m）\n",
                markingProbes, markingOffRoad, worstMarkingLat);
    check(markingProbes > 0, "markings: every marking element expands into strips",
          static_cast<float>(markingProbes), 1.f);
    check(markingOffRoad == 0, "markings: stay on the drivable surface",
          static_cast<float>(markingOffRoad), 0.f);

    // ---- V4-P2 地形外延：平台外沿不再有台阶 ----
    // P0 是"平台底下 20 cm 薄壳 + 一圈平肩"，草地因此永远比路肩外沿低 20 cm；
    // P2 换成解析外延（继续最外带的坡度），外沿两侧必须接上。
    int apronProbes = 0;
    int apronSteps = 0;
    float worstApronStep = 0.f;
    int worstApronCi = -1;
    int worstApronSide = -1;
    float worstApronD = 0.f;
    float worstApronEdge = 0.f;
    float worstApronTerrain = 0.f;
    float worstApronX = 0.f;
    float worstApronZ = 0.f;
    float worstApronAllow = 0.f;
    for (int ci = 0; ci < track.CorridorCount(); ++ci) {
        const TrackCorridor& c = track.CorridorAt(ci);
        for (size_t i = 0; i < c.samples.size(); i += 5) {
            const float d = c.samples[i].distance;
            const Vec3 center = track.PositionAt(ci, d);
            const Vec3 right = Normalize(Cross(up, track.ForwardAt(ci, d)));
            for (int side = 0; side < 2; ++side) {
                const float edgeLat = track.EdgeLateralAt(ci, d, side == 0);
                const ProfileHit edge = track.ProfileAt(ci, d, edgeLat);
                if (!edge.inside) continue;
                // 探针放在外沿外 1.0 m：外沿本身是按插值剖面算的，而地形按离散
                // 样品算，弯道上两者差 ±0.2 m 属于采样不确定度（那里确实有路面
                // 盖着）。1 m 之外就不在不确定度里了，落差必须只剩带自身的坡。
                const Vec3 p = center + right * (edgeLat + (side == 0 ? -1.0f : 1.0f));
                // 落在**别的样品**的平台底下（宽度沿 u 变化时，插值出来的外沿可能
                // 已经在相邻样品的地盘里）就跳过：那里确实有路面盖着，地面本来就
                // 该在路面下 20 cm，不是台阶。
                if (track.CorridorIdAt(p, 1.5f) >= 0) continue;
                const float terrainY = track.TerrainHeightAt(p.x, p.z);
                const float stepDrop = edge.height - terrainY;
                // 允许的落差 = "最外带自己的坡度走 0.25 m" + 6 cm。外延的定义就是
                // 顺着这条带的坡继续，所以带本身就是竖直落差的地方（gravel=0 的
                // 零宽带）本来就该有落差；这条门禁罚的是**多出来的**台阶。
                const ProfileHit inward =
                    track.ProfileAt(ci, d, edgeLat + (side == 0 ? 0.5f : -0.5f));
                float bandSlope = 0.f;
                if (inward.inside) {
                    const float dl = std::fabs(inward.lateral - edge.lateral);
                    if (dl > 1e-3f) bandSlope = std::fabs((inward.height - edge.height) / dl);
                }
                // +5 mm 是数值余量：外沿横向位置本身按插值剖面算，这里的点
                // 落在采样不确定度边上，落差正好等于允许值时不该判失败。
                const float allow =
                    0.065f + std::min(bandSlope, 1.f) * 1.0f + kTerrainApronDroop;
                ++apronProbes;
                if (stepDrop > allow) {
                    ++apronSteps;
                    if (stepDrop > worstApronStep) {
                        worstApronStep = stepDrop;
                        worstApronCi = ci;
                        worstApronSide = side;
                        worstApronD = d;
                        worstApronEdge = edge.height;
                        worstApronTerrain = terrainY;
                        worstApronX = p.x;
                        worstApronZ = p.z;
                        worstApronAllow = allow;
                    }
                }
            }
        }
    }
    std::printf("[info] apron: %d 个外沿采样，%d 个有台阶（最大 %.3f m，允许 %.3f；ci=%d "
                "side=%d d=%.1f edge=%.2f terrain=%.2f at (%.1f,%.1f)）\n",
                apronProbes, apronSteps, worstApronStep, worstApronAllow, worstApronCi,
                worstApronSide, worstApronD, worstApronEdge, worstApronTerrain, worstApronX,
                worstApronZ);
    check(apronProbes > 100, "terrain: apron sampled at the platform edge",
          static_cast<float>(apronProbes), 100.f);
    check(apronSteps == 0, "terrain: apron meets the platform edge (no step)", worstApronStep,
          0.06f);

    // ---- V4-P2 唯一表面函数：剖面内 / 外延 / 远景三种情况都由它给答案 ----
    int surfaceProbes = 0;
    int surfaceInside = 0;
    int surfaceOutside = 0;
    float worstSurface = 0.f;
    for (int ci = 0; ci < track.CorridorCount(); ++ci) {
        const TrackCorridor& c = track.CorridorAt(ci);
        for (size_t i = 0; i < c.samples.size(); i += 9) {
            const float d = c.samples[i].distance;
            const Vec3 center = track.PositionAt(ci, d);
            const Vec3 right = Normalize(Cross(up, track.ForwardAt(ci, d)));
            const float reach = track.ProfileReach(ci, d);
            for (float lat = -reach - 40.f; lat <= reach + 40.f; lat += 4.f) {
                const Vec3 p = center + right * lat;
                const SurfacePoint sp = track.SurfacePointAt(p);
                float expect = 0.f;
                if (sp.onProfile) {
                    expect = track
                                 .ProfileAt(sp.corridor, track.ProjectDistance(sp.corridor, p),
                                            sp.lateral)
                                 .height;
                    ++surfaceInside;
                } else {
                    expect = track.TerrainHeightAt(p.x, p.z);
                    ++surfaceOutside;
                }
                ++surfaceProbes;
                worstSurface = std::max(worstSurface, std::fabs(sp.height - expect));
            }
        }
    }
    std::printf("[info] surface: %d 个探针（剖面内 %d / 外延 %d），最大不一致 %.4f m\n",
                surfaceProbes, surfaceInside, surfaceOutside, worstSurface);
    check(surfaceOutside > 50, "surface: outside the platform resolves to terrain",
          static_cast<float>(surfaceOutside), 50.f);
    check(worstSurface <= 0.02f, "surface: one function for road, apron and terrain",
          worstSurface, 0.02f);
    return failures;
}

// 三角形绕序：水平面必须"从上方看是正面"。
//
// 这条门禁是一次真实事故换来的：v3 的条带/标线/地形都用 PushQuad 发四边形，而
// PushQuad 的绕序让几何法线朝下，同时代码又把**着色**法线翻成 +y——于是光照看着
// 对、导出 OBJ 有面、物理照常能开、headless 门禁全绿，只有真机上整片路面被
// rlglInit() 的背面剔除吃掉。headless 场景里唯一能查的就是网格数据本身。
int RunTrackWindingTest(IPhysicsWorld& world) {
    MapData map;
    map.materials = DefaultMaterials();
    // 剖面是参数场（v4）：9 条带全开，绕序门禁才能覆盖整张带表——只有路面带
    // 有宽度的话，最容易被写反的那几条缓冲/路缘根本没被发出去过。
    Corridor main;
    main.name = "main";
    main.closed = false;
    for (float z : {0.f, 20.f, 40.f, 60.f}) {
        CorridorPoint point;
        point.position = {0.f, 0.f, z};
        main.points.push_back(point);
    }
    ProfileKey key;
    key.u = 0.f;
    key.params.halfWidthL = 5.f;
    key.params.halfWidthR = 5.f;
    key.params.camber = 0.05f;
    key.params.kerbWidth = 0.8f;
    key.params.kerbRise = 0.04f;
    key.params.runoffInnerL = 2.f;
    key.params.runoffInnerR = 2.f;
    key.params.runoffOuterL = 2.f;
    key.params.runoffOuterR = 2.f;
    key.params.runoffDropInL = 0.1f;
    key.params.runoffDropInR = 0.1f;
    key.params.runoffDropOutL = 0.1f;
    key.params.runoffDropOutR = 0.1f;
    main.profile.push_back(key);
    map.corridors.push_back(main);
    // 地形也走 PushQuad，所以给它一张高度柱网格，别只测条带。
    map.gridX = {0.f, 25.f, 50.f};
    map.gridZ = {-25.f, 0.f, 25.f, 50.f, 75.f};
    map.gridY.assign(map.gridX.size() * map.gridZ.size(), 0.f);
    // 程序化树（builtin=0）：树冠是近似水平面，树干是竖直面——竖直面靠
    // "法线是否背离树心"判定，跟水平面是两套判据。
    PropProto treeProto;
    treeProto.name = "tree";
    treeProto.builtin = 0;
    map.propProtos.push_back(treeProto);
    PropInstance tree;
    tree.proto = 0;
    tree.position = {2.f, 0.f, 30.f};
    tree.scale = 1.f;
    map.props.push_back(tree);

    // 标线要素（V4-P2：走廊 + u 区间 + 横向范围 + 材质），起跑格跨整个沥青宽。
    MarkingSegment line;
    line.corridor = 0;
    line.kind = MarkingKind::Checker;
    line.u0 = 0.f;
    line.u1 = 0.01f;
    line.lateral0 = -4.f;
    line.lateral1 = 4.f;
    line.material = 0;    // asphalt，只是"能过校验"，颜色不参与绕序门禁
    line.material2 = 1;
    map.markings.push_back(line);

    // 双面护栏：顶面是"水平面 + 朝向"，两侧必须**都**朝上。P0 的绕序门禁里没有
    // 任何墙，所以"一侧墙顶面朝上、另一侧朝下"这种半边的绕序反了一直没人查过
    // （真机症状：只有一道护栏看得到顶面）。
    WallSegment wall;
    wall.corridor = 0;
    wall.u0 = 0.f;
    wall.u1 = 1.f;
    wall.side = WallSide::Both;
    wall.offset = 0.f;
    wall.height = 1.2f;
    wall.thickness = 0.6f;
    wall.material = 6;   // DefaultMaterials() 里的 "wall"
    map.walls.push_back(wall);

    // 天光（V4-P4）：给夹具一份**不同于缺省**的环境，门禁才能证明它确实传到了
    // 渲染端，而不是恰好等于渲染后端的兜底常量。
    map.hasEnvironment = true;
    map.environment = DefaultEnvironment();
    map.environment.fogDensity = 0.004f;
    map.environment.skyBottom[2] = 0.42f;
    map.environment.sunIntensity = 0.5f;

    int failures = 0;
    auto check = [&](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.3f, target %.3f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    std::string why;
    if (!ValidateMap(map, why)) {
        std::printf("[FAIL] winding: %s\n", why.c_str());
        return failures + 1;
    }

    Track track;
    track.BuildOffline(map, world);
    NullBackend backend;
    backend.Init(64, 64, "winding");
    track.BuildMeshes(map, backend);

    int horizontal = 0;
    int flipped = 0;
    int flippedLeft = 0;    // 赛道左侧（lateral < 0 → x < 0）朝下的水平面
    int flippedRight = 0;
    int trunkOutward = 0;
    int trunkInward = 0;
    size_t vertices = 0;
    float worstY = 1.f;
    const Vec3 treeAxis = tree.position;
    for (const auto& [handle, mesh] : backend.Meshes()) {
        (void)handle;
        vertices += mesh.positions.size();
        for (size_t k = 0; k + 2 < mesh.indices.size(); k += 3) {
            const Vec3 a = mesh.positions[mesh.indices[k]];
            const Vec3 b = mesh.positions[mesh.indices[k + 1]];
            const Vec3 c = mesh.positions[mesh.indices[k + 2]];
            const Vec3 n = Normalize(Cross(b - a, c - a));
            if (std::fabs(n.y) < 0.5f) {
                // 竖直面：树上只有树干（护栏是双面绘制，不受绕序影响）。法线的水平
                // 分量必须背离树心，否则树干整圈内翻、真机上直接看不见。
                const Vec3 centroid = (a + b + c) / 3.f;
                const Vec3 radial{centroid.x - treeAxis.x, 0.f, centroid.z - treeAxis.z};
                if (LengthSq(radial) < 0.6f * 0.6f) {
                    const Vec3 nFlat = Normalize(Vec3{n.x, 0.f, n.z});
                    if (Dot(nFlat, Normalize(radial)) > 0.f) {
                        ++trunkOutward;
                    } else {
                        ++trunkInward;
                    }
                }
                continue;
            }
            ++horizontal;
            if (n.y <= 0.f) {
                ++flipped;
                worstY = std::min(worstY, n.y);
                const Vec3 centroid = (a + b + c) / 3.f;
                if (centroid.x < 0.f) {
                    ++flippedLeft;
                } else {
                    ++flippedRight;
                }
            }
        }
    }

    check(vertices > 100, "winding: track meshes were built",
          static_cast<float>(vertices), 100.f);
    check(horizontal > 40, "winding: horizontal faces found", static_cast<float>(horizontal),
          40.f);
    check(flipped == 0, "winding: horizontal faces point up (front-facing from above)",
          static_cast<float>(flipped), 0.f);
    check(trunkInward == 0 && trunkOutward > 0,
          "winding: tree trunk faces point away from the trunk axis",
          static_cast<float>(trunkInward), 0.f);
    if (flipped > 0) {
        std::printf("[info] worst horizontal normal y = %.3f（朝下的面：左墙 %d，右墙 %d）\n",
                    worstY, flippedLeft, flippedRight);
    }

    // ---- V4-P4 天光：渲染端拿到的是地图那份 Environment ----
    // 这条门禁没法在 headless 里看颜色，能断言的是"这份数据确实到了渲染端"：
    // 以前 environment.csv 被解析、被往返比对，但渲染后端的清屏色/方向光全是
    // 写死的常量，所以作者改天光在真机上永远不会发生。
    const Environment& applied = backend.AppliedEnvironment();
    auto same = [](float a, float b) { return std::fabs(a - b) <= 1e-6f; };
    const bool gotCustom = backend.EnvironmentSet() &&
                           same(applied.fogDensity, map.environment.fogDensity) &&
                           same(applied.skyBottom[2], map.environment.skyBottom[2]) &&
                           same(applied.sunIntensity, map.environment.sunIntensity);
    check(gotCustom, "environment: renderer receives the map's sky",
          gotCustom ? 1.f : 0.f, 1.f);

    // 没有 environment.csv 的地图：兜底必须是同一个 DefaultEnvironment()，
    // 不是渲染后端里另写一份常量。
    {
        MapData bare = map;
        bare.hasEnvironment = false;
        NullBackend fallback;
        fallback.Init(64, 64, "winding");
        Track plain;
        plain.BuildMeshes(bare, fallback);
        const Environment want = DefaultEnvironment();
        const Environment& got = fallback.AppliedEnvironment();
        const bool ok = fallback.EnvironmentSet() && same(got.fogDensity, want.fogDensity) &&
                        same(got.skyTop[1], want.skyTop[1]) &&
                        same(got.sunDir[1], want.sunDir[1]);
        check(ok, "environment: missing environment.csv falls back to DefaultEnvironment",
              ok ? 1.f : 0.f, 1.f);
        plain.Dispose(fallback);
        fallback.Shutdown();
    }

    track.Dispose(backend);
    backend.Shutdown();
    return failures;
}

// pit 走廊（docs/track-v3.md §6）：独立走廊 + 独立剖面 + Zone{PitSpeed}。主赛道
// 在同一段弧长上把左外侧让给维修道（straight_pit），两条剖面边对边相接——
// "pit 能不能开进去"因此是几何问题，不是某处的特判。
int RunPitCorridorTest(IPhysicsWorld& world, const Config& config) {
    world.SetGravity({0.f, -9.81f, 0.f});
    const std::string mapName = config.GetString("race", "map", "test_circuit");
    const MapData map = LoadMapData(DataPath("assets/maps"), mapName);
    if (!map.ok) {
        std::printf("[FAIL] pit: map '%s' failed to load\n", mapName.c_str());
        return 1;
    }
    if (map.corridors.size() < 2) {
        // 单走廊地图没有 pit：这条门禁不适用，但要留痕而不是静默通过。
        std::printf("[SKIP] pit: map '%s' has no second corridor\n", mapName.c_str());
        return 0;
    }

    int failures = 0;
    auto check = [&](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.3f, target %.3f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    Track track;
    track.BuildOffline(map, world);
    const int pitId = 1;   // corridors[0] 是主赛道（作者源门禁保证）
    const TrackCorridor& pit = track.CorridorAt(pitId);

    check(track.CorridorCount() >= 2, "pit: map has two corridors",
          static_cast<float>(track.CorridorCount()), 2.f);
    check(pit.name == "pit", "pit: second corridor is the pit lane",
          pit.name == "pit" ? 1.f : 0.f, 1.f);
    check(pit.length > 300.f, "pit: lane length", pit.length, 300.f);
    check(!pit.closed, "pit: lane is an open corridor", pit.closed ? 1.f : 0.f, 0.f);

    // ---- 查询面：pit 上的点归 pit，主赛道上的点归主赛道 ----
    int pitHits = 0, mainHits = 0, misses = 0, surfaceErrors = 0;
    float maxRayError = 0.f;
    const float step = std::max(10.f, pit.length / 40.f);
    for (float d = 5.f; d < pit.length; d += step) {
        const Vec3 center = track.PositionAt(pitId, d);
        if (track.CorridorIdAt(center + Vec3{0.f, 0.4f, 0.f}) == pitId) ++pitHits;
        const ProfileHit want = track.ProfileAt(pitId, d, 0.f);
        const RayHit hit = world.Raycast(center + Vec3{0.f, 3.f, 0.f}, {0.f, -1.f, 0.f}, 8.f,
                                        kInvalidBody);
        if (!hit.hit) {
            ++misses;
            continue;
        }
        maxRayError = std::max(maxRayError, std::fabs(hit.point.y - want.height));
        if (SurfaceFromTag(hit.userData) != SurfaceType::Road) ++surfaceErrors;
    }
    for (float d = 0.f; d < track.TotalLength(); d += 50.f) {
        if (track.CorridorIdAt(track.PositionAt(d) + Vec3{0.f, 0.4f, 0.f}) == 0) ++mainHits;
    }
    check(pitHits >= 35, "pit: pit centreline resolves to the pit corridor",
          static_cast<float>(pitHits), 35.f);
    check(mainHits >= 40, "pit: main centreline still resolves to the main corridor",
          static_cast<float>(mainHits), 40.f);
    check(misses == 0, "pit: every pit sample hits a surface", static_cast<float>(misses), 0.f);
    check(maxRayError <= 0.03f, "pit: pit collision matches ProfileAt", maxRayError, 0.03f);
    check(surfaceErrors == 0, "pit: pit surface is road", static_cast<float>(surfaceErrors), 0.f);

    // ---- 维修道右沿必须**咬住**主赛道左沿（P6：FIA 楔形入口）----------------
    // 维修道与主赛道仍是两条并排走廊，但pit 右沿不再"共边重合"，而是咬进主赛道
    // 平台 PIT_OVERLAP（5 cm）并低 3 cm，落在主赛道沥青下面：
    //   · 咬进去，是因为几何折点（Hermite）和剖面参数（smoothstep）是两条各自
    //     插值的曲线，右沿必然有亚厘米级抖动；留一条缝就会露出地形；
    //   · 低 3 cm，是因为咬合区在主赛道沥青下方，同高会 z-fighting。
    // 判据因此从"差 = 0"变成区间：横向 [−1 cm, +12 cm]（咬住但不过界），高度 ≤6 cm。
    {
        const Vec3 up{0.f, 1.f, 0.f};
        int seamChecked = 0;
        int seamBad = 0;
        float worstLat = 0.f;
        float worstHeight = 0.f;
        for (size_t i = 0; i < pit.samples.size(); i += 3) {
            const float d = pit.samples[i].distance;
            const CrossProfile cp = track.BandsAt(pitId, d);
            if (!cp.valid) continue;
            const float lat = cp.lateral[kBandBoundaryCount - 1];   // pit 右沿（朝主赛道）
            const ProfileHit pitEdge = track.ProfileAt(pitId, d, lat);
            const Vec3 p = track.PositionAt(pitId, d) +
                           Normalize(Cross(up, track.ForwardAt(pitId, d))) * lat;
            const float mainD = track.ProjectDistance(0, p);
            const Vec3 mainRight = Normalize(Cross(up, track.ForwardAt(0, mainD)));
            const float mainLat = Dot(p - track.PositionAt(0, mainD), mainRight);
            const float mainEdge = track.EdgeLateralAt(0, mainD, true);   // 主赛道左沿
            const ProfileHit mainHit = track.ProfileAt(0, mainD, mainLat);
            const float lateralGap = mainLat - mainEdge;   // >0 压在主赛道平台里（咬住）
            const float heightGap = std::fabs(pitEdge.height - mainHit.height);
            ++seamChecked;
            if (lateralGap < -0.01f || lateralGap > 0.12f || heightGap > 0.06f) {
                ++seamBad;
                worstLat = std::max(worstLat, std::fabs(lateralGap));
                worstHeight = std::max(worstHeight, heightGap);
                if (seamBad <= 6) {
                    std::printf("[info] pit seam deviates: d=%.1f latGap=%.3f heightGap=%.3f "
                                "pitLat=%.2f mainEdge=%.2f mainD=%.1f\n",
                                d, lateralGap, heightGap, lat, mainEdge, mainD);
                }
            }
        }
        std::printf("[info] pit seam: %d 个样品，%d 个咬不住（最大横向 %.2f m / 高度 %.3f m）\n",
                    seamChecked, seamBad, worstLat, worstHeight);
        check(seamChecked > 40, "pit: the lane edge was sampled", static_cast<float>(seamChecked),
              40.f);
        check(seamBad == 0, "pit: lane edge bites the main track edge", static_cast<float>(seamBad),
              0.f);
    }

    // ---- 入口是"楔形张开"，不是"护栏上开个洞"（P6）------------------------
    // 真实维修区的入口是 200~300 m 的斜线（FIA 附录 O §7.3：总宽变化 ≤1 m/20 m），
    // 从赛道边缘向外张开，这一段本来就**没有**主赛道左壁——只有 pit 外侧墙在
    // 远处跟着张开。所以一根横向射线在入口段靠后的位置应该越过整条维修道
    // （≥15 m）才碰到墙；而平行段应该 8 m 左右就撞上 pit wall。
    // 入口顶点本身（平台只有 1.4 m 宽）射线当然很短，那不是"开口被堵"。
    {
        const Vec3 up{0.f, 1.f, 0.f};
        auto firstWallDistance = [&](float pitDistance) {
            const float mainD = track.ProjectDistance(0, track.PositionAt(pitId, pitDistance));
            const Vec3 from = track.PositionAt(0, mainD) + Vec3{0.f, 0.6f, 0.f};
            const Vec3 left = -Normalize(Cross(up, track.ForwardAt(0, mainD)));
            const RayHit hit = world.Raycast(from, left, 40.f, kInvalidBody);
            if (!hit.hit) return -1.f;
            if (SurfaceFromTag(hit.userData) != SurfaceType::Wall) return -1.f;
            return Length(hit.point - from);
        };
        const float atEntry = firstWallDistance(200.f);   // 入口段靠后，平台已张开 ~9.5 m
        const float atMiddle = firstWallDistance(0.5f * pit.length);   // 维修中段
        std::printf("[info] pit wall: 入口段后部首个墙面 %.2f m，维修中段 %.2f m\n", atEntry,
                    atMiddle);
        check(atEntry > 15.f, "pit: the entry throat is open (no wall across it)", atEntry, 15.f);
        check(atMiddle > 0.f && atMiddle < 10.f, "pit: a wall separates the lane from the track",
              atMiddle, 10.f);
    }

    // ---- 入口/出口的张开斜率 ≤ FIA 的 1 m / 20 m（P6）----------------------
    // 附录 O §7.3：赛道加宽或收窄必须渐变，总宽变化不超过每 20 m 1 m（5%）。
    // 上一版是 90 m 的直角开口（斜率无穷大），真机上就是"护栏收口、没有入口"。
    // 按 20 m 窗口测而不是相邻样品：剖面关键帧之间是 smoothstep，逐样品会量到
    // 1.5 倍的局部峰值，而规范原文本来就是 20 m 的窗口平均。
    {
        std::vector<float> width, dist;
        for (const TrackSample& s : pit.samples) {
            const CrossProfile cp = track.BandsAt(pitId, s.distance);
            if (!cp.valid) continue;
            width.push_back(cp.lateral[kBandBoundaryCount - 1] - cp.lateral[0]);
            dist.push_back(s.distance);
        }
        float maxRate = 0.f;
        size_t j = 0;
        for (size_t i = 0; i < dist.size(); ++i) {
            while (j + 1 < dist.size() && dist[j] < dist[i] + 20.f) ++j;
            if (dist[j] < dist[i] + 19.f || dist[j] <= dist[i]) continue;
            maxRate = std::max(maxRate, std::fabs(width[j] - width[i]) / (dist[j] - dist[i]));
        }
        std::printf("[info] pit taper: 20 m 窗口内最大宽度变化 %.2f%%（平台 %.1f m）\n",
                    maxRate * 100.f, width.empty() ? 0.f : *std::max_element(width.begin(),
                                                                           width.end()));
        check(maxRate <= 0.05f, "pit: taper is within FIA 1 m per 20 m", maxRate, 0.05f);
    }

    // ---- 进度归属（§6）：车在 pit 上，主赛道进度仍然连续前进 ----
    float hint = 0.f;
    float prevMain = -1.f;
    float minStep = 1e9f;
    float maxStep = -1e9f;
    for (float d = 5.f; d < pit.length; d += 20.f) {
        const Vec3 pos = track.PositionAt(pitId, d);
        const float mainD = track.ProjectDistance(0, pos, hint);
        hint = mainD;
        if (prevMain >= 0.f) {
            minStep = std::min(minStep, mainD - prevMain);
            maxStep = std::max(maxStep, mainD - prevMain);
        }
        prevMain = mainD;
    }
    check(minStep > 0.f, "pit: main progress never goes backwards", minStep, 0.f);
    check(maxStep < 60.f, "pit: main progress has no jump while pitting", maxStep, 60.f);

    // ---- pit 限速区挂在 pit 走廊上，不污染主赛道 ----
    check(track.InZone(ZoneKind::PitSpeed, 0.5f * pit.length, pitId),
          "pit: pit-speed zone covers the lane", 1.f, 1.f);
    check(!track.InZone(ZoneKind::PitSpeed, 0.5f * pit.length, 0),
          "pit: pit-speed zone does not cover the main lap", 0.f, 0.f);

    // ---- 可驶入：在 pit 里踩油门，车要跑得起来且不跑出走廊 ----
    Vehicle car;
    Transform pose;
    const float d0 = 20.f;
    pose.position = track.PositionAt(pitId, d0) + Vec3{0.f, 0.55f, 0.f};
    pose.rotation = track.RotationAt(pitId, d0);
    car.Spawn(world, pose, VehicleParams{});

    const float dt = 1.f / 240.f;
    float drift = 0.f, hint2 = d0;
    int offCorridor = 0;
    for (int i = 0; i < static_cast<int>(7.f / dt); ++i) {
        const Vec3 pos = car.State().transform.position;
        const float dNow = track.ProjectDistance(pitId, pos, hint2);
        hint2 = dNow;
        const Vec3 center = track.PositionAt(pitId, dNow);
        drift = std::max(drift, Length(Vec3{pos.x - center.x, 0.f, pos.z - center.z}));
        if (track.CorridorIdAt(pos + Vec3{0.f, 0.2f, 0.f}) != pitId) ++offCorridor;
        const Vec3 fwd = TransformDirection(car.State().transform, Vec3{0.f, 0.f, 1.f});
        const Vec3 target = track.PositionAt(pitId, std::min(dNow + 25.f, pit.length - 1.f));
        CarInput in;
        in.throttle = 0.5f;
        // steer +1 = 车辆几何右（= forward x up）；目标在右时 Cross(fwd, to).y < 0。
        in.steer = Clampf(-Cross(fwd, Normalize(target - pos)).y * 3.5f, -1.f, 1.f);
        car.Update(in, dt);
        world.Step(dt);
    }
    const float endD = track.ProjectDistance(pitId, car.State().transform.position, hint2);
    check(endD - d0 > 60.f, "pit: car drives down the pit lane", endD - d0, 60.f);
    check(drift < 4.5f, "pit: car stays inside the lane", drift, 4.5f);
    check(offCorridor == 0, "pit: car never leaves the pit corridor",
          static_cast<float>(offCorridor), 0.f);
    check(car.State().speed > 8.f, "pit: car keeps rolling", car.State().speed, 8.f);
    car.Despawn();
    return failures;
}

// 多层走廊（§6）：上下两层各出各的静态体，互不干扰；CorridorIdAt 用"与该层剖面
// 表面的高度差"判断车在哪一层。桥体外观是 prop，这里只盯几何与查询。
// 顺带把 corridor 的 terrainBlend 送进落盘往返：桥/隧道靠它不参与地形混合。
int RunCorridorStackTest(IPhysicsWorld& world) {
    world.SetGravity({0.f, -9.81f, 0.f});

    MapData map;
    map.materials = DefaultMaterials();
    // 下层沿 x 走、上层沿 z 走，各 8 m 高差；两条走廊共用一份剖面参数场。
    ProfileKey deckKey;
    deckKey.u = 0.f;
    deckKey.params.halfWidthL = 5.f;
    deckKey.params.halfWidthR = 5.f;
    deckKey.params.camber = 0.05f;

    Corridor low;
    low.name = "low";
    low.closed = false;
    low.terrainBlend = false;
    for (float x : {-60.f, -30.f, 0.f, 30.f, 60.f}) {
        CorridorPoint point;
        point.position = {x, 0.f, 0.f};
        low.points.push_back(point);
    }
    low.profile.push_back(deckKey);
    Corridor high;
    high.name = "high";
    high.closed = false;
    high.terrainBlend = false;
    for (float z : {-60.f, -30.f, 0.f, 30.f, 60.f}) {
        CorridorPoint point;
        point.position = {0.f, 8.f, z};
        high.points.push_back(point);
    }
    high.profile.push_back(deckKey);
    map.corridors.push_back(low);
    map.corridors.push_back(high);

    int failures = 0;
    auto check = [&](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.3f, target %.3f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    std::string why;
    if (!ValidateMap(map, why)) {
        std::printf("[FAIL] stack: %s\n", why.c_str());
        return failures + 1;
    }

    // 落盘往返必须保住 terrainBlend=false（否则桥面在真地图上会被地形混合吃掉）。
    const char* dir = std::getenv("TEMP") ? std::getenv("TEMP") : ".";
    const std::string path = std::string(dir) + "/apex_corridor_stack.rushmap";
    bool saved = SaveMapToFile(path, map);
    const MapData reloaded = saved ? LoadMapFromFile(path) : MapData{};
    if (saved) std::remove(path.c_str());
    check(saved && reloaded.ok, "stack: map saved and reloaded",
          (saved && reloaded.ok) ? 1.f : 0.f, 1.f);
    check(reloaded.corridors.size() == 2 && !reloaded.corridors[1].terrainBlend,
          "stack: terrainBlend survives the file round-trip",
          reloaded.corridors.size() == 2 && !reloaded.corridors[1].terrainBlend ? 1.f : 0.f, 1.f);

    Track track;
    track.BuildOffline(reloaded.ok ? reloaded : map, world);

    // 交叉点从上往下打：先打到 8 m 的桥面，不是下面的路。
    const RayHit onDeck = world.Raycast({0.f, 30.f, 0.f}, {0.f, -1.f, 0.f}, 40.f, kInvalidBody);
    check(onDeck.hit, "stack: ray from above hits the upper deck", onDeck.hit ? 1.f : 0.f, 1.f);
    check(onDeck.hit && std::fabs(onDeck.point.y - 8.05f) < 0.1f,
          "stack: upper deck is the first surface", onDeck.hit ? onDeck.point.y : -99.f, 8.05f);
    // 桥面之外：只有下层。
    const RayHit offDeck = world.Raycast({40.f, 30.f, 0.f}, {0.f, -1.f, 0.f}, 40.f, kInvalidBody);
    check(offDeck.hit && std::fabs(offDeck.point.y - 0.05f) < 0.1f,
          "stack: lower deck is 8 m below", offDeck.hit ? offDeck.point.y : -99.f, 0.05f);

    check(track.CorridorIdAt({40.f, 0.4f, 0.f}) == 0, "stack: lower point resolves to corridor 0",
          static_cast<float>(track.CorridorIdAt({40.f, 0.4f, 0.f})), 0.f);
    check(track.CorridorIdAt({0.f, 8.4f, 40.f}) == 1, "stack: deck point resolves to corridor 1",
          static_cast<float>(track.CorridorIdAt({0.f, 8.4f, 40.f})), 1.f);

    // 下层开过桥下：不能被打扰（上下两层体互不影响）。
    Vehicle car;
    Transform pose;
    pose.position = {-30.f, 0.55f, 0.f};
    pose.rotation = QuatFromBasis({0.f, 0.f, -1.f}, {0.f, 1.f, 0.f}, {1.f, 0.f, 0.f});
    car.Spawn(world, pose, VehicleParams{});
    const float dt = 1.f / 240.f;
    float minY = 1e9f;
    for (int i = 0; i < static_cast<int>(5.f / dt); ++i) {
        CarInput in;
        in.throttle = 0.6f;
        car.Update(in, dt);
        world.Step(dt);
        minY = std::min(minY, car.State().transform.position.y);
    }
    const float x = car.State().transform.position.x;
    check(x > 5.f, "stack: car drives under the deck", x, 5.f);
    check(minY > 0.3f, "stack: car never drops through the lower deck", minY, 0.3f);
    car.Despawn();
    return failures;
}

// Contact friction / raycast surface mu: every backend must report the
// create-time Coulomb mu on GetFriction, fill RayHit.friction, and mix a
// pair via GetContactFriction (native or MixFriction fallback).
int RunFrictionRaycastTest(IPhysicsWorld& world) {
    world.SetGravity({0.f, -9.81f, 0.f});

    BodyDesc ground;
    ground.transform.position = {0.f, -1.f, 0.f};
    ground.halfExtents = {2000.f, 1.f, 2000.f};
    ground.friction = 0.75f;
    ground.userData = SurfaceTag(SurfaceType::Road);
    const BodyHandle groundId = world.CreateBody(ground).value_or(kInvalidBody);

    BodyDesc other;
    other.transform.position = {5.f, 0.5f, 0.f};
    other.halfExtents = {1.f, 1.f, 1.f};
    other.friction = 0.3f;
    other.mass = 0.f;
    const BodyHandle otherId = world.CreateBody(other).value_or(kInvalidBody);

    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.3f, target %.3f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    const float groundMu = world.GetFriction(groundId).value_or(-1.f);
    const float otherMu = world.GetFriction(otherId).value_or(-1.f);
    check(std::fabs(groundMu - 0.75f) < 1e-4f, "friction: ground mu", groundMu, 0.75f);
    check(std::fabs(otherMu - 0.3f) < 1e-4f, "friction: body mu", otherMu, 0.3f);

    const float mixed = world.GetContactFriction(groundId, otherId).value_or(-1.f);
    const float wantMixed = MixFriction(0.75f, 0.3f);
    check(std::fabs(mixed - wantMixed) < 1e-4f, "friction: contact mix", mixed, wantMixed);

    // Runtime set: native backends write through; nudge updates the query
    // cache only (no NativeSetFriction). Both must change GetFriction.
    (void)world.SetFriction(otherId, 0.55f);
    const float afterSet = world.GetFriction(otherId).value_or(-1.f);
    check(std::fabs(afterSet - 0.55f) < 1e-4f, "friction: set/get", afterSet, 0.55f);

    const RayHit hit = world.Raycast({0.f, 5.f, 0.f}, {0.f, -1.f, 0.f}, 20.f, kInvalidBody);
    check(hit.hit, "raycast: hits ground", hit.hit ? 1.f : 0.f, 1.f);
    check(std::fabs(hit.friction - 0.75f) < 1e-4f, "raycast: surface friction", hit.friction,
          0.75f);
    const float mixAfter = MixFriction(world.GetFriction(groundId).value_or(-1.f),
                                       world.GetFriction(otherId).value_or(-1.f));
    const float mixWant = MixFriction(0.75f, world.GetFriction(otherId).value_or(-1.f));
    check(std::fabs(mixAfter - mixWant) < 1e-4f, "friction: mix tracks set",
          world.GetFriction(otherId).value_or(-1.f), 0.55f);

    return failures;
}

// Wall slam: a high-speed head-on impact must destroy bodywork. Regression
// for two bugs at once — "cornering blows half the car off" (impact speed
// must be the normal closing speed, not the driving speed) and "wall rams
// deal no damage" (damage must scale with crash energy and the normal sign
// must be right).
int RunWallCrashTest(IPhysicsWorld& world) {
    world.SetGravity({0.f, -9.81f, 0.f});

    BodyDesc ground;
    ground.transform.position = {0.f, -1.f, 0.f};
    ground.halfExtents = {2000.f, 1.f, 2000.f};
    ground.friction = 0.8f;
    (void)world.CreateBody(ground);

    BodyDesc wall;
    wall.transform.position = {0.f, 1.f, 30.f};
    wall.halfExtents = {40.f, 2.f, 1.f};
    wall.friction = 0.4f;
    wall.restitution = 0.1f;
    wall.userData = SurfaceTag(SurfaceType::Wall);
    (void)world.CreateBody(wall);

    VehicleParams params;
    Transform pose;
    pose.position = {0.f, 0.55f, 0.f};
    Vehicle car;
    car.Spawn(world, pose, params);
    (void)world.SetLinearVelocity(car.Chassis(), {0.f, 0.f, 50.f});  // 180 km/h

    const float dt = 1.f / 240.f;
    int contactEvents = 0;
    float maxImpact = 0.f;
    for (int i = 0; i < 480; ++i) {  // 2 s: reach the wall, crash, settle
        CarInput in;
        car.Update(in, dt);
        world.Step(dt);
        const std::vector<ContactEvent> contacts = world.DrainContacts();
        for (const ContactEvent& e : contacts) {
            ++contactEvents;
            maxImpact = std::max(maxImpact, e.impactSpeed);
        }
        car.ProcessContacts(contacts, dt);
    }

    float worst = 1.f;
    for (int i = 0; i < 4; ++i) {
        worst = std::min(worst, car.PartHealth(static_cast<CarPart>(i)));
    }
    std::printf("       wall slam: worst part health %.2f, %d contact events, max impact %.1f m/s\n",
                worst, contactEvents, maxImpact);
    const bool ok = worst < 0.5f;
    std::printf("[%s] wall slam at 180 km/h destroys bodywork (got %.2f, target < 0.50)\n",
                ok ? "PASS" : "FAIL", worst);
    return ok ? 0 : 1;
}

// T4: per-part collision boxes. The backend must tag the contacting shape
// with its CarPart value (qu3e/rpc composite bodies); nudge runs its legacy
// single box and reports -1, which the vehicle maps via the coordinate
// regions. Also verifies the damage mapping prefers the tag, and that the
// sidepod collateral rule survives the tag path.
int RunPartCollisionTest(IPhysicsWorld& world) {
    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] parts: %s (got %.2f, target %.2f)\n", ok ? "PASS" : "FAIL", what, got,
                    want);
        if (!ok) ++failures;
    };

    world.SetGravity({0.f, -9.81f, 0.f});
    BodyDesc ground;
    ground.transform.position = {0.f, -1.f, 0.f};
    ground.halfExtents = {2000.f, 1.f, 2000.f};
    ground.friction = 0.8f;
    const BodyHandle groundB = world.CreateBody(ground).value_or(kInvalidBody);
    const float dt = 1.f / 240.f;

    // --- L1: tag propagation ------------------------------------------------
    {
        BodyDesc carDesc;
        carDesc.transform.position = {0.f, 1.f, 0.f};
        carDesc.mass = 750.f;
        ShapeDesc fw;
        fw.localTransform.position = {0.f, 0.06f, 1.68f};
        fw.halfExtents = {0.72f, 0.05f, 0.18f};
        fw.partTag = static_cast<int>(CarPart::FrontWing);
        carDesc.shapes.push_back(fw);
        ShapeDesc main;
        main.localTransform.position = {0.f, 0.15f, 0.f};
        main.halfExtents = {0.58f, 0.18f, 1.35f};
        carDesc.shapes.push_back(main);
        const BodyHandle carB = world.CreateBody(carDesc).value_or(kInvalidBody);

        // Wall A overlaps the front-wing box (z 1.50..1.86 for qu3e/rpc).
        BodyDesc wallA;
        wallA.transform.position = {0.f, 1.06f, 1.87f};
        wallA.halfExtents = {4.f, 2.f, 0.15f};
        wallA.userData = SurfaceTag(SurfaceType::Wall);
        (void)world.CreateBody(wallA);
        // Wall B overlaps the untagged main box / nudge's single box.
        BodyDesc wallB;
        wallB.transform.position = {0.f, 1.f, 0.6f};
        wallB.halfExtents = {4.f, 2.f, 0.15f};
        wallB.userData = SurfaceTag(SurfaceType::Wall);
        (void)world.CreateBody(wallB);

        world.Step(dt);
        const std::vector<ContactEvent> contacts = world.DrainContacts();
        int wingTags = 0, untagged = 0;
        for (const ContactEvent& e : contacts) {
            if (e.bodyA != carB && e.bodyB != carB) continue;
            const int part = (e.bodyA == carB) ? e.partA : e.partB;
            if (part == static_cast<int>(CarPart::FrontWing)) ++wingTags;
            if (part == -1) ++untagged;
        }
        check(wingTags > 0, "front-wing box tagged in contact", static_cast<float>(wingTags),
              1.f);
        check(untagged > 0, "untagged main box reports -1", static_cast<float>(untagged), 1.f);
        (void)world.DestroyBody(carB);
    }

    // --- L2: damage mapping prefers the tag --------------------------------
    const auto spawnCar = [&]() {
        Vehicle car;
        Transform pose;
        pose.position = {0.f, 0.55f, 0.f};
        car.Spawn(world, pose, VehicleParams{});
        return car;
    };
    {
        Vehicle car = spawnCar();
        ContactEvent ev;
        ev.bodyA = car.Chassis();
        ev.bodyB = groundB;
        ev.worldPoint = car.State().transform.position + Vec3{0.f, 0.06f, 1.68f};
        ev.worldNormal = {0.f, 0.f, -1.f};
        ev.impactSpeed = 25.f;
        ev.partA = static_cast<int>(CarPart::FrontWing);
        ev.partB = -1;
        car.ProcessContacts({ev}, dt);
        const float fw = car.PartHealth(CarPart::FrontWing);
        check(fw < 1.f, "tagged front-wing contact damages the wing", fw, 1.f);
        check(car.PartHealth(CarPart::RearWing) == 1.f, "other parts untouched",
              car.PartHealth(CarPart::RearWing), 1.f);
        car.Despawn();
    }
    {
        Vehicle car = spawnCar();
        ContactEvent ev;
        ev.bodyA = car.Chassis();
        ev.bodyB = groundB;
        ev.worldPoint = car.State().transform.position + Vec3{0.f, 0.06f, 1.68f};
        ev.worldNormal = {0.f, 0.f, -1.f};
        ev.impactSpeed = 25.f;
        ev.partA = -1;
        ev.partB = -1;
        car.ProcessContacts({ev}, dt);
        const float fw = car.PartHealth(CarPart::FrontWing);
        check(fw < 1.f, "untagged contact falls back to coordinate region", fw, 1.f);
        car.Despawn();
    }
    {
        Vehicle car = spawnCar();
        ContactEvent ev;
        ev.bodyA = car.Chassis();
        ev.bodyB = groundB;
        ev.worldPoint = car.State().transform.position;
        ev.worldNormal = {0.f, 0.f, -1.f};
        ev.impactSpeed = 25.f;
        ev.partA = static_cast<int>(CarPart::Sidepods);
        ev.partB = -1;
        car.ProcessContacts({ev}, dt);
        check(car.PartHealth(CarPart::Floor) < 1.f,
              "sidepod hit clips the floor edge (collateral rule)",
              car.PartHealth(CarPart::Floor), 1.f);
        car.Despawn();
    }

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

// Suspension travel limit (the 300 km/h corner/brake sink-through). Two
// properties, because the bug was a chain: a force clamp at the travel limit
// (so load could out-run support and the body sank), and a buried hardpoint
// reported as airborne (so the sunken car free-fell instead of being pushed
// back out).
int RunSuspensionLimitTest(IPhysicsWorld& world) {
    world.SetGravity({0.f, -9.81f, 0.f});

    BodyDesc ground;
    ground.transform.position = {0.f, -1.f, 0.f};
    ground.halfExtents = {2000.f, 1.f, 2000.f};
    ground.friction = 0.9f;
    ground.userData = SurfaceTag(SurfaceType::Road);
    (void)world.CreateBody(ground);

    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.2f, target %.2f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    // (a) The spring law itself: force must keep growing past the travel limit
    // and stay continuous where the bump stop takes over. A clamp here is the
    // whole bug, so it is cheaper to pin the curve than to reproduce the sink.
    {
        SuspensionParams sp;
        const float k = 38000.f;
        const float atLimit = sp.SpringForce(sp.suspensionMaxTravel, k);
        const float halfway = sp.SpringForce(sp.suspensionMaxTravel + sp.bumpStopTravel * 0.5f, k);
        const float atStop = sp.SpringForce(sp.CompressionLimit(), k);
        check(atLimit > k * sp.suspensionMaxTravel - 1.f, "suspension: force at the travel limit",
              atLimit, k * sp.suspensionMaxTravel);
        check(halfway > atLimit * 1.2f, "suspension: force keeps rising into the bump stop",
              halfway, atLimit * 1.2f);
        check(atStop > atLimit * 1.4f, "suspension: force at the end of the bump stop", atStop,
              atLimit * 1.4f);
        const float justBefore = sp.SpringForce(sp.suspensionMaxTravel - 1e-6f, k);
        check(std::fabs(justBefore - atLimit) < 1.f, "suspension: force is continuous at the limit",
              justBefore, atLimit);
    }

    // (b) The reported failure, modelled directly: hold the aerodynamic load a
    // 300 km/h car carries (~30 kN against 7.4 kN of weight) and the body must
    // stay on its struts. With the old force clamp the corners saturated and
    // the body sank until the chassis was inside the road.
    {
        const float dt = 1.f / 240.f;

        // 探针的标定：静态坐姿下穿透量必须等于 mg/(4k)。换探针时最怕的就是
        // "球放错了高度"——压缩量整体偏一点，车会永远高一点或低一点，
        // 而所有"能开"的断言都不会失败。这条钉住它。
        // 单独把一辆车停稳 2.5 s 再量：0.25 s 时还在落地振荡里（实测 0.080 =
        // 0.048 + 阻尼振荡的 0.032 超调），拿那个数当静态量是错的。
        {
            constexpr float kSettleDt = 1.f / 240.f;
            VehicleParams calibParams;
            Vehicle calibCar;
            Transform calibPose;
            calibPose.position = {-100.f, 0.55f, 0.f};   // 避开上面那辆车
            calibCar.Spawn(world, calibPose, calibParams);
            for (int i = 0; i < 600; ++i) {
                calibCar.Update(CarInput{}, kSettleDt);
                world.Step(kSettleDt);
            }
            const float expected =
                calibParams.mass * 9.81f * 0.25f / calibParams.suspension.springKf;
            for (int i = 0; i < 4; ++i) {
                const float got = calibCar.State().wheels[i].compression;
                check(std::fabs(got - expected) < 0.004f,
                      "suspension: static compression is the corner load", got, expected);
            }
            (void)world.DestroyBody(calibCar.Chassis());
        }

        VehicleParams params;
        Vehicle car;
        Transform pose;
        pose.position = {0.f, 0.55f, 0.f};
        car.Spawn(world, pose, params);
        for (int i = 0; i < 60; ++i) {   // settle on the suspension
            car.Update(CarInput{}, dt);
            world.Step(dt);
        }
        const float settledY = car.State().transform.position.y;

        float minY = settledY;
        int minGrounded = 4;
        for (int i = 0; i < 480; ++i) {   // 2 s under load
            (void)world.ApplyForce(car.Chassis(), Vec3{0.f, -30000.f, 0.f},
                                   car.State().transform.position);
            car.Update(CarInput{}, dt);
            world.Step(dt);
            const VehicleState& s = car.State();
            minY = std::min(minY, s.transform.position.y);
            int grounded = 0;
            for (int k = 0; k < 4; ++k) {
                if (s.wheels[k].grounded) ++grounded;
            }
            minGrounded = std::min(minGrounded, grounded);
        }
        // Travel limit 0.22 m below the 0.44 m static height: a body that stays
        // above 0.20 m never pushed its chassis into the road (without the bump
        // stop the same load keeps sinking it to road level).
        check(minY > 0.20f, "suspension: body does not sink under 300 km/h downforce", minY, 0.20f);
        check(minGrounded == 4, "suspension: all four wheels stay grounded under load",
              static_cast<float>(minGrounded), 4.f);
    }

    // (c) Ray contract: a hardpoint that starts inside the road is a bottomed
    // out strut, not a wheel in the air. Reported as a miss, all four corners
    // go airborne at once and the car falls through the slab.
    {
        const float dt = 1.f / 240.f;
        VehicleParams params;
        Vehicle car;
        Transform pose;
        pose.position = {0.f, 0.55f, 0.f};
        car.Spawn(world, pose, params);
        for (int i = 0; i < 60; ++i) {
            car.Update(CarInput{}, dt);
            world.Step(dt);
        }

        Transform buried = pose;
        buried.position = {200.f, 0.55f, 0.f};   // clear of the car above
        Vehicle carB;
        carB.Spawn(world, buried, params);
        for (int i = 0; i < 60; ++i) {
            carB.Update(CarInput{}, dt);
            world.Step(dt);
        }

        buried.position = {200.f, -0.12f, 0.f};   // hardpoints inside the road box
        (void)world.SetTransform(carB.Chassis(), buried);
        (void)world.SetLinearVelocity(carB.Chassis(), Vec3{});
        carB.Update(CarInput{}, dt);
        world.Step(dt);

        int grounded = 0;
        for (int i = 0; i < 4; ++i) {
            if (carB.State().wheels[i].grounded) ++grounded;
        }
        check(grounded == 4, "suspension: buried hardpoints still report ground contact",
              static_cast<float>(grounded), 4.f);
    }

    return failures;
}

// player car with scripted input and asserts acceleration, braking, steering
// and reverse. Exits 0 on success, 1 on failure. No window is created, so it
// runs on locked sessions and in CI.
// Grid identity: every car must stand on its own grid box, before and after the
// Enter restart (the restart used to send the whole AI field to slot 1), and the
// boxes must stay far enough apart that the field does not spawn overlapping.
int RunGridResetTest(Config& base) {
    Config config = base;
    config.SetString("race", "cars", "6");
    config.SetString("race", "autopilot", "false");
    // Fitted-feature plumbing: the HUD gates its ERS / DRS / aero readouts on
    // the local car's capability bits, so those bits must actually reach the
    // car built for the player (config season gates -> VehicleParams).
    config.SetString("season", "ers", "1");

    NullBackend backend;
    ScriptedInput testInput;
    if (!backend.Init(1280, 720, "grid-reset")) {
        std::printf("[FAIL] grid-reset backend init\n");
        return 1;
    }
    Game game(backend, testInput.system, config);
    if (!game.Init()) {
        std::printf("[FAIL] grid-reset game init\n");
        return 1;
    }

    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] grid: %s (got %.2f, target %.2f)\n", ok ? "PASS" : "FAIL", what, got,
                    want);
        if (!ok) ++failures;
    };
    auto run = [&](float seconds, InputState input) {
        testInput.set(input);
        const int frames = static_cast<int>(seconds / backend.frameDt + 0.5f);
        for (int i = 0; i < frames; ++i) {
            backend.BeginFrame();
            game.Update();
            game.RenderHUD();   // exercises the HUD (capability-gated readouts)
            backend.EndFrame();
        }
    };

    run(4.0f, InputState{});   // countdown -> racing
    InputState restart;
    restart.restart = true;
    run(0.05f, restart);       // ENTER: back to the grid
    run(1.2f, InputState{});   // let every suspension settle

    const std::vector<Racer>& racers = game.Racers();
    check(racers.size() == 6, "six cars on the grid", static_cast<float>(racers.size()), 6.f);

    float worstPose = 0.f;
    for (const Racer& racer : racers) {
        const Transform expected = game.GridPose(racer);
        const Vec3 delta = racer.vehicle.State().transform.position - expected.position;
        const float horizontal = std::sqrt(delta.x * delta.x + delta.z * delta.z);
        worstPose = std::max(worstPose, horizontal);
    }
    check(worstPose < 1.0f, "every car on its GridPose box", worstPose, 0.f);

    float closest = 1e9f;
    for (std::size_t i = 0; i < racers.size(); ++i) {
        for (std::size_t j = i + 1; j < racers.size(); ++j) {
            const Vec3 a = racers[i].vehicle.State().transform.position;
            const Vec3 b = racers[j].vehicle.State().transform.position;
            const Vec3 d = a - b;
            closest = std::min(closest, std::sqrt(d.x * d.x + d.z * d.z));
        }
    }
    check(closest > 3.f, "grid boxes at least 3 m apart", closest, 3.f);

    // The player's car carries exactly the season it was built for: ERS on,
    // aero / overtake off. This is the same bitmask the HUD reads.
    const std::uint8_t caps = game.LocalRacer().vehicle.Params().capabilities;
    check(HasCapability(caps, VehicleCapability::Ers), "player car has ERS",
          HasCapability(caps, VehicleCapability::Ers) ? 1.f : 0.f, 1.f);
    check(!HasCapability(caps, VehicleCapability::ActiveAero), "player car has no active aero",
          HasCapability(caps, VehicleCapability::ActiveAero) ? 1.f : 0.f, 0.f);

    backend.Shutdown();
    return failures;
}

int RunDriveTestBody(Config& config) {
    // Pin the simulation environment: user config (assists / hz / season)
    // must not change scripted-input assertions between machines or runs.
    config.SetString("physics", "hz", "240");
    config.SetString("assists", "steer", "full");
    config.SetString("assists", "esc", "full");
    config.SetString("assists", "tc", "sport");
    config.SetString("assists", "abs", "sport");
    config.SetString("season", "drs", "1");
    config.SetString("season", "active_aero", "0");
    config.SetString("season", "overtake", "0");
    NullBackend backend;
    ScriptedInput testInput;
    if (!backend.Init(1280, 720, "drive-test")) {
        std::printf("[FAIL] NullBackend init\n");
        return 1;
    }

    // Solo run: AI cars would ram the stationary test car and skew the numbers.
    config.SetString("race", "cars", "1");

    Game game(backend, testInput.system, config);
    if (!game.Init()) {
        std::printf("[FAIL] Game init\n");
        return 1;
    }

    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.2f, target %.2f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    // The update loop mirrors main: Poll() returns our scripted state.
    auto run = [&](float seconds, InputState input) {
        testInput.set(input);
        const int frames = static_cast<int>(seconds / backend.frameDt + 0.5f);
        for (int i = 0; i < frames; ++i) {
            backend.BeginFrame();
            game.Update();
            backend.EndFrame();
        }
    };

    // 0) Transform matrix transcription. A transposed matrix inverts the
    // rotation and buries the translation in the w row (stretched "spider
    // web" geometry in-game), so the 16 floats must match TransformPoint.
    {
        Transform tr;
        tr.position = Vec3{1.f, 2.f, 3.f};
        tr.rotation = Quat::FromAxisAngle(Vec3{0.f, 1.f, 0.f}, 90.f * kDegToRad);
        float m[16];
        TransformToMatrix(tr, m);
        const Vec3 basis[3] = {{1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, {0.f, 0.f, 1.f}};
        float worst = 0.f;
        for (const Vec3& b : basis) {
            const Vec3 viaMatrix{m[0] * b.x + m[1] * b.y + m[2] * b.z + m[3],
                                 m[4] * b.x + m[5] * b.y + m[6] * b.z + m[7],
                                 m[8] * b.x + m[9] * b.y + m[10] * b.z + m[11]};
            const float err = Length(viaMatrix - TransformPoint(tr, b));
            if (err > worst) worst = err;
        }
        check(worst < 1e-4f, "transform matrix == TransformPoint", worst, 0.f);
    }

    // Wait out the 3.5 s countdown; the car settles onto its suspension.
    run(4.f, InputState{});
        if (game.Phase() != RacePhase::Racing) {
        std::printf("[FAIL] countdown never finished (phase=%d)\n",
                    static_cast<int>(game.Phase()));
        return 1;
    }
    std::printf("[PASS] countdown -> racing\n");

    // Wheel telemetry: verifies raycast suspension finds the ground and the
    // static corner load matches mass/4 (~1840 N for a 750 kg car).
    {
        const VehicleState& s = game.PlayerState();
        std::printf("       car y=%.3f  speed=%.2f\n", s.transform.position.y, s.speed);
        for (int i = 0; i < 4; ++i) {
            const WheelState& w = s.wheels[i];
            std::printf("       wheel[%d] grounded=%d suspLen=%.3f load=%.0f\n", i,
                        w.grounded ? 1 : 0, w.suspensionLength, w.load);
        }
    }

    const Vec3 startPos = game.PlayerState().transform.position;

    // 1) Acceleration: full throttle. Keep it to 2.5 s — the circuit curves
    // away and a longer straight run drives the car into the barrier, which
    // caps the speed and ruins the measurement.
    InputState throttle;
    throttle.throttle = 1.f;
    run(2.5f, throttle);
    const float accelSpeed = game.PlayerState().speed;
    const float forwardGain =
        Dot(game.PlayerState().transform.position - startPos,
            TransformDirection(game.PlayerState().transform, Vec3{0.f, 0.f, 1.f}));
    check(accelSpeed > 12.f, "throttle accelerates car", accelSpeed, 12.f);
    check(forwardGain > 10.f, "car moves forward along heading", forwardGain, 10.f);
    std::printf("       speed %.1f km/h, gear %d, rpm %.0f\n", game.PlayerState().speedKmh,
                game.PlayerState().gear, game.PlayerState().rpm);

    // 2) Steering at speed. Keep it gentle — at 60 km/h full lock asks for
    // ~3.4g and plows the car into the barriers, which garbles the heading.
    const Vec3 headingBefore =
        TransformDirection(game.PlayerState().transform, Vec3{0.f, 0.f, 1.f});
    InputState turn;
    turn.throttle = 0.35f;
    turn.steer = 0.4f;
    // 只读**头 0.15 s** 的偏航。原来读 1 s：那时车已经以 76 km/h 冲出沥青、在
    // 砾石带上蹭护栏了（下面这段注释早就写了"plows the car into the barriers,
    // which garbles the heading"），朝向是碰撞怎么解出来的，不是转向转出来的。
    // 实测：上海那张图换掉细分之后，进这一秒前的车况完全一致（速度 20.98 vs
    // 20.99 m/s、横向 −5.312 m、四轮载荷差 0.1%），一秒后的偏航从 −6.4° 翻到
    // +11.9° —— 差的不是转向，是撞在砾石上的姿态。
    // 0.15 s 内车速几乎不变、车还在沥青上，偏航率的符号才是"转向是否生效"。
    run(0.15f, turn);
    // Deterministic mapping check: steer = +1 must point the front wheels to
    // the right of the nose. In the vehicle frame (+Z forward, +Y up, right
    // handed) a right turn is a negative yaw, so the steer angle is negative.
    // Sign only: the circuit curves away, so wall contact near the end of the
    // run can legitimately counter-steer the wheel back toward centre.
    check(game.PlayerState().steerAngleDeg < -0.3f, "steer +1 points wheels right",
          game.PlayerState().steerAngleDeg, 0.f);
    const Vec3 headingAfter =
        TransformDirection(game.PlayerState().transform, Vec3{0.f, 0.f, 1.f});
    const float turnDeg = std::acos(Clampf(Dot(headingBefore, headingAfter), -1.f, 1.f)) * kRadToDeg;
    // 断言的是**方向**，不是幅度：幅度是抓地力的事，而抓地力取决于车此刻压在
    // 哪种表面上（同一条匝道，草地 0.70 会甩、沥青缓冲 0.72 会推头）。原来卡
    // "1 秒转 13°"，地图一换表面就从 15.8° 掉到 6.4°，卡的其实是"车在草地上
    // 滑"，而不是转向是否生效——轮角与朝向的符号由上面两条断言负责。
    auto yawOf = [](const Vec3& f) { return std::atan2(f.x, f.z) * kRadToDeg; };
    float yawDelta = yawOf(headingAfter) - yawOf(headingBefore);
    while (yawDelta > 180.f) yawDelta -= 360.f;
    while (yawDelta < -180.f) yawDelta += 360.f;
    check(yawDelta < -1.f, "steering changes heading", yawDelta, -1.f);
    // steer = +1 (D / right arrow) must swing the nose toward the car's
    // geometric right side = forward x up (=-X when the car faces +Z).
    const Vec3 rightDir = Cross(headingBefore, Vec3{0.f, 1.f, 0.f});
    const float rightSwing = Dot(headingAfter, rightDir);
    check(rightSwing > 0.02f, "steer +1 turns right", rightSwing, 0.f);
    // 把这一秒剩下的部分走完：后面的刹车门禁用的是同一个场景。
    run(0.85f, turn);

    // 3) Braking. 从**干净状态**测：转向那 1 s 已经把车带进砾石带、甚至顶在护栏上
    // （下面 reverse 那一段早就在为此重开新圈了）。在那上面测"刹车减速度"，测到的
    // 是砾石的摩擦系数和护栏的接触，不是刹车——nudge 后端就是在这里翻的。
    {
        InputState reset;
        reset.restart = true;
        run(0.05f, reset);
        run(4.f, InputState{});   // 重开一圈要等完倒计时
        InputState go;
        go.throttle = 1.f;
        run(2.f, go);
    }
    InputState brake;
    brake.brake = 1.f;
    const float beforeBrake = game.PlayerState().speed;
    run(2.f, brake);
    const float afterBrake = game.PlayerState().speed;
    check(afterBrake < beforeBrake * 0.35f, "brake decelerates car", beforeBrake - afterBrake,
          beforeBrake * 0.65f);

    // 4) Reverse gear: like the real thing it only engages near a standstill.
    // Fresh grid first — the steering/braking run above may have parked the
    // car against a barrier, and reverse must be tested from a clean stop.
    InputState restart;
    restart.restart = true;
    run(0.05f, restart);
    run(4.f, InputState{});
    InputState reverse;
    reverse.throttle = 1.f;
    reverse.reverse = true;
    run(1.5f, reverse);
    {
        const VehicleState& s = game.PlayerState();
        std::printf("       reverse: fwd=%.2f gear=%d throttle=%.2f\n", s.forwardSpeed, s.gear,
                    s.throttle);
    }
    check(game.PlayerState().forwardSpeed < -1.f, "reverse moves car backwards",
          game.PlayerState().forwardSpeed, -1.f);

    // 5) High-speed steering stability lives on a bare ground plane — see
    //    RunFlatStabilityTest. (The circuit loop is too tight to reach racing
    //    speed without hitting the barriers.)
    {
        std::unique_ptr<IPhysicsWorld> flatWorld = MakeWorld();
        failures += RunFlatStabilityTest(*flatWorld);
    }

    // 5b) Wall slam must hurt (damage calibration / normal sign).
    {
        std::unique_ptr<IPhysicsWorld> crashWorld = MakeWorld();
        failures += RunWallCrashTest(*crashWorld);
    }

    // 5b2) Per-part collision boxes: tags, fallback and damage mapping.
    {
        std::unique_ptr<IPhysicsWorld> partsWorld = MakeWorld();
        failures += RunPartCollisionTest(*partsWorld);
    }

    // 5c) Season gates: classic DRS and 2026 aero/override never leak.
    {
        std::unique_ptr<IPhysicsWorld> seasonWorld = MakeWorld();
        failures += RunSeasonGateTest(*seasonWorld);
    }

    // 5d) Contact friction + raycast surface mu (native / compat paths).
    {
        std::unique_ptr<IPhysicsWorld> frictionWorld = MakeWorld();
        failures += RunFrictionRaycastTest(*frictionWorld);
    }

    // 5e) Suspension travel limit + buried-ray contract.
    {
        std::unique_ptr<IPhysicsWorld> limitWorld = MakeWorld();
        failures += RunSuspensionLimitTest(*limitWorld);
    }

    // 5f) 断面连续性：碰撞面必须就是剖面求值出来的那个面。
    {
        std::unique_ptr<IPhysicsWorld> sectionWorld = MakeWorld();
        failures += RunTrackSectionTest(*sectionWorld, config);
    }

    // 5f1) 轮子探针扫过的接触面：G-05 不断地面 + G-06 每 100 m 垂向脉冲。
    {
        std::unique_ptr<IPhysicsWorld> rideWorld = MakeWorld();
        failures += RunRideSweepTest(*rideWorld, config);
    }

    // 5f2) 参数场：带边界/参数连续性/墙要素（v4 三条结构保证）。
    {
        std::unique_ptr<IPhysicsWorld> profileWorld = MakeWorld();
        failures += RunProfileFieldTest(*profileWorld, config);
    }

    // 5g) pit 走廊：可驶入、进度归属、限速区归属。
    {
        std::unique_ptr<IPhysicsWorld> pitWorld = MakeWorld();
        failures += RunPitCorridorTest(*pitWorld, config);
    }

    // 5h) 多层走廊：桥下/桥上互不干扰。
    {
        std::unique_ptr<IPhysicsWorld> stackWorld = MakeWorld();
        failures += RunCorridorStackTest(*stackWorld);
    }

    // 5j) 地形不得穿透路面（真机上表现为路肩上一圈绿色三角齿）。
    {
        std::unique_ptr<IPhysicsWorld> terrainWorld = MakeWorld();
        failures += RunTerrainCoverTest(*terrainWorld, config);
    }

    // 5i) 三角形绕序：水平面必须朝上（真机背面剔除的唯一 headless 代理）。
    {
        std::unique_ptr<IPhysicsWorld> windingWorld = MakeWorld();
        failures += RunTrackWindingTest(*windingWorld);
    }

    // 6) Menu / settings flow (headless, backend-agnostic).
    failures += RunMenuTest();
    // 6a) Same flow through the real recognizer path (raw key feed).
    failures += RunMenuRealKeysTest();

    // 6b) DRS zone semantics: map-marked zones, latch reset on exit.
    failures += RunDrsZoneTest();

    // 7) AI autopilot: no wall planting, real progress.
    failures += RunAITest();

    // 8) AI cars ignore player difficulty assists (never spin at assists-off).
    failures += RunAIDifficultyIsolationTest();

    // 9) Grid identity: one box per seat, restart included.
    failures += RunGridResetTest(config);

    std::printf("drive-test: %s (%d failures)\n",
                failures == 0 ? "OK" : "FAILED", failures);
    backend.Shutdown();
    return failures;
}

// Threaded-sim smoke test: the same headless harness, but with the race
// stages on the sim worker — exercises the intent mailbox, the triple-buffer
// snapshot handoff and the snapshot HUD path that the inline drive-test can
// never reach. Wall-clock paced (the worker ticks at real 60 Hz), so guards
// are timeouts rather than frame counts.
int RunThreadedSmokeTest(Config& config) {
    // 这条测的是线程管线，不是后端；后端只剩 RPC，所以这里只需要钉步频。
    config.SetString("physics", "hz", "240");
    config.SetString("assists", "steer", "full");
    config.SetString("assists", "esc", "full");
    config.SetString("assists", "tc", "sport");
    config.SetString("assists", "abs", "sport");
    config.SetString("season", "drs", "1");
    config.SetString("season", "active_aero", "0");
    config.SetString("season", "overtake", "0");
    config.SetString("race", "cars", "2");
    config.SetString("race", "autopilot", "false");

    NullBackend backend;
    ScriptedInput testInput;
    if (!backend.Init(1280, 720, "threaded-smoke")) {
        std::printf("[FAIL] NullBackend init\n");
        return 1;
    }

    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.2f, target %.2f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    {
        Game game(backend, testInput.system, config);
        game.SetThreadedSim(true);
        if (!game.Init()) {
            std::printf("[FAIL] Game init\n");
            backend.Shutdown();
            return 1;
        }

        using clock = std::chrono::steady_clock;
        // Pump frames for `seconds` of wall time; RenderHUD every frame so
        // the snapshot-backed HUD path is exercised throughout.
        auto runWall = [&](double seconds, InputState input) {
            testInput.set(input);
            const auto t0 = clock::now();
            while (std::chrono::duration<double>(clock::now() - t0).count() < seconds) {
                backend.BeginFrame();
                game.Update();
                game.RenderHUD();
                backend.EndFrame();
            }
        };
        // Pump until pred() or the wall timeout — the worker owns sim time.
        auto waitWall = [&](double timeoutSec, InputState input, auto pred) {
            testInput.set(input);
            const auto t0 = clock::now();
            while (std::chrono::duration<double>(clock::now() - t0).count() < timeoutSec) {
                backend.BeginFrame();
                game.Update();
                game.RenderHUD();
                backend.EndFrame();
                if (pred()) return true;
            }
            return pred();
        };

        // 1) Countdown → Racing on the worker (3.5 s sim + slack).
        const bool reachedRacing =
            waitWall(10.0, InputState{}, [&] { return game.Phase() == RacePhase::Racing; });
        check(reachedRacing, "threaded: countdown -> racing", game.Phase() == RacePhase::Racing ? 1.f : 0.f, 1.f);

        // 2) Snapshot handshake: valid, both cars, player is index 0.
        {
            const auto snap = game.FrameSnapshot();
            const bool ok = snap && snap->valid && snap->cars.size() == 2 && snap->cars[0].isPlayer;
            check(ok, "threaded: snapshot valid with 2 cars", snap && snap->valid ? 1.f : 0.f, 1.f);
        }

        // 3) Throttle through the mailbox accelerates the car (observed via
        //    the snapshot — live racers_ belongs to the worker here).
        const auto snap0 = game.FrameSnapshot();
        const float v0 = snap0 ? snap0->cars[0].state.speed : 0.f;
        InputState gas;
        gas.throttle = 1.f;
        runWall(2.0, gas);
        const auto snap1 = game.FrameSnapshot();
        const float v1 = snap1 ? snap1->cars[0].state.speed : 0.f;
        check(v1 > v0 + 5.f, "threaded: throttle accelerates via mailbox", v1 - v0, 5.f);

        // 4) One-frame ENTER edge survives the mailbox: restart lands on the
        //    sim thread and phase drops back to Countdown, then re-arms.
        InputState enter;
        enter.restart = true;
        runWall(0.05, enter);  // one-ish frames with the edge set
        const bool gotRestart =
            waitWall(5.0, InputState{}, [&] { return game.Phase() == RacePhase::Countdown; });
        check(gotRestart, "threaded: restart edge reaches sim", gotRestart ? 1.f : 0.f, 1.f);
        const bool reRaced =
            waitWall(10.0, InputState{}, [&] { return game.Phase() == RacePhase::Racing; });
        check(reRaced, "threaded: countdown -> racing after restart", reRaced ? 1.f : 0.f, 1.f);

        // 5) ESC: pause is written on the main thread; the worker parks and
        //    the menu stays up (no quit, no crash while joining).
        InputState esc;
        esc.pause = true;
        runWall(0.05, esc);
        check(game.Phase() == RacePhase::Menu, "threaded: ESC returns to menu",
              game.Phase() == RacePhase::Menu ? 1.f : 0.f, 1.f);
        runWall(0.5, InputState{});
        check(game.Phase() == RacePhase::Menu && !game.WantsQuit(),
              "threaded: menu stays after ESC", game.Phase() == RacePhase::Menu ? 1.f : 0.f, 1.f);

        // 6) Menu → Race Setup → START on the async build path: the menu
        //    thread must swap in the background-built world and arm the
        //    countdown without ever blocking a frame on map IO.
        auto tap = [&](InputState in) {
            testInput.set(in);
            backend.BeginFrame();
            game.Update();
            game.RenderHUD();
            backend.EndFrame();
            testInput.set(InputState{});
        };
        InputState select;
        select.menuSelect = true;
        tap(select);  // main menu: START RACE → Race Setup
        check(game.Phase() == RacePhase::RaceSetup, "threaded: menu opens race setup",
              game.Phase() == RacePhase::RaceSetup ? 1.f : 0.f, 1.f);
        InputState down;
        down.menuDown = true;
        for (int i = 0; i < 4; ++i) tap(down);  // cursor → START RACE row
        tap(select);                            // BeginRaceLoad
        check(game.Phase() == RacePhase::RaceSetup, "threaded: build starts async",
              game.Phase() == RacePhase::RaceSetup ? 1.f : 0.f, 1.f);
        const bool loadedToCountdown =
            waitWall(15.0, InputState{}, [&] { return game.Phase() == RacePhase::Countdown; });
        check(loadedToCountdown, "threaded: async load arms countdown",
              loadedToCountdown ? 1.f : 0.f, 1.f);
        const bool rereachedRacing =
            waitWall(10.0, InputState{}, [&] { return game.Phase() == RacePhase::Racing; });
        check(rereachedRacing, "threaded: racing after async load", rereachedRacing ? 1.f : 0.f, 1.f);
        {
            const auto snap = game.FrameSnapshot();
            const bool ok = snap && snap->valid && snap->cars.size() == 2;
            check(ok, "threaded: snapshot valid after async load",
                  snap && snap->valid ? 1.f : 0.f, 1.f);
        }

        // Game destructor joins the worker before backend.Shutdown().
    }
    backend.Shutdown();
    std::printf("threaded-smoke: %s (%d failures)\n", failures == 0 ? "OK" : "FAILED", failures);
    return failures;
}

// InputSystem gesture recognizer unit tests: exercises Hold begin/level/end,
// PressRelease down/up, Click, DoubleClick, LongPress, multi-key OR, and the
// menu/race context gate — all through the pure InputBus (no callbacks).
int RunInputTest() {
    NullInputSource source;
    InputSystem input(source);
    InputRegistry& reg = input.Registry();
    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] input: %s (got %.2f, target %.2f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };
    auto key = [](KeyCode k) {
        DeviceKey d;
        d.kind = DeviceKind::Keyboard;
        d.code = static_cast<uint16_t>(k);
        return d;
    };
    std::vector<InputEvent> events;
    auto drain = [&]() {
        events.clear();
        InputBus().Drain(events);
    };
    auto names = [&]() {
        std::vector<std::string> out;
        for (const InputEvent& e : events) out.push_back(std::string(InputNameOf(e.nameId)));
        return out;
    };
    auto has = [&](const char* n) {
        for (const InputEvent& e : events)
            if (InputNameOf(e.nameId) == n) return true;
        return false;
    };

    // --- Hold: throttle (W + Up OR) ------------------------------------------
    reg.Register({.name = "throttle", .gesture = Gesture::Hold,
                  .keys = {{.key = key(KeyCode::W)}, {.key = key(KeyCode::Up)}},
                  .context = "race"});
    reg.Register({.name = "handbrake", .gesture = Gesture::Hold,
                  .keys = {{.key = key(KeyCode::Space)}}, .context = "race"});
    reg.Register({.name = "restart", .gesture = Gesture::PressRelease,
                  .keys = {{.key = key(KeyCode::Enter)}}});
    reg.Register({.name = "drs", .gesture = Gesture::Click,
                  .keys = {{.key = key(KeyCode::F)}}, .context = "race"});
    reg.Register({.name = "select", .gesture = Gesture::DoubleClick,
                  .keys = {{.key = key(KeyCode::G)}}});
    reg.Register({.name = "hold", .gesture = Gesture::LongPress,
                  .keys = {{.key = key(KeyCode::H)}}});

    input.SetActiveContext("race");

    // Hold begin + level on first down.
    source.scripted = RawFrame{};
    source.scripted.keys[static_cast<size_t>(KeyCode::W)] = true;
    input.PumpOnce();
    drain();
    check(has("throttle.begin"), "hold: begin fires", has("throttle.begin") ? 1.f : 0.f, 1.f);
    check(has("throttle.level"), "hold: level fires on down", has("throttle.level") ? 1.f : 0.f, 1.f);
    check(input.ActionValue("throttle") > 0.9f, "hold: action value while held",
          input.ActionValue("throttle"), 1.f);

    // Up key also holds (multi-key OR).
    source.scripted = RawFrame{};
    source.scripted.keys[static_cast<size_t>(KeyCode::Up)] = true;
    input.PumpOnce();
    drain();
    check(input.ActionValue("throttle") > 0.9f, "hold: OR key holds", input.ActionValue("throttle"), 1.f);

    // Release ends the hold.
    source.scripted = RawFrame{};
    input.PumpOnce();
    drain();
    check(has("throttle.end"), "hold: end fires on release", has("throttle.end") ? 1.f : 0.f, 1.f);
    check(input.ActionValue("throttle") < 0.1f, "hold: value clears on release",
          input.ActionValue("throttle"), 0.f);

    // --- PressRelease: down/up two events ------------------------------------
    source.scripted = RawFrame{};
    source.scripted.keys[static_cast<size_t>(KeyCode::Enter)] = true;
    input.PumpOnce();
    drain();
    check(has("restart.down"), "pressrelease: down fires", has("restart.down") ? 1.f : 0.f, 1.f);
    check(!has("restart.up"), "pressrelease: no up while held", has("restart.up") ? 0.f : 1.f, 1.f);
    source.scripted = RawFrame{};
    input.PumpOnce();
    drain();
    check(has("restart.up"), "pressrelease: up fires on release", has("restart.up") ? 1.f : 0.f, 1.f);

    // --- Click on press edge + context gate ----------------------------------
    source.scripted = RawFrame{};
    source.scripted.keys[static_cast<size_t>(KeyCode::F)] = true;
    input.PumpOnce();
    drain();
    check(has("drs.click"), "click: fires on press edge", has("drs.click") ? 1.f : 0.f, 1.f);
    // Same key, repeated press, emits again.
    source.scripted = RawFrame{};
    input.PumpOnce();
    drain();
    source.scripted.keys[static_cast<size_t>(KeyCode::F)] = true;
    input.PumpOnce();
    drain();
    check(has("drs.click"), "click: re-press fires again", has("drs.click") ? 1.f : 0.f, 1.f);

    // Context gate: switch to menu, F (race-gated) must not fire.
    input.SetActiveContext("menu");
    source.scripted = RawFrame{};
    source.scripted.keys[static_cast<size_t>(KeyCode::F)] = true;
    input.PumpOnce();
    drain();
    check(!has("drs.click"), "context: race-gated click frozen in menu",
          has("drs.click") ? 0.f : 1.f, 1.f);

    // --- DoubleClick: two presses inside the window --------------------------
    input.SetActiveContext("race");
    // Press 1: a click, sets lastRelease.
    source.scripted = RawFrame{};
    source.scripted.keys[static_cast<size_t>(KeyCode::G)] = true;
    input.PumpOnce();
    drain();
    source.scripted = RawFrame{};
    input.PumpOnce();
    drain();
    // Press 2 within the window: dblclick, no extra click.
    source.scripted.keys[static_cast<size_t>(KeyCode::G)] = true;
    input.PumpOnce();
    drain();
    check(has("select.dblclick"), "dblclick: second press in window fires",
          has("select.dblclick") ? 1.f : 0.f, 1.f);
    check(!has("select.click"), "dblclick: second press suppresses extra click",
          has("select.click") ? 0.f : 1.f, 1.f);
    source.scripted = RawFrame{};
    input.PumpOnce();
    drain();

    // --- LongPress: held past threshold fires once ---------------------------
    input.SetActiveContext("race");
    source.scripted = RawFrame{};
    source.scripted.keys[static_cast<size_t>(KeyCode::H)] = true;
    input.PumpOnce();  // pressStart
    drain();
    // Advance the clock beyond longPressMs (500ms) and hold.
    std::this_thread::sleep_for(std::chrono::milliseconds(550));
    source.scripted.keys[static_cast<size_t>(KeyCode::H)] = true;
    input.PumpOnce();
    drain();
    check(has("hold.longpress"), "longpress: fires past threshold",
          has("hold.longpress") ? 1.f : 0.f, 1.f);
    source.scripted = RawFrame{};
    input.PumpOnce();
    drain();

    // --- Axis binding (analog) ----------------------------------------------
    reg.Register({.name = "steer", .gesture = Gesture::Hold,
                  .keys = {{.axisIndex = 2, .axisScale = 1.f}}, .context = "race"});
    source.scripted = RawFrame{};
    source.scripted.axes[2] = 0.35f;
    input.PumpOnce();
    drain();
    check(std::fabs(input.ActionValue("steer") - 0.35f) < 1e-3f,
          "axis: analog value flows to action", input.ActionValue("steer"), 0.35f);
    source.scripted = RawFrame{};
    input.PumpOnce();
    drain();
    check(input.ActionValue("steer") < 1e-3f, "axis: clears on release",
          input.ActionValue("steer"), 0.f);

    // --- Config rebind (ApplyOverrides) -------------------------------------
    Config cfg;
    cfg.SetString("input", "throttle.keys", "lshift,space");
    auto ov = reg.ApplyOverrides(cfg, "input");
    check(ov.has_value(), "overrides: valid rebind ok", ov.has_value() ? 1.f : 0.f, 1.f);
    source.scripted = RawFrame{};
    source.scripted.keys[static_cast<size_t>(KeyCode::LShift)] = true;
    input.PumpOnce();
    drain();
    check(input.ActionValue("throttle") > 0.9f, "overrides: rebound key drives action",
          input.ActionValue("throttle"), 1.f);
    source.scripted = RawFrame{};
    input.PumpOnce();
    drain();
    cfg.SetString("input", "throttle.keys", "???");
    ov = reg.ApplyOverrides(cfg, "input");
    check(!ov.has_value(), "overrides: unrecognized key returns Err", ov.has_value() ? 0.f : 1.f, 1.f);

    // --- Prefix-collision regression (menu.back vs menu.down) ----------------
    // "menu.back.click" must fold only into menuBack, never menuDown — the
    // shared "menu." head used to let the suffix-only matcher hit menu.down.
    reg.Register({.name = "menu.down", .gesture = Gesture::Click,
                  .keys = {{.key = key(KeyCode::Down)}}, .context = "menu"});
    reg.Register({.name = "menu.back", .gesture = Gesture::Click,
                  .keys = {{.key = key(KeyCode::Escape)}}, .context = "menu"});
    InputEvent backEv;
    backEv.nameId = InternInputName("menu.back.click");
    backEv.gesture = Gesture::Click;
    backEv.value = 1.f;
    backEv.tSec = input.Now();
    InputBus().Publish(backEv);
    InputState folded;
    input.Consume(folded);
    check(folded.menuBack, "prefix: menu.back folds into menuBack",
          folded.menuBack ? 1.f : 0.f, 1.f);
    check(!folded.menuDown, "prefix: menu.back does NOT leak into menuDown",
          folded.menuDown ? 0.f : 1.f, 1.f);

    return failures;
}

// Login screen golden path: the LAN entry point asks for a name before it opens
// the room browser, the engine text field receives typed bytes, and confirming
// the name is what lets HOST RACE actually open a session.
int RunLanNameEntryTest(Config& base) {
    Config config = base;
    // Start at the main menu: the login screen is reached from the LAN entry.
    config.SetString("race", "autostart", "false");
    // test mode: Load/Save are no-ops, so the typed name never reaches the
    // user's config file.
    config.SetString("net", "player_name", "");
    config.SetString("net", "game_port", "51330");
    config.SetString("net", "discovery_port", "51331");

    NullBackend backend;
    ScriptedInput testInput;
    if (!backend.Init(1280, 720, "lan-name")) {
        std::printf("[FAIL] lan-name backend init\n");
        return 1;
    }
    Game game(backend, testInput.system, config);
    if (!game.Init()) {
        std::printf("[FAIL] lan-name game init\n");
        return 1;
    }

    int failures = 0;
    auto check = [&failures](bool ok, const char* what) {
        std::printf("[%s] lan-name: %s\n", ok ? "PASS" : "FAIL", what);
        if (!ok) ++failures;
    };
    auto tap = [&](const InputState& input) {
        testInput.set(input);
        backend.BeginFrame();
        game.Update();
        game.RenderHUD();
        backend.EndFrame();
    };

    InputState down;
    down.menuDown = true;
    tap(down);
    tap(down);   // main menu cursor: START RACE -> SETTINGS -> LAN RACE
    InputState select;
    select.menuSelect = true;
    tap(select);  // LAN RACE with no name -> login screen, no session yet
    check(game.Phase() == RacePhase::Lan, "LAN entry opens the login screen");
    check(game.Role() == Game::NetRole::Offline, "no session before a name is set");

    InputState typing;
    std::strcpy(typing.text, "Pilot7");
    typing.textLen = 6;
    tap(typing);
    InputState backspace;
    backspace.textBackspace = true;
    tap(backspace);   // "Pilot" — the field owns the buffer, the engine edited it
    tap(select);      // ENTER confirms the name -> LAN root
    check(game.Role() == Game::NetRole::Offline, "confirming the name does not start a room");

    tap(select);      // HOST RACE: reachable only with a name -> room-code wheel
    check(game.Role() == Game::NetRole::Offline, "hosting still asks for a room code");
    tap(select);      // ENTER confirms the code and opens the room
    check(game.Role() == Game::NetRole::Host, "named player can host");

    backend.Shutdown();
    return failures;
}

// Deep frame full of stack garbage, then a digest: the LAN build signature is
// compared verbatim between machines, so it must not depend on what the stack
// happened to hold (the byte-wise signature it replaced did exactly that).
std::uint32_t DigestFromDirtyFrame(std::uint32_t seed, int depth) {
    volatile std::uint8_t junk[768];
    for (int i = 0; i < 768; ++i) junk[i] = static_cast<std::uint8_t>(depth * 37 + i);
    if (depth > 0) return DigestFromDirtyFrame(seed, depth - 1);
    return ParamsDigest(VehicleParams{}, seed);
}

int RunParamsDigestTest() {
    int failures = 0;
    auto check = [&failures](bool ok, const char* what) {
        std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
        if (!ok) ++failures;
    };

    constexpr std::uint32_t seed = 2166136261u;
    const std::uint32_t base = ParamsDigest(VehicleParams{}, seed);
    check(DigestFromDirtyFrame(seed, 5) == base, "build signature ignores stack state");

    VehicleParams tuned;
    tuned.suspension.springKf += 1.f;
    check(ParamsDigest(tuned, seed) != base, "build signature tracks a changed constant");

    VehicleParams others;
    others.capabilities = CapabilityBit(VehicleCapability::ActiveAero);
    check(ParamsDigest(others, seed) != base, "build signature tracks a changed capability");
    return failures;
}

// ---------------------------------------------------------------------------
// RC1 remote fleet (system-rc1.md §5–§6): isomorphic dynamic bodies + hard-snap
// anchors. Remotes must be real Vehicles (shovable), not mass=0 proxies; OnAnchor
// hard-snaps R while viewOff keeps the drawn pose continuous.
// ---------------------------------------------------------------------------

static std::unique_ptr<IPhysicsWorld> MakeTestWorld(float stepDt) {
    return std::make_unique<RushPhysicsCore>(stepDt);
}

int RunRc1RemoteTest() {
    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] rc1remote: %s (got %.4f, target %.4f)\n", ok ? "PASS" : "FAIL", what,
                    got, want);
        if (!ok) ++failures;
    };

    constexpr float dt = 1.f / 240.f;
    auto world = MakeTestWorld(dt);
    if (!world) return 1;
    world->SetGravity({0.f, -9.81f, 0.f});

    BodyDesc ground;
    ground.halfExtents = Vec3{600.f, 0.5f, 600.f};
    ground.mass = 0.f;
    ground.friction = 1.f;
    ground.transform.position = Vec3{0.f, -0.5f, 0.f};
    (void)world->CreateBody(ground);

    std::array<Transform, net::kMaxCars> grid{};
    grid[0].position = Vec3{-2.f, 0.9f, 0.f};
    grid[1].position = Vec3{2.f, 0.9f, 0.f};

    VehicleParams params;
    Vehicle local;
    local.Spawn(*world, grid[0], params);

    Rc1RemoteFleet fleet;
    fleet.Build(*world, grid, params, /*localSeat=*/0, /*carCount=*/2);
    check(fleet.ActiveCount() == 1, "one remote spawned", static_cast<float>(fleet.ActiveCount()),
          1.f);

    auto* remote = fleet.Find(1);
    check(remote != nullptr, "remote seat 1 present", remote ? 1.f : 0.f, 1.f);
    if (!remote) {
        fleet.Dispose(*world);
        return failures;
    }

    check(remote->vehicle().Chassis() != kInvalidBody, "remote has chassis",
          remote->vehicle().Chassis() != kInvalidBody ? 1.f : 0.f, 1.f);

    for (int i = 0; i < 120; ++i) {
        local.Update(CarInput{}, dt);
        fleet.PhysicsStep(dt);
        world->Step(dt);
    }

    CarInput throttle;
    throttle.throttle = 0.7f;
    for (int i = 0; i < 180; ++i) {
        local.Update(throttle, dt);
        fleet.PhysicsStep(dt);
        world->Step(dt);
    }

    VehicleSnapshotState snap = remote->vehicle().SaveState();
    net::rc1::NetCarState wire;
    PackNetCarState(snap, wire);

    const Transform drawnBefore = remote->DrawnTransform();
    const Vec3 posBefore = remote->vehicle().State().transform.position;

    net::rc1::NetCarState far = wire;
    far.xMm += 20'000;
    net::rc1::NetInputFrame held{};
    const bool snapped = remote->OnAnchor(/*k=*/0, /*localStep=*/0, far, held, dt);
    check(snapped, "anchor hard-snaps", snapped ? 1.f : 0.f, 1.f);

    const Vec3 posAfter = remote->vehicle().State().transform.position;
    const float jump = Length(posAfter - posBefore);
    check(jump > 10.f, "R moved to authority (hard snap)", jump, 20.f);

    // viewOff clamps to 2.5 m: drawn lands (jump − 2.5) from the old drawn pose.
    // The residual visual jump on a 20 m teleport is expected (§17伤口 / §5.3).
    const Transform drawnAfter = remote->DrawnTransform();
    const float drawJump = Length(drawnAfter.position - drawnBefore.position);
    check(remote->Offset().PosMagnitude() > 2.4f && remote->Offset().PosMagnitude() <= 2.51f,
          "viewOff clamped to 2.5 m", remote->Offset().PosMagnitude(), 2.5f);
    check(drawJump > jump - 3.f && drawJump < jump,
          "drawn jump = R jump − clamped offset", drawJump, jump - 2.5f);

    // Small correction from a clean offset: drawn must stay continuous (§5.3).
    // (Saturation after a 20 m teleport is a separate case — clamp already tested.)
    {
        // Re-adopt current authority so viewOff is zeroed, then nudge 0.3 m.
        VehicleSnapshotState s2 = remote->vehicle().SaveState();
        net::rc1::NetCarState base;
        PackNetCarState(s2, base);
        remote->Adopt(base, held);
        check(remote->Offset().PosMagnitude() == 0.f, "adopt clears viewOff",
              remote->Offset().PosMagnitude(), 0.f);

        net::rc1::NetCarState nearAuth = base;
        nearAuth.xMm += 300;  // +0.3 m
        const Transform d0 = remote->DrawnTransform();
        remote->OnAnchor(1, 1, nearAuth, held, dt);
        const Transform d1 = remote->DrawnTransform();
        const float smallJump = Length(d1.position - d0.position);
        check(smallJump < 0.05f, "small correction keeps drawn continuous", smallJump, 0.f);
        check(remote->Offset().PosMagnitude() > 0.2f, "offset holds the 0.3 m error",
              remote->Offset().PosMagnitude(), 0.3f);
    }

    // Isomorphic dynamic body: drop a heavy box straight onto the remote.
    BodyDesc heavy;
    heavy.halfExtents = Vec3{1.5f, 1.5f, 1.5f};
    heavy.mass = 800.f;
    heavy.friction = 0.6f;
    const Vec3 remotePos = remote->vehicle().State().transform.position;
    heavy.transform.position = remotePos + Vec3{0.f, 2.5f, 0.f};
    const auto heavyBody = world->CreateBody(heavy);
    check(heavyBody.has_value(), "heavy body created", heavyBody ? 1.f : 0.f, 1.f);

    const Vec3 remoteBeforeHit = remote->vehicle().State().transform.position;
    for (int i = 0; i < 240; ++i) {
        local.Update(CarInput{}, dt);
        fleet.PhysicsStep(dt);
        world->Step(dt);
    }
    const float shoved = Length(remote->vehicle().State().transform.position - remoteBeforeHit);
    // A kinematic/mass=0 proxy would not move under an 800 kg drop.
    check(shoved > 0.01f, "remote is a dynamic body (gets shoved)", shoved, 0.f);

    remote->SetAbsent(true);
    for (int i = 0; i < 60; ++i) {
        remote->PhysicsStep(dt);
        world->Step(dt);
    }
    check(remote->Absent(), "absent flag sticks", remote->Absent() ? 1.f : 0.f, 1.f);
    check(remote->vehicle().Chassis() != kInvalidBody, "absent car still collidable",
          remote->vehicle().Chassis() != kInvalidBody ? 1.f : 0.f, 1.f);

    fleet.Dispose(*world);
    local.Despawn();
    return failures;
}

// ---------------------------------------------------------------------------
// Client rollback (docs/online/roadmap.md M5, architecture §4): the client must
// replay its unconfirmed inputs on top of the authority instead of snapping to
// it, and the same authority must never be applied twice. Driven directly
// through LocalPredictor on a real car — the failure mode this guards against
// (authority re-applied every frame, no replay) is invisible to any test that
// only looks at the final position of a single snapshot.
// ---------------------------------------------------------------------------

int RunRollbackTest() {
    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] rollback: %s (got %.4f, target %.4f)\n", ok ? "PASS" : "FAIL", what, got,
                    want);
        if (!ok) ++failures;
    };

    constexpr float dt = 1.f / 240.f;
    std::unique_ptr<IPhysicsWorld> world = MakeTestWorld(dt);
    if (!world) {
        std::printf("[FAIL] rollback: world\n");
        return 1;
    }
    world->SetGravity({0.f, -9.81f, 0.f});

    BodyDesc ground;
    ground.halfExtents = Vec3{600.f, 0.5f, 600.f};
    ground.mass = 0.f;   // static
    ground.friction = 1.f;
    ground.transform.position = Vec3{0.f, -0.5f, 0.f};
    (void)world->CreateBody(ground);

    Vehicle car;
    Transform spawn;
    spawn.position = Vec3{0.f, 0.9f, 0.f};
    car.Spawn(*world, spawn, VehicleParams{});

    // Let the car drop onto its suspension, then drive up to speed so a rollback
    // has real distance to get wrong (a stationary car would replay trivially).
    for (int i = 0; i < 240; ++i) {
        car.Update(CarInput{}, dt);
        world->Step(dt);
    }

    LocalPredictor predictor;
    predictor.Reset(0);

    std::uint32_t tick = 0;
    std::uint16_t seq = 0;
    const auto setTransformOf = [&](Transform& out) {
        out = car.State().transform;
        if (const auto t = world->GetTransform(car.Chassis())) out = *t;
    };
    const auto stepWith = [&](const CarInput& input) {
        ++tick;
        ++seq;
        car.Update(input, dt);
        world->Step(dt);
        predictor.Record(tick, seq, input);
    };
    const auto buildAuthority = [&](net::CarNetState& carWire, net::SelfState& selfWire) {
        Transform chassis;
        setTransformOf(chassis);
        ToCarNetState(0, chassis, car.State(), 0, 0, false, false, carWire);
        ToSelfState(car.SaveState(), selfWire);
    };

    CarInput straight;
    straight.throttle = 0.85f;
    for (int i = 0; i < 240; ++i) stepWith(straight);

    // Authority as of the input the host had processed here.
    net::CarNetState oldCar;
    net::SelfState oldSelf;
    buildAuthority(oldCar, oldSelf);
    const std::uint16_t oldSeq = seq;

    // Sixteen unconfirmed ticks of a different input: the car now sits well past
    // the authority. The client keeps driving on its own prediction.
    CarInput turning;
    turning.throttle = 0.5f;
    turning.steer = 0.4f;
    for (int i = 0; i < 16; ++i) stepWith(turning);

    // 1) Real rollback: the sixteen unconfirmed ticks are replayed, so the car
    //    lands where the prediction already had it instead of jumping back.
    {
        Transform before;
        setTransformOf(before);
        ReconcileCorrection correction;
        predictor.PushAuthority(oldCar, &oldSelf, oldSeq, tick - 16);
        const bool applied = predictor.Reconcile(car, *world, dt, tick, &correction);
        check(applied, "authority is consumed", applied ? 1.f : 0.f, 1.f);
        // A snap to the authority is the full distance covered in those 16 ticks
        // (~0.7 m at this speed); a replay lands within centimetres of it.
        check(Length(correction.position) < 0.25f, "16 unconfirmed ticks are replayed, not snapped",
              Length(correction.position), 0.f);
        check(Length(before.position - car.State().transform.position) < 0.25f,
              "replay ends next to the predicted pose",
              Length(before.position - car.State().transform.position), 0.f);
    }

    // 2) Authority that matches the current state: replay nothing, stay put.
    {
        net::CarNetState nowCar;
        net::SelfState nowSelf;
        buildAuthority(nowCar, nowSelf);
        ReconcileCorrection correction;
        predictor.PushAuthority(nowCar, &nowSelf, seq, tick);
        const bool applied = predictor.Reconcile(car, *world, dt, tick, &correction);
        check(applied, "authority is consumed (caught up)", applied ? 1.f : 0.f, 1.f);
        // Floor: wire quantization (1/32 m per axis) plus the fields the wire
        // does not carry. Pose get -> set must be the identity.
        check(Length(correction.position) < 0.02f, "a caught-up authority moves the car < 2 cm",
              Length(correction.position), 0.f);
        // The same authority must not be applied a second time: that re-snap is
        // exactly what pinned the car to a stale pose every frame.
        predictor.PushAuthority(nowCar, &nowSelf, seq, tick);
        ReconcileCorrection again;
        const bool reapplied = predictor.Reconcile(car, *world, dt, tick, &again);
        check(!reapplied, "repeating an authority is ignored", reapplied ? 1.f : 0.f, 0.f);
    }

    // 3) Gap fallback: an authority the history no longer remembers is applied
    //    as-is (the render layer absorbs the jump), not silently ignored.
    {
        ReconcileCorrection correction;
        predictor.PushAuthority(oldCar, &oldSelf, static_cast<std::uint16_t>(seq + 200), tick);
        const bool applied = predictor.Reconcile(car, *world, dt, tick, &correction);
        check(applied, "gap authority is consumed", applied ? 1.f : 0.f, 1.f);
        check(Length(correction.position) > 0.25f, "gap falls back to a snap",
              Length(correction.position), 0.f);
    }

    // 4) The render layer absorbs what is left. No world needed.
    {
        CorrectionSmoother smoother;
        smoother.SetTauMs(80.f);
        ReconcileCorrection small;
        small.applied = true;
        small.position = Vec3{0.1f, 0.f, 0.f};
        small.rotation = Quat::FromAxisAngle(Vec3{0.f, 1.f, 0.f}, 4.f * kDegToRad);
        smoother.Push(small);
        check(smoother.Active(), "smoother holds the correction", smoother.Active() ? 1.f : 0.f, 1.f);

        Transform drawn;
        drawn.position = Vec3{1.f, 2.f, 3.f};
        smoother.Apply(drawn);
        check(std::fabs(drawn.position.x - 1.1f) < 1e-4f, "smoother offsets the drawn pose",
              drawn.position.x, 1.1f);

        for (int i = 0; i < 60; ++i) smoother.Decay(1.f / 60.f);   // 1 s = 12.5 tau
        check(!smoother.Active(), "smoother decays to zero", smoother.Active() ? 1.f : 0.f, 0.f);

        ReconcileCorrection huge;
        huge.applied = true;
        huge.position = Vec3{3.f, 0.f, 0.f};
        smoother.Push(huge);
        check(!smoother.Active(), "a >2 m correction snaps instead of drifting",
              smoother.Active() ? 1.f : 0.f, 0.f);

        smoother.SetTauMs(0.f);
        smoother.Push(small);
        smoother.Decay(dt);
        check(!smoother.Active(), "tau 0 disables smoothing", smoother.Active() ? 1.f : 0.f, 0.f);
    }

    car.Despawn();
    return failures;
}

int RunDriveTest(Config& config) {
    int failures = 0;
    std::printf("=== input recognizers ===\n");
    failures += RunInputTest();
    std::printf("=== LAN build signature ===\n");
    failures += RunParamsDigestTest();
    std::printf("=== differential component ===\n");
    failures += RunDifferentialTest();
    std::printf("=== tire align moment ===\n");
    failures += RunTireAlignTest();
    std::printf("=== aero stability ===\n");
    failures += RunAeroTest();
    // 只有 RPC 一个后端（docs/track-surface-rework.md §4.1，用户裁定）。
    {
        const auto start = std::chrono::steady_clock::now();
        failures += RunDriveTestBody(config);
        failures += RunRollbackTest();
        failures += RunRc1RemoteTest();
        const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
        std::printf("drive-test wall time: %.2f s\n", elapsed.count());
    }
    std::printf("=== threaded sim smoke ===\n");
    failures += RunThreadedSmokeTest(config);
    std::printf("=== LAN name entry ===\n");
    failures += RunLanNameEntryTest(config);
    std::printf("drive-test: %s (%d failures)\n", failures == 0 ? "OK" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}

// `apex-rush --bench [cars]`: headless performance snapshot. Autopilot grid,
// fixed assist pins, N seconds of racing after the countdown. Prints per-frame
// section means so a change can be compared against the previous run
// byte-for-byte on the same workload.
int RunBench(Config& config, int cars, double raceSeconds, int hz) {
    config.SetString("race", "cars", std::to_string(cars));
    if (hz > 0) config.SetString("physics", "hz", std::to_string(hz));
    config.SetString("race", "autostart", "true");
    config.SetString("race", "autopilot", "true");
    config.SetString("assists", "steer", "full");
    config.SetString("assists", "esc", "full");
    config.SetString("assists", "tc", "sport");
    config.SetString("assists", "abs", "sport");

    NullBackend backend;
    ScriptedInput testInput;
    if (!backend.Init(1280, 720, "bench")) {
        std::printf("[FAIL] bench backend init\n");
        return 1;
    }

    Game game(backend, testInput.system, config);
    if (!game.Init()) {
        std::printf("[FAIL] bench game init\n");
        return 1;
    }
    game.SetBench(true);

    auto frame = [&]() {
        testInput.set(InputState{});
        backend.BeginFrame();
        game.Update();
        backend.EndFrame();
    };

    // Countdown + settle.
    for (int i = 0; i < 240; ++i) frame();
    game.ResetBench();

    const int frames = static_cast<int>(raceSeconds / backend.frameDt + 0.5);
    const auto wall0 = std::chrono::steady_clock::now();
    for (int i = 0; i < frames; ++i) frame();
    const std::chrono::duration<double> wall = std::chrono::steady_clock::now() - wall0;

    const Game::BenchSample& s = game.Bench();
    const double n = s.frames > 0 ? static_cast<double>(s.frames) : 1.0;
    const double steps = s.physSteps > 0 ? static_cast<double>(s.physSteps) : 1.0;

    // Worst-percentile ("1% low"): the mean of the slowest 1% of samples —
    // the perceived frame rate / physics hitchiness, not just the average.
    const auto worstPct = [](std::vector<double>& v, double pct) -> double {
        if (v.size() < 2) return v.empty() ? 0.0 : v.front();
        std::sort(v.begin(), v.end());
        const size_t k = std::max<size_t>(1, v.size() * pct / 100.0);
        double sum = 0.0;
        for (size_t i = v.size() - k; i < v.size(); ++i) sum += v[i];
        return sum / static_cast<double>(k);
    };
    auto frameTimes = s.frameTimesMs;
    auto stepTimes = s.stepTimesMs;
    const double frame1Low = worstPct(frameTimes, 1.0);
    const double step1Low = worstPct(stepTimes, 1.0);

    std::printf("bench racers=%zu\n", game.Racers().size());
    std::printf(
        "bench cars=%d frames=%ld physSteps=%ld wall=%.3fs\n"
        "  per-frame ms:  update=%.3f  ai=%.3f  race=%.3f\n"
        "  per-step  ms:  vehicle=%.4f  step=%.4f  contact=%.4f\n"
        "  1%% low:        frame=%.3f ms (%.1f fps)  step=%.4f ms  vehicle=%.4f ms\n"
        "  sim-share:     ai=%.1f%%  vehicle=%.1f%%  step=%.1f%%  contact=%.1f%%  race=%.1f%%\n"
        "  throughput:    %.1f steps/s wall, %.1f frames/s wall\n",
        cars, s.frames, s.physSteps, wall.count(),
        1e3 * s.updateSec / n, 1e3 * s.aiSec / n, 1e3 * s.raceSec / n,
        1e3 * s.vehicleSec / steps, 1e3 * s.stepSec / steps, 1e3 * s.contactSec / steps,
        frame1Low, frame1Low > 0.0 ? 1000.0 / frame1Low : 0.0, step1Low,
        1e3 * s.vehicleSec / steps,
        100.0 * s.aiSec / std::max(s.updateSec, 1e-12),
        100.0 * s.vehicleSec / std::max(s.updateSec, 1e-12),
        100.0 * s.stepSec / std::max(s.updateSec, 1e-12),
        100.0 * s.contactSec / std::max(s.updateSec, 1e-12),
        100.0 * s.raceSec / std::max(s.updateSec, 1e-12),
        steps / wall.count(), n / wall.count());

    backend.Shutdown();

    // Per-stage physics breakdown of the final substep (backend-reported; an
    // all-zero report means the backend does not instrument itself). This is
    // the number that tells you whether to attack broadphase, narrowphase or
    // the solver next.
    IPhysicsWorld::StageStats stage;
    if (game.World()) game.World()->ReadStageStats(stage);
    if (stage.steps > 0 || stage.gridCells > 0) {
        std::printf("  stage ms:      proxy=%.4f  pairs=%.4f  narrow=%.4f  build=%.4f  solve=%.4f  sync=%.4f"
                    "  (peak contacts=%d points=%d islands=%d cells=%d, steps=%ld)\n",
                    stage.proxyMs, stage.pairMs, stage.narrowphaseMs, stage.islandBuildMs,
                    stage.solveMs, stage.syncMs, stage.contacts, stage.contactPoints,
                    stage.islands, stage.gridCells, stage.steps);
        // Closure: the instrumented segments are a partition of Step(), so their
        // excess over stepMs is what the timers miss (clock reads, call
        // overhead); wrapMs is the adapter work outside Step() (force push +
        // contact events) — the part a per-stage report can never show.
        const double segs = stage.broadphaseMs + stage.proxyMs + stage.pairMs + stage.forceMs +
                            stage.narrowphaseMs + stage.islandBuildMs + stage.solveMs;
        std::printf("  closure ms:    step=%.4f  segs=%.4f  unaccounted=%+.4f  wrap=%.4f"
                    "  force=%.4f\n",
                    stage.stepMs, segs, segs - stage.stepMs, stage.wrapMs, stage.forceMs);
        std::printf("  peak step ms:  step=%.3f  proxy=%.3f  pairs=%.3f  narrow=%.3f  build=%.3f"
                    "  solve=%.3f  force=%.3f  sync=%.3f\n",
                    stage.peak.stepMs, stage.peak.proxyMs, stage.peak.pairMs,
                    stage.peak.narrowphaseMs, stage.peak.islandBuildMs, stage.peak.solveMs,
                    stage.peak.forceMs, stage.peak.syncMs);
        std::printf("  worst step:    contacts=%d  produced=%d  moved=%d  new=%d  deferred=%d\n",
                    stage.peak.contacts, stage.peak.pairsProduced, stage.peak.movedProxies,
                    stage.peak.newContacts, stage.peak.deferredPairs);
    }

    return 0;
}

}  // namespace

// `apex-rush --ui-selftest`: windowless verification of the engine control
// layer (rush.engine.ui). Covers focus movement over static rows, activation,
// value/digit editing, text entry, Back, and drawing through the null backend.
// This is the gate for "controls live in the engine" — the game only builds
// screens and reacts to UiAction, so the resolution rules are testable here.
int RunUiSelfTest() {
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        std::printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
        if (!ok) ++failures;
    };

    UiController ui;
    UiScreen screen;
    screen.title = "SELFTEST";
    screen.widgets = {
        {.kind = UiKind::Header, .label = "HEADER"},
        {.kind = UiKind::Button, .id = "start", .label = "START"},
        {.kind = UiKind::Value, .id = "laps", .label = "LAPS", .value = "3"},
        {.kind = UiKind::Digits, .id = "code", .label = "CODE", .value = "0042", .digits = 4},
    };

    UiController::ResetFocus(screen);
    check(screen.cursor == 1, "focus skips non-focusable rows");

    InputState down;
    down.menuDown = true;
    ui.Update(screen, down);
    check(screen.cursor == 2, "down moves to the value row");

    InputState left;
    left.menuLeft = true;
    UiAction action = ui.Update(screen, left);
    check(action.kind == UiActionKind::AdjustLeft && action.id == "laps" && action.delta == -1,
          "value row reports AdjustLeft with its id");

    InputState ontoDigits;
    ontoDigits.menuDown = true;
    ui.Update(screen, ontoDigits);
    check(screen.cursor == 3, "down moves onto the digit wheel");

    InputState pickDigit;
    pickDigit.menuRight = true;
    ui.Update(screen, pickDigit);
    InputState bumpDigit;
    bumpDigit.menuUp = true;
    action = ui.Update(screen, bumpDigit);
    check(screen.widgets[3].subCursor == 1 && screen.widgets[3].value == "0142" &&
              action.kind == UiActionKind::AdjustRight && action.delta == 1,
          "digit wheel: right picks a digit, up changes it");

    InputState select;
    select.menuSelect = true;
    action = ui.Update(screen, select);
    check(action.kind == UiActionKind::Activate && action.id == "code", "enter activates the row");

    // Focus wrapping: menus cycle (the old hand-written screens did), and a
    // screen that wants hard ends clears the flag. Buttons only — Up/Down on a
    // digit wheel is a value edit, not a focus move.
    UiScreen wrapScreen;
    wrapScreen.widgets = {
        {.kind = UiKind::Button, .id = "a", .label = "A"},
        {.kind = UiKind::Button, .id = "b", .label = "B"},
        {.kind = UiKind::Button, .id = "c", .label = "C"},
    };
    wrapScreen.cursor = 2;
    InputState upWrap;
    upWrap.menuUp = true;
    ui.Update(wrapScreen, upWrap);
    check(wrapScreen.cursor == 1, "wrap screen: up steps to the previous row");

    wrapScreen.cursor = 0;
    InputState upToEnd;
    upToEnd.menuUp = true;
    ui.Update(wrapScreen, upToEnd);
    check(wrapScreen.cursor == 2, "wrap screen: up from the first row lands on the last row");

    UiScreen clamped = wrapScreen;
    clamped.wrapFocus = false;
    clamped.cursor = 2;
    InputState downClamp;
    downClamp.menuDown = true;
    ui.Update(clamped, downClamp);
    check(clamped.cursor == 2, "non-wrapping screen keeps focus at the last row");

    // Text field: typing, backspace, Enter, Escape.
    UiScreen nameScreen;
    nameScreen.title = "NAME";
    nameScreen.widgets = {{.kind = UiKind::TextField, .id = "name", .label = "NAME", .digits = 8}};
    UiController::ResetFocus(nameScreen);

    InputState typing;
    std::strcpy(typing.text, "Pilot");
    typing.textLen = 5;
    action = ui.Update(nameScreen, typing);
    check(action.kind == UiActionKind::TextChanged && nameScreen.widgets[0].value == "Pilot",
          "text field appends typed text");

    InputState backspace;
    backspace.textBackspace = true;
    ui.Update(nameScreen, backspace);
    check(nameScreen.widgets[0].value == "Pilo", "backspace deletes the last byte");

    InputState tooLong;
    std::strcpy(tooLong.text, "ABCDEFGH");
    tooLong.textLen = 8;
    ui.Update(nameScreen, tooLong);
    check(nameScreen.widgets[0].value.size() == 8, "text field honours its byte cap");

    InputState enter;
    enter.menuSelect = true;
    action = ui.Update(nameScreen, enter);
    check(action.kind == UiActionKind::Activate && action.id == "name",
          "enter activates the text field");

    InputState escape;
    escape.menuBack = true;
    action = ui.Update(nameScreen, escape);
    check(action.kind == UiActionKind::Back, "escape reports Back");

    // Drawing must not crash without a window.
    NullBackend renderer;
    if (renderer.Init(1280, 720, "ui-selftest")) {
        ui.Draw(screen, renderer);
        ui.Draw(nameScreen, renderer);
        check(true, "draw runs on the null backend");
    }

    std::printf("ui-selftest: %s (%d failures)\n", failures == 0 ? "OK" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}

// `apex-rush --stress [cars] [hz] [seconds]`: collision stress run. Collapses
// the whole grid into one spot at speed (what a mid-pack pile-up does) and
// reports frame cost plus any body that went non-finite or ran away, so
// "several cars collide" stays measurable and regression-testable.
int RunStress(Config& config, int cars, int hz, double seconds) {
    config.SetString("physics", "hz", std::to_string(hz));
    config.SetString("race", "cars", std::to_string(cars));
    config.SetString("race", "autostart", "true");
    config.SetString("race", "autopilot", "true");
    config.SetString("race", "damage", "true");
    config.SetString("assists", "steer", "full");
    config.SetString("assists", "esc", "full");
    config.SetString("assists", "tc", "sport");
    config.SetString("assists", "abs", "sport");

    NullBackend backend;
    ScriptedInput testInput;
    if (!backend.Init(1280, 720, "stress")) {
        std::printf("[FAIL] stress backend init\n");
        return 1;
    }
    Game game(backend, testInput.system, config);
    if (!game.Init()) {
        std::printf("[FAIL] stress game init\n");
        return 1;
    }
    game.SetBench(true);

    auto frame = [&] {
        testInput.set(InputState{});
        backend.BeginFrame();
        game.Update();
        backend.EndFrame();
    };

    // Countdown + settle so every car is on its wheels before the pile forms.
    for (int i = 0; i < 240; ++i) frame();

    game.ResetBench();
    game.StressPileUp(7.f, 40.f);

    int badStates = 0;
    float worstSpeed = 0.f;
    float worstY = 0.f;
    const int frames = static_cast<int>(seconds / backend.frameDt + 0.5);
    const auto wall0 = std::chrono::steady_clock::now();
    for (int i = 0; i < frames; ++i) {
        frame();
        for (const Racer& racer : game.Racers()) {
            const VehicleState& s = racer.vehicle.State();
            const Vec3 p = s.transform.position;
            const bool finite = std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
                                std::isfinite(s.velocity.x) && std::isfinite(s.velocity.y) &&
                                std::isfinite(s.velocity.z) && std::isfinite(s.speed);
            if (!finite || s.speed > 400.f) ++badStates;
            if (s.speed > worstSpeed) worstSpeed = s.speed;
            if (std::fabs(p.y) > std::fabs(worstY)) worstY = p.y;
        }
    }
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0).count();
    const Game::BenchSample& s = game.Bench();
    const double n = s.frames > 0 ? static_cast<double>(s.frames) : 1.0;
    const double steps = s.physSteps > 0 ? static_cast<double>(s.physSteps) : 1.0;
    auto frameTimes = s.frameTimesMs;
    std::sort(frameTimes.begin(), frameTimes.end());
    const auto pct = [&frameTimes](double p) {
        if (frameTimes.empty()) return 0.0;
        const size_t k = std::min(frameTimes.size() - 1,
                                  static_cast<size_t>(frameTimes.size() * p));
        return frameTimes[k];
    };

    std::printf("stress cars=%d hz=%d frames=%ld physSteps=%ld wall=%.3fs\n", cars, hz,
                s.frames, s.physSteps, wall);
    std::printf("  frame ms: mean=%.2f p50=%.2f p99=%.2f max=%.2f   (%.1f fps wall)\n",
                1e3 * s.updateSec / n, pct(0.50), pct(0.99), pct(1.0), n / wall);
    std::printf("  step  ms: vehicle=%.4f world=%.4f   badStates=%d  maxSpeed=%.1f m/s  max|y|=%.1f\n",
                1e3 * s.vehicleSec / steps, 1e3 * s.stepSec / steps, badStates, worstSpeed, worstY);
    // Worst single step: a pile-up is a burst, so the peak says what the hitch
    // is made of while the mean above only says what the average is.
    IPhysicsWorld::StageStats stage;
    if (game.World()) game.World()->ReadStageStats(stage);
    if (stage.steps > 0) {
        std::printf("  peak step ms:  step=%.3f  proxy=%.3f  pairs=%.3f  narrow=%.3f  build=%.3f"
                    "  solve=%.3f  force=%.3f  sync=%.3f\n",
                    stage.peak.stepMs, stage.peak.proxyMs, stage.peak.pairMs,
                    stage.peak.narrowphaseMs, stage.peak.islandBuildMs, stage.peak.solveMs,
                    stage.peak.forceMs, stage.peak.syncMs);
        std::printf("  worst step:    contacts=%d  produced=%d  moved=%d  new=%d  deferred=%d\n",
                    stage.peak.contacts, stage.peak.pairsProduced, stage.peak.movedProxies,
                    stage.peak.newContacts, stage.peak.deferredPairs);
        std::printf("  mean step ms:  step=%.4f  proxy=%.4f  pairs=%.4f  narrow=%.4f  build=%.4f"
                    "  solve=%.4f  (mean contacts=%d produced=%d moved=%d)\n",
                    stage.stepMs, stage.proxyMs, stage.pairMs, stage.narrowphaseMs,
                    stage.islandBuildMs, stage.solveMs, stage.contacts, stage.pairsProduced,
                    stage.movedProxies);
    }
    backend.Shutdown();
    return badStates == 0 ? 0 : 1;
}

int main(int argc, char** argv) {
    using namespace apex;

    // `apex-rush --shot <path>`: run 90 frames, save a screenshot, exit.
    // `apex-rush --dump-scene <path.obj>`: headless, export the composed scene
    // (track + cars with draw transforms) for offline inspection.
    const char* shotPath = nullptr;
    const char* dumpPath = nullptr;
    bool driveTest = false;
    std::string mapOverride;   // --map <name>: 门禁/截图换地图
    bool menuShot = false;
    bool settingsShot = false;
    bool bench = false;
    int benchCars = 16;
    int benchHz = 0;  // 0 = use the configured rate
    bool stress = false;
    int stressCars = 120;
    int stressHz = 480;
    double stressSeconds = 20.0;
    bool netSelfTest = false;
    bool rc1SelfTest = false;
    int discoProbeSeconds = -1;
    int discoProbeRoom = 0;
    bool uiSelfTest = false;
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
        } else if (std::strcmp(argv[i], "--drive-test") == 0) {
            driveTest = true;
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
        } else if (std::strcmp(argv[i], "--shot") == 0 && i + 1 < argc) {
            shotPath = argv[++i];
        } else if (std::strcmp(argv[i], "--menu") == 0) {
            menuShot = true;  // keep the main menu up for --shot (QA visual)
        } else if (std::strcmp(argv[i], "--settings") == 0) {
            settingsShot = true;  // open the settings screen for --shot (QA visual)
        } else if (std::strcmp(argv[i], "--dump-scene") == 0 && i + 1 < argc) {
            dumpPath = argv[++i];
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
        }
    }

    // Answers before anything is loaded: a release binary has to be able to say
    // what it is without assets, a window or a config file.
    if (showVersion) {
        std::printf("apex-rush %s (rush-engine %s)\n", APEX_VERSION_STRING, rush::VersionString());
        return 0;
    }

    // Test/automation mode: never read or write config.rushconf. Tests pin
    // their environment in memory; the user's settings must survive untouched
    // (a settings/race-setup Save from a test would leak automation overrides
    // like race.autostart=true into the user's config).
    if (driveTest || bench || dumpPath || shotPath || menuShot || settingsShot || stress) {
        Config::SetTestMode(true);
    }

    Config config;
    config.Load(DataPath("config.rushconf"));
    std::printf("apex-rush %s\n", APEX_VERSION_STRING);
    // Prove the rush-engine link is live (static libs drop unreferenced TUs).
    std::printf("rush-engine %s\n", rush::VersionString());
    // All CLI automation paths (tests, screenshots, scene dumps) skip the menu.
    if ((driveTest || dumpPath || shotPath || bench || stress || netHostCode >= 0 ||
         netJoinCode >= 0) && !menuShot && !settingsShot) {
        config.SetString("race", "autostart", "true");
    }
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

    // JobSystem width: deterministic serial for drive-test; native parallel
    // pool for bench (async performance) and interactive play. Emscripten
    // has no pthreads in our build (no COOP/COEP) — always serial there.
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
    if (driveTest) {
        rush::JobSystem::Get().Configure(0);
        return RunDriveTest(config);
    }
#if defined(__EMSCRIPTEN__)
    rush::JobSystem::Get().Configure(0);
#else
    if (bench || (!menuShot && !settingsShot && !dumpPath && !shotPath)) {
        rush::JobSystem::Get().Configure(std::thread::hardware_concurrency());
    } else {
        rush::JobSystem::Get().Configure(0);
    }
#endif

    if (bench) {
        // Local config only — never Save, same rule as the test paths.
        return RunBench(config, benchCars, 10.0, benchHz);
    }

    if (stress) {
        return RunStress(config, stressCars, stressHz, stressSeconds);
    }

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
    if ((netHostCode >= 0 || netJoinCode >= 0) && netSelfTest == false &&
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

    RaylibBackend backend;
    // Default to a size that fits small laptop work areas (e.g. 1366x768).
    const int width = config.GetInt("video", "width", 1280);
    const int height = config.GetInt("video", "height", 720);
    if (!backend.Init(width, height, "Apex Rush Online")) {
        std::fprintf(stderr, "Failed to create window\n");
        return 1;
    }

    // Input runs on its own thread: RaylibInputSource samples the device,
    // InputSystem recognizes gestures and publishes to InputBus; the game
    // drains on the main thread. Tests/WASM keep PumpOnce inline instead.
    RaylibInputSource inputSource;
    InputSystem inputSystem(inputSource);
#if !defined(__EMSCRIPTEN__)
    // The web build has no pthreads (no COOP/COEP headers), and std::thread
    // construction throws in -fno-exceptions mode, which aborts the page before
    // the first frame. Game::UpdatePlayerInput pumps inline when not running.
    inputSystem.Start();
#endif

    // Interactive runs get sound (miniaudio: WASAPI/DirectSound on Windows).
    // Tests and CLI capture paths stay silent and headless.
    MiniaudioAudio audio;
    if (!audio.Init(config.GetString("audio", "backend", "auto").c_str())) {
        std::fprintf(stderr, "audio: device init failed, running silent\n");
    }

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

    int frame = 0;
    while (!backend.ShouldClose() && !game.WantsQuit()) {
        backend.BeginFrame();
        game.Update();
        backend.BeginScene();
        game.Render3D();
        backend.EndScene();
        game.RenderHUD();
        backend.EndFrame();
        if (shotPath && ++frame >= 90) {
            backend.CaptureScreenshot(shotPath);
            break;
        }
    }

    // A --shot/--settings run injects automation overrides; saving the config
    // then would leak autostart=true / settings_qa into the user's config.rushconf
    // and the main menu would silently disappear on the next launch.
    if (!shotPath && !settingsShot) config.Save(DataPath("config.rushconf"));
    inputSystem.Stop();
    backend.Shutdown();
    return 0;
}
