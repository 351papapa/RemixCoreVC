#include "CClock.h"
#include "plugin.h"
#include <algorithm>
#include <bridge_remix_api.h>
#include <remix_c.h>
#include "CTimer.h"
#include "config.h"

#include "CWorld.h"
#include "CSector.h"
#include "CPtrList.h"
#include "CPtrNode.h"
#include "CEntity.h"
#include "CModelInfo.h"

#include "rw/rwcore.h"
#include "rw/rpworld.h"

#include <cstring>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <windows.h>
#include <fstream>
#include <string>
#include <algorithm>
#include <vector>

// ============================================================
// Remix API State
// ============================================================
static remixapi_Interface g_remixInterface = { 0 };
static bool g_remixInitialized = false;
static bool g_remixInitAttempted = false;
// bridge_initRemixApi may return a function table while the bridge API is
// disabled.  Calls then synchronously fail in the bridge.  Disable this ASI's
// Remix path after the first failed call instead of retrying every frame.
static bool g_remixApiUnavailable = false;
static bool s_moon0EnabledState = false;
static bool s_moon0EnabledStateValid = false;

static remixapi_LightHandle g_sunLightHandle = nullptr;
static remixapi_LightHandle g_moonLightHandle = nullptr;

static const uint64_t SUN_LIGHT_HASH = 0xFFFF000000000001ULL;
static const uint64_t MOON_LIGHT_HASH = 0xFFFF000000000002ULL;

// ============================================================
// Remix PlusAPI State
// ============================================================
static float g_sunRadianceScale = 5.0f;
static float g_sunAngularDiameter = 0.53f;

static float g_moonRadianceScale = 0.1f;
static float g_moonAngularDiameter = 2.0f;

static float g_sunModelDistance = 200000.0f;
static float g_moonModelDistance = 200000.0f;
static float g_sunAzimuthOffsetDeg = 0.0f;
static float g_sunElevationOffsetDeg = 0.0f;
static int   g_sunAzimuthInvert = 0;
static int   g_skyMode = 0;  // 0 = SkyboxRasterization (show dff models), 1 = PhysicalAtmosphere (hide dff models)

static float g_sunMoonVolumetricScale = 1.0f;

// Per-frame easing time constant for the smoothed sun direction.
// Larger value = smoother but adds more lag; 0.4s is a good default.
// VC game-minute ≈ 1 real second, so without easing each slot boundary
// (every 90 game-minutes) produces a visible shadow step.
static float g_sunSmoothingSeconds = 0.4f;

// Per-weather radiance multipliers (index = weather type: 0=SUNNY,1=CLOUDY,2=RAINY,3=FOGGY,4=EXTRASUNNY,5=HURRICANE,6=EXTRACOLORS)
static float g_sunWeatherRadiance[7] = { 1.0f, 0.3f, 0.15f, 0.25f, 1.2f, 0.1f, 1.0f };
static float g_moonWeatherRadiance[7] = { 1.0f, 0.3f, 0.15f, 0.25f, 1.2f, 0.1f, 1.0f };

// ============================================================
// Weather Transition State (shared with Skybox WeatherTransitionSeconds)
// ============================================================
static float g_weatherTransitionDurationSeconds = 10.0f;

static int   g_lastWeather = -1;
static bool  g_weatherFading = false;
static float g_fadeElapsed = 0.0f;

// Starting values at the moment of weather switch
static float g_oldSunWeatherMul = 1.0f;
static float g_oldMoonWeatherMul = 1.0f;
static float g_oldAlphaMul = 1.0f;

// Current blended values used each frame
static float g_blendedSunWeatherMul = 1.0f;
static float g_blendedMoonWeatherMul = 1.0f;
static float g_blendedAlphaMul = 1.0f;

// ============================================================
// Per-Weather Full Config — replaces __weather.target presets.
// One config block per VC weather id (0..6). Loaded from WeatherConfig.ini
// at game start. During transitions we lerp between configs and push via
// SetConfigVariable; AFTER the transition we STOP writing entirely so
// users can freely tune values via Remix ImGui / direct SetConfigVariable.
// ============================================================
// Legacy Altitude and CloudAnvilBias INI keys have no supported fork options.
struct WeatherFullConfig {
    int   sunColor[3];
    float sunIlluminance;
    int   airColor[3];
    float airScatteringStrength;
    // INI mapping in PushWeatherFullConfig():
    // - SunColor + SunIlluminance -> rtx.atmosphere.sunIlluminance (Vector3)
    // - AirColor + AirScatteringStrength -> rtx.atmosphere.rayleighScattering (Vector3)
    // - Air density is pinned to 1.0f so rayleighScattering stays absolute.
    float dustDensity; // INI DustDensity -> rtx.atmosphere.aerosolDensity
    float nightSkyBrightness;
    int   nightSkyColor[3];
    float cloudCoverageMean;
    float cloudCoverageSpread;
    float cloudDensity;
    float cloudWindSpeed;
    int   cloudColor[3];
};

static bool              g_weatherFullEnable = false;
static WeatherFullConfig g_weatherFull[7];

static WeatherFullConfig g_weatherFullStart{};
static WeatherFullConfig g_weatherFullTarget{};
static bool              g_weatherFullActive = false;
static float             g_weatherFullElapsed = 0.0f;

// ============================================================
// INI Config Helper
// ============================================================
static float ReadFloatINI(const char* section, const char* key, float def, const char* iniPath) {
    char buf[64];
    char defStr[32];
    _snprintf_s(defStr, sizeof(defStr), _TRUNCATE, "%g", def);
    GetPrivateProfileStringA(section, key, defStr, buf, sizeof(buf), iniPath);
    return (float)atof(buf);
}

static int ReadIntINI(const char* section, const char* key, int def, const char* iniPath) {
    char buf[64];
    char defStr[32];
    _snprintf_s(defStr, sizeof(defStr), _TRUNCATE, "%d", def);
    GetPrivateProfileStringA(section, key, defStr, buf, sizeof(buf), iniPath);
    int v = atoi(buf);
    if (v < 0)   v = 0;
    if (v > 255) v = 255;
    return v;
}

static void LoadOneWeatherFullConfig(const char* section, WeatherFullConfig& cfg, const char* iniPath) {
    cfg.sunColor[0] = ReadIntINI(section, "SunColorR", 255, iniPath);
    cfg.sunColor[1] = ReadIntINI(section, "SunColorG", 255, iniPath);
    cfg.sunColor[2] = ReadIntINI(section, "SunColorB", 255, iniPath);
    cfg.sunIlluminance = ReadFloatINI(section, "SunIlluminance", 20.0f, iniPath);
    cfg.airColor[0] = ReadIntINI(section, "AirColorR", 46, iniPath);
    cfg.airColor[1] = ReadIntINI(section, "AirColorG", 92, iniPath);
    cfg.airColor[2] = ReadIntINI(section, "AirColorB", 204, iniPath);
    cfg.airScatteringStrength = ReadFloatINI(section, "AirScatteringStrength", 1.0f, iniPath);
    cfg.dustDensity = ReadFloatINI(section, "DustDensity", 0.3f, iniPath);

    cfg.nightSkyBrightness = ReadFloatINI(section, "NightSkyBrightness", 0.0f, iniPath);
    cfg.nightSkyColor[0] = ReadIntINI(section, "NightSkyColorR", 13, iniPath);
    cfg.nightSkyColor[1] = ReadIntINI(section, "NightSkyColorG", 13, iniPath);
    cfg.nightSkyColor[2] = ReadIntINI(section, "NightSkyColorB", 26, iniPath);

    cfg.cloudCoverageMean = ReadFloatINI(section, "CloudCoverageMean", 0.3f, iniPath);
    cfg.cloudCoverageSpread = ReadFloatINI(section, "CloudCoverageSpread", 0.1f, iniPath);
    cfg.cloudDensity = ReadFloatINI(section, "CloudDensity", 0.5f, iniPath);
    cfg.cloudWindSpeed = ReadFloatINI(section, "CloudWindSpeed", 0.05f, iniPath);
    cfg.cloudColor[0] = ReadIntINI(section, "CloudColorR", 255, iniPath);
    cfg.cloudColor[1] = ReadIntINI(section, "CloudColorG", 255, iniPath);
    cfg.cloudColor[2] = ReadIntINI(section, "CloudColorB", 255, iniPath);
}

