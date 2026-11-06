#pragma once
#include <algorithm>
#include <cmath>

// Sky colour mapping for the Im3D sky sphere.
//  - ClassicGradient: the whole sphere is one ramp, SkyBottom at the south pole
//    and SkyTop at the zenith, so the visible sky is always a gradual blend.
//  - OriginalVC: rotationally symmetric approximation of reVC Clouds.cpp's Im2D
//    bands (top ramp, 4px stripe, 48/448 ground patch). It matches the screen
//    centre of a level camera; VC's pitch/roll-dependent screen gradient cannot
//    be represented exactly by a camera-independent sky sphere.
namespace VCSkyProfile {
constexpr float HalfPi = 1.5707963267948966f;
// Sky colour mapping modes.
enum class SkyMode {
    ClassicGradient = 0, // whole sphere: south pole SkyBottom -> zenith SkyTop
    OriginalVC = 1,      // reVC banding: top ramp, 4px stripe, ground patch
    LegacyAngles = 2,    // old sphere gradient driven by HorizonAngle/SkyGlowAngle
};
inline SkyMode ClampSkyMode(int value) {
    return static_cast<SkyMode>(std::clamp(value, 0, 2));
}
struct Color { float r, g, b; };
inline Color Mix(Color a, Color b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return { a.r + (b.r-a.r)*t, a.g + (b.g-a.g)*t, a.b + (b.b-a.b)*t };
}
// Smoothstep, used to ease the classic ramp so neither end has a hard knee.
inline float Smooth(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t*t*(3.0f - 2.0f*t);
}
// Classic sky dome ramp: SkyBottom at the south pole, SkyTop at the zenith,
// smoothstepped across the whole sphere. gradientCentreDeg is the elevation of
// the 50% blend (0 = horizon); it is clamped so each side keeps a real ramp.
inline Color ClassicGradient(float elevation, const Color& bottom, const Color& top,
                            float gradientCentreDeg = 0.0f) {
    const float centre = std::clamp(gradientCentreDeg, -85.0f, 85.0f) * (HalfPi / 90.0f);
    const float t = (elevation - centre + HalfPi) / (2.0f * HalfPi);
    return Mix(bottom, top, Smooth(t));
}
struct Profile {
    float horizon, top, stripe, ground;
    Color topColor, bottomColor, fogColor, groundColor;
    Profile(float viewY, float height, float cameraZ, Color t, Color b, Color ambient)
        : topColor(t), bottomColor(b) {
        viewY = std::max(viewY, 0.001f);
        height = std::max(height, 1.0f);
        const float slope = -cameraZ / 3000.0f; // CalcHorizonCoors: sea level at 3000 units
        horizon = std::atan(slope);
        top = std::atan(slope + viewY); // half a screen above horizon
        stripe = std::atan(slope - 2.0f * viewY * 4.0f / height);
        ground = std::atan(slope - 2.0f * viewY * (4.0f / height + 48.0f / 448.0f));
        fogColor = { std::floor((t.r+2*b.r)/3), std::floor((t.g+2*b.g)/3), std::floor((t.b+2*b.b)/3) };
        groundColor = { std::floor(128*ambient.r), std::floor(128*ambient.g), std::floor(128*ambient.b) };
    }
    // 49 rows: duplicate horizon vertices preserve VC's bottom/fog discontinuity.
    float Elevation(int row) const {
        if (row <= 0) return -HalfPi;
        if (row >= 48) return HalfPi;
        if (row == 20 || row == 21) return horizon;
        float a, b, t;
        if (row <= 8) { a=-HalfPi; b=ground; t=row/8.0f; }
        else if (row <= 16) { a=ground; b=stripe; t=(row-8)/8.0f; }
        else if (row <= 20) { a=stripe; b=horizon; t=(row-16)/4.0f; }
        else if (row <= 44) { a=horizon; b=top; t=(row-21)/23.0f; }
        else { a=top; b=HalfPi; t=(row-44)/4.0f; }
        return a+(b-a)*t;
    }
    Color Sample(int row) const {
        if (row <= 8) return groundColor;
        if (row <= 16) {
            float t = (std::tan(Elevation(row))-std::tan(ground)) /
                      (std::tan(stripe)-std::tan(ground));
            // RenderHorizon alpha 230->255 is a scene overlay in VC. A sky
            // sphere uses opaque endpoint colours, leaving scene fog separate.
            return Mix(groundColor, fogColor, t);
        }
        if (row <= 20) return fogColor;
        if (row >= 44) return topColor;
        float t = (std::tan(Elevation(row))-std::tan(horizon)) /
                  (std::tan(top)-std::tan(horizon));
        return Mix(bottomColor, topColor, t);
    }
};
}
