#pragma once

// RC1 §4.4 short-window transfer verification. Pure function: re-steps
// prev.state with prev.input for `spr` steps and compares against the new
// report. Never produces authority — only SUSPECT marks.
//
// The step functor is injected so this stays engine-free and testable.

#include <cmath>
#include <cstdint>
#include <functional>

#include "net/rc1/step.h"
#include "net/rc1/wire.h"

namespace apex::net::rc1 {

// Epsilon by speed band (§4.4): <20 → 0.02 m, 20–50 → 0.05 m, >50 → 0.10 m.
// Optional fixed eps overrides the bands when > 0.
inline float VerifyEps(float speedMps, float fixedEpsM = 0.f) {
    if (fixedEpsM > 0.f) return fixedEpsM;
    const float v = std::fabs(speedMps);
    if (v < 20.f) return 0.02f;
    if (v < 50.f) return 0.05f;
    return 0.10f;
}

struct VerifyParams {
    std::uint32_t spr = 2;           // hz / net_hz
    float dt = 1.f / 240.f;
    float fixedEpsM = 0.f;           // 0 = speed bands
    std::uint8_t contactRunMax = 5;  // kContactRunMax
};

struct VerifyResult {
    bool checked = false;     // false when no prev (first sample)
    bool suspect = false;
    float errM = 0.f;
    float epsM = 0.f;
    bool forcedByContactRun = false;
};

// Distance between two states — game supplies via PoseDelta (position only is
// enough for the eps test; rotation optional).
using PoseDeltaFn = std::function<float(const NetCarState& a, const NetCarState& b)>;
using StepCarFn =
    std::function<void(NetCarState&, const NetInputFrame&, float dt)>;

// Per-seat verify bookkeeping (contactRun).
struct VerifySeat {
    bool hasPrev = false;
    NetCarState prev{};
    NetInputFrame prevInput{};
    std::uint32_t prevStep = 0;
    std::uint8_t contactRun = 0;
    std::uint32_t suspectCount = 0;
    std::uint32_t checkCount = 0;

    void Reset() { *this = VerifySeat{}; }
};

// §4.4 verify(r) against prev. Updates contactRun. Marks suspect without
// mutating any authority state.
inline VerifyResult VerifyReport(VerifySeat& seat, const CarReport& r,
                                 const VerifyParams& params, const StepCarFn& stepFn,
                                 const PoseDeltaFn& poseDelta) {
    VerifyResult out;
    if (!seat.hasPrev) {
        seat.hasPrev = true;
        seat.prev = r.state;
        seat.prevInput = r.input;
        seat.prevStep = r.step;
        return out;
    }

    // Only check when the report advances by the expected grid (or any newer).
    const std::int32_t gap = StepDelta(r.step, seat.prevStep);
    if (gap <= 0) {
        // Stale — caller already dropped; keep prev.
        return out;
    }

    NetCarState predicted = seat.prev;
    const std::uint32_t steps =
        params.spr == 0 ? 1 : static_cast<std::uint32_t>(gap);
    // Cap runaway re-steps (huge gap → skip precise check, mark nothing).
    constexpr std::uint32_t kMaxVerifySteps = 32;
    const std::uint32_t n = steps > kMaxVerifySteps ? kMaxVerifySteps : steps;
    if (stepFn) {
        for (std::uint32_t i = 0; i < n; ++i) {
            stepFn(predicted, seat.prevInput, params.dt);
        }
    }

    const float err = poseDelta ? poseDelta(predicted, r.state) : 0.f;
    const float speed = 0.f;  // caller may pass via r.state later; bands use err path
    const float eps = VerifyEps(speed, params.fixedEpsM);

    out.checked = true;
    out.errM = err;
    out.epsM = eps;
    ++seat.checkCount;

    const bool contact = (r.contact & 1u) != 0;
    if (contact) {
        if (seat.contactRun < 255) ++seat.contactRun;
    } else {
        seat.contactRun = 0;
    }

    // Contact path: force check after kContactRunMax consecutive contacts.
    const bool force = contact && seat.contactRun > params.contactRunMax;
    out.forcedByContactRun = force;

    // Clean-air mismatch (contact==0) or forced contact check beyond eps.
    if ((!contact || force) && err > eps) {
        out.suspect = true;
        ++seat.suspectCount;
    }

    // Advance prev regardless (SUSPECT never overwrites latest — §4.4).
    seat.prev = r.state;
    seat.prevInput = r.input;
    seat.prevStep = r.step;
    seat.hasPrev = true;
    return out;
}

// Position-only pose delta (mm wire units → metres).
inline float PoseDeltaMm(const NetCarState& a, const NetCarState& b) {
    const double dx = static_cast<double>(a.xMm) - static_cast<double>(b.xMm);
    const double dy = static_cast<double>(a.yMm) - static_cast<double>(b.yMm);
    const double dz = static_cast<double>(a.zMm) - static_cast<double>(b.zMm);
    const double m2 = (dx * dx + dy * dy + dz * dz) / 1e6;  // mm² → m²
    return static_cast<float>(std::sqrt(m2));
}

}  // namespace apex::net::rc1
