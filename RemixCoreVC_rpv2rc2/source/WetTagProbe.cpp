// WetTagProbe (M2 - REMOVE AFTER VERIFICATION)
// Per-frame rain-strength publisher with smooth weather transitions.
//
// NOTE: GTA Vice City uses a single shared MinHook instance per process
// (MinHook.x86.dll), so two ASIs cannot both hook the same address - the
// second MH_CreateHook on RwD3D8DrawIndexedPrimitive (0x65F410) returns
// MH_ERROR_ALREADY_CREATED and breaks the existing hook. The draw hooks are
// owned by the merged ColorFix path; this module computes the rain strength
// (0..255) each frame and forwards it through ColorFix_SetWetTag().
//
// Strength ramps in/out over g_fadeSeconds when the weather crosses the
// rain threshold. Since both the M1 wet sheen and the M2 puddles read the
// same strength value, they appear/disappear together.

#include <windows.h>
#include <cstdint>

#include "WetTagProbe.h"
#include "colorfix.h"
#include "CWeather.h"
#include "CGame.h"
#include "CTimer.h"

namespace {

constexpr short WEATHER_RAINY = 2;
constexpr short WEATHER_HURRICANE = 5;

// Seconds for wetness/puddles to fade in (rain start) or out (rain end).
constexpr float g_fadeSeconds = 10.0f;

typedef void(__cdecl* tSetWetTag)(unsigned int tag);
tSetWetTag s_setWetTag = nullptr;
typedef void(__cdecl* tSetAreaTag)(unsigned int area);
tSetAreaTag s_setAreaTag = nullptr;

tSetWetTag ResolveSetWetTag()
{
    return &ColorFix_SetWetTag;
}

tSetAreaTag ResolveSetAreaTag()
{
    return &ColorFix_SetAreaTag;
}

// Smoothly ramps g_strength (0..1) toward target using the game time step.
float g_strength = 0.0f;

float StepToward(float current, float target, float dt)
{
    if (current < target)
        return current + dt < target ? current + dt : target;
    if (current > target)
        return current - dt > target ? current - dt : target;
    return target;
}

} // namespace

void WetTagProbe_Update()
{
    // Advance the strength ramp every frame regardless of whether RTXSphere is
    // loaded yet, so the transition is seamless once the export resolves.
    const float dt = CTimer::ms_fTimeStep / 50.0f;  // game ticks ~50/s -> seconds
    const short w = CWeather::NewWeatherType;
    const bool rainy = (w == WEATHER_RAINY || w == WEATHER_HURRICANE);
    // Publish the game's authoritative room state. This is deliberately the
    // same CGame::currArea convention used by precipitation/roughness code;
    // no camera shelter or top-down ray probe is involved.
    if (tSetAreaTag areaFn = ResolveSetAreaTag())
        areaFn((unsigned int)(CGame::currArea < 0 ? 0 : CGame::currArea));
    // Interiors (CGame::currArea != 0) never get wet surfaces: no wet sheen,
    // no puddles, no rain beads. Same area convention as RoughnessControl /
    // PrecipitationGameSwitch.
    //
    // Fork (2026-09-06): indoor must kill puddles INSTANTLY, not over the 10s
    // weather ramp. The puddle mask is a world-space noise field multiplied by
    // this strength; ramping strength down over 10s left indoor floors visibly
    // wet for seconds after stepping inside. So: indoors -> strength snaps to
    // 0 this frame; back outdoors -> ramp resumes from 0 (fresh rain fade-in).
    const bool indoor = (CGame::currArea != 0);
    if (indoor)
    {
        g_strength = 0.0f;
    }
    else
    {
        const float target = rainy ? 1.0f : 0.0f;
        g_strength = StepToward(g_strength, target, dt / g_fadeSeconds);
    }

    tSetWetTag fn = ResolveSetWetTag();
    if (!fn)
        return; // ColorFix path not available yet

    // Publish the rain strength. Class composition (vehicle/world) is done by
    // RTXSphere's ColorFix per render window; final wire tag = (class << 24) | strength.
    unsigned int strength = (unsigned int)(g_strength * 255.0f + 0.5f);
    if (strength > 255u) strength = 255u;
    fn(strength);
}