static void LoadWeatherFullConfigsINI(const char* dllDir) {
    char iniPath[MAX_PATH];
    _snprintf_s(iniPath, sizeof(iniPath), _TRUNCATE, "%sVCRTXRemix\\WeatherConfig.ini", dllDir);

    g_weatherFullEnable = (int)ReadFloatINI("General", "Enable", 0.0f, iniPath) != 0;

    static const char* kSectionNames[7] = {
        "Weather_SUNNY", "Weather_CLOUDY", "Weather_RAINY", "Weather_FOGGY",
        "Weather_EXTRASUNNY", "Weather_HURRICANE", "Weather_EXTRACOLORS"
    };
    for (int i = 0; i < 7; ++i) {
        LoadOneWeatherFullConfig(kSectionNames[i], g_weatherFull[i], iniPath);
    }

    char dbg[512];
    _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
        "[SunMoon] WeatherFullConfig loaded from: %s (Enable=%d)",
        iniPath, (int)g_weatherFullEnable);
    OutputDebugStringA(dbg);
}

static void LoadSunMoonINI() {
    char dllPath[MAX_PATH] = { 0 };
    HMODULE hMod = nullptr;
    GetModuleHandleExA(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        (LPCSTR)&LoadSunMoonINI,
        &hMod);
    if (hMod)
        GetModuleFileNameA(hMod, dllPath, MAX_PATH);
    else
        OutputDebugStringA("[SunMoon] WARNING: Could not locate own module; using defaults.");

    char* lastSlash = strrchr(dllPath, '\\');
    if (lastSlash)
        *(lastSlash + 1) = '\0';
    else
        dllPath[0] = '\0';

    char iniPath[MAX_PATH];
    _snprintf_s(iniPath, sizeof(iniPath), _TRUNCATE, "%sVCRTXRemix\\RTXLights.ini", dllPath);

    g_sunRadianceScale = ReadFloatINI("SunMoon", "SunRadianceScale", 5.0f, iniPath);
    g_sunAngularDiameter = ReadFloatINI("SunMoon", "SunAngularDiameter", 0.53f, iniPath);
    g_moonRadianceScale = ReadFloatINI("SunMoon", "MoonRadianceScale", 0.1f, iniPath);
    g_moonAngularDiameter = ReadFloatINI("SunMoon", "MoonAngularDiameter", 2.0f, iniPath);
    g_sunModelDistance = ReadFloatINI("SunMoon", "SunModelDistance", 200000.0f, iniPath);
    g_moonModelDistance = ReadFloatINI("SunMoon", "MoonModelDistance", 200000.0f, iniPath);
    g_sunAzimuthOffsetDeg = ReadFloatINI("SunMoon", "SunAzimuthOffsetDeg", 0.0f, iniPath);
    g_sunElevationOffsetDeg = ReadFloatINI("SunMoon", "SunElevationOffsetDeg", 0.0f, iniPath);
    g_sunAzimuthInvert = (int)ReadFloatINI("SunMoon", "SunAzimuthInvert", 0.0f, iniPath);
    g_skyMode = (int)ReadFloatINI("SunMoon", "SkyMode", 0.0f, iniPath);
    g_sunMoonVolumetricScale = ReadFloatINI("Volumetric", "SunMoonVolumetricScale", 1.0f, iniPath);

    g_sunWeatherRadiance[0] = ReadFloatINI("SunMoon", "SunWeatherRadiance_Sunny", 1.0f, iniPath);
    g_sunWeatherRadiance[1] = ReadFloatINI("SunMoon", "SunWeatherRadiance_Cloudy", 0.3f, iniPath);
    g_sunWeatherRadiance[2] = ReadFloatINI("SunMoon", "SunWeatherRadiance_Rainy", 0.15f, iniPath);
    g_sunWeatherRadiance[3] = ReadFloatINI("SunMoon", "SunWeatherRadiance_Foggy", 0.25f, iniPath);
    g_sunWeatherRadiance[4] = ReadFloatINI("SunMoon", "SunWeatherRadiance_ExtraSunny", 1.2f, iniPath);
    g_sunWeatherRadiance[5] = ReadFloatINI("SunMoon", "SunWeatherRadiance_Hurricane", 0.1f, iniPath);
    g_sunWeatherRadiance[6] = ReadFloatINI("SunMoon", "SunWeatherRadiance_ExtraColors", 1.0f, iniPath);

    g_moonWeatherRadiance[0] = ReadFloatINI("SunMoon", "MoonWeatherRadiance_Sunny", 1.0f, iniPath);
    g_moonWeatherRadiance[1] = ReadFloatINI("SunMoon", "MoonWeatherRadiance_Cloudy", 0.3f, iniPath);
    g_moonWeatherRadiance[2] = ReadFloatINI("SunMoon", "MoonWeatherRadiance_Rainy", 0.15f, iniPath);
    g_moonWeatherRadiance[3] = ReadFloatINI("SunMoon", "MoonWeatherRadiance_Foggy", 0.25f, iniPath);
    g_moonWeatherRadiance[4] = ReadFloatINI("SunMoon", "MoonWeatherRadiance_ExtraSunny", 1.2f, iniPath);
    g_moonWeatherRadiance[5] = ReadFloatINI("SunMoon", "MoonWeatherRadiance_Hurricane", 0.1f, iniPath);
    g_moonWeatherRadiance[6] = ReadFloatINI("SunMoon", "MoonWeatherRadiance_ExtraColors", 1.0f, iniPath);

    // Read same transition key as Skybox so both systems use the same value
    g_weatherTransitionDurationSeconds = ReadFloatINI("Skybox", "WeatherTransitionSeconds", 10.0f, iniPath);
    if (g_weatherTransitionDurationSeconds < 0.1f) g_weatherTransitionDurationSeconds = 0.1f;

    g_sunSmoothingSeconds = ReadFloatINI("SunMoon", "SunSmoothingSeconds", 0.4f, iniPath);
    if (g_sunSmoothingSeconds < 0.01f) g_sunSmoothingSeconds = 0.01f;

    char dbg[1400];
    _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
        "[SunMoon] INI loaded from: %s\n"
        "  SunRadianceScale=%.4g  SunAngularDiameter=%.4g\n"
        "  MoonRadianceScale=%.4g  MoonAngularDiameter=%.4g\n"
        "  SunModelDistance=%.4g  MoonModelDistance=%.4g\n"
        "  SunAzimuthOffsetDeg=%.4g  SunElevationOffsetDeg=%.4g  SunAzimuthInvert=%d\n"
        "  SkyMode=%d  SunSmoothingSeconds=%.4g\n"
        "  SunMoonVolumetricScale=%.4g\n"
        "  SunWeatherRadiance:  Sunny=%.4g Cloudy=%.4g Rainy=%.4g Foggy=%.4g ExtraSunny=%.4g Hurricane=%.4g ExtraColors=%.4g\n"
        "  MoonWeatherRadiance: Sunny=%.4g Cloudy=%.4g Rainy=%.4g Foggy=%.4g ExtraSunny=%.4g Hurricane=%.4g ExtraColors=%.4g",
        iniPath,
        g_sunRadianceScale, g_sunAngularDiameter,
        g_moonRadianceScale, g_moonAngularDiameter,
        g_sunModelDistance, g_moonModelDistance,
        g_sunAzimuthOffsetDeg, g_sunElevationOffsetDeg, g_sunAzimuthInvert,
        g_skyMode, g_sunSmoothingSeconds,
        g_sunMoonVolumetricScale,
        g_sunWeatherRadiance[0], g_sunWeatherRadiance[1], g_sunWeatherRadiance[2],
        g_sunWeatherRadiance[3], g_sunWeatherRadiance[4], g_sunWeatherRadiance[5], g_sunWeatherRadiance[6],
        g_moonWeatherRadiance[0], g_moonWeatherRadiance[1], g_moonWeatherRadiance[2],
        g_moonWeatherRadiance[3], g_moonWeatherRadiance[4], g_moonWeatherRadiance[5], g_moonWeatherRadiance[6]);
    OutputDebugStringA(dbg);

    // Load the per-weather full config from WeatherConfig.ini (DLL-adjacent).
    LoadWeatherFullConfigsINI(dllPath);
}

