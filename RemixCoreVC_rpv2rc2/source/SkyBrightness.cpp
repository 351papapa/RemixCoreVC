#include "CoreIni.h"
#include "WorldMeshModule.h"
// ============================================================
// SkyBrightness.cpp
// GTA Vice City ASI plugin — drives rtx.skyBrightness based on
// current weather type and time of day, reading brightness curves
// from an external SkyBrightness.ini.
//
// Compiled as part of the same ASI as SunMoon_plus.cpp.
// All globals/functions are file-scoped (static) to avoid symbol
// collisions with SunMoon_plus.cpp.
//
// Weather -> brightness column mapping:
//   0 SUNNY          -> col 0
//   4 EXTRASUNNY     -> col 1
//   1 CLOUDY, 3 FOGGY -> col 2  (shared)
//   2 RAINY, 5 HURRICANE -> col 3  (shared)
//   6 EXTRACOLORS / out-of-range -> General.DefaultBrightness (scalar bypass)
//
// NOTE: SetConfigVariable writes to the Remix User Settings layer
// (priority 0xFFFFFFFE). This plugin writes rtx.skyBrightness every
// frame so that the per-minute (≈per-real-second) interpolated value
// is always reflected in the runtime, giving smooth per-game-minute
// transitions. Consequently, manual ImGui edits to rtx.skyBrightness
// are overridden while the plugin is enabled. Set [General] Enable=0
// in SkyBrightness.ini to release control of rtx.skyBrightness.
// ============================================================

#include "CoreBisection.h"
#include "plugin.h"
#include <bridge_remix_api.h>
#include <remix_c.h>
#include "CTimer.h"
#include "colorfix.h"
#include "CVehicle.h"
#include "CPed.h"
#include "CObject.h"

#include <cstring>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <windows.h>

// ============================================================
// Remix API State (independent of SunMoon_plus.cpp)
// ============================================================
static remixapi_Interface g_sb_remixInterface = { 0 };
static bool g_sb_remixInitialized = false;
static bool g_sb_remixInitAttempted = false;

// bridge_initRemixApi can succeed even when the bridge has not exposed the
// Remix API.  In that state the function table is valid, but every
// SetConfigVariable call returns an error and blocks in the bridge.  Latch the
// first such error and stop entering the per-frame path for this process.
static bool g_sb_remixApiUnavailable = false;

static void SB_DisableRemixApi() {
    g_sb_remixApiUnavailable = true;
    g_sb_remixInitialized = false;
    memset(&g_sb_remixInterface, 0, sizeof(g_sb_remixInterface));
}

static bool SB_InitRemixApi() {
    if (g_sb_remixApiUnavailable || g_sb_remixInitAttempted) return g_sb_remixInitialized;
    g_sb_remixInitAttempted = true;
    remixapi_ErrorCode status = remixapi::bridge_initRemixApi(&g_sb_remixInterface);
    if (status != REMIXAPI_ERROR_CODE_SUCCESS) return false;
    g_sb_remixInitialized = true;
    OutputDebugStringA("[SkyBrightness] Remix API OK!");
    return true;
}

static bool SB_SetConfigVariable(const char* key, const char* value) {
    if (g_sb_remixApiUnavailable || !g_sb_remixInitialized ||
        !g_sb_remixInterface.SetConfigVariable)
        return false;

    const remixapi_ErrorCode status =
        g_sb_remixInterface.SetConfigVariable(key, value);
    if (status == REMIXAPI_ERROR_CODE_NOT_INITIALIZED) {
        SB_DisableRemixApi();
        return false;
    }
    return true;
}

// ============================================================
// GTA VC addresses (copied from SunMoon_plus.cpp)
// ============================================================
static int16_t& SB_GetNewWeatherType() { return *(int16_t*)0xA10A2E; }
static uint8_t& SB_GetCurrentHour() { return *(uint8_t*)0xA10B6B; }
static uint8_t& SB_GetCurrentMinute() { return *(uint8_t*)0xA10B92; }

