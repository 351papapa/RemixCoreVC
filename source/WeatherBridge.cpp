#include "WeatherBridge.h"
#include "Config.h"
#include "CWeather.h"
#include "GameLogPath.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>

// ============================================================
// VC weather -> Remix Plus weather-preset bridge.
//
// The fork's WeatherBlender (rtx_weather.cpp) is dormant until the game side
// writes two GameStateStore keys via SetGameValue:
//   __weather.target        = preset name ("" returns to dormant)
//   __weather.blend_seconds = crossfade duration (float as string)
// Once active, the blender lerps 63 rtx.weather.preset.<name>.* fields onto
// the Derived layer each frame, INCLUDING precipitationIntensity which drives
// the runtime-internal PrecipitationSystem (GPU particle rain/snow/sand).
//
// VC has 6 real weather ids (reVC Weather.h):
//   0 SUNNY 1 CLOUDY 2 RAINY 3 FOGGY 4 EXTRA_SUNNY 5 HURRICANE
// (WEATHER_EXTRACOLOURS=6 is a CTimeCycle colour filter, not a weather slot.)
// ============================================================

static bool   g_wbEnabled = false;
static float  g_wbTransitionSeconds = 15.0f;
// Full-strength precipitation (1.0) makes the runtime's GPU rain/volumetric
// path change frame cost sharply on this title. Keep the visual weather preset,
// but cap the particle intensity with a small configurable override.
static float  g_wbRainIntensity = 0.75f;
static float  g_wbStormIntensity = 0.85f;
static bool   g_wbIntensityApplied = false;

// Default mapping; every entry overridable via [WeatherBridge] Preset0..5.
static const char* g_wbPresets[6] = {
    "clear",         // 0 SUNNY
    "partlyCloudy",  // 1 CLOUDY
    "rainstorm",     // 2 RAINY      (precipitationIntensity 0.80 -> particle rain)
    "foggy",         // 3 FOGGY
    "clear",         // 4 EXTRA_SUNNY
    "thunderstorm",  // 5 HURRICANE  (intensity 1.00 + lightning strikes)
};

static int  g_lastWeatherSent = -1;
static bool g_setGameValueWarned = false;
static char g_iniPath[MAX_PATH] = { 0 };
static bool g_iniMissing = false;

static void WB_ResolveIniPath(char* out, size_t cap)
{
    HMODULE hMod = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCSTR>(&WB_ResolveIniPath), &hMod))
        hMod = nullptr;
    if (!hMod) hMod = GetModuleHandleA("RTXLights.asi");
    if (!hMod) hMod = GetModuleHandleA("RTXLights.dll");

    char dllPath[MAX_PATH] = { 0 };
    if (hMod)
        GetModuleFileNameA(hMod, dllPath, MAX_PATH);

    char* lastSlash = strrchr(dllPath, '\\');
    if (lastSlash)
        *(lastSlash + 1) = '\0';
    else
        dllPath[0] = '\0';

    _snprintf_s(out, cap, _TRUNCATE, "%sVCRTXRemix\\RTXLights.ini", dllPath);
}

