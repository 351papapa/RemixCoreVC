// Copyright 2026 Remix Plus contributors
// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace boatdrops {
struct Settings {
    bool enabled = false;
    float rate = 24.0f;
    float fullSpeedMeters = 25.0f;
    float cameraRange = 18.0f;
    unsigned limit = 32;
};
inline float saturate(float value) { return (std::max)(0.0f, (std::min)(1.0f, value)); }
inline float sourceRate(const Settings& config, float speedNative, float splashSize, float cameraDistance) {
    if (!config.enabled || !std::isfinite(speedNative) || !std::isfinite(splashSize) ||
        !std::isfinite(cameraDistance) || speedNative <= 0 || splashSize <= 0 || cameraDistance < 0 ||
        !std::isfinite(config.rate) || !std::isfinite(config.fullSpeedMeters) || !std::isfinite(config.cameraRange) ||
        config.rate <= 0 || config.fullSpeedMeters <= 0 || config.cameraRange <= 0) return 0;
    // VC physics velocity is in world units per 1/50 second. Native hull size
    // carries the boat model's actual spray strength, capped by its source.
    const float speed = saturate(speedNative * 50.0f / config.fullSpeedMeters);
    const float spray = saturate(splashSize / 0.5f);
    const float proximity = saturate((config.cameraRange - cameraDistance) / (0.2f * config.cameraRange));
    return (std::min)(config.rate, 60.0f) * speed * spray * proximity;
}
struct Budget {
    double credit = 0;
    float rate = 0;
    uint32_t sourceFrame = 0, consumedFrame = 0;
    bool hasSource = false, hasConsumed = false;
    void observe(uint32_t frame, float sourceRateValue) {
        if (!hasSource || frame != sourceFrame) { sourceFrame = frame; rate = 0; hasSource = true; }
        if (std::isfinite(sourceRateValue) && sourceRateValue > rate) rate = sourceRateValue;
    }
    unsigned take(uint32_t frame, float seconds, unsigned active, unsigned limit, bool enabled) {
        if (hasConsumed && frame == consumedFrame) return 0;
        const bool forwardFrame = !hasConsumed || uint32_t(frame - consumedFrame) < 0x80000000u;
        consumedFrame = frame; hasConsumed = true;
        limit = (std::min)(limit, 63u);
        if (!enabled || !forwardFrame || !hasSource || sourceFrame != frame ||
            !std::isfinite(seconds) || seconds <= 0 || rate <= 0 || active >= limit) {
            credit = 0; return 0;
        }
        // Clipped simulation time matches native physics. No hitch or paused
        // interval is repaid later as a burst of particles.
        credit += double((std::min)(seconds, 0.06f)) * double((std::min)(rate, 60.0f));
        const unsigned requested = static_cast<unsigned>(credit + 1.e-7);
        const unsigned result = (std::min)(requested, limit - active);
        credit -= requested;
        if (credit < 0) credit = 0;
        return result;
    }
};
}