// ============================================================
// GTA VC Addresses
// ============================================================
static RwV3d* GetVecToSunArr() { return (RwV3d*)0x792C70; }
static int& GetCurrentTCValue() { return *(int*)0xA0CFF8; }
static uint8_t& GetCurrentHour() { return *(uint8_t*)0xA10B6B; }
static uint8_t& GetCurrentMinute() { return *(uint8_t*)0xA10B92; }
int16_t& GetNewWeatherType() { return *(int16_t*)0xA10A2E; }

// ============================================================
// Sun Color Customization
// ============================================================
static const int NUM_HOURS = 24;
static const int NUM_WEATHERS = 7;

static float GetWeatherAlphaMultiplier() {
    int weather = (int)GetNewWeatherType();
    switch (weather) {
    case 0: return 1.0f;   // SUNNY
    case 1: return 0.1f;   // CLOUDY
    case 2: return 0.0f;   // RAINY
    case 3: return 0.1f;   // FOGGY
    case 4: return 1.0f;   // EXTRASUNNY
    case 5: return 0.05f;   // HURRICANE
    default: return 1.0f;  // EXTRACOLORS
    }
}


struct SunColorEntry {
    uint8_t r, g, b;
};

static SunColorEntry g_sunColors[NUM_WEATHERS][NUM_HOURS];
static bool g_sunColorsLoaded = false;

static bool ParseSunColorDat() {
    const char* paths[] = {
        "VCRTXRemix\\suncolor.dat",
        "data\\suncolor.dat",
        "DATA\\suncolor.dat",
        "suncolor.dat"
    };

    std::ifstream file;
    for (const char* p : paths) {
        file.open(p);
        if (file.is_open()) break;
    }

    if (!file.is_open()) {
        OutputDebugStringA("[SunMoon] ERROR: Cannot open suncolor.dat");
        return false;
    }

    int weatherIdx = 0;
    int count = 0;

    std::string line;
    while (std::getline(file, line)) {
        if (line.empty()) continue;
        size_t start = line.find_first_not_of(" \t\r\n");
        if (start == std::string::npos) continue;
        line = line.substr(start);
        if (line[0] == ';' || line[0] == '#' || line[0] == '/') continue;

        int hour, r, g, b;
        if (sscanf(line.c_str(), "%d %d %d %d", &hour, &r, &g, &b) == 4) {
            if (hour >= 0 && hour < NUM_HOURS && weatherIdx < NUM_WEATHERS) {
                g_sunColors[weatherIdx][hour].r = (uint8_t)r;
                g_sunColors[weatherIdx][hour].g = (uint8_t)g;
                g_sunColors[weatherIdx][hour].b = (uint8_t)b;
                count++;
                if (hour == 23) weatherIdx++;
            }
        }
    }

    file.close();
    g_sunColorsLoaded = (weatherIdx >= NUM_WEATHERS);
    return g_sunColorsLoaded;
}

// ============================================================
// Sun's Color
// ============================================================
void GetSunColor(float& outR, float& outG, float& outB) {
    if (!g_sunColorsLoaded) {
        outR = 1.0f; outG = 1.0f; outB = 1.0f;
        return;
    }

    int weather = (int)GetNewWeatherType();
    if (weather < 0 || weather >= NUM_WEATHERS) weather = 0;

    int hour = (int)GetCurrentHour();
    int minute = (int)GetCurrentMinute();
    if (hour < 0 || hour >= 24) hour = 0;
    if (minute < 0 || minute >= 60) minute = 0;

    int nextHour = (hour + 1) % 24;
    float t = (float)minute / 60.0f;

    float rA = (float)g_sunColors[weather][hour].r;
    float gA = (float)g_sunColors[weather][hour].g;
    float bA = (float)g_sunColors[weather][hour].b;

    float rB = (float)g_sunColors[weather][nextHour].r;
    float gB = (float)g_sunColors[weather][nextHour].g;
    float bB = (float)g_sunColors[weather][nextHour].b;

    outR = (rA * (1.0f - t) + rB * t) / 255.0f;
    outG = (gA * (1.0f - t) + gB * t) / 255.0f;
    outB = (bA * (1.0f - t) + bB * t) / 255.0f;
}

static void GetSunColorRGBA(RwRGBA& out) {
    float r, g, b;
    GetSunColor(r, g, b);
    out.red = (RwUInt8)(r * 255.0f);
    out.green = (RwUInt8)(g * 255.0f);
    out.blue = (RwUInt8)(b * 255.0f);
    out.alpha = 255;
}

// ============================================================
// Time
// ============================================================
static float GetTimeOfDay() {
    return (float)GetCurrentHour() + (float)GetCurrentMinute() / 60.0f;
}

static float GetSunIntensityFactor() {
    float t = GetTimeOfDay();
    if (t >= 5.0f && t < 19.0f)       return 1.0f;
    else if (t >= 4.0f && t < 5.0f)   return (t - 4.0f);
    else if (t >= 19.0f && t < 20.0f) return 1.0f - (t - 19.0f);
    else                                return 0.0f;
}

static float GetMoonIntensityFactor() {
    float t = GetTimeOfDay();
    if (t >= 20.0f || t < 4.0f)        return 1.0f;
    else if (t >= 19.0f && t < 20.0f)  return (t - 19.0f);
    else if (t >= 4.0f && t < 5.0f)    return 1.0f - (t - 4.0f);
    else                                 return 0.0f;
}

// ============================================================
// Remix Init
// ============================================================
static bool InitRemixApi() {
    if (g_remixApiUnavailable || g_remixInitAttempted) return g_remixInitialized;
    g_remixInitAttempted = true;
    remixapi_ErrorCode status = remixapi::bridge_initRemixApi(&g_remixInterface);
    if (status != REMIXAPI_ERROR_CODE_SUCCESS) return false;
    g_remixInitialized = true;
    return true;
}

static void DisableRemixApi(remixapi_ErrorCode status) {
    if (status != REMIXAPI_ERROR_CODE_NOT_INITIALIZED) return;
    g_remixApiUnavailable = true;
    g_remixInitialized = false;
    memset(&g_remixInterface, 0, sizeof(g_remixInterface));
}

// ============================================================
// Helper
// ============================================================
static void NormalizeDir(float& x, float& y, float& z) {
    float len = sqrtf(x * x + y * y + z * z);
    if (len < 0.0001f) { x = 0; y = -1; z = 0; return; }
    x /= len; y /= len; z /= len;
}

// Spherical linear interpolation between two unit direction vectors.
// Falls back to normalised lerp when vectors are nearly parallel (dot > 0.9995).
static RwV3d Slerp(RwV3d a, RwV3d b, float t) {
    // Ensure inputs are unit length.
    float aLen = sqrtf(a.x * a.x + a.y * a.y + a.z * a.z);
    if (aLen > 0.0001f) { a.x /= aLen; a.y /= aLen; a.z /= aLen; }
    float bLen = sqrtf(b.x * b.x + b.y * b.y + b.z * b.z);
    if (bLen > 0.0001f) { b.x /= bLen; b.y /= bLen; b.z /= bLen; }

    float dot = a.x * b.x + a.y * b.y + a.z * b.z;
    if (dot > 1.0f)  dot = 1.0f;
    if (dot < -1.0f) dot = -1.0f;

    RwV3d result;
    if (dot > 0.9995f) {
        // Vectors nearly identical — use normalised lerp to avoid division by near-zero sin.
        result.x = a.x + (b.x - a.x) * t;
        result.y = a.y + (b.y - a.y) * t;
        result.z = a.z + (b.z - a.z) * t;
    }
    else {
        float theta = acosf(dot);
        float sinTheta = sinf(theta);
        float wa = sinf((1.0f - t) * theta) / sinTheta;
        float wb = sinf(t * theta) / sinTheta;
        result.x = a.x * wa + b.x * wb;
        result.y = a.y * wa + b.y * wb;
        result.z = a.z * wa + b.z * wb;
    }

    // Normalise result.
    float rLen = sqrtf(result.x * result.x + result.y * result.y + result.z * result.z);
    if (rLen > 0.0001f) { result.x /= rLen; result.y /= rLen; result.z /= rLen; }
    return result;
}

