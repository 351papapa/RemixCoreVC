#include "CoreIni.h"
#include "RoughnessControl.h"
#include "Config.h"
#include "CGame.h"
#include "CTimer.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cmath>

// ============================================================
// Config State
// ============================================================
static bool  g_roughnessEnabled = false;
static float g_transitionSeconds = 10.0f;

static float g_rainyLegacyRoughness = 0.35f;
static float g_rainyPBRRoughnessScale = 0.5f;
static float g_stormyLegacyRoughness = 0.14f;
static float g_stormyPBRRoughnessScale = 0.2f;
static float g_defaultLegacyRoughness = 0.7f;
static float g_defaultPBRRoughnessScale = 1.0f;

// ============================================================
// Transition State
// ============================================================
static int   g_lastWeather = -1;
static bool  g_fading = false;
static float g_fadeElapsed = 0.0f;

static float g_oldLegacyRoughness = 0.7f;
static float g_oldPBRRoughnessScale = 1.0f;

static float g_blendedLegacyRoughness = 0.7f;
static float g_blendedPBRRoughnessScale = 1.0f;
static bool  g_haveWrittenValues = false;
static float g_lastWrittenLegacy = 0.0f;
static float g_lastWrittenPBR = 0.0f;
static int   g_lastWrittenArea = -1;
static DWORD g_lastWrittenTick = 0;

static void WriteRoughnessIfChanged(float legacy, float pbr, int area)
{
    // SetConfigVariable crosses the game/runtime bridge and takes a mutex. The
    // previous code did two synchronous writes on every drawing event even when
    // weather and the indoor/outdoor state were unchanged. That turned a stable
    // rain frame into periodic CPU stalls. Keep the transition smooth, but only
    // send values when they materially changed.
    if (g_haveWrittenValues && area == g_lastWrittenArea) {
        const float delta = (fabsf(legacy - g_lastWrittenLegacy) > fabsf(pbr - g_lastWrittenPBR))
            ? fabsf(legacy - g_lastWrittenLegacy) : fabsf(pbr - g_lastWrittenPBR);
        if (delta < 0.0015f && DWORD(GetTickCount() - g_lastWrittenTick) < 50)
            return;
    }

    char legacyStr[32], pbrStr[32];
    _snprintf_s(legacyStr, sizeof(legacyStr), _TRUNCATE, "%f", legacy);
    _snprintf_s(pbrStr, sizeof(pbrStr), _TRUNCATE, "%f", pbr);
    const remixapi_ErrorCode hrLegacy = g_remixInterface.SetConfigVariable(
        "rtx.legacyMaterial.roughnessConstant", legacyStr);
    const remixapi_ErrorCode hrPbr = g_remixInterface.SetConfigVariable(
        "rtx.opaqueMaterial.roughnessScale", pbrStr);
    if (hrLegacy == REMIXAPI_ERROR_CODE_SUCCESS && hrPbr == REMIXAPI_ERROR_CODE_SUCCESS) {
        g_lastWrittenLegacy = legacy;
        g_lastWrittenPBR = pbr;
        g_lastWrittenArea = area;
        g_lastWrittenTick = GetTickCount();
        g_haveWrittenValues = true;
    }
}

// ============================================================
// INI Helper
// ============================================================
static float ReadFloat(const char* section, const char* key, float def,
    const char* iniPath)
{
    char buf[64];
    char defStr[32];
    _snprintf_s(defStr, sizeof(defStr), _TRUNCATE, "%g", def);
    coreini::readStringA(section, key, defStr, buf, sizeof(buf), iniPath);
    return (float)atof(buf);
}

