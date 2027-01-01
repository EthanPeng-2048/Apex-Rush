#pragma once

#include <cmath>

import rush.engine.physics;

namespace apex {

// Keep a single slew limiter in DriverControls, including its rollback state.
// The rack range still comes from the season car's SteerEnvelopeDeg.
inline void TunePlayerControls(DriverControlsParams& p, float dt) {
    // 50 ms tap: <= 1/4 lock at parking speed, ~1/7 at 250 km/h.
    // Unwind independently so a correction doesn't require two wind-ups.
    p.steerTauWindBase = 0.20f;
    p.steerTauWindPerSpeed = 0.0022f;
    p.steerTauWindMax = 0.36f;
    p.steerTauUnwind = 0.105f;
    p.counterSteerMaxSport = 0.32f;

    // Process() multiplies these rates by dt. Match a continuous first-order
    // response exactly at tick boundaries for all physics presets.
    const auto rate = [dt](float timeTo90) {
        return -std::expm1(std::log(0.1f) * dt / timeTo90) / dt;
    };
    p.throttleRate = rate(0.25f);
    p.brakeRate = rate(0.125f);
}

}  // namespace apex
