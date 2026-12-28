// Network suites: LAN build signature, name entry, RC1 remotes, client rollback.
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

}  // namespace apex::tests
