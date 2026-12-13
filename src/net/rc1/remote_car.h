#pragma once

// RC1 remote car (system-rc1.md §5): continuous integration with heldInput,
// hard-snap R to the catch-up prediction T on anchor, viewOff only for draw.
//
// Physics coupling is injected as a step functor so this unit stays free of
// engine headers and is unit-testable. The game layer supplies VehicleStep.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>

#include "net/rc1/step.h"
#include "net/rc1/wire.h"

namespace apex::net::rc1 {

// Render-only offset. Collision and game logic never read this.
struct ViewOffset {
    float posX = 0.f;
    float posY = 0.f;
    float posZ = 0.f;
    float velX = 0.f;
    float velY = 0.f;
    float velZ = 0.f;

    void Clear() { *this = ViewOffset{}; }

    float PosMagnitude() const {
        return std::sqrt(posX * posX + posY * posY + posZ * posZ);
    }
};

// Minimal pose the snap maths needs (world position + linear velocity).
struct PoseSample {
    float x = 0.f;
    float y = 0.f;
    float z = 0.f;
    float vx = 0.f;
    float vy = 0.f;
    float vz = 0.f;
};

// Parameters locked at race start (§5.3, §12).
struct RemoteCarParams {
    float dt = 1.f / 240.f;
    float tauSec = 0.12f;          // corr_tau_ms default 120
    std::uint32_t catchupMax = 24; // hz/10 default; set from rules
    float snapPosM = 2.5f;         // viewOff.pos clamp
    float velCorrScale = 0.3f;     // kVel
    float velCorrMax = 5.f;        // m/s
    float clearEpsM = 0.05f;       // small-error clear threshold
};

// Anchor: authority sample at step k with the held input that followed it.
template <typename StateT, typename InputT>
struct Anchor {
    std::uint32_t step = 0;
    StateT state{};
    InputT input{};
    bool valid = false;
};

// One remote seat. `StateT` is whatever the game uses for a full recoverable
// car state (VehicleSnapshotState in production; a float blob in tests).
template <typename StateT, typename InputT>
class RemoteCar {
public:
    using StepFn = std::function<void(StateT&, const InputT&, float dt)>;
    using PoseFn = std::function<PoseSample(const StateT&)>;

    void Configure(const RemoteCarParams& params, StepFn step, PoseFn pose) {
        params_ = params;
        step_ = std::move(step);
        pose_ = std::move(pose);
    }

    void Reset() {
        hasR_ = false;
        held_ = InputT{};
        viewOff_.Clear();
        lastAnchorStep_ = 0;
        hasAnchor_ = false;
    }

    bool HasState() const { return hasR_; }
    const StateT& State() const { return r_; }
    StateT& MutableState() { return r_; }
    const InputT& HeldInput() const { return held_; }
    const ViewOffset& Offset() const { return viewOff_; }
    std::uint32_t LastAnchorStep() const { return lastAnchorStep_; }

    // Drawn pose = R + viewOff (never fed back into physics).
    PoseSample DrawnPose() const {
        if (!hasR_) return {};
        const PoseSample p = pose_(r_);
        PoseSample d = p;
        d.x += viewOff_.posX;
        d.y += viewOff_.posY;
        d.z += viewOff_.posZ;
        d.vx += viewOff_.velX;
        d.vy += viewOff_.velY;
        d.vz += viewOff_.velZ;
        return d;
    }

    // Install R from an initial authority state (first Full / catch-up snap).
    void AdoptState(const StateT& s, const InputT& held) {
        r_ = s;
        hasR_ = true;
        held_ = held;
        viewOff_.Clear();
    }

    // Each local physics step (§5.2): integrate with heldInput, decay viewOff.
    void PhysicsStep() {
        if (!hasR_ || !step_) return;
        step_(r_, held_, params_.dt);
        const float k = std::exp(-params_.dt / std::max(params_.tauSec, 1e-4f));
        viewOff_.posX *= k;
        viewOff_.posY *= k;
        viewOff_.posZ *= k;
        viewOff_.velX *= k;
        viewOff_.velY *= k;
        viewOff_.velZ *= k;
    }

    // Receive anchor (k, S_k, input_k) and hard-snap R to the catch-up T (§5.3).
    // `localStep` is the current integration counter. Returns true when R was
    // replaced (hard snap or catch-up snap).
    bool OnAnchor(std::uint32_t k, std::uint32_t localStep, const StateT& sk,
                  const InputT& inputK) {
        held_ = inputK;
        lastAnchorStep_ = k;
        hasAnchor_ = true;

        if (!hasR_) {
            r_ = sk;
            hasR_ = true;
            viewOff_.Clear();
            return true;
        }

        const std::int32_t stepsBehind = StepDelta(localStep, k);

        if (stepsBehind > static_cast<std::int32_t>(params_.catchupMax)) {
            r_ = sk;
            viewOff_.Clear();
            return true;
        }

        // T = S_k stepped forward (stepsBehind) times with inputK.
        StateT t = sk;
        if (step_) {
            for (std::int32_t i = 0; i < stepsBehind; ++i) {
                step_(t, inputK, params_.dt);
            }
        }

        const PoseSample oldDrawn = DrawnPose();
        const PoseSample tPose = pose_ ? pose_(t) : PoseSample{};

        // Hard snap R := T.
        r_ = t;
        hasR_ = true;

        // viewOff absorbs the visual jump so the drawn car stays put.
        const float dx = oldDrawn.x - tPose.x;
        const float dy = oldDrawn.y - tPose.y;
        const float dz = oldDrawn.z - tPose.z;
        const float mag = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (mag < params_.clearEpsM) {
            viewOff_.Clear();
        } else {
            const float clamped = std::min(mag, params_.snapPosM);
            const float scale = mag > 1e-6f ? clamped / mag : 0.f;
            viewOff_.posX = dx * scale;
            viewOff_.posY = dy * scale;
            viewOff_.posZ = dz * scale;

            float dvx = (oldDrawn.vx - tPose.vx) * params_.velCorrScale;
            float dvy = (oldDrawn.vy - tPose.vy) * params_.velCorrScale;
            float dvz = (oldDrawn.vz - tPose.vz) * params_.velCorrScale;
            const float vmag = std::sqrt(dvx * dvx + dvy * dvy + dvz * dvz);
            if (vmag > params_.velCorrMax) {
                const float vs = params_.velCorrMax / vmag;
                dvx *= vs;
                dvy *= vs;
                dvz *= vs;
            }
            viewOff_.velX = dvx;
            viewOff_.velY = dvy;
            viewOff_.velZ = dvz;
        }
        return true;
    }

    void NoteAnchorStep(std::uint32_t k) {
        lastAnchorStep_ = k;
        hasAnchor_ = true;
    }

private:
    RemoteCarParams params_{};
    StepFn step_;
    PoseFn pose_;
    StateT r_{};
    InputT held_{};
    ViewOffset viewOff_{};
    std::uint32_t lastAnchorStep_ = 0;
    bool hasR_ = false;
    bool hasAnchor_ = false;
};

// Derive catchupMax = hz/10 (§5.3). Never independently configured.
inline std::uint32_t CatchupMaxFromHz(std::uint32_t hz) {
    if (hz == 0) return 24;
    const std::uint32_t m = hz / 10;
    return m == 0 ? 1 : m;
}

}  // namespace apex::net::rc1