// Exponential smoothing is reset whenever a save is loaded.
static RwV3d s_smoothedSunDir = { 0.0f, -1.0f, 0.0f };
static bool s_smoothedSunDirInit = false;

static RwV3d GetSmoothedSunDir() {
    // VC 1.0 CTimeCycle::Update (0x4CEA40): the 16 vectors are frame history,
    // not time-of-day slots. Derive from the restored clock even in interiors.
    const float minutes = CClock::ms_nGameClockHours * 60.0f
        + CClock::ms_nGameClockMinutes + CClock::ms_nGameClockSeconds / 60.0f;
    const float angle = minutes * (6.28318530718f / 1440.0f);
    RwV3d target = { sinf(angle), 1.0f, 0.2f - cosf(angle) };
    const float length = sqrtf(target.x * target.x + target.y * target.y + target.z * target.z);
    target.x /= length; target.y /= length; target.z /= length;

    if (!s_smoothedSunDirInit) {
        s_smoothedSunDir = target;
        s_smoothedSunDirInit = true;
        return s_smoothedSunDir;
    }

    // Per-frame exponential easing toward the current clock direction.
    // CTimer::ms_fTimeStep is in game ticks at the 50 fps baseline; dividing by 50
    // converts to seconds so the smoothing constant g_sunSmoothingSeconds is in real seconds.
    float dt = CTimer::ms_fTimeStep / 50.0f;
    float k = 1.0f - expf(-dt / g_sunSmoothingSeconds);
    s_smoothedSunDir = Slerp(s_smoothedSunDir, target, k);

    return s_smoothedSunDir;
}

static bool PushAtmosphereBool(const char* key, bool v) {
    if (g_remixApiUnavailable || !g_remixInitialized || !g_remixInterface.SetConfigVariable) return false;
    const remixapi_ErrorCode status = g_remixInterface.SetConfigVariable(key, v ? "True" : "False");
    if (status != REMIXAPI_ERROR_CODE_SUCCESS) DisableRemixApi(status);
    return status == REMIXAPI_ERROR_CODE_SUCCESS;
}

static bool PushAtmosphereFloat(const char* key, float v) {
    if (g_remixApiUnavailable || !g_remixInitialized || !g_remixInterface.SetConfigVariable) return false;
    char buf[32];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%.4f", v);
    const remixapi_ErrorCode status = g_remixInterface.SetConfigVariable(key, buf);
    if (status != REMIXAPI_ERROR_CODE_SUCCESS) DisableRemixApi(status);
    return status == REMIXAPI_ERROR_CODE_SUCCESS;
}

static void ComputeSunPoseDegrees(const RwV3d& sunDir, float& sunElevDeg, float& sunAziDeg) {
    static constexpr float kRadToDeg = 57.2957795f;

    float sx = sunDir.x;
    float sy = sunDir.y;
    float sz = sunDir.z;

    float clampedZ = std::max(-1.0f, std::min(1.0f, sz));
    sunElevDeg = asinf(clampedZ) * kRadToDeg;
    sunAziDeg = atan2f(sx, sy) * kRadToDeg;
    if (g_sunAzimuthInvert) sunAziDeg = -sunAziDeg;
    sunAziDeg += g_sunAzimuthOffsetDeg;
    sunAziDeg = fmodf(sunAziDeg, 360.0f);
    if (sunAziDeg < 0.0f) sunAziDeg += 360.0f;
    sunElevDeg += g_sunElevationOffsetDeg;
}

static void PushAtmosphereFromSunPose(float sunElevDeg, float sunAziDeg) {
    PushAtmosphereFloat("rtx.atmosphere.sunElevation", sunElevDeg);
    PushAtmosphereFloat("rtx.atmosphere.sunRotation", sunAziDeg);

    float t = GetTimeOfDay();
    bool moonShouldShow = (t >= 18.5f || t < 5.5f);
    if (!s_moon0EnabledStateValid || s_moon0EnabledState != moonShouldShow) {
        if (PushAtmosphereBool("rtx.atmosphere.moon0.enabled", moonShouldShow)) {
            s_moon0EnabledState = moonShouldShow;
            s_moon0EnabledStateValid = true;
        }
    }

    if (!moonShouldShow)
        return;

    float moonElevDeg = -sunElevDeg;
    float moonAziDeg = fmodf(sunAziDeg + 180.0f, 360.0f);
    if (moonAziDeg < 0.0f) moonAziDeg += 360.0f;

    PushAtmosphereFloat("rtx.atmosphere.moon0.elevation", moonElevDeg);
    PushAtmosphereFloat("rtx.atmosphere.moon0.rotation", moonAziDeg);
    PushAtmosphereFloat("rtx.atmosphere.moon0.phase", 0.5f);
}

// ============================================================
// SetConfigVariable key table — adjust if Remix Plus renames any option.
// ============================================================
namespace WeatherKeys {
    static const char* kSunIlluminance = "rtx.atmosphere.sunIlluminance";
    static const char* kRayleighScattering = "rtx.atmosphere.rayleighScattering";
    static const char* kAirDensity = "rtx.atmosphere.airDensity";
    static const char* kAerosolDensity = "rtx.atmosphere.aerosolDensity";
    static const char* kNightSkyBrightness = "rtx.atmosphere.nightSkyBrightness";
    static const char* kNightSkyColor = "rtx.atmosphere.nightSkyColor";
    static const char* kCloudCoverageMean = "rtx.atmosphere.cloudCoverageMean";
    static const char* kCloudCoverageSpread = "rtx.atmosphere.cloudCoverageSpread";
    static const char* kCloudDensity = "rtx.atmosphere.cloudDensity";
    static const char* kCloudWindSpeed = "rtx.atmosphere.cloudWindSpeed";
    static const char* kCloudColor = "rtx.atmosphere.cloudColor";
}

static void PushVec3Config(const char* baseKey, const float v[3]) {
    if (g_remixApiUnavailable || !g_remixInitialized || !g_remixInterface.SetConfigVariable) return;
    char valBuf[64];
    _snprintf_s(valBuf, sizeof(valBuf), _TRUNCATE, "%.6f, %.6f, %.6f", v[0], v[1], v[2]);
    const remixapi_ErrorCode status = g_remixInterface.SetConfigVariable(baseKey, valBuf);
    if (status != REMIXAPI_ERROR_CODE_SUCCESS) DisableRemixApi(status);
}

static void PushVec3ConfigFromInt(const char* baseKey, const int v[3]) {
    int maxRGB = std::max({ v[0], v[1], v[2], 1 });
    float vf[3] = {
        (float)v[0] / (float)maxRGB,
        (float)v[1] / (float)maxRGB,
        (float)v[2] / (float)maxRGB
    };
    PushVec3Config(baseKey, vf);
}

static void PushFloatConfig(const char* key, float v) {
    if (g_remixApiUnavailable || !g_remixInitialized || !g_remixInterface.SetConfigVariable) return;
    char buf[32];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%.4f", v);
    const remixapi_ErrorCode status = g_remixInterface.SetConfigVariable(key, buf);
    if (status != REMIXAPI_ERROR_CODE_SUCCESS) DisableRemixApi(status);
}