// ============================================================
// INI Config
// ============================================================
static bool  g_sb_enable = true;
static float g_sb_transitionSeconds = 10.0f;
static float g_sb_writeThreshold = 0.002f;
static float g_sb_defaultBrightness = 0.25f;

// Column-major brightness curve: g_sb_curve[col][hour]
// col 0 = SUNNY, col 1 = EXTRASUNNY, col 2 = CLOUDY/FOGGY, col 3 = RAINY/HURRICANE
static float g_sb_curve[4][24];

// ============================================================
// INI helper (mirrors ReadFloatINI in SunMoon_plus.cpp)
// ============================================================
static float SB_ReadFloat(const char* section, const char* key, float def, const char* iniPath) {
    char buf[64];
    char defStr[32];
    _snprintf_s(defStr, sizeof(defStr), _TRUNCATE, "%g", def);
    coreini::readStringA(section, key, defStr, buf, sizeof(buf), iniPath);
    return (float)atof(buf);
}

// ============================================================
// INI Load
// ============================================================
static void SB_LoadINI() {
    // Locate own module directory — mirrors LoadSunMoonINI pattern exactly.
    char dllPath[MAX_PATH] = { 0 };
    HMODULE hMod = nullptr;
    GetModuleHandleExA(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        (LPCSTR)&SB_LoadINI,
        &hMod);
    if (hMod)
        GetModuleFileNameA(hMod, dllPath, MAX_PATH);
    else
        OutputDebugStringA("[SkyBrightness] WARNING: Could not locate own module; using defaults.");

    char* lastSlash = strrchr(dllPath, '\\');
    if (lastSlash)
        *(lastSlash + 1) = '\0';
    else
        dllPath[0] = '\0';

    char iniPath[MAX_PATH];
    _snprintf_s(iniPath, sizeof(iniPath), _TRUNCATE, "%sVCRTXRemix\\SkyBrightness.ini", dllPath);

    g_sb_enable = (int)SB_ReadFloat("General", "Enable", 1.0f, iniPath) != 0;
    g_sb_transitionSeconds = SB_ReadFloat("General", "WeatherTransitionSeconds", 10.0f, iniPath);
    g_sb_writeThreshold = SB_ReadFloat("General", "WriteThreshold", 0.002f, iniPath);
    g_sb_defaultBrightness = SB_ReadFloat("General", "DefaultBrightness", 0.25f, iniPath);

    if (g_sb_transitionSeconds < 0.1f) g_sb_transitionSeconds = 0.1f;
    if (g_sb_writeThreshold < 0.0f) g_sb_writeThreshold = 0.0f;

    // Parse 24 Hour lines, each with 4 comma-separated float values.
    for (int h = 0; h < 24; ++h) {
        char key[16];
        _snprintf_s(key, sizeof(key), _TRUNCATE, "Hour%d", h);
        char raw[256];
        char defStr[64];
        // Build a sensible default string for missing hours
        _snprintf_s(defStr, sizeof(defStr), _TRUNCATE, "%g, %g, %g, %g",
            g_sb_defaultBrightness, g_sb_defaultBrightness,
            g_sb_defaultBrightness, g_sb_defaultBrightness);
        coreini::readStringA("Brightness", key, defStr, raw, sizeof(raw), iniPath);

        // Parse up to 4 comma-separated tokens robustly.
        float vals[4] = {
            g_sb_defaultBrightness, g_sb_defaultBrightness,
            g_sb_defaultBrightness, g_sb_defaultBrightness
        };
        char  copy[256];
        _snprintf_s(copy, sizeof(copy), _TRUNCATE, "%s", raw);
        char* ctx = nullptr;
        char* token = strtok_s(copy, ",", &ctx);
        for (int col = 0; col < 4 && token != nullptr; ++col) {
            vals[col] = (float)atof(token);
            token = strtok_s(nullptr, ",", &ctx);
        }

        for (int col = 0; col < 4; ++col)
            g_sb_curve[col][h] = vals[col];
    }

    char dbg[512];
    _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
        "[SkyBrightness] INI loaded from: %s  Enable=%d  TransitionSeconds=%.2f"
        "  WriteThreshold=%.4f  DefaultBrightness=%.4f",
        iniPath, (int)g_sb_enable, g_sb_transitionSeconds,
        g_sb_writeThreshold, g_sb_defaultBrightness);
    OutputDebugStringA(dbg);
}

