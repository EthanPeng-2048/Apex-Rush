#pragma once

// RC1 absent / stale / coast (system-rc1.md §5.5, §10). Pure helpers so the
// game layer and selftest share one definition.

#include <cmath>
#include <cstdint>

namespace apex::net::rc1 {

// Default stale threshold (§10): 300 ms without a valid CarReport.
constexpr std::uint32_t kStaleMsDefault = 300;

// True when a seat has been silent longer than staleMs.
inline bool IsStale(std::uint64_t nowMs, std::uint64_t lastRecvMs,
                    std::uint32_t staleMs = kStaleMsDefault) {
    if (lastRecvMs == 0) return true;
    if (nowMs < lastRecvMs) return false;
    return (nowMs - lastRecvMs) > staleMs;
}

// Coast throttle: exponential decay toward 0 over stale window (§10).
// `held` is the last known level input; returns the coasted throttle.
inline std::uint8_t CoastThrottle(std::uint8_t held, std::uint64_t nowMs,
                                  std::uint64_t lastRecvMs, std::uint32_t staleMs =
                                                                 kStaleMsDefault) {
    if (lastRecvMs == 0 || nowMs <= lastRecvMs) return held;
    const double elapsed = static_cast<double>(nowMs - lastRecvMs);
    if (elapsed >= static_cast<double>(staleMs)) return 0;
    // tau = staleMs/3 → ~95% decayed by staleMs.
    const double tau = static_cast<double>(staleMs) / 3.0;
    const double k = std::exp(-elapsed / tau);
    const double v = static_cast<double>(held) * k;
    if (v < 1.0) return 0;
    if (v > 255.0) return 255;
    return static_cast<std::uint8_t>(v);
}

// Host: should this seat be marked absent on the next close/full?
inline bool ShouldMarkAbsent(bool hasReport, std::uint64_t nowMs, std::uint64_t lastRecvMs,
                             std::uint32_t staleMs = kStaleMsDefault) {
    if (!hasReport) return true;
    return IsStale(nowMs, lastRecvMs, staleMs);
}

}  // namespace apex::net::rc1