static WeatherFullConfig LerpWeatherConfig(const WeatherFullConfig& a, const WeatherFullConfig& b, float t) {
    auto L = [t](float x, float y) { return x + (y - x) * t; };
    auto Li = [t](int x, int y) -> int {
        float f = (float)x + ((float)y - (float)x) * t;
        int v = (int)(f + 0.5f);
        if (v < 0)   v = 0;
        if (v > 255) v = 255;
        return v;
        };
    WeatherFullConfig o;
    for (int i = 0; i < 3; ++i) o.sunColor[i] = Li(a.sunColor[i], b.sunColor[i]);
    o.sunIlluminance = L(a.sunIlluminance, b.sunIlluminance);
    for (int i = 0; i < 3; ++i) o.airColor[i] = Li(a.airColor[i], b.airColor[i]);
    o.airScatteringStrength = L(a.airScatteringStrength, b.airScatteringStrength);
    o.dustDensity = L(a.dustDensity, b.dustDensity);
    o.nightSkyBrightness = L(a.nightSkyBrightness, b.nightSkyBrightness);
    for (int i = 0; i < 3; ++i) o.nightSkyColor[i] = Li(a.nightSkyColor[i], b.nightSkyColor[i]);
    o.cloudCoverageMean = L(a.cloudCoverageMean, b.cloudCoverageMean);
    o.cloudCoverageSpread = L(a.cloudCoverageSpread, b.cloudCoverageSpread);
    o.cloudDensity = L(a.cloudDensity, b.cloudDensity);
    o.cloudWindSpeed = L(a.cloudWindSpeed, b.cloudWindSpeed);
    for (int i = 0; i < 3; ++i) o.cloudColor[i] = Li(a.cloudColor[i], b.cloudColor[i]);
    return o;
}

// ============================================================
// User-layer "release" — probes d3d9.dll at runtime for a
// remixapi_ClearConfigVariable export that the 351papapa/dxvk-remix
// fork can optionally expose.  If found, it calls
// RtxOptionImpl::disableLayerValue(getUserLayer()) internally,
// removing the User-layer entry so that subsequent ImGui slider edits
// (which write to the lower-priority Remix Config / rtxConf layer at
// priority 3) take effect immediately.
//
// If the export is absent the function logs a one-time warning and
// degrades gracefully: the final transition values remain frozen in
// User layer until the user restarts the game or clicks
// DevMenu > Settings Management > Reload Config.
// ============================================================
typedef remixapi_ErrorCode(REMIXAPI_CALL* PFN_remixapi_ClearConfigVariable)(const char* key);
static PFN_remixapi_ClearConfigVariable s_pfnClearConfigVariable = nullptr;
static bool s_clearConfigProbed = false;

static void ProbeForClearConfigVariable() {
    if (s_clearConfigProbed) return;
    s_clearConfigProbed = true;
    HMODULE hMod = GetModuleHandleA("d3d9.dll");
    if (hMod) {
        s_pfnClearConfigVariable = reinterpret_cast<PFN_remixapi_ClearConfigVariable>(
            GetProcAddress(hMod, "remixapi_ClearConfigVariable"));
    }
    if (s_pfnClearConfigVariable) {
        OutputDebugStringA("[SunMoon] remixapi_ClearConfigVariable found in d3d9.dll "
            "— User-layer release is fully supported.");
    }
    else {
        OutputDebugStringA("[SunMoon] WARNING: remixapi_ClearConfigVariable not found in d3d9.dll. "
            "SetConfigVariable writes are permanently locked in the User Settings layer "
            "(priority 0xFFFFFFFE). ImGui slider edits for atmosphere/cloud options "
            "go to the lower-priority Remix Config layer (priority 3) and will be "
            "overridden until game restart or DevMenu > Settings Management > Reload Config. "
            "To fully fix this, expose remixapi_ClearConfigVariable in 351papapa/dxvk-remix "
            "by adding a thin wrapper that calls "
            "RtxOptionImpl::disableLayerValue(getUserLayer()) for the given key.");
    }
}

static void ClearVec3UserLayer(const char* baseKey) {
    if (!s_pfnClearConfigVariable) return;
    s_pfnClearConfigVariable(baseKey);
}

static void ClearFloatUserLayer(const char* key) {
    if (!s_pfnClearConfigVariable) return;
    s_pfnClearConfigVariable(key);
}

// Clears all weather-config option keys from the User Settings layer so
// that subsequent ImGui edits (rtxConf layer, priority 3) take effect.
// Only has real effect when d3d9.dll exports remixapi_ClearConfigVariable.
static void ResetWeatherFullConfig() {
    ProbeForClearConfigVariable();
    if (!s_pfnClearConfigVariable) {
        // Cannot clear User layer — fallback: values remain in User layer.
        // The transition target is already visually correct; the limitation
        // is that ImGui slider changes will have no effect until game restart.
        return;
    }
    ClearVec3UserLayer(WeatherKeys::kSunIlluminance);
    ClearVec3UserLayer(WeatherKeys::kRayleighScattering);
    ClearFloatUserLayer(WeatherKeys::kAirDensity);
    ClearFloatUserLayer(WeatherKeys::kAerosolDensity);
    ClearFloatUserLayer(WeatherKeys::kNightSkyBrightness);
    ClearVec3UserLayer(WeatherKeys::kNightSkyColor);
    ClearFloatUserLayer(WeatherKeys::kCloudCoverageMean);
    ClearFloatUserLayer(WeatherKeys::kCloudCoverageSpread);
    ClearFloatUserLayer(WeatherKeys::kCloudDensity);
    ClearFloatUserLayer(WeatherKeys::kCloudWindSpeed);
    ClearVec3UserLayer(WeatherKeys::kCloudColor);
    OutputDebugStringA("[SunMoon] WeatherFullConfig: User-layer entries cleared "
        "— ImGui slider edits now take effect immediately.");
}

static void PushWeatherFullConfig(const WeatherFullConfig& c) {

    auto pushChromaScaled = [](const char* key, const int rgb[3], float strength) {
        int maxRGB = std::max({ rgb[0], rgb[1], rgb[2], 1 });
        float v[3] = {
            (float)rgb[0] / (float)maxRGB * strength,
            (float)rgb[1] / (float)maxRGB * strength,
            (float)rgb[2] / (float)maxRGB * strength
        };
        PushVec3Config(key, v);
        };

    pushChromaScaled(WeatherKeys::kSunIlluminance, c.sunColor, c.sunIlluminance);
    pushChromaScaled(WeatherKeys::kRayleighScattering, c.airColor, c.airScatteringStrength);
    // Keep airDensity fixed at 1.0 so rayleighScattering is absolute km^-1.
    PushFloatConfig(WeatherKeys::kAirDensity, 1.0f);

    PushFloatConfig(WeatherKeys::kAerosolDensity, c.dustDensity);
    PushFloatConfig(WeatherKeys::kNightSkyBrightness, c.nightSkyBrightness);
    PushVec3ConfigFromInt(WeatherKeys::kNightSkyColor, c.nightSkyColor);
    PushFloatConfig(WeatherKeys::kCloudCoverageMean, c.cloudCoverageMean);
    PushFloatConfig(WeatherKeys::kCloudCoverageSpread, c.cloudCoverageSpread);
    PushFloatConfig(WeatherKeys::kCloudDensity, c.cloudDensity);
    PushFloatConfig(WeatherKeys::kCloudWindSpeed, c.cloudWindSpeed);
    PushVec3ConfigFromInt(WeatherKeys::kCloudColor, c.cloudColor);
}

static remixapi_LightHandle CreateDistantLight(
    uint64_t hash, float dirX, float dirY, float dirZ,
    float radR, float radG, float radB, float angularDiameter)
{
    if (g_remixApiUnavailable || !g_remixInitialized || !g_remixInterface.CreateLight)
        return nullptr;

    remixapi_LightInfoDistantEXT distExt;
    memset(&distExt, 0, sizeof(distExt));
    distExt.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_DISTANT_EXT;
    distExt.pNext = nullptr;
    distExt.direction.x = dirX;
    distExt.direction.y = dirY;
    distExt.direction.z = dirZ;
    distExt.angularDiameterDegrees = angularDiameter;
    distExt.volumetricRadianceScale = g_sunMoonVolumetricScale;

    remixapi_LightInfo info;
    memset(&info, 0, sizeof(info));
    info.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO;
    info.pNext = &distExt;
    info.hash = hash;
    info.radiance.x = radR;
    info.radiance.y = radG;
    info.radiance.z = radB;
    info.isDynamic = true;
    info.ignoreViewModel = false;

    remixapi_LightHandle handle = nullptr;
    const remixapi_ErrorCode status = g_remixInterface.CreateLight(&info, &handle);
    if (status != REMIXAPI_ERROR_CODE_SUCCESS) {
        DisableRemixApi(status);
        return nullptr;
    }
    return handle;
}

