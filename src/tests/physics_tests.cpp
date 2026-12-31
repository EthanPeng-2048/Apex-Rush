// Vehicle physics suites: stability, differential, tire align, aero, ride sweep,
// contact, wall, part collision, suspension limits.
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

// TireModel reported-slip regression (T-17): `out.slipRatio` must describe the
// wheel speed that actually ran **this substep**, not the spin the substep
// started from. The defect it pins: when the brake holds the wheel (the lock
// branch re-solves the contact force at κ = −vLong/vRef), the report used to
// keep the entry-substep spin, so the locking substep reported a rolling wheel
// and only the next substep showed the lock — and ABS reads wheel state a
// substep later again (docs/tyre-model-v2.md §6.5/§6.6). Two of the checks below
// are inverted by the old code (lock substep reports ~0 instead of −1), the rest
// guard the slaved-wheel rule that must NOT change: a driven wheel reports the
// commanded crank speed, never its stale internal spin.
int RunTireSlipReportTest() {
    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] slip-report: %s (got %.6f, target %.6f)\n", ok ? "PASS" : "FAIL", what,
                    got, want);
        if (!ok) ++failures;
    };

    const float load = 4000.f;
    const Vec3 fwd{0.f, 0.f, 1.f};
    const Vec3 right{1.f, 0.f, 0.f};
    const float dt = 1.f / 240.f;
    const float v = 10.f;   // contact speed, above every slipDenomFloor (0.5 m/s)
    TireModel::Params p = TireModel::Params::Front();
    const float r = p.wheelRadius;
    const float vRef = std::max(std::fabs(v), p.slipDenomFloor);
    const float rolling = v / r;              // pure-rolling spin at 10 m/s
    const float kLock = -v / vRef;            // what a held wheel must report: -1
    const float brake = 40000.f;              // enough to cross zero inside one substep

    // 1. The wheel locks inside this substep: the report has to show the lock now,
    //    and the integrator really is at zero (not just clamped in the report).
    {
        TireModel tire(p);
        tire.SetIntegrator(rolling, 0.f);
        const auto out = tire.Compute(load, Vec3{0.f, 0.f, v}, fwd, right, 0.f, brake, dt, 0.f,
                                      false, 0.f, 0.f);
        check(tire.Omega() == 0.f, "held wheel -> spin is zero", tire.Omega(), 0.f);
        check(std::fabs(out.slipRatio - kLock) < 1e-4f, "held wheel -> slip reports the lock",
              out.slipRatio, kLock);
    }

    // 2. Same substep, but the wheel was already held: identical report. A report
    //    that depends on the entry spin cannot satisfy both 1 and 2.
    {
        TireModel tire(p);
        tire.SetIntegrator(0.f, 0.f);
        const auto out = tire.Compute(load, Vec3{0.f, 0.f, v}, fwd, right, 0.f, brake, dt, 0.f,
                                      false, 0.f, 0.f);
        check(std::fabs(out.slipRatio - kLock) < 1e-4f,
              "already-held wheel -> same slip (no substep of lag)", out.slipRatio, kLock);
    }

    // 3. Free-rolling branch: the report must equal κ of the spin the tire ends the
    //    substep with. Drive force, no brake, low speed (large Δω per substep).
    {
        TireModel tire(p);
        tire.SetIntegrator(rolling, 0.f);
        const float vLow = 3.f;
        const auto out = tire.Compute(load, Vec3{0.f, 0.f, vLow}, fwd, right, 3000.f, 0.f, dt, 0.f,
                                      false, 0.f, 0.f);
        const float realized = (tire.Omega() * r - vLow) / std::max(std::fabs(vLow),
                                                                   p.slipDenomFloor);
        check(std::fabs(out.slipRatio - realized) < 1e-6f,
              "free wheel -> slip equals the realized spin", out.slipRatio, realized);
        check(std::fabs(out.slipRatio) > 1e-3f, "free wheel -> the two samples do differ",
              out.slipRatio, realized);   // guards against a test that cannot discriminate
    }

    // 4. Slaved wheel (driven axle, clutch engaged): the commanded crank speed is
    //    the wheel speed in effect — its stale internal spin must not leak into
    //    the report (that would read a permanent lock), and the commanded speed
    //    being zero is a real lock that must be reported.
    {
        TireModel tire(p);
        tire.SetIntegrator(0.f, 0.f);   // stale internal spin
        const auto rollingCmd = tire.Compute(load, Vec3{0.f, 0.f, v}, fwd, right, 0.f, 0.f, dt, 0.f,
                                             true, rolling, 0.f);
        check(std::fabs(rollingCmd.slipRatio) < 1e-4f,
              "slaved wheel -> commanded spin, not the stale internal one",
              rollingCmd.slipRatio, 0.f);
        check(tire.Omega() == 0.f, "slaved wheel -> no free spin integration", tire.Omega(), 0.f);
        const auto lockedCmd = tire.Compute(load, Vec3{0.f, 0.f, v}, fwd, right, 0.f, 0.f, dt, 0.f,
                                            true, 0.f, 0.f);
        check(std::fabs(lockedCmd.slipRatio - kLock) < 1e-4f,
              "slaved wheel -> commanded zero reports the lock", lockedCmd.slipRatio, kLock);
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

// ---- 曲面重做 R3 门禁（docs/track-surface-rework.md §6）----------------------
//
// G-05「300 km/h 不断地面」与 G-06「每 100 m 的垂向脉冲」量的是同一份东西：
// **轮子沿走廊扫过去时踩到的接触面与解析面差了多少**。
//
// 1) 为什么量**残差**（接触面 − 解析面）而不是绝对高度。
//    绝对高度里有真实竖曲线（v²/R 的 1~2 g，持续几百个样本），直接量它，"是不是
//    接缝"就没有分辨力了。残差里只剩"三角化相对解析面多给了什么"：解析面连续
//    （G-02 已证），而三角化的弦高预算由 `ride: the contact surface is the
//    tessellation (chord budget)` 那条门钉在 **5 mm**（= kChordError），实测
//    test_circuit 0.1 mm / shanghai 12.9 mm（那张图目前就是红的）。所以接缝是
//    残差里的**主要**脉冲来源。门槛 0.5 g 在 240 Hz 下等价于 1.8 mm 的台阶，当年
//    合并平板的 2.5 mm 台阶是 0.68 g，判得出；test_circuit 实测残差 0.03 mm =
//    0.01 g。注意：这里曾经写"弦高预算只有 0.1 mm"——那是 test_circuit 的**实测
//    值**，不是预算，拿它当论据会把余量算大 50 倍（AP-11）。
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

}  // namespace apex::tests
