#pragma once

// ============================================================
// CoronaBoard distance-band maths.
//
// Split out of CoronaBoard.cpp so it can be tested offline by
// tools/test_coronaboard_alpha.cpp without pulling in Windows, RenderWare or
// the plugin SDK. Keep this header dependency-free and pure ASCII: the project
// compiles in the MBCS (GBK/936) code page, where a multi-byte character in a
// comment can silently swallow the following line.
// ============================================================

namespace coronaboard {

enum class VehicleBulb { None, Head, Tail, Brake, Reverse, FrontIndicator, RearIndicator };

inline VehicleBulb VehicleBulbForId(unsigned id)
{
    if ((id >= 5100 && id <= 5105) || (id >= 100000 && id < 110000)) return VehicleBulb::Head;
    if (id == 5110 || id == 5111 || (id >= 5124 && id <= 5127) || (id >= 110000 && id < 120000)) return VehicleBulb::Tail;
    if ((id >= 5120 && id <= 5123) || (id >= 120000 && id < 130000)) return VehicleBulb::Brake;
    if (id == 5130 || id == 5131 || (id >= 130000 && id < 140000)) return VehicleBulb::Reverse;
    if ((id >= 58000 && id < 60000) || (id >= 140000 && id < 160000)) return VehicleBulb::FrontIndicator;
    if ((id >= 60000 && id < 62000) || (id >= 160000 && id < 180000)) return VehicleBulb::RearIndicator;
    return VehicleBulb::None;
}

inline bool VehicleFlareSourceOn(VehicleBulb bulb, bool head, bool tail, bool brake, bool reverse) {
    switch (bulb) {
    case VehicleBulb::Head: return head;
    case VehicleBulb::Tail: return tail;
    case VehicleBulb::Brake: return brake;
    case VehicleBulb::Reverse: return reverse;
    // Indicator producers select the side, flash phase and damage state before submission.
    case VehicleBulb::FrontIndicator: case VehicleBulb::RearIndicator: return true;
    default: return false;
    }
}

inline bool VehicleBulbFacesRear(VehicleBulb bulb) {
    return bulb == VehicleBulb::Tail || bulb == VehicleBulb::Brake || bulb == VehicleBulb::Reverse || bulb == VehicleBulb::RearIndicator;
}

// Solves the two-point linear system the way Project2DFX does
// (LODLights.ixx:769-775): returns the line through (a,b) and (c,d), clamped to
// d, so it reads as "b at a, d at c, never more than d".
inline float TwoPointLerp(float a, float b, float c, float d, float value)
{
    const float determinant = a - c;
    if (determinant > -0.0001f && determinant < 0.0001f) return d;
    const float x = (b - d) / determinant;
    const float y = (a * d - b * c) / determinant;
    const float r = x * value + y;
    return r < d ? r : d;
}

// Extra size multiplier for distant coronas, ported from Project2DFX
// (LODLights.ixx:856-857). Project2DFX scales each lamp against its own draw
// distance; the board list has no per-lamp draw distance, so a single reference
// distance is used instead. `start` is where the growth begins, `end` where it
// reaches `maximum` (4.0 in Project2DFX, from the `GrowMax` INI key).
//
// Below `start` the factor is 0, which is deliberate: a board so close it would be
// sub-pixel should not keep a fixed world size.
inline float DistanceGrowFactor(float dist, float start, float end, float maximum)
{
    if (!(maximum > 1.0f) || !(end > start)) return 1.0f;
    const float t = (dist - start) / (end - start);
    const float factor = 1.0f + (t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t)) * (maximum - 1.0f);
    return factor < 1.0f ? 1.0f : factor;
}

// Distance attenuation for the requested behaviour: bright far away, fading out
// as you approach. Returns 0 outside the band, 1 in the middle.
//   <= inEnd              : 0     (close range is left to the RTX lights)
//   inEnd .. inStart      : linear fade in
//   inStart .. outStart   : 1
//   outStart .. outEnd    : linear fade out
//   >= outEnd             : 0
inline float DistanceAlpha(float dist, float inEnd, float inStart,
    float outStart, float outEnd)
{
    if (dist <= inEnd || dist >= outEnd) return 0.0f;
    float k = 1.0f;
    if (dist < inStart) {
        const float span = inStart - inEnd;
        k = span > 0.0001f ? (dist - inEnd) / span : 1.0f;
    }
    if (dist > outStart) {
        const float span = outEnd - outStart;
        const float f = span > 0.0001f ? 1.0f - (dist - outStart) / span : 0.0f;
        if (f < k) k = f;
    }
    if (k < 0.0f) k = 0.0f;
    if (k > 1.0f) k = 1.0f;
    return k;
}

// C1-continuous transition shared by the corona and complementary near flare.
inline float SmoothBand(float value, float start, float end)
{
    if (!(end > start)) return value >= end ? 1.f : 0.f;
    float t = (value - start) / (end - start);
    if (t <= 0.f) return 0.f;
    if (t >= 1.f) return 1.f;
    return t*t*(3.f-2.f*t);
}

// Configuration as read from the INI, before sanity clamping.
struct BandConfig {
    float inEnd;
    float inStart;
    float outStart;
    float outEnd;
    float maxDist;
    float sizeScale;
    float minHalf;
};

// Clamp a user-supplied band into a usable one: inEnd <= inStart <= outStart <
// outEnd, positive size and floor. Mirrors the clamping in CoronaBoard.cpp.
inline void SanitizeBand(BandConfig& c)
{
    if (c.inEnd < 0.0f) c.inEnd = 0.0f;
    if (c.inStart < c.inEnd) c.inStart = c.inEnd;
    if (c.outStart < c.inStart) c.outStart = c.inStart;
    if (!(c.outEnd > c.outStart)) c.outEnd = c.outStart + 1.0f;
    if (!(c.maxDist > 0.0f)) c.maxDist = c.outEnd;
    if (!(c.sizeScale > 0.0f)) c.sizeScale = 1.0f;
    if (!(c.minHalf > 0.0f)) c.minHalf = 0.001f;
}

} // namespace coronaboard
