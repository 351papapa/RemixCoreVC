#pragma once
#include <cmath>
#include <cstdint>

namespace engineparticles {
struct HorizontalSpreadRotation {
    float cosine = 1.f;
    float sine = 0.f;
};

inline HorizontalSpreadRotation horizontalSpreadRotation(float halfAngleDegrees, uint32_t sourceSlot) {
    if (!std::isfinite(halfAngleDegrees) || halfAngleDegrees <= 0.f) {
        return {};
    }
    if (halfAngleDegrees > 180.f) {
        halfAngleDegrees = 180.f;
    }
    // Adjacent slots get opposite azimuths of equal magnitude. The seed depends
    // only on the existing fixed source slot, never the frame or game RNG.
    uint32_t seed = (sourceSlot >> 1u) ^ 0xa511e9b3u;
    seed ^= seed >> 16u;
    seed *= 0x7feb352du;
    seed ^= seed >> 15u;
    seed *= 0x846ca68bu;
    seed ^= seed >> 16u;
    const float fraction = (float(seed & 0x00ffffffu) + 0.5f) / 16777216.f;
    const float sign = (sourceSlot & 1u) ? 1.f : -1.f;
    const float radians = sign * halfAngleDegrees * fraction * 0.017453292519943295f;
    return {std::cos(radians), std::sin(radians)};
}
}
