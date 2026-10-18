#include "EmissiveControl.h"
#include "Config.h"
#include "CGame.h"
#include "CWeather.h"
#include "CTimer.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cmath>

// ============================================================
// Config State
// ============================================================
static bool  g_emissiveEnabled = false;
static int   g_dayStartHour = 5;
static int   g_nightStartHour = 19;
static int   g_transitionMinutes = 15;
static float g_dayEmissiveIntensity = 0.0f;
static float g_nightEmissiveIntensity = 1.0f;
static float g_indoorEmissiveIntensity = 1.0f;
static float g_rainyDayEmissiveIntensity = 0.005f;
static float g_stormyDayEmissiveIntensity = 0.0075f;
static float g_foggyDayEmissiveIntensity = 0.1f;

// Cross-weather fade uses the SAME smoothstep pattern as the day/night transition:
// on a weather-id change we record the value at that moment and lerp to the new
// target over [WeatherBridge] TransitionSeconds. No separate rate-integrator.
static float g_weatherFadeSeconds = 15.0f;
static short g_prevWeather = -1;          // weather id last frame
static float g_wxFadeFrom = 0.0f;         // blend start value when weather changed
static float g_lastBlendedDayTarget = 0.0f; // blend output written last frame
static DWORD g_wxFadeStartTick = 0;       // GetTickCount at the moment weather changed
static bool  g_wxFading = false;

// Diagnostics: resolved ini path, missing-file flag, last written value,
// and a periodic debug dump so a mid-session "emissive stuck" repro can be
// attributed to either the game side (wrong computed value / stopped writes)
// or the runtime side (writes sent but not applied).
static char     g_iniPath[MAX_PATH] = { 0 };
static bool     g_iniMissing = false;
static float    g_lastWrittenValue = -1.0f;
static DWORD    g_lastWrittenTick = 0;
static uint32_t g_lastDbgTick = 0;

// Resolve the ini path from THIS module's own base address so it keeps working
// even if the asi file is renamed (the old GetModuleHandleA("RTXLights.asi")
// lookup silently failed in that case and left Enabled=0 with no ini at all).
static void ResolveIniPath(char* out, size_t cap)
{
    HMODULE hMod = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCSTR>(&ResolveIniPath), &hMod))
        hMod = nullptr;
    if (!hMod) hMod = GetModuleHandleA("RTXLights.asi");
    if (!hMod) hMod = GetModuleHandleA("RTXLights.dll");

    char dllPath[MAX_PATH] = { 0 };
    if (hMod)
        GetModuleFileNameA(hMod, dllPath, MAX_PATH);
    else
        OutputDebugStringA("[EmissiveControl] WARNING: could not resolve own module; ini falls back to CWD.");

    char* lastSlash = strrchr(dllPath, '\\');
    if (lastSlash)
        *(lastSlash + 1) = '\0';
    else
        dllPath[0] = '\0';

    _snprintf_s(out, cap, _TRUNCATE, "%sVCRTXRemix\\RTXLights.ini", dllPath);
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
    GetPrivateProfileStringA(section, key, defStr, buf, sizeof(buf), iniPath);
    return (float)atof(buf);
}

