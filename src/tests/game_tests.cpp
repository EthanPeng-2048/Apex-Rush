// Game-level suites: AI, grid identity, the drive-test aggregate, threaded smoke,
// --bench and --stress workloads.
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
#include <rush/core/LatestMailbox.h>

import rush.engine.core;

#include "audio/MiniaudioAudio.h"
#include "game/Game.h"
#include "game/PlayerControls.h"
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

    check(playerParams.controls.steerTauWindBase > aiParams.controls.steerTauWindBase,
          "keyboard: human rack calibration active", playerParams.controls.steerTauWindBase, 0.2f);

    for (const char* season : {"2025", "2026"}) {
        const VehicleParams car = VehicleParamsForSeason(season, VehicleParams{});
        for (int hz : {120, 240, 480}) {
            CarFrame frame{};
            frame.dt = 1.f / hz;
            auto tuning = car.controls;
            TunePlayerControls(tuning, frame.dt);
            tuning.steerLevel = AssistLevel::Off;
            DriverControls controls;
            controls.Init(tuning);
            CarInput keys{};
            keys.steer = keys.throttle = 1.f;
            auto advance = [&](int ticks) {
                while (--ticks > 0) controls.Process(keys, frame, car);
                return controls.Process(keys, frame, car);
            };
            const auto tap = advance(hz / 20);
            const float lowLock = SteerEnvelopeDeg(car, 0.f) * kDegToRad;
            const float fraction = -tap.steer / lowLock;
            check(fraction > 0.20f && fraction <= 0.251f,
                  "keyboard: 50ms parking tap", fraction, 0.25f);
            check(tap.throttle > 0.3f && tap.throttle < 0.4f,
                  "keyboard: 50ms throttle blip", tap.throttle, 0.37f);
            const auto held = advance(hz / 5);
            check(std::fabs(held.throttle - 0.9f) < 1e-4f &&
                      std::fabs(held.steer + lowLock) < 1e-5f,
                  "keyboard: full rack and 90% throttle at 250ms", held.throttle, 0.9f);
            keys = {};
            keys.brake = 1.f;
            const auto lift = advance(hz / 8);
            check(std::fabs(lift.brake - 0.9f) < 1e-4f && lift.steer == 0.f &&
                      lift.throttle < 0.3f, "keyboard: lift and brake", lift.brake, 0.9f);

            frame.speed = frame.forwardSpeed = 70.f;
            const float lock = SteerEnvelopeDeg(car, frame.speed) * kDegToRad;
            keys = {};
            keys.steer = 1.f;
            const float fast = -advance(hz / 20).steer / lock;
            check(lock < lowLock && fast > 0.12f && fast < 0.16f,
                  "keyboard: 50ms high speed tap", fast, 0.14f);
            const auto full = advance(hz / 2);
            keys.steer = -1.f;
            const float reverse = advance(hz / 8).steer / lock;
            check(std::fabs(full.steer + lock) < 1e-5f && reverse > 0.f && reverse < 0.1f,
                  "keyboard: full lock then reverse through centre", reverse, 0.056f);
        }
    }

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