// ============================================================
// Map weather type to brightness column.
// Returns -1 for EXTRACOLORS / out-of-range (use DefaultBrightness).
// ============================================================
static int SB_WeatherToCol(int weather) {
    switch (weather) {
    case 0: return 0;  // SUNNY
    case 4: return 1;  // EXTRASUNNY
    case 1: // CLOUDY
    case 3: return 2;  // FOGGY
    case 2: // RAINY
    case 5: return 3;  // HURRICANE
    default: return -1; // EXTRACOLORS (6) or out-of-range
    }
}

// ============================================================
// Compute the target brightness for the current weather + time,
// with sub-hour smoothing (linear interpolation by minute/60).
// ============================================================
static float SB_GetTargetBrightness() {
    int weather = (int)SB_GetNewWeatherType();
    int col = SB_WeatherToCol(weather);
    if (col < 0) return g_sb_defaultBrightness;  // EXTRACOLORS / out-of-range

    int hour = (int)SB_GetCurrentHour();
    int minute = (int)SB_GetCurrentMinute();
    if (hour < 0 || hour >= 24) hour = 0;
    if (minute < 0 || minute >= 60) minute = 0;

    int nextHour = (hour + 1) % 24;
    float t = (float)minute / 60.0f;

    float a = g_sb_curve[col][hour];
    float b = g_sb_curve[col][nextHour];
    return a + (b - a) * t;
}

// ============================================================
// Weather-change smoothing state (mirrors SunMoon_plus.cpp pattern)
// ============================================================
static int   g_sb_lastWeather = -1;
static bool  g_sb_fading = false;
static float g_sb_fadeElapsed = 0.0f;
static float g_sb_fadeStartValue = 0.0f;  // blended brightness at the moment weather changed

static float g_sb_currentBlended = -1.0f; // -1 = not yet initialised
static float g_sb_lastWritten = -999.0f;

// ============================================================
// Per-frame update: advance smoothing state, push value if needed.
// ============================================================
static void SB_Update() {
    if (!g_sb_enable) return;
    if (g_sb_remixApiUnavailable || !g_sb_remixInitialized ||
        !g_sb_remixInterface.SetConfigVariable) return;

    int curWeather = (int)SB_GetNewWeatherType();
    float target = SB_GetTargetBrightness();

    // First frame: snap to target directly.
    if (g_sb_currentBlended < 0.0f) {
        g_sb_currentBlended = target;
        g_sb_lastWeather = curWeather;
    }

    if (curWeather != g_sb_lastWeather) {
        // Weather changed: record the current blended value as the fade start point.
        g_sb_fadeStartValue = g_sb_currentBlended;
        g_sb_fading = true;
        g_sb_fadeElapsed = 0.0f;
        g_sb_lastWeather = curWeather;
    }

    if (g_sb_fading) {
        // Advance elapsed using the same time-step convention as SunMoon_plus.cpp.
        // CTimer::ms_fTimeStep is in game ticks at the 50 fps baseline; dividing
        // by 50 converts to seconds so g_sb_transitionSeconds is in real seconds.
        float dt = CTimer::ms_fTimeStep / 50.0f;
        g_sb_fadeElapsed += dt;

        if (g_sb_fadeElapsed >= g_sb_transitionSeconds) {
            g_sb_fading = false;
            g_sb_currentBlended = target;
        }
        else {
            float ft = g_sb_fadeElapsed / g_sb_transitionSeconds;
            ft = ft * ft * (3.0f - 2.0f * ft); // smoothstep
            g_sb_currentBlended = g_sb_fadeStartValue + (target - g_sb_fadeStartValue) * ft;
        }
    }
    else {
        // Not fading: follow the time-of-day interpolation directly.
        g_sb_currentBlended = target;
    }

    // Clamp to avoid negative brightness values.
    if (g_sb_currentBlended < 0.0f) g_sb_currentBlended = 0.0f;

    // Write every frame so the per-minute (≈per-real-second) interpolated
    // value is always reflected in the Remix runtime, giving smooth
    // per-game-minute transitions. WriteThreshold is no longer used to gate
    // writes (see INI note). g_sb_lastWritten is kept for potential future use.
    char buf[32];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%.4f", g_sb_currentBlended);
    SB_SetConfigVariable("rtx.skyBrightness", buf);
    g_sb_lastWritten = g_sb_currentBlended;
}