// ============================================================
// Weather Transition Update (call once per game-process frame)
// ============================================================
static float GetWeatherAlphaTarget(int weather) {
    switch (weather) {
    case 0: return 1.0f;    // SUNNY
    case 1: return 0.1f;    // CLOUDY
    case 2: return 0.0f;    // RAINY
    case 3: return 0.1f;    // FOGGY
    case 4: return 1.0f;    // EXTRASUNNY
    case 5: return 0.05f;   // HURRICANE
    default: return 1.0f;   // EXTRACOLORS
    }
}

static void PushWeatherPreset(int vcWeatherId) {
    // Legacy __weather.target path is fully retired. The new pipeline is
    // managed by g_weatherFull* state + the push block at the tail of
    // UpdateWeatherTransition().
    if (!g_weatherFullEnable) return;
    if (vcWeatherId < 0 || vcWeatherId >= 7) return;

    if (g_weatherFullActive) {
        // Mid-transition retarget: lock in the current interpolated state
        // as the new start point so we continue smoothly from where we are.
        float t = (g_weatherTransitionDurationSeconds > 0.0f)
            ? (g_weatherFullElapsed / g_weatherTransitionDurationSeconds) : 1.0f;
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;
        g_weatherFullStart = LerpWeatherConfig(g_weatherFullStart, g_weatherFullTarget, t);
    }
    else {
        // If we've already landed a previous weather target, start from that
        // final target so each new weather change fades from the last landed
        // config. Intentionally do NOT read back current ImGui-edited values;
        // design requires using last landed target to avoid readback overhead.
        // On the very first activation, fall back to target itself.
        g_weatherFullStart = (g_lastWeather >= 0) ? g_weatherFullTarget : g_weatherFull[vcWeatherId];
    }

    g_weatherFullTarget = g_weatherFull[vcWeatherId];
    g_weatherFullElapsed = 0.0f;
    g_weatherFullActive = true;

    char dbg[256];
    _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
        "[SunMoon] WeatherFullConfig -> VC weather %d (blend %.2fs)",
        vcWeatherId, g_weatherTransitionDurationSeconds);
    OutputDebugStringA(dbg);
}

static void UpdateWeatherTransition() {
    if (g_remixApiUnavailable || !g_remixInitialized)
        return;

    int curWeather = (int)GetNewWeatherType();
    if (curWeather < 0 || curWeather >= NUM_WEATHERS) curWeather = 0;

    float targetSunMul = g_sunWeatherRadiance[curWeather];
    float targetMoonMul = g_moonWeatherRadiance[curWeather];
    float targetAlpha = GetWeatherAlphaTarget(curWeather);

    if (g_lastWeather == -1) {
        // First frame: snap to target, no transition
        g_blendedSunWeatherMul = targetSunMul;
        g_blendedMoonWeatherMul = targetMoonMul;
        g_blendedAlphaMul = targetAlpha;
        PushWeatherPreset(curWeather);
        g_lastWeather = curWeather;
        return;
    }

    if (curWeather != g_lastWeather) {
        // Weather changed: record current blended values as the starting point
        g_oldSunWeatherMul = g_blendedSunWeatherMul;
        g_oldMoonWeatherMul = g_blendedMoonWeatherMul;
        g_oldAlphaMul = g_blendedAlphaMul;
        g_weatherFading = true;
        g_fadeElapsed = 0.0f;
        g_lastWeather = curWeather;
        PushWeatherPreset(curWeather);
    }

    if (g_weatherFading) {
        float dt = CTimer::ms_fTimeStep / 50.0f; // ms_fTimeStep is in game ticks at 50fps base; divide to get seconds
        g_fadeElapsed += dt;

        if (g_fadeElapsed >= g_weatherTransitionDurationSeconds) {
            g_weatherFading = false;
            g_blendedSunWeatherMul = targetSunMul;
            g_blendedMoonWeatherMul = targetMoonMul;
            g_blendedAlphaMul = targetAlpha;
        }
        else {
            float ft = g_fadeElapsed / g_weatherTransitionDurationSeconds;
            ft = ft * ft * (3.0f - 2.0f * ft); // smoothstep

            g_blendedSunWeatherMul = g_oldSunWeatherMul + (targetSunMul - g_oldSunWeatherMul) * ft;
            g_blendedMoonWeatherMul = g_oldMoonWeatherMul + (targetMoonMul - g_oldMoonWeatherMul) * ft;
            g_blendedAlphaMul = g_oldAlphaMul + (targetAlpha - g_oldAlphaMul) * ft;
        }
    }
    // ----------------------------------------------------------------
    // WeatherFullConfig push pipeline.
    //
    // CRITICAL: only writes to SetConfigVariable while a transition is in
    // progress. After the transition completes, we write ONE final t=1.0
    // frame to guarantee values land exactly, then immediately set
    // g_weatherFullActive = false and STOP writing entirely. This ensures
    // the user can freely edit any parameter via Remix ImGui without the
    // plugin clobbering their changes every frame.
    //
    // The next weather change re-engages the state machine for another
    // transition (lock during fade -> release after).
    // ----------------------------------------------------------------
    if (g_weatherFullActive) {
        float dt = CTimer::ms_fTimeStep / 50.0f;
        g_weatherFullElapsed += dt;

        if (g_weatherFullElapsed >= g_weatherTransitionDurationSeconds) {
            // Final write at t=1.0, then attempt to release User-layer control.
            PushWeatherFullConfig(g_weatherFullTarget);
            // Try to remove the User-layer entries so ImGui slider edits take effect.
            // ResetWeatherFullConfig() probes d3d9.dll once for remixapi_ClearConfigVariable;
            // if found it clears all 14 keys, otherwise it logs a warning and exits.
            ResetWeatherFullConfig();
            g_weatherFullActive = false;
            if (s_pfnClearConfigVariable) {
                OutputDebugStringA("[SunMoon] WeatherFullConfig blend complete, released config layer (manual edits now persist)");
            }
            else {
                OutputDebugStringA("[SunMoon] WeatherFullConfig blend complete (config layer NOT released — "
                    "remixapi_ClearConfigVariable unavailable; ImGui edits remain blocked "
                    "until game restart or DevMenu > Settings Management > Reload Config)");
            }
        }
        else {
            float ft = g_weatherFullElapsed / g_weatherTransitionDurationSeconds;
            ft = ft * ft * (3.0f - 2.0f * ft); // smoothstep — matches the sun/moon fade curve above
            WeatherFullConfig interp = LerpWeatherConfig(g_weatherFullStart, g_weatherFullTarget, ft);
            PushWeatherFullConfig(interp);
        }
    }
}

// ============================================================
// Sun Light
// ============================================================
static void SubmitSunLight(const RwV3d& smoothedSunDir) {
    if (g_remixApiUnavailable || !g_remixInitialized)
        return;

    float sunFactor = GetSunIntensityFactor();
    if (sunFactor < 0.001f) {
        if (g_sunLightHandle) {
            const remixapi_ErrorCode status = g_remixInterface.DestroyLight(g_sunLightHandle);
            if (status != REMIXAPI_ERROR_CODE_SUCCESS) DisableRemixApi(status);
            g_sunLightHandle = nullptr;
        }
        return;
    }

    // Sun light travels opposite to the vector-to-sun direction.
    float dx = -smoothedSunDir.x, dy = -smoothedSunDir.y, dz = -smoothedSunDir.z;
    NormalizeDir(dx, dy, dz);

    float sunR, sunG, sunB;
    GetSunColor(sunR, sunG, sunB);

    // Safety: guard against NaN, negative, or all-zero color
    if (!std::isfinite(sunR) || sunR < 0.0f) sunR = 1.0f;
    if (!std::isfinite(sunG) || sunG < 0.0f) sunG = 1.0f;
    if (!std::isfinite(sunB) || sunB < 0.0f) sunB = 1.0f;
    if (sunR == 0.0f && sunG == 0.0f && sunB == 0.0f) { sunR = 1.0f; sunG = 1.0f; sunB = 1.0f; }

    float radiance = g_sunRadianceScale * g_blendedSunWeatherMul;

    float radR = std::max(0.0f, sunR * radiance * sunFactor);
    float radG = std::max(0.0f, sunG * radiance * sunFactor);
    float radB = std::max(0.0f, sunB * radiance * sunFactor);

    // Same-hash CreateLight refreshes the sun light in place on Remix Plus.
    // Don't Destroy+Create — render-thread queue ordering can delete the new light.
    g_sunLightHandle = CreateDistantLight(
        SUN_LIGHT_HASH, dx, dy, dz,
        radR, radG, radB, g_sunAngularDiameter);

    if (g_sunLightHandle && g_remixInterface.DrawLightInstance) {
        const remixapi_ErrorCode status = g_remixInterface.DrawLightInstance(g_sunLightHandle);
        if (status != REMIXAPI_ERROR_CODE_SUCCESS) DisableRemixApi(status);
    }
}