// ============================================================
// EmissiveControl_LoadConfig
// ============================================================
void EmissiveControl_LoadConfig()
{
    ResolveIniPath(g_iniPath, sizeof(g_iniPath));

    g_iniMissing = (GetFileAttributesA(g_iniPath) == INVALID_FILE_ATTRIBUTES);
    if (g_iniMissing) {
        char buf[MAX_PATH + 96];
        _snprintf_s(buf, sizeof(buf), _TRUNCATE,
            "[EmissiveControl] ERROR: ini not found: %s — Enabled defaults to 0 and emissive control stays OFF for this session!", g_iniPath);
        OutputDebugStringA(buf);
    }

    g_emissiveEnabled = (GetPrivateProfileIntA("EmissiveControl", "Enabled", 0, g_iniPath) != 0);
    g_dayStartHour = GetPrivateProfileIntA("EmissiveControl", "DayStartHour", 5, g_iniPath);
    g_nightStartHour = GetPrivateProfileIntA("EmissiveControl", "NightStartHour", 19, g_iniPath);
    g_transitionMinutes = GetPrivateProfileIntA("EmissiveControl", "TransitionMinutes", 15, g_iniPath);

    if (g_transitionMinutes < 0) g_transitionMinutes = 0;

    g_dayEmissiveIntensity = ReadFloat("EmissiveControl", "DayEmissiveIntensity", 0.0f, g_iniPath);
    g_nightEmissiveIntensity = ReadFloat("EmissiveControl", "NightEmissiveIntensity", 1.0f, g_iniPath);
    g_indoorEmissiveIntensity = ReadFloat("EmissiveControl", "IndoorEmissiveIntensity", 1.0f, g_iniPath);
    g_foggyDayEmissiveIntensity = ReadFloat("EmissiveControl", "FoggyDayEmissiveIntensity", 0.1f, g_iniPath);
    // Reuse WeatherBridge's transition duration so weather-driven effects stay in sync.
    g_weatherFadeSeconds = ReadFloat("WeatherBridge", "TransitionSeconds", 15.0f, g_iniPath);
    if (g_weatherFadeSeconds < 0.1f) g_weatherFadeSeconds = 0.1f;
    g_rainyDayEmissiveIntensity = ReadFloat("EmissiveControl", "RainyDayEmissiveIntensity", 0.005f, g_iniPath);
    g_stormyDayEmissiveIntensity = ReadFloat("EmissiveControl", "StormyDayEmissiveIntensity", 0.0075f, g_iniPath);

    char buf[512];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE,
        "[EmissiveControl] Config loaded (%s): Enabled=%d DayStart=%d NightStart=%d TransMinutes=%d DayIntensity=%.4g NightIntensity=%.4g IndoorIntensity=%.4g",
        g_iniPath,
        (int)g_emissiveEnabled, g_dayStartHour, g_nightStartHour, g_transitionMinutes,
        g_dayEmissiveIntensity, g_nightEmissiveIntensity, g_indoorEmissiveIntensity);
    OutputDebugStringA(buf);
}

// ============================================================
// EmissiveControl_Update
// ============================================================
static void EmitDebugLine(int area, int hour, int minute, float emissive, bool writeOk)
{
    uint32_t now = GetTickCount();
    if (now - g_lastDbgTick < 2000)
        return;
    g_lastDbgTick = now;

    char dbg[160];
    _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
        "[EmissiveControl] area=%d %02d:%02d -> %.4f (last=%.4f) write=%s ini=%s",
        area, hour, minute, emissive, g_lastWrittenValue,
        writeOk ? "ok" : "FAIL",
        g_iniMissing ? "MISSING" : g_iniPath);
    OutputDebugStringA(dbg);
}

