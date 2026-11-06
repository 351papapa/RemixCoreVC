#pragma once
#include <algorithm>
#include <cmath>
#include "CoronaBoardMath.h"

namespace coronaboard {

// Reference: a compact round core, a soft halo and eight screen-aligned rays.
// The long horizontal diffraction ray must not stretch the central bulb.
// This is an analytical emission profile, not a photograph or a stock texture.
inline float FlareRayProfile(float along, float across, float reach, float width, float power)
{
    const float t = std::abs(along) / reach;
    if (t >= 1.f) return 0.f;
    const float envelope = (1.f-t)*(1.f-t)*(1.f-t) * std::exp(-0.8f*t);
    const float w = width * (0.35f + 0.65f*(1.f-t));
    return power * envelope * std::exp(-(across*across)/(w*w));
}

inline float SampleLensFlareProfile(float x, float y)
{
    const float edge = (std::max)(std::abs(x), std::abs(y));
    if (edge >= 1.f) return 0.f;
    const float r2 = x*x+y*y;
    float linear = 0.95f*std::exp(-r2/(2.f*0.018f*0.018f));
    linear += 0.035f*std::exp(-r2/(2.f*0.09f*0.09f));
    linear += 0.003f*std::exp(-r2/(2.f*0.23f*0.23f));
    linear += FlareRayProfile(x, y, 1.f, 0.004f, 0.14f);
    linear += FlareRayProfile(y, x, 0.38f, 0.005f, 0.10f);
    constexpr float diagonal = 0.70710678118f;
    linear += FlareRayProfile((x+y)*diagonal, (y-x)*diagonal, 0.50f, 0.005f, 0.14f);
    linear += FlareRayProfile((x-y)*diagonal, (y+x)*diagonal, 0.50f, 0.005f, 0.14f);
    linear *= 1.f-SmoothBand(edge, 0.85f, 1.f);
    // Legacy BGRA8 UNORM is decoded by the runtime gammaToLinear path.
    return std::pow((std::min)(1.f, linear), 1.f/2.2f);
}

inline float LensFlareDistanceGain(float distance, float closeEnd, float closeStart,
    float inEnd, float inStart)
{
    // Only hand off to the flare once the approaching corona has returned to
    // its original size. No star contribution outside the near transition.
    const float close = SmoothBand(distance, closeEnd, closeStart);
    const float handoff = 1.f-SmoothBand(distance, inEnd, inStart);
    return close * handoff;
}

} // namespace coronaboard
