#pragma once
#include "VCSkyProfile.h"
#include <array>

// Blend final band colours, including fog, ambient and optional legacy glow.
// Retarget from the last displayed frame, never from the new weather's target.
template <size_t N>
class SkyColorTransition {
public:
    using Colors = std::array<VCSkyProfile::Color, N>;
    const Colors& Update(int weather, float dt, float duration, const Colors& target) {
        if (!initialized) {
            initialized = true;
            lastWeather = weather;
            displayed = target;
            return displayed;
        }
        if (weather != lastWeather) {
            start = displayed;
            lastWeather = weather;
            elapsed = 0.0f;
            fading = true;
        } else if (fading) {
            elapsed += std::max(dt, 0.0f);
        }
        float t = fading ? std::clamp(elapsed / std::max(duration, 0.001f), 0.0f, 1.0f) : 1.0f;
        if (t >= 1.0f) fading = false;
        t = t*t*(3.0f-2.0f*t);
        for (size_t i = 0; i < N; ++i)
            displayed[i] = fading ? VCSkyProfile::Mix(start[i], target[i], t) : target[i];
        return displayed;
    }
private:
    bool initialized = false, fading = false;
    int lastWeather = 0;
    float elapsed = 0.0f;
    Colors start{}, displayed{};
};