// ============================================================
// RoughnessControl_LoadConfig
// ============================================================
void RoughnessControl_LoadConfig()
{
    char dllPath[MAX_PATH] = { 0 };
    HMODULE hMod = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                       GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(&RoughnessControl_LoadConfig), &hMod);
    if (hMod)
        GetModuleFileNameA(hMod, dllPath, MAX_PATH);
    else
        OutputDebugStringA("[RoughnessControl] WARNING: Could not locate RTXLights module; using defaults.");

    char* lastSlash = strrchr(dllPath, '\\');
    if (lastSlash)
        *(lastSlash + 1) = '\0';
    else
        dllPath[0] = '\0';

    char iniPath[MAX_PATH];
    _snprintf_s(iniPath, sizeof(iniPath), _TRUNCATE, "%sVCRTXRemix\\RTXLights.ini", dllPath);

    g_roughnessEnabled = (coreini::readIntA("RoughnessControl", "Enabled", 0, iniPath) != 0);
    g_transitionSeconds = ReadFloat("RoughnessControl", "TransitionSeconds", 10.0f, iniPath);
    g_rainyLegacyRoughness = ReadFloat("RoughnessControl", "RainyLegacyRoughness", 0.35f, iniPath);
    g_rainyPBRRoughnessScale = ReadFloat("RoughnessControl", "RainyPBRRoughnessScale", 0.5f, iniPath);
    g_stormyLegacyRoughness = ReadFloat("RoughnessControl", "StormyLegacyRoughness", 0.14f, iniPath);
    g_stormyPBRRoughnessScale = ReadFloat("RoughnessControl", "StormyPBRRoughnessScale", 0.2f, iniPath);
    g_defaultLegacyRoughness = ReadFloat("RoughnessControl", "DefaultLegacyRoughness", 0.7f, iniPath);
    g_defaultPBRRoughnessScale = ReadFloat("RoughnessControl", "DefaultPBRRoughnessScale", 1.0f, iniPath);

    if (g_transitionSeconds < 0.1f) g_transitionSeconds = 0.1f;

    // Initialize blended values to defaults so first frame isn't stale
    g_blendedLegacyRoughness = g_defaultLegacyRoughness;
    g_blendedPBRRoughnessScale = g_defaultPBRRoughnessScale;
    g_lastWeather = -1;
    g_haveWrittenValues = false;
    g_lastWrittenArea = -1;

    char buf[512];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE,
        "[RoughnessControl] Config loaded: Enabled=%d TransitionSeconds=%.2f\n"
        "  Rainy: Legacy=%.4g PBRScale=%.4g\n"
        "  Stormy: Legacy=%.4g PBRScale=%.4g\n"
        "  Default: Legacy=%.4g PBRScale=%.4g",
        (int)g_roughnessEnabled, g_transitionSeconds,
        g_rainyLegacyRoughness, g_rainyPBRRoughnessScale,
        g_stormyLegacyRoughness, g_stormyPBRRoughnessScale,
        g_defaultLegacyRoughness, g_defaultPBRRoughnessScale);
    OutputDebugStringA(buf);
}

// ============================================================
// Target roughness values for current weather
// ============================================================
static void GetWeatherTargets(int weather, float& outLegacy, float& outPBR)
{
    switch (weather) {
    case 2: // RAINY
        outLegacy = g_rainyLegacyRoughness;
        outPBR = g_rainyPBRRoughnessScale;
        break;
    case 5: // HURRICANE / STORMY
        outLegacy = g_stormyLegacyRoughness;
        outPBR = g_stormyPBRRoughnessScale;
        break;
    default:
        outLegacy = g_defaultLegacyRoughness;
        outPBR = g_defaultPBRRoughnessScale;
        break;
    }
}

// ============================================================
// RoughnessControl_Update
// ============================================================
void RoughnessControl_Update()
{
    if (!g_roughnessEnabled || !g_remixInitialized)
        return;

    // Indoor: use default roughness values, weather has no effect
    if (CGame::currArea != 0) {
        WriteRoughnessIfChanged(g_defaultLegacyRoughness, g_defaultPBRRoughnessScale, CGame::currArea);
        return;
    }

    int curWeather = (int)*(int16_t*)0xA10A2E;
    if (curWeather < 0 || curWeather > 6) curWeather = 0;

    float targetLegacy, targetPBR;
    GetWeatherTargets(curWeather, targetLegacy, targetPBR);

    if (g_lastWeather == -1) {
        // First frame: snap to target without transition
        g_blendedLegacyRoughness = targetLegacy;
        g_blendedPBRRoughnessScale = targetPBR;
        g_lastWeather = curWeather;
    }
    else if (curWeather != g_lastWeather) {
        // Weather changed: begin transition from current blended values
        g_oldLegacyRoughness = g_blendedLegacyRoughness;
        g_oldPBRRoughnessScale = g_blendedPBRRoughnessScale;
        g_fading = true;
        g_fadeElapsed = 0.0f;
        g_lastWeather = curWeather;
    }

    if (g_fading) {
        float dt = CTimer::ms_fTimeStep / 50.0f; // game ticks at 50fps base -> seconds
        g_fadeElapsed += dt;

        if (g_fadeElapsed >= g_transitionSeconds) {
            g_fading = false;
            g_blendedLegacyRoughness = targetLegacy;
            g_blendedPBRRoughnessScale = targetPBR;
        }
        else {
            float ft = g_fadeElapsed / g_transitionSeconds;
            ft = ft * ft * (3.0f - 2.0f * ft); // smoothstep

            g_blendedLegacyRoughness = g_oldLegacyRoughness + (targetLegacy - g_oldLegacyRoughness) * ft;
            g_blendedPBRRoughnessScale = g_oldPBRRoughnessScale + (targetPBR - g_oldPBRRoughnessScale) * ft;
        }
    }

    WriteRoughnessIfChanged(g_blendedLegacyRoughness, g_blendedPBRRoughnessScale, 0);
}