// ============================================================
// Plugin
// ============================================================
using namespace plugin;

class SkyBrightnessPlugin {
public:
    SkyBrightnessPlugin() {
        Events::initGameEvent += []() {
            SB_LoadINI();
            ColorFix_Install();
            worldmesh::install();
            };

        // ============================================================
        // ColorFix 烧毁检测（v10）：
        // 每个载具渲染前由游戏传入 CVehicle*，读取 bRenderScorched
        // 决定是否把该载具材质颜色 RGB × 0.1（模拟原版爆炸变黑）。
        // 行人/物体/帧末渲染事件用于复位标志，避免误伤其他实体。
        // ============================================================
        Events::vehicleRenderEvent += [](CVehicle* v) {
            ColorFix_SetScorchedFlag(v && v->bRenderScorched);
            ColorFix_SetRenderClass(1);   // WetTagProbe (M2): vehicle window
            };
        // NOTE (M3): do NOT reset the class at vehicleRenderEvent.after -
        // vehicle atomics with alpha materials (chassis/door on many models)
        // are deferred to CVisibilityPlugins' alpha list and rendered AFTER
        // CEntity::Render returns (RenderAlphaAtomics). Closing the window
        // early misclassifies them as world. The reset stays with the next
        // ped/object/scene event, matching the original design.
        Events::pedRenderEvent += [](CPed*) {
            ColorFix_SetScorchedFlag(false);
            ColorFix_SetRenderClass(2);   // WetTagProbe (M2): back to world
            };
        Events::objectRenderEvent += [](CObject*) {
            ColorFix_SetScorchedFlag(false);
            ColorFix_SetRenderClass(2);   // WetTagProbe (M2): back to world
            };
        Events::renderSceneEvent += []() {
            ColorFix_SetScorchedFlag(false);
            ColorFix_SetRenderClass(2);   // WetTagProbe (M2): frame end -> world
            };
        // M3: the effects pass (CRubbish newspapers/leaves, glass, particles)
        // renders atomics directly without CEntity::Render, so the funnel hook
        // never resets the class for them and they would inherit class 1 from
        // a previously rendered vehicle. Force world class before the pass.
        Events::renderEffectsEvent.before += []() {
            ColorFix_SetRenderClass(2);
            };

        Events::drawingEvent.before += []() {
            // Im2D/Im3D overlays must not inherit the last vehicle's RGB scale.
            ColorFix_SetScorchedFlag(false);
            if (!g_sb_remixInitialized && !g_sb_remixInitAttempted) {
                HMODULE hD3D9 = GetModuleHandleA("d3d9.dll");
                if (hD3D9) SB_InitRemixApi();
            }
            };

        Events::gameProcessEvent += []() {
            if (corebench::enabled(corebench::SkyBrightness)) SB_Update();
            };
    }
} skyBrightnessPlugin;

void CoreReloadSkyBrightness() { SB_LoadINI(); g_sb_lastWeather = -1; g_sb_lastWritten = -999.0f; }