// player car with scripted input and asserts acceleration, braking, steering
// and reverse. Exits 0 on success, 1 on failure. No window is created, so it
// runs on locked sessions and in CI.
// Grid identity: every car must stand on its own grid box, before and after the
// Enter restart (the restart used to send the whole AI field to slot 1), and the
// boxes must stay far enough apart that the field does not spawn overlapping.
int RunGridResetTest(Config& base) {
    Config config = base;
    config.SetString("race", "cars", "6");
    config.SetString("race", "laps", "1");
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
    auto pedal = [&](bool left, bool right, float x) {
        auto& pointer = testInput.source.scripted;
        pointer.mouseX = x;
        pointer.mouseButtons[0] = left;
        pointer.mouseButtons[1] = right;
        backend.BeginFrame();
        game.Update();
        backend.EndFrame();
        return game.LocalRacer().input;
    };
    const auto gas = pedal(true, false, 960.f);
    const auto brake = pedal(false, true, 320.f);
    const auto coast = pedal(false, false, 320.f);
    check(gas.throttle == 1 && gas.steer == .5f && brake.brake == 1 && brake.steer == -.5f
          && coast.steer == 0 && coast.brake == 0, "mouse pedals, steering and release", gas.steer, .5f);
    InputState throttle;
    throttle.throttle = 1.f;
    run(2.f, throttle);
    const auto& launched = game.LocalRacer();
    check(launched.winding == 0 && !launched.lap && !launched.finished &&
          launched.bestLapTime == 0 && launched.lastLapTime == 0,
          "launch crosses line without setting a lap time", launched.bestLapTime, 0.f);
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

    {
        struct Sample { int axis = 0; bool edge = false; };
        rush::engine::LatestMailbox<Sample> mailbox;
        Sample sample;
        mailbox.publish([](Sample& s) { s = {1, true}; });
        mailbox.publish([](Sample& s) { s.axis = 2; });
        check(mailbox.consume(sample) && sample.axis == 2 && sample.edge,
              "input: coalesce axes and preserve edge", 0, 0);
        check(!mailbox.consume(sample), "input: no duplicate read", 0, 0);
        mailbox.publish([](Sample& s) { s.axis = 3; });
        check(mailbox.consume(sample) && !sample.edge, "input: edge cleared", 0, 0);
    }
    {
        DriverControls controls;
        DriverControlsParams tuning{};
        tuning.steerLevel = AssistLevel::Off;
        controls.Init(tuning);
        VehicleParams vehicle{};
        CarFrame frame{};
        frame.speed = frame.forwardSpeed = 50.f;
        CarInput raw{};
        raw.steer = 1.f;
        frame.dt = tuning.steerTauWindMax;
        const float lock = controls.Process(raw, frame, vehicle).steer;
        raw.steer = -1.f;
        frame.dt = tuning.steerTauUnwind;
        const float centred = controls.Process(raw, frame, vehicle).steer;
        check(lock < 0 && std::fabs(centred) < 1e-6f,
              "steering: reversal reaches centre at release time", centred, 0);
    }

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

    // 5e2) 车数据接线：静态轴荷比与滚阻（assets/cars/*.csv 的 drive_share /
    //      rolling_resistance 以前被丢弃，启动每次打 [car-data] WARN）。
    {
        std::unique_ptr<IPhysicsWorld> loadWorld = MakeWorld();
        failures += RunStaticLoadShareTest(*loadWorld);
    }
    {
        std::unique_ptr<IPhysicsWorld> rollingWorld = MakeWorld();
        failures += RunRollingResistanceTest(*rollingWorld);
    }
    {
        std::unique_ptr<IPhysicsWorld> holdWorld = MakeWorld();
        failures += RunStandstillHoldTest(*holdWorld);
    }
    {
        std::unique_ptr<IPhysicsWorld> coastWorld = MakeWorld();
        failures += RunCoastNoLockTest(*coastWorld);
    }

    // 5f) 断面连续性：碰撞面必须就是剖面求值出来的那个面。
    {
        std::unique_ptr<IPhysicsWorld> sectionWorld = MakeWorld();
        failures += RunTrackSectionTest(*sectionWorld, config);
        // 折线平滑度指标的判别力自证（AP-09）：合成圆弧 + 合成锯齿走同一个函数。
        failures += RunPolylineExcessSelfProof();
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

    // 5g1) 建筑摆放：props 的贴地足迹不许压在行驶面上（零容差）。
    {
        std::unique_ptr<IPhysicsWorld> propWorld = MakeWorld();
        failures += RunPropPlacementTest(*propWorld, config);
    }

    // 5h) 多层走廊：桥下/桥上互不干扰。
    {
        std::unique_ptr<IPhysicsWorld> stackWorld = MakeWorld();
        failures += RunCorridorStackTest(*stackWorld);
    }

    // 5h1) 计时线语义：越线/圈内弧长/发车格读的是地图的 lap_line，不是 u=0。
    {
        std::unique_ptr<IPhysicsWorld> lapWorld = MakeWorld();
        failures += RunLapLineTest(*lapWorld);
    }

    // 5h2) 本图的计时线和"画出来的那条线"是同一个位置（数据自洽，T25）：
    //      地图声明 lap_line、markings.csv 画棋盘格、StartPosition 排发车格，
    //      三处各自独立。上赛曾经只错了其中一处（整体偏 312 m）却全绿，所以
    //      这里把"它们必须重合"写成门禁。
    {
        const Track& track = game.GetTrack();
        const float total = track.TotalLength();
        const std::string mapName = config.GetString("race", "map", "test_circuit");
        const MapData map = LoadMapData(DataPath("assets/maps"), mapName);
        float checkerErr = -1.f;
        for (const MarkingSegment& m : map.markings) {
            if (m.kind != MarkingKind::Checker || m.corridor != 0 || total <= 0.f) continue;
            const float mid = 0.5f * (m.u0 + m.u1) * total;
            const float err = std::fabs(mid - track.LapLine());
            checkerErr = std::min(err, total - err);   // 跨 0 的画法也算近
        }
        check(track.LapLine() >= 0.f && track.LapLine() < total,
              "laps: the declared lap line is inside the loop", track.LapLine(), total);
        check(checkerErr >= 0.f && checkerErr <= 3.f,
              "laps: the checker band is painted on the lap line", checkerErr, 0.f);
        const float pole = total - track.LapDistance(track.ProjectDistance(track.StartPosition(0)));
        check(pole > 3.f && pole < 20.f, "laps: pole slot is just behind the lap line", pole, 8.f);
        Racer probe;
        probe.ResetTiming(track);
        auto at = [&](float offset) {
            return probe.AdvanceTiming(track, std::fmod(track.LapLine() + total + offset, total));
        };
        check(probe.progress < 0 && !at(1) && probe.lap == 0 && probe.progress >= 0,
              "laps: launch crossing emits no lap or record", probe.lap, 0);
        check(!at(-1) && !at(1) && probe.lap == 0,
              "laps: reverse and re-cross cannot score", probe.lap, 0);
        for (int lap = 1; lap <= 3; ++lap) {
            bool early = false;
            for (int i = 1; i <= 8; ++i) early |= at(total * i / 8.f - 1.f);
            const bool scored = at(1);
            check(!early && scored && probe.lap == lap,
                  "laps: exactly one result per full circuit", probe.lap, lap);
        }
        probe.bestLapTime = 1;
        probe.lapInvalid = true;
        probe.ResetTiming(track);
        check(!at(1) && !probe.lap && !probe.bestLapTime && !probe.lapInvalid,
              "laps: restart clears timing and re-arms start", probe.lap, 0);
    }

    // 5g2) 判罚规则（docs/rules-v3.md §2/§6）：14 条规则 + limits.csv 数据门禁。
    //      每条都自带判别力自证（造违章必须判、造干净必须不判、改门槛必须翻）。
    {
        std::unique_ptr<IPhysicsWorld> rulesWorld = MakeWorld();
        failures += apex::rules::RunRulesLimitsDataTest(*rulesWorld, config);
    }
    {
        std::unique_ptr<IPhysicsWorld> rulesWorld = MakeWorld();
        failures += apex::rules::RunRulesOffTrackTest(*rulesWorld, config);
    }
    {
        std::unique_ptr<IPhysicsWorld> rulesWorld = MakeWorld();
        failures += apex::rules::RunRulesCutTest(*rulesWorld, config);
    }
    {
        std::unique_ptr<IPhysicsWorld> rulesWorld = MakeWorld();
        failures += apex::rules::RunRulesJumpStartTest(*rulesWorld, config);
    }
    {
        std::unique_ptr<IPhysicsWorld> rulesWorld = MakeWorld();
        failures += apex::rules::RunRulesPitSpeedTest(*rulesWorld, config);
    }
    {
        std::unique_ptr<IPhysicsWorld> rulesWorld = MakeWorld();
        failures += apex::rules::RunRulesUnsafeReleaseTest(*rulesWorld, config);
    }
    {
        std::unique_ptr<IPhysicsWorld> rulesWorld = MakeWorld();
        failures += apex::rules::RunRulesContactFaultTest(*rulesWorld, config);
    }
    {
        std::unique_ptr<IPhysicsWorld> rulesWorld = MakeWorld();
        failures += apex::rules::RunRulesYellowSectorTest(*rulesWorld, config);
    }
    {
        std::unique_ptr<IPhysicsWorld> rulesWorld = MakeWorld();
        failures += apex::rules::RunRulesBlueFlagTest(*rulesWorld, config);
    }
    {
        std::unique_ptr<IPhysicsWorld> rulesWorld = MakeWorld();
        failures += apex::rules::RunRulesDrsTest(*rulesWorld, config);
    }
    {
        std::unique_ptr<IPhysicsWorld> rulesWorld = MakeWorld();
        failures += apex::rules::RunRulesInvalidLapTest(*rulesWorld, config);
    }
    {
        std::unique_ptr<IPhysicsWorld> rulesWorld = MakeWorld();
        failures += apex::rules::RunRulesBestLapDeletedTest(*rulesWorld, config);
    }
    {
        std::unique_ptr<IPhysicsWorld> rulesWorld = MakeWorld();
        failures += apex::rules::RunRulesPenaltyOnceTest(*rulesWorld, config);
    }
    {
        std::unique_ptr<IPhysicsWorld> rulesWorld = MakeWorld();
        failures += apex::rules::RunRulesDriveThroughTest(*rulesWorld, config);
    }
    {
        std::unique_ptr<IPhysicsWorld> rulesWorld = MakeWorld();
        failures += apex::rules::RunRulesDisqualifyTest(*rulesWorld, config);
    }
    {
        std::unique_ptr<IPhysicsWorld> rulesWorld = MakeWorld();
        failures += apex::rules::RunRulesLateralAgreementTest(*rulesWorld, config);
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
        InputState cancel;
        cancel.menuBack = true;
        tap(cancel);
        const bool cancelled = waitWall(15.0, InputState{}, [&] {
            return game.Phase() == RacePhase::Menu;
        });
        check(cancelled && !game.HasScene(), "threaded: cancel drains resources", cancelled, 1);
        tap(select);
        for (int i = 0; i < 4; ++i) tap(down);
        tap(select);
        int loadFrames = 0;
        const bool loadedToCountdown =
            waitWall(15.0, InputState{}, [&] {
                ++loadFrames;
                return game.Phase() == RacePhase::Countdown;
            });
        check(loadFrames > 1, "threaded: UI pumps while building", loadFrames, 2);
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
    std::printf("=== tire slip report ===\n");
    failures += RunTireSlipReportTest();
    std::printf("=== tire law (single source) ===\n");
    failures += RunTireLawTest();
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

}  // namespace apex::tests