// ============================================================
// Moon Light
// ============================================================
static void SubmitMoonLight(const RwV3d& smoothedSunDir) {
    if (g_remixApiUnavailable || !g_remixInitialized)
        return;

    float moonFactor = GetMoonIntensityFactor();
    if (moonFactor < 0.001f) {
        if (g_moonLightHandle) {
            const remixapi_ErrorCode status = g_remixInterface.DestroyLight(g_moonLightHandle);
            if (status != REMIXAPI_ERROR_CODE_SUCCESS) DisableRemixApi(status);
            g_moonLightHandle = nullptr;
        }
        return;
    }

    // Moon light travels in the same direction as the vector-to-sun
    // (i.e. the moon is opposite the sun).
    float dx = smoothedSunDir.x, dy = smoothedSunDir.y, dz = smoothedSunDir.z;
    NormalizeDir(dx, dy, dz);

    float moonR, moonG, moonB;
    GetSunColor(moonR, moonG, moonB);

    // Safety: guard against NaN, negative, or all-zero color
    if (!std::isfinite(moonR) || moonR < 0.0f) moonR = 1.0f;
    if (!std::isfinite(moonG) || moonG < 0.0f) moonG = 1.0f;
    if (!std::isfinite(moonB) || moonB < 0.0f) moonB = 1.0f;
    if (moonR == 0.0f && moonG == 0.0f && moonB == 0.0f) { moonR = 1.0f; moonG = 1.0f; moonB = 1.0f; }

    float radR = std::max(0.0f, moonR * g_moonRadianceScale * g_blendedMoonWeatherMul * moonFactor);
    float radG = std::max(0.0f, moonG * g_moonRadianceScale * g_blendedMoonWeatherMul * moonFactor);
    float radB = std::max(0.0f, moonB * g_moonRadianceScale * g_blendedMoonWeatherMul * moonFactor);

    // Same-hash CreateLight refreshes the moon light in place on Remix Plus.
    // Don't Destroy+Create — render-thread queue ordering can delete the new light.
    g_moonLightHandle = CreateDistantLight(
        MOON_LIGHT_HASH, dx, dy, dz,
        radR, radG, radB, g_moonAngularDiameter);

    if (g_moonLightHandle && g_remixInterface.DrawLightInstance) {
        const remixapi_ErrorCode status = g_remixInterface.DrawLightInstance(g_moonLightHandle);
        if (status != REMIXAPI_ERROR_CODE_SUCCESS) DisableRemixApi(status);
    }
}

// ============================================================
// FindModelByID
// ============================================================
static int FindModelIdByDffName(const char* dffName) {
    for (int i = 0; i < 10000; i++) {
        CBaseModelInfo* info = CModelInfo::GetModelInfo(i);
        if (info && info->m_szName[0] != '\0') {
            if (_stricmp(info->m_szName, dffName) == 0)
                return i;
        }
    }
    return -1;
}

static RpAtomic* SetAtomicColorCB(RpAtomic* atomic, void* data) {
    if (!atomic || !atomic->geometry)
        return atomic;

    RpGeometry* geom = atomic->geometry;
    RwRGBA* color = static_cast<RwRGBA*>(data);

    int matCount = geom->matList.numMaterials;
    for (int i = 0; i < matCount; i++) {
        RpMaterial* mat = geom->matList.materials[i];
        if (mat) {
            mat->color.red = color->red;
            mat->color.green = color->green;
            mat->color.blue = color->blue;
        }
    }
    return atomic;
}

static void MoveAndColorEntity(CEntity* entity, int modelID, RwRGBA* color, CVector* pos) {
    if (!entity) return;
    if (entity->m_nModelIndex != modelID) return;

    RwObject* rwObj = entity->m_pRwObject;
    if (!rwObj) return;

    RwUInt8 type = rwObj->type;

    if (type == rpATOMIC) {
        RpAtomic* atomic = reinterpret_cast<RpAtomic*>(rwObj);
        RwFrame* frame = RpAtomicGetFrame(atomic);
        if (frame) {
            RwMatrix* mat = RwFrameGetMatrix(frame);
            if (mat) {
                mat->pos.x = pos->x;
                mat->pos.y = pos->y;
                mat->pos.z = pos->z;
                RwMatrixUpdate(mat);
            }
            RwFrameUpdateObjects(frame);
        }
        SetAtomicColorCB(atomic, color);
    }
    else if (type == rpCLUMP) {
        RpClump* clump = reinterpret_cast<RpClump*>(rwObj);
        RwFrame* frame = RpClumpGetFrame(clump);
        if (frame) {
            RwMatrix* mat = RwFrameGetMatrix(frame);
            if (mat) {
                mat->pos.x = pos->x;
                mat->pos.y = pos->y;
                mat->pos.z = pos->z;
                RwMatrixUpdate(mat);
            }
            RwFrameUpdateObjects(frame);
        }
        RpClumpForAllAtomics(clump, SetAtomicColorCB, color);
    }
}

static void ProcessPtrListModel(CPtrList& list, int modelID, RwRGBA* color, CVector* pos) {
    CPtrNode* node = list.GetNode();
    while (node) {
        CEntity* entity = static_cast<CEntity*>(node->m_pVoid);
        MoveAndColorEntity(entity, modelID, color, pos);
        node = node->m_pPrev;
    }
}

static void SearchAllSectors(int modelID, RwRGBA* color, CVector* pos) {
    for (int y = 0; y < 80; y++) {
        for (int x = 0; x < 80; x++) {
            CSector& sector = CWorld::ms_aSectors[y * 80 + x];
            ProcessPtrListModel(sector.m_buildingList, modelID, color, pos);
        }
    }
    for (int level = 0; level < 3; level++) {
        ProcessPtrListModel(CWorld::ms_bigBuildingsList[level], modelID, color, pos);
    }
}

// ============================================================
// rtxsun.dff Sun Model / rtxmoon.dff Moon Model
// ============================================================
// Distance used to move models out of view (beyond any rendering range)
static const float HIDE_MODEL_DISTANCE = 1000000.0f;
static const float MIN_INTENSITY_THRESHOLD = 0.001f;
static const int   WEATHER_SUNNY = 0;
static const int   WEATHER_EXTRASUNNY = 4;

static bool IsWeatherSunnyOrExtraSunny() {
    int w = (int)GetNewWeatherType();
    return (w == WEATHER_SUNNY || w == WEATHER_EXTRASUNNY);
}

static const char* SUN_DFF_NAME = "rtxsun";
static int g_sunCachedModelID = -1;
static bool g_sunCacheResolved = false;
static bool g_sunModelsRemoved = false;
static bool g_moonModelsRemoved = false;

static void RemoveAllEntitiesOfModel(int modelID) {
    if (modelID < 0) return;

    std::vector<CEntity*> toRemove;
    auto collect = [&](CPtrList& list) {
        CPtrNode* node = list.GetNode();
        while (node) {
            CEntity* e = static_cast<CEntity*>(node->m_pVoid);
            if (e && e->m_nModelIndex == modelID) toRemove.push_back(e);
            node = node->m_pPrev;
        }
        };
    for (int y = 0; y < 80; y++) {
        for (int x = 0; x < 80; x++) {
            CSector& sector = CWorld::ms_aSectors[y * 80 + x];
            collect(sector.m_buildingList);
        }
    }
    for (int level = 0; level < 3; level++) {
        collect(CWorld::ms_bigBuildingsList[level]);
    }

    for (CEntity* e : toRemove) {
        CWorld::Remove(e);
    }

    char dbg[128];
    _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
        "[SunMoon] Removed %zu entities of model ID %d from world", toRemove.size(), modelID);
    OutputDebugStringA(dbg);
}