void WeatherBridge_LoadConfig()
{
    WB_ResolveIniPath(g_iniPath, sizeof(g_iniPath));

    g_iniMissing = (GetFileAttributesA(g_iniPath) == INVALID_FILE_ATTRIBUTES);

    g_wbEnabled = (GetPrivateProfileIntA("WeatherBridge", "Enabled", 0, g_iniPath) != 0);
    {
        char defStr[16];
        _snprintf_s(defStr, sizeof(defStr), _TRUNCATE, "%.1f", g_wbTransitionSeconds);
        char buf[32];
        GetPrivateProfileStringA("WeatherBridge", "TransitionSeconds", defStr, buf, sizeof(buf), g_iniPath);
        g_wbTransitionSeconds = (float)atof(buf);
    }

    {
        char buf[32];
        GetPrivateProfileStringA("WeatherBridge", "RainPrecipitationIntensity", "0.75",
            buf, sizeof(buf), g_iniPath);
        g_wbRainIntensity = (float)atof(buf);
        GetPrivateProfileStringA("WeatherBridge", "StormPrecipitationIntensity", "0.85",
            buf, sizeof(buf), g_iniPath);
        g_wbStormIntensity = (float)atof(buf);
        if (g_wbRainIntensity < 0.0f) g_wbRainIntensity = 0.0f;
        if (g_wbRainIntensity > 1.0f) g_wbRainIntensity = 1.0f;
        if (g_wbStormIntensity < 0.0f) g_wbStormIntensity = 0.0f;
        if (g_wbStormIntensity > 1.0f) g_wbStormIntensity = 1.0f;
    }

    char buf[64];
    for (int i = 0; i < 6; i++) {
        char key[16];
        _snprintf_s(key, sizeof(key), _TRUNCATE, "Preset%d", i);
        GetPrivateProfileStringA("WeatherBridge", key, g_wbPresets[i], buf, sizeof(buf), g_iniPath);
        // keep a static copy
        static char presetStorage[6][32];
        strncpy_s(presetStorage[i], buf, _TRUNCATE);
        g_wbPresets[i] = presetStorage[i];
    }

    if (g_wbTransitionSeconds < 0.1f) g_wbTransitionSeconds = 0.1f;
    g_lastWeatherSent = -1;
    g_wbIntensityApplied = false;

    char dbg[384];
    _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
        "[WeatherBridge] Config loaded (%s): Enabled=%d Transition=%.1fs Map: sunny=%s cloudy=%s rainy=%s foggy=%s extrasunny=%s hurricane=%s%s",
        g_iniMissing ? "MISSING" : g_iniPath,
        (int)g_wbEnabled, g_wbTransitionSeconds,
        g_wbPresets[0], g_wbPresets[1], g_wbPresets[2],
        g_wbPresets[3], g_wbPresets[4], g_wbPresets[5],
        g_iniMissing ? " [INI MISSING - defaults in use]" : "");
    OutputDebugStringA(dbg);
}

void WeatherBridge_ResetForLoad()
{
    g_lastWeatherSent = -1;
    g_setGameValueWarned = false;
}

void WeatherBridge_Update()
{
    if (!g_wbEnabled || !g_remixInitialized)
        return;

    if (!g_remixInterface.SetGameValue) {
        if (!g_setGameValueWarned) {
            g_setGameValueWarned = true;
            OutputDebugStringA("[WeatherBridge] remix interface has no SetGameValue - fork too old for __weather keys!");
        }
        return;
    }

    if (!g_wbIntensityApplied && g_remixInterface.SetConfigVariable) {
        auto applyIntensity = [](const char* preset, float value) {
            char key[160], val[32];
            _snprintf_s(key, sizeof(key), _TRUNCATE,
                "rtx.weather.preset.%s.%s_precipitationIntensity", preset, preset);
            _snprintf_s(val, sizeof(val), _TRUNCATE, "%.3f", value);
            return g_remixInterface.SetConfigVariable(key, val);
        };
        const remixapi_ErrorCode rainHr = applyIntensity(g_wbPresets[2], g_wbRainIntensity);
        const remixapi_ErrorCode stormHr = applyIntensity(g_wbPresets[5], g_wbStormIntensity);
        char dbg[240];
        _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
            "[WeatherBridge] precipitation caps rain=%.3f storm=%.3f set=%d/%d",
            g_wbRainIntensity, g_wbStormIntensity, (int)rainHr, (int)stormHr);
        OutputDebugStringA(dbg);
        FILE* log = nullptr;
        if (fopen_s(&log, GameLogPath("WeatherBridge.log"), "a") == 0 && log) {
            fprintf(log, "%s\n", dbg);
            fclose(log);
        }
        g_wbIntensityApplied = (rainHr == REMIXAPI_ERROR_CODE_SUCCESS
            && stormHr == REMIXAPI_ERROR_CODE_SUCCESS);
    }

    const short w = CWeather::NewWeatherType;
    if (w < 0 || w > 5) return;

    if (w == g_lastWeatherSent)
        return;
    char secondsBuf[16];
    _snprintf_s(secondsBuf, sizeof(secondsBuf), _TRUNCATE, "%.1f", g_wbTransitionSeconds);

    // Write duration first so the blender reads both on the same frame.
    remixapi_ErrorCode hr1 = g_remixInterface.SetGameValue("__weather.blend_seconds", secondsBuf);
    remixapi_ErrorCode hr2 = g_remixInterface.SetGameValue("__weather.target", g_wbPresets[w]);

    char dbg[192];
    _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
        "[WeatherBridge] vc weather %d -> '%s' (%.1fs)  setBlend=%d setTarget=%d",
        (int)w, g_wbPresets[w], g_wbTransitionSeconds, (int)hr1, (int)hr2);
    OutputDebugStringA(dbg);
    if (hr1 == REMIXAPI_ERROR_CODE_SUCCESS && hr2 == REMIXAPI_ERROR_CODE_SUCCESS)
        g_lastWeatherSent = w;
}