void EmissiveControl_Update()
{
    if (!g_emissiveEnabled || !g_remixInitialized)
        return;

    if (!g_remixInterface.SetConfigVariable) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            OutputDebugStringA("[EmissiveControl] remix interface has no SetConfigVariable pointer!");
        }
        return;
    }

    const int area = CGame::currArea;
    int hour = 0, minute = 0;

    // ---- 1) Compute the weather-driven DAY target (instant, by weather id) ----
    const short wx = CWeather::NewWeatherType;
    float dayTarget = g_dayEmissiveIntensity;
    if (wx == 2)                  // RAINY
        dayTarget = g_rainyDayEmissiveIntensity;
    else if (wx == 5)             // STORMY/HURRICANE
        dayTarget = g_stormyDayEmissiveIntensity;
    else if (wx == 3)             // FOGGY
        dayTarget = g_foggyDayEmissiveIntensity;

    // ---- 2) Cross-weather fade (same smoothstep pattern as day/night) ----
    // On a weather change, remember the current dayTarget and start a timed blend
    // to the new one over [WeatherBridge] TransitionSeconds.
    // g_lastBlendedDayTarget holds the value written LAST frame (the blend output).
    // On a weather change we fade from that held value to the new dayTarget.
    if (g_prevWeather < 0) {                 // first frame: snap, no fade
        g_prevWeather = wx;
        g_lastBlendedDayTarget = dayTarget;
        g_wxFading = false;
    }
    if (wx != g_prevWeather) {               // weather changed: fade from last frame's output
        g_wxFadeFrom = g_lastBlendedDayTarget;
        g_wxFading = true;
        g_wxFadeStartTick = GetTickCount();
        g_prevWeather = wx;
    }

    float blendedDayTarget = dayTarget;
    if (g_wxFading) {
        const float elapsed = (float)(GetTickCount() - g_wxFadeStartTick) * 0.001f;
        if (elapsed >= g_weatherFadeSeconds) {
            g_wxFading = false;
            blendedDayTarget = dayTarget;
        } else {
            float ft = (g_weatherFadeSeconds > 0.0f) ? (elapsed / g_weatherFadeSeconds) : 1.0f;
            ft = ft * ft * (3.0f - 2.0f * ft);  // smoothstep, identical to dawn/dusk
            blendedDayTarget = g_wxFadeFrom + (dayTarget - g_wxFadeFrom) * ft;
        }
    }
    g_lastBlendedDayTarget = blendedDayTarget;   // remember for next frame's fade start

    // ---- 3) Day/night cycle applied on top of the (possibly weather-faded) day target ----
    float emissive;
    if (area != 0) {
        // Indoors: always restore full emissive
        emissive = g_indoorEmissiveIntensity;
        hour = (int)*(uint8_t*)0xA10B6B;
        minute = (int)*(uint8_t*)0xA10B92;
    }
    else {
        hour = (int)*(uint8_t*)0xA10B6B;
        minute = (int)*(uint8_t*)0xA10B92;

        float timeH = (float)hour + (float)minute / 60.0f;
        float transH = (float)g_transitionMinutes / 60.0f;
        float dayStart = (float)g_dayStartHour;
        float nightStart = (float)g_nightStartHour;
        float dayTransEnd = dayStart + transH;
        float nightTransEnd = nightStart + transH;

        if (timeH >= dayTransEnd && timeH < nightStart) {
            emissive = blendedDayTarget;                       // full day
        }
        else if (timeH >= nightTransEnd || timeH < dayStart) {
            emissive = g_nightEmissiveIntensity;               // full night
        }
        else if (timeH >= dayStart && timeH < dayTransEnd) {
            float t = (transH > 0.0f) ? (timeH - dayStart) / transH : 1.0f;
            t = t * t * (3.0f - 2.0f * t);                     // dawn smoothstep
            emissive = g_nightEmissiveIntensity + (blendedDayTarget - g_nightEmissiveIntensity) * t;
        }
        else {
            float t = (transH > 0.0f) ? (timeH - nightStart) / transH : 1.0f;
            t = t * t * (3.0f - 2.0f * t);                     // dusk smoothstep
            emissive = blendedDayTarget + (g_nightEmissiveIntensity - blendedDayTarget) * t;
        }
    }

    const float outValue = emissive;

    // Throttle IPC writes: SetConfigVariable takes a cross-thread mutex + builds
    // std::strings + does a hash lookup + parses the value EVERY call, which caused
    // periodic micro-hitches. In steady state (no weather fade running, no day/night
    // transition) the value is constant, so only write when it actually changed.
    // While a fade IS running the value moves each frame and we keep writing.
    if (fabsf(outValue - g_lastWrittenValue) < 0.0015f
        && DWORD(GetTickCount() - g_lastWrittenTick) < 50)
        return;

    char valStr[32];
    _snprintf_s(valStr, sizeof(valStr), _TRUNCATE, "%f", outValue);
    bool writeOk = g_remixInterface.SetConfigVariable("rtx.emissiveIntensity", valStr)
        == REMIXAPI_ERROR_CODE_SUCCESS;
    if (writeOk) {
        g_lastWrittenValue = outValue;
        g_lastWrittenTick = GetTickCount();
    }
    // Periodic debug dump disabled (was spamming the debugger every 2s and
    // contributing to frame hitches). Re-enable EmitDebugLine only when debugging.
}