static void UpdateSunModel() {
    if (!g_sunCacheResolved) {
        g_sunCachedModelID = FindModelIdByDffName(SUN_DFF_NAME);
        g_sunCacheResolved = true;
        if (g_sunCachedModelID >= 0) {
            char dbg[256];
            sprintf(dbg, "[SunMoon] Found rtxsun model ID: %d", g_sunCachedModelID);
            OutputDebugStringA(dbg);
        }
        else {
            OutputDebugStringA("[SunMoon] WARNING: rtxsun not found!");
        }
    }

    if (g_sunCachedModelID < 0) return;

    // PhysicalAtmosphere mode: delete the sun entity outright (once) and skip all further work
        // PhysicalAtmosphere mode: 每帧确保 sun 实体不在世界里
    // (流式加载 / 新游戏世界重建都可能把它加载回来, 所以不能只删一次)
    if (g_skyMode != 0) {
        RemoveAllEntitiesOfModel(g_sunCachedModelID);
        return;
    }

    // SkyboxRasterization (default): existing show/hide-by-distance logic
    RwV3d* vecToSunArr = GetVecToSunArr();
    int tcIdx = GetCurrentTCValue();
    if (tcIdx < 0 || tcIdx > 15) tcIdx = 0;
    RwV3d sunDir = vecToSunArr[tcIdx];
    float sunDirLen = sqrtf(sunDir.x * sunDir.x + sunDir.y * sunDir.y + sunDir.z * sunDir.z);
    if (sunDirLen < 0.01f) return;

    int w = (int)GetNewWeatherType();
    bool weatherOk = (w == WEATHER_SUNNY || w == WEATHER_EXTRASUNNY);
    float sunFactor = GetSunIntensityFactor();
    float dist = (weatherOk && sunFactor >= MIN_INTENSITY_THRESHOLD) ? g_sunModelDistance : HIDE_MODEL_DISTANCE;

    CVector sunPos;
    sunPos.x = sunDir.x * dist;
    sunPos.y = sunDir.y * dist;
    sunPos.z = sunDir.z * dist;

    RwRGBA sunColor;
    GetSunColorRGBA(sunColor);

    // Safety: if RGB is all-zero but sun should be visible, use a neutral color
    if (sunColor.red == 0 && sunColor.green == 0 && sunColor.blue == 0) {
        sunColor.red = 255; sunColor.green = 255; sunColor.blue = 255;
    }

    SearchAllSectors(g_sunCachedModelID, &sunColor, &sunPos);
}

// ============================================================
// rtxmoon.dff Moon Model
// ============================================================
static const char* MOON_DFF_NAME = "rtxmoon";
static int g_moonCachedModelID = -1;
static bool g_moonCacheResolved = false;

static void UpdateMoonModel() {
    if (!g_moonCacheResolved) {
        g_moonCachedModelID = FindModelIdByDffName(MOON_DFF_NAME);
        g_moonCacheResolved = true;
        if (g_moonCachedModelID >= 0) {
            char dbg[256];
            sprintf(dbg, "[SunMoon] Found rtxmoon model ID: %d", g_moonCachedModelID);
            OutputDebugStringA(dbg);
        }
        else {
            OutputDebugStringA("[SunMoon] WARNING: rtxmoon not found!");
        }
    }

    if (g_moonCachedModelID < 0) return;

    // PhysicalAtmosphere mode: delete the moon entity outright (once) and skip all further work
        // PhysicalAtmosphere mode: 每帧确保 sun 实体不在世界里
    // (流式加载 / 新游戏世界重建都可能把它加载回来, 所以不能只删一次)
    if (g_skyMode != 0) {
        RemoveAllEntitiesOfModel(g_moonCachedModelID);
        return;
    }

    // SkyboxRasterization (default): existing show/hide-by-distance logic
    RwV3d* vecToSunArr = GetVecToSunArr();
    int tcIdx = GetCurrentTCValue();
    if (tcIdx < 0 || tcIdx > 15) tcIdx = 0;
    RwV3d sunDir = vecToSunArr[tcIdx];

    int w = (int)GetNewWeatherType();
    bool weatherOk = (w == WEATHER_SUNNY || w == WEATHER_EXTRASUNNY);
    float moonFactor = GetMoonIntensityFactor();
    float dist = (weatherOk && moonFactor >= MIN_INTENSITY_THRESHOLD) ? g_moonModelDistance : HIDE_MODEL_DISTANCE;

    CVector moonPos;
    moonPos.x = -sunDir.x * dist;
    moonPos.y = -sunDir.y * dist;
    moonPos.z = -sunDir.z * dist;

    float t = GetTimeOfDay();
    RwRGBA moonColor;

    if (t >= 20.0f || t < 4.0f) {
        moonColor.red = 201;
        moonColor.green = 192;
        moonColor.blue = 149;
    }
    else if (t >= 19.0f && t < 20.0f) {
        moonColor.red = 38;
        moonColor.green = 36;
        moonColor.blue = 28;
    }
    else if (t >= 4.0f && t < 5.0f) {
        moonColor.red = 38;
        moonColor.green = 36;
        moonColor.blue = 28;
    }
    else {
        moonColor.red = 0;
        moonColor.green = 0;
        moonColor.blue = 0;
    }

    SearchAllSectors(g_moonCachedModelID, &moonColor, &moonPos);
}

// ============================================================
// Plugin
// ============================================================
using namespace plugin;

class SunMoonPlugin {
public:
    SunMoonPlugin() {
        Events::restartGameEvent += []() {
            // This event precedes GenericLoad; sample only on subsequent game frames.
            s_smoothedSunDirInit = false;
            s_moon0EnabledStateValid = false;
            g_lastWeather = -1;
            g_weatherFading = false;
            g_weatherFullActive = false;
            g_weatherFullElapsed = 0.0f;
        };
        Events::initGameEvent += []() {
            LoadSunMoonINI();
            g_sunColorsLoaded = ParseSunColorDat();
            g_sunCacheResolved = false;
            g_moonCacheResolved = false;
            g_sunCachedModelID = -1;
            g_moonCachedModelID = -1;
            g_sunModelsRemoved = false;
            g_moonModelsRemoved = false;
            };

        Events::drawingEvent.before += []() {
            if (!g_remixInitialized && !g_remixInitAttempted) {
                HMODULE hD3D9 = GetModuleHandleA("d3d9.dll");
                if (hD3D9) InitRemixApi();
            }
            };

        Events::drawingEvent += []() {
            if (!g_remixInitialized) return;
            // Compute the smoothed sun direction once per frame; all consumers
            // (sun light, atmosphere pose, moon light) use this cached value.
            RwV3d smoothedDir = GetSmoothedSunDir();
            SubmitSunLight(smoothedDir);
            float sunElevDeg = 0.0f, sunAziDeg = 0.0f;
            ComputeSunPoseDegrees(smoothedDir, sunElevDeg, sunAziDeg);
            PushAtmosphereFromSunPose(sunElevDeg, sunAziDeg);
            SubmitMoonLight(smoothedDir);
            };

        Events::gameProcessEvent += []() {
            UpdateWeatherTransition();
            // Legacy rtxsun.dff / rtxmoon.dff updates are superseded by skybox_v2.cpp's Im3D disc rendering.
            // UpdateSunModel();
            // UpdateMoonModel();

            // Re-emit every externally-created light handle this frame so that lights for
            // entities which didn't run an update (culled / off-screen / paused) still
            // stay alive. Required because Remix Plus garbage-collects isDynamic=true
            // lights after a single untouched frame.
            if (!g_remixApiUnavailable && g_remixInitialized &&
                g_remixInterface.AutoInstancePersistentLights &&
                !g_lightCullingEnabled) {
                const remixapi_ErrorCode status =
                    g_remixInterface.AutoInstancePersistentLights();
                if (status != REMIXAPI_ERROR_CODE_SUCCESS) DisableRemixApi(status);
            }
            };
    }
} sunMoonPlugin;
