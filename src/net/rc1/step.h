#pragma once

// RC1 step axis (system-rc1.md §2): one u32 integration counter, no wall-clock
// timestamps in formulas. Wrap compares use signed difference only.

#include <cstdint>

namespace apex::net::rc1 {

// Newer(a, b): true when a advanced past b across a u32 wrap.
inline bool Newer(std::uint32_t a, std::uint32_t b) {
    return static_cast<std::int32_t>(a - b) > 0;
}

// Signed step distance a - b (may be negative when a is older).
inline std::int32_t StepDelta(std::uint32_t a, std::uint32_t b) {
    return static_cast<std::int32_t>(a - b);
}

// Fixed-step accumulator: wall clock only drives this; simulation advances in
// whole `dt` steps (system-rc1.md §2.3).
class StepClock {
public:
    explicit StepClock(double dtSeconds = 1.0 / 240.0) : dt_(dtSeconds) {}

    void SetDt(double dtSeconds) { dt_ = dtSeconds > 0.0 ? dtSeconds : dt_; }
    double Dt() const { return dt_; }

    // Advance by wall delta; returns how many whole steps fired. Each fired
    // step increments the caller-owned counter before world.Step.
    int Advance(double wallDt) {
        if (wallDt < 0.0) wallDt = 0.0;
        // Cap spiral-of-death: never more than a few steps per call.
        constexpr int kMaxStepsPerAdvance = 8;
        acc_ += wallDt;
        int steps = 0;
        while (acc_ >= dt_ && steps < kMaxStepsPerAdvance) {
            acc_ -= dt_;
            ++steps;
        }
        if (steps == kMaxStepsPerAdvance && acc_ >= dt_) {
            acc_ = 0.0;  // drop the backlog rather than freeze the game
        }
        return steps;
    }

    void Reset() { acc_ = 0.0; }

private:
    double dt_;
    double acc_ = 0.0;
};

// spr = hz / net_hz (derived, never independently configured).
inline std::uint32_t SamplesPerReport(std::uint32_t hz, std::uint32_t netHz) {
    if (netHz == 0 || hz == 0) return 1;
    const std::uint32_t spr = hz / netHz;
    return spr == 0 ? 1 : spr;
}

// Report grid: k % spr == 0 (session-fixed choice, system-rc1.md §3.1).
inline bool IsReportStep(std::uint32_t step, std::uint32_t spr) {
    if (spr <= 1) return true;
    return (step % spr) == 0;
}

}  // namespace apex::net::rc1
