#include "CoreIni.h"
/*
 *  GTA Vice City 1.0 - Im3D Sky Dome + TXD Texture
 *  Plugin-SDK for VC
 */

#include "CoreBisection.h"
#include "plugin.h"
#include "GameLogPath.h"
#include "ModuleLogSwitch.h"
#include "CWorld.h"
#include "CCamera.h"
#include "CClock.h"
#include "CTimer.h"
#include "CWeather.h"
#include "config.h"
#include "VCSkyProfile.h"
#include "SkyColorTransition.h"

#include "rw/rwcore.h"
#include "rw/rpworld.h"

#include <cmath>
#include <cstdarg>
#include <algorithm>
#include <windows.h>

 // ============================================================================
 // switch
 // ============================================================================
static bool gSkyEnabled = true;
static bool g_sunsetGradient = false;
static bool g_sunriseGradient = false;
static bool g_sunDustUseOriginalColor = false;

// ============================================================================
// GTA VC 1.0 timecycle
// ============================================================================
static int& m_nCurrentSkyTopRed = *(int*)0xA0CE98;
static int& m_nCurrentSkyTopGreen = *(int*)0xA0FD70;
static int& m_nCurrentSkyTopBlue = *(int*)0x978D1C;

static int& m_nCurrentSkyBottomRed = *(int*)0xA0D958;
static int& m_nCurrentSkyBottomGreen = *(int*)0x97F208;
static int& m_nCurrentSkyBottomBlue = *(int*)0x9B6DF4;

// Vice City 1.0 EN, RGB bytes passed to RegisterCorona for SUN_CORONA (id 2).
// CTimeCycle::Update supplies these values after weather and time interpolation.
static const auto& m_nCurrentSunCoronaRed = *reinterpret_cast<const uint8_t*>(0x97F260);
static const auto& m_nCurrentSunCoronaGreen = *reinterpret_cast<const uint8_t*>(0x974B38);
static const auto& m_nCurrentSunCoronaBlue = *reinterpret_cast<const uint8_t*>(0x94DD18);

static CVector* GetCamPos()
{
    return (CVector*)(0x7E4688 + 0x7D8);
}

// ============================================================================
// Extern from SunMoon.cpp (same DLL)
// ============================================================================
extern int16_t& GetNewWeatherType();
extern void GetSunColor(float& outR, float& outG, float& outB);
extern float GetVcMoonSizeScale();

static const char* SkyModeName(int mode)
{
    switch (VCSkyProfile::ClampSkyMode(mode)) {
    case VCSkyProfile::SkyMode::ClassicGradient: return "ClassicGradient";
    case VCSkyProfile::SkyMode::OriginalVC:      return "OriginalVC";
    default:                                     return "LegacyAngles";
    }
}

// Sky diagnostics use the RTXSphere logging setting.
static void SkyLog(const char* fmt, ...)
{
    FILE* f = modulelog::open<modulelog::RtxSphere>("RTXSphere_sky.log", "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fclose(f);
}

// ============================================================================
// Game clock - read addresses directly
// ============================================================================
static float GetSkyTimeOfDay()
{
    float hour = (float)(*(uint8_t*)0xA10B6B);
    float minute = (float)(*(uint8_t*)0xA10B92);
    return hour + minute / 60.0f;
}

// Sun-blend time window factor: 0=no blend, 1=full blend
//   Morning : 5:00->6:00 ramp in, 6:00->7:00 full, 7:00->8:00 ramp out
//   Evening : 17:00->19:00 ramp in, 19:00->19:30 full, 19:30->20:00 ramp out
static float GetSunBlendTimeFactor()
{
    float t = GetSkyTimeOfDay();
    if (t >= 5.0f && t < 6.0f)  return t - 5.0f;
    else if (t >= 6.0f && t < 7.0f)  return 1.0f;
    else if (t >= 7.0f && t < 8.0f)  return 1.0f - (t - 7.0f);
    else if (t >= 17.0f && t < 19.0f) return (t - 17.0f) * 0.5f;
    else if (t >= 19.0f && t < 19.5f) return 1.0f;
    else if (t >= 19.5f && t < 20.0f) return 1.0f - (t - 19.5f) * 2.0f;
    return 0.0f;
}

// ============================================================================
// Skybox INI Parameters
// ============================================================================
// 0 = whole sphere SkyBottom -> SkyTop ramp, 1 = reVC banding, 2 = legacy angles.
static int g_skyMode = (int)VCSkyProfile::SkyMode::ClassicGradient;
// Elevation (degrees) of the classic ramp's 50% blend; 0 = horizon.
static float g_skyGradientCenter = 0.0f;
static bool g_useSkyTexture = true; // retain Remix sky texture classification
static float g_skyTopBlendFactor = 0.7f;   // timecycle weight for SkyTop
static float g_skyBotBlendFactor = 0.5f;   // timecycle weight for SkyBottom
static float g_horizonAngle = -10.0f; // degrees: SkyBottom start point (can be negative)
static float g_skyGlowAngle = 30.0f; // degrees: sun glow blend end point (must > horizonAngle)
static float g_sunDiscRadius = 5000.0f;
static float g_moonDiscRadius = 5000.0f;
static float g_sunDiscDistance = 200000.0f;
static float g_moonDiscDistance = 200000.0f;

// ============================================================================
// Weather transition
// ============================================================================
static float g_weatherTransitionDuration = 10.0f; // seconds, read from INI

static float ReadFloatINI(const char* section, const char* key, float def, const char* iniPath) {
    char buf[64];
    char defStr[32];
    _snprintf_s(defStr, sizeof(defStr), _TRUNCATE, "%g", def);
    coreini::readStringA(section, key, defStr, buf, sizeof(buf), iniPath);
    return (float)atof(buf);
}

static void LoadSkyboxINI() {
    char dllPath[MAX_PATH] = { 0 };
    char exePath[MAX_PATH] = { 0 };
    HMODULE hMod = nullptr;
    GetModuleHandleExA(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        (LPCSTR)&LoadSkyboxINI,
        &hMod);
    if (hMod)
        GetModuleFileNameA(hMod, dllPath, MAX_PATH);
    else
        OutputDebugStringA("[Skybox] WARNING: Could not locate own module; using defaults.");

    char* lastSlash = strrchr(dllPath, '\\');
    if (lastSlash)
        *(lastSlash + 1) = '\0';
    else
        dllPath[0] = '\0';

    if (GetModuleFileNameA(NULL, exePath, MAX_PATH))
    {
        char* exeSlash = strrchr(exePath, '\\');
        if (exeSlash)
            *(exeSlash + 1) = '\0';
        else
            exePath[0] = '\0';
    }

    char moduleIniPath[MAX_PATH];
    char exeIniPath[MAX_PATH];
    char cwdIniPath[MAX_PATH];
    _snprintf_s(moduleIniPath, sizeof(moduleIniPath), _TRUNCATE, "%sVCRTXRemix\\RTXLights.ini", dllPath);
    _snprintf_s(exeIniPath, sizeof(exeIniPath), _TRUNCATE, "%sVCRTXRemix\\RTXLights.ini", exePath);
    _snprintf_s(cwdIniPath, sizeof(cwdIniPath), _TRUNCATE, "VCRTXRemix\\RTXLights.ini");

    const char* iniPath = moduleIniPath;
    const char* candidates[] = { moduleIniPath, exeIniPath, cwdIniPath };
    for (const char* candidate : candidates)
    {
        if (GetFileAttributesW(coreini::resolve(candidate, L"Skybox").path.c_str()) != INVALID_FILE_ATTRIBUTES)
        {
            iniPath = candidate;
            break;
        }
    }

    // SkyMode wins when present; SkyTopBlendFactor doubles as the legacy marker
    // because the configs written for it always carry that key, which keeps an
    // existing UseOriginalVCProfile=1 install on the reVC banding it expects.
    char modeBuf[32] = { 0 };
    char legacyBuf[32] = { 0 };
    const bool hasSkyMode = coreini::readStringA("Skybox", "SkyMode", "", modeBuf, sizeof(modeBuf), iniPath) > 0;
    const bool hasLegacyKey = coreini::readStringA("Skybox", "SkyTopBlendFactor", "", legacyBuf, sizeof(legacyBuf), iniPath) > 0;
    const int oldProfileFlag = coreini::readIntA("Skybox", "UseOriginalVCProfile", 1, iniPath);
    if (hasSkyMode) {
        if (_stricmp(modeBuf, "classic") == 0)        g_skyMode = (int)VCSkyProfile::SkyMode::ClassicGradient;
        else if (_stricmp(modeBuf, "originalvc") == 0) g_skyMode = (int)VCSkyProfile::SkyMode::OriginalVC;
        else if (_stricmp(modeBuf, "legacy") == 0)     g_skyMode = (int)VCSkyProfile::SkyMode::LegacyAngles;
        else g_skyMode = (int)VCSkyProfile::ClampSkyMode(atoi(modeBuf));
    } else if (hasLegacyKey) {
        g_skyMode = oldProfileFlag ? (int)VCSkyProfile::SkyMode::OriginalVC
                                   : (int)VCSkyProfile::SkyMode::LegacyAngles;
    } else {
        g_skyMode = (int)VCSkyProfile::SkyMode::ClassicGradient;
    }

    gSkyEnabled = coreini::readIntA("Skybox", "DrawSkybox", 1, iniPath) != 0;
    g_sunsetGradient = coreini::readIntA("Skybox", "SunsetGradient", 0, iniPath) != 0;
    g_sunriseGradient = coreini::readIntA("Skybox", "SunriseGradient", 0, iniPath) != 0;
    g_sunDustUseOriginalColor = coreini::readIntA("Skybox", "SunDustUseOriginalColor", 0, iniPath) != 0;
    g_useSkyTexture = coreini::readIntA("Skybox", "UseSkyTexture", 1, iniPath) != 0;
    g_skyGradientCenter = ReadFloatINI("Skybox", "SkyGradientCenter", 0.0f, iniPath);
    g_skyTopBlendFactor = ReadFloatINI("Skybox", "SkyTopBlendFactor", 0.7f, iniPath);
    g_skyBotBlendFactor = ReadFloatINI("Skybox", "SkyBottomBlendFactor", 0.5f, iniPath);
    g_horizonAngle = ReadFloatINI("Skybox", "HorizonAngle", -10.0f, iniPath);
    g_skyGlowAngle = ReadFloatINI("Skybox", "SkyGlowAngle", 30.0f, iniPath);
    g_sunDiscRadius = ReadFloatINI("SunMoonDisc", "SunDiscRadius", 5000.0f, iniPath);
    g_moonDiscRadius = ReadFloatINI("SunMoonDisc", "MoonDiscRadius", 5000.0f, iniPath);
    g_sunDiscDistance = ReadFloatINI("SunMoonDisc", "SunDiscDistance", 200000.0f, iniPath);
    g_moonDiscDistance = ReadFloatINI("SunMoonDisc", "MoonDiscDistance", 200000.0f, iniPath);

    // Clamp
    g_skyTopBlendFactor = std::clamp(g_skyTopBlendFactor, 0.0f, 1.0f);
    g_skyBotBlendFactor = std::clamp(g_skyBotBlendFactor, 0.0f, 1.0f);
    if (g_horizonAngle < -89.9f) g_horizonAngle = -89.9f;
    if (g_horizonAngle > 89.9f) g_horizonAngle = 89.9f;
    if (g_skyGlowAngle < g_horizonAngle + 0.1f) g_skyGlowAngle = g_horizonAngle + 0.1f;
    if (g_skyGlowAngle > 89.9f) g_skyGlowAngle = 89.9f;
    g_skyGradientCenter = std::clamp(g_skyGradientCenter, -85.0f, 85.0f);
    g_sunDiscRadius = std::max(g_sunDiscRadius, 0.0f);
    g_moonDiscRadius = std::max(g_moonDiscRadius, 0.0f);
    g_sunDiscDistance = std::max(g_sunDiscDistance, 0.0f);
    g_moonDiscDistance = std::max(g_moonDiscDistance, 0.0f);

    g_weatherTransitionDuration = ReadFloatINI("Skybox", "WeatherTransitionSeconds", 10.0f, iniPath);
    if (g_weatherTransitionDuration < 0.1f) g_weatherTransitionDuration = 0.1f;

    char dbg[512];
    _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
        "[Skybox] INI loaded from: %s\n"
        "  SkyMode=%d (%s)  SkyGradientCenter=%.4g deg\n"
        "  SkyTopBlendFactor=%.4g  SkyBottomBlendFactor=%.4g\n"
        "  HorizonAngle=%.4g  SkyGlowAngle=%.4g\n"
        "  WeatherTransitionSeconds=%.4g\n"
        "  SunDiscRadius=%.4g  MoonDiscRadius=%.4g\n"
        "  SunDiscDistance=%.4g  MoonDiscDistance=%.4g",
        iniPath,
        g_skyMode, SkyModeName(g_skyMode), g_skyGradientCenter,
        g_skyTopBlendFactor, g_skyBotBlendFactor,
        g_horizonAngle, g_skyGlowAngle,
        g_weatherTransitionDuration,
        g_sunDiscRadius, g_moonDiscRadius,
        g_sunDiscDistance, g_moonDiscDistance);
    OutputDebugStringA(dbg);

    SkyLog("[Skybox] ini=%s\n"
           "  SkyMode=%d (%s)  SkyGradientCenter=%.4g\n"
           "  keys: SkyMode=%d UseOriginalVCProfile=%d SkyTopBlendFactor=%d UseSkyTexture=%d\n"
           "  UseSkyTexture=%d  WeatherTransitionSeconds=%.4g\n",
           iniPath, g_skyMode, SkyModeName(g_skyMode), g_skyGradientCenter,
           (int)hasSkyMode, (int)oldProfileFlag, (int)hasLegacyKey, g_useSkyTexture,
           g_useSkyTexture, g_weatherTransitionDuration);
}

// ============================================================================
// Skybox Parameters
// ============================================================================
static const int SKY_RINGS = 48;
static const int SKY_SEGMENTS = 48;
static const float SKY_RADIUS = 900.0f;

static const int NUM_VERTS = (SKY_RINGS + 1) * (SKY_SEGMENTS + 1);
static const int NUM_TRIS = SKY_RINGS * SKY_SEGMENTS * 2;
static const int NUM_INDICES = NUM_TRIS * 3;

static RwIm3DVertex    gSkyVerts[NUM_VERTS];
static RwImVertexIndex gSkyIndices[NUM_INDICES];
static bool gIndicesBuilt = false;

static RwTexture* gSkyTexture = nullptr;
static RwTexture* gSunTexture = nullptr;
static RwTexture* gMoonTexture = nullptr;
static RwTexDictionary* gSkyTxd = nullptr;
static bool             gTexLoaded = false;
static bool             gTexFailed = false;
static const int DISC_SEGMENTS = 32;
static constexpr int DISC_RING_VERTS = DISC_SEGMENTS + 1;
static constexpr float SUN_FEATHER_RADII[] = {0.26f, 0.47f, 0.67f, 0.85f, 1.0f};
static constexpr float SUN_FEATHER_OPACITY[] = {0.89f, 0.72f, 0.46f, 0.19f, 0.0f};
static constexpr int SUN_FEATHER_RINGS = static_cast<int>(std::size(SUN_FEATHER_RADII));
static_assert(std::size(SUN_FEATHER_OPACITY) == SUN_FEATHER_RINGS);
static constexpr int DISC_FAN_INDICES = DISC_SEGMENTS * 3;
static constexpr int SUN_FEATHER_INDICES = DISC_FAN_INDICES + (SUN_FEATHER_RINGS - 1) * DISC_SEGMENTS * 6;
static RwIm3DVertex gDiscVerts[1 + SUN_FEATHER_RINGS * DISC_RING_VERTS];
static RwImVertexIndex gDiscIndices[SUN_FEATHER_INDICES];
static bool gDiscIndicesBuilt = false;

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static RwUInt8 ClampByte(int v) {
    return (RwUInt8)std::clamp(v, 0, 255);
}
static float Lerp(float a, float b, float t) {
    return a + (b - a) * t;
}

static float Length3(const RwV3d& v) {
    return sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
}

static RwV3d Normalize3(const RwV3d& v) {
    float len = Length3(v);
    if (len < 0.0001f)
        return { 0.0f, 0.0f, 0.0f };
    return { v.x / len, v.y / len, v.z / len };
}

static RwV3d Cross3(const RwV3d& a, const RwV3d& b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

static void ComputeTargetSkyColors(
    float& outTopR, float& outTopG, float& outTopB,
    float& outBotR, float& outBotG, float& outBotB,
    float& outSunR255, float& outSunG255, float& outSunB255,
    float& outTimeFactor, bool& outDoSunBlend)
{
    float topR = (float)std::clamp(m_nCurrentSkyTopRed,    0, 255);
    float topG = (float)std::clamp(m_nCurrentSkyTopGreen,  0, 255);
    float topB = (float)std::clamp(m_nCurrentSkyTopBlue,   0, 255);
    float botR = (float)std::clamp(m_nCurrentSkyBottomRed, 0, 255);
    float botG = (float)std::clamp(m_nCurrentSkyBottomGreen, 0, 255);
    float botB = (float)std::clamp(m_nCurrentSkyBottomBlue, 0, 255);

    outTopR = topR; outTopG = topG; outTopB = topB;
    outBotR = botR; outBotG = botG; outBotB = botB;
    outSunR255 = 0.0f; outSunG255 = 0.0f; outSunB255 = 0.0f;
    outTimeFactor = 0.0f;

    outDoSunBlend = false;
    // The classic ramp and the reVC banding both take the timecycle colours as
    // they are; only the legacy angle mode adds the sunrise/sunset sun tint.
    if (g_skyMode != (int)VCSkyProfile::SkyMode::LegacyAngles) return;

    int weather = GetNewWeatherType();
    outDoSunBlend = (weather == 0 || weather == 4);
    if (outDoSunBlend) {
        outTimeFactor = GetSunBlendTimeFactor();
        if (outTimeFactor > 0.0f) {
            float sunR, sunG, sunB;
            GetSunColor(sunR, sunG, sunB);
            outSunR255 = sunR * 255.0f;
            outSunG255 = sunG * 255.0f;
            outSunB255 = sunB * 255.0f;

            float aTop = Lerp(1.0f, g_skyTopBlendFactor, outTimeFactor);
            float aBot = Lerp(1.0f, g_skyBotBlendFactor, outTimeFactor);

            outTopR = topR * aTop + outSunR255 * (1.0f - aTop);
            outTopG = topG * aTop + outSunG255 * (1.0f - aTop);
            outTopB = topB * aTop + outSunB255 * (1.0f - aTop);

            outBotR = botR * aBot + outSunR255 * (1.0f - aBot);
            outBotG = botG * aBot + outSunG255 * (1.0f - aBot);
            outBotB = botB * aBot + outSunB255 * (1.0f - aBot);
        }
    }
}

// ============================================================================
// Load Texture
// ============================================================================
static bool LoadSkyTexture()
{
    if (gTexLoaded) return (gSkyTexture != nullptr);
    if (gTexFailed) return false;

    const char* paths[] = {
        "VCRTXRemix\\Textures\\rtxskybox.txd",
        "models\\rtxskybox.txd",
        "MODELS\\rtxskybox.txd",
        "rtxskybox.txd"
    };

    RwStream* stream = nullptr;
    for (const char* p : paths)
    {
        stream = RwStreamOpen(rwSTREAMFILENAME, rwSTREAMREAD, p);
        if (stream) break;
    }
    if (!stream) { gTexFailed = true; return false; }

    RwTexDictionary* txd = nullptr;
    if (RwStreamFindChunk(stream, rwID_TEXDICTIONARY, nullptr, nullptr))
        txd = RwTexDictionaryStreamRead(stream);
    RwStreamClose(stream, nullptr);

    if (!txd) { gTexFailed = true; return false; }
    gSkyTxd = txd;

    RwTexDictionary* prev = RwTexDictionaryGetCurrent();
    RwTexDictionarySetCurrent(txd);
    gSkyTexture = RwTextureRead("blue", nullptr);
    gSunTexture = RwTextureRead("rtxsun", nullptr);
    if (!gSunTexture)
        gSunTexture = RwTexDictionaryFindNamedTexture(gSkyTxd, "rtxsun");
    gMoonTexture = RwTextureRead("rtxmoon", nullptr);
    if (!gMoonTexture)
        gMoonTexture = RwTexDictionaryFindNamedTexture(gSkyTxd, "rtxmoon");
    RwTexDictionarySetCurrent(prev);

    gTexLoaded = true;
    if (!gSkyTexture) { gTexFailed = true; return false; }
    return true;
}

// ============================================================================
// Build Indices
// ============================================================================
static void BuildIndices()
{
    if (gIndicesBuilt) return;

    int idx = 0;
    for (int ring = 0; ring < SKY_RINGS; ring++)
    {
        for (int seg = 0; seg < SKY_SEGMENTS; seg++)
        {
            int current = ring * (SKY_SEGMENTS + 1) + seg;
            int next = current + (SKY_SEGMENTS + 1);

            gSkyIndices[idx++] = (RwImVertexIndex)current;
            gSkyIndices[idx++] = (RwImVertexIndex)next;
            gSkyIndices[idx++] = (RwImVertexIndex)(current + 1);

            gSkyIndices[idx++] = (RwImVertexIndex)(current + 1);
            gSkyIndices[idx++] = (RwImVertexIndex)next;
            gSkyIndices[idx++] = (RwImVertexIndex)(next + 1);
        }
    }
    gIndicesBuilt = true;
}

static void BuildDiscIndices()
{
    if (gDiscIndicesBuilt) return;

    for (int i = 0; i < DISC_SEGMENTS; ++i)
    {
        int idx = i * 3;
        gDiscIndices[idx] = 0;
        gDiscIndices[idx + 1] = (RwImVertexIndex)(i + 1);
        gDiscIndices[idx + 2] = (RwImVertexIndex)(i + 2);
    }
    int index = DISC_FAN_INDICES;
    for (int ring = 1; ring < SUN_FEATHER_RINGS; ++ring) {
        const int start = 1 + (ring - 1) * DISC_RING_VERTS;
        for (int segment = 0; segment < DISC_SEGMENTS; ++segment) {
            const auto inner = static_cast<RwImVertexIndex>(start + segment);
            const auto outer = static_cast<RwImVertexIndex>(inner + DISC_RING_VERTS);
            gDiscIndices[index++] = inner;
            gDiscIndices[index++] = outer;
            gDiscIndices[index++] = static_cast<RwImVertexIndex>(outer + 1);
            gDiscIndices[index++] = inner;
            gDiscIndices[index++] = static_cast<RwImVertexIndex>(outer + 1);
            gDiscIndices[index++] = static_cast<RwImVertexIndex>(inner + 1);
        }
    }
    gDiscIndicesBuilt = true;
}

// ============================================================================
// Update Vertices
// ============================================================================
static void UpdateSkyDome()
{
    CVector* camPos = GetCamPos();
    float cx = camPos->x;
    float cy = camPos->y;
    float cz = camPos->z;

    // ---- 计算当前帧的目标天空色 ----
    float targetTopR, targetTopG, targetTopB;
    float targetBotR, targetBotG, targetBotB;
    float sunR255, sunG255, sunB255, timeFactor;
    bool doSunBlend;
    ComputeTargetSkyColors(targetTopR, targetTopG, targetTopB,
                           targetBotR, targetBotG, targetBotB,
                           sunR255, sunG255, sunB255,
                           timeFactor, doSunBlend);

    float topR = targetTopR, topG = targetTopG, topB = targetTopB;
    float botR = targetBotR, botG = targetBotG, botB = targetBotB;

    // VC 1.0 EN ambient addresses (also used by skygfx_vc/src/leeds.cpp).
    RwCamera* camera = TheCamera.m_pRwCamera;
    const float vcViewY = camera ? RwCameraGetViewWindow(camera)->y : 0.525f;
    RwRaster* raster = camera ? RwCameraGetRaster(camera) : nullptr;
    const float vcHeight = raster ? (float)RwRasterGetHeight(raster) : 448.0f;

    // One-shot diagnosis: the actual timecycle colours and the resulting sample
    // of the active mapping, so a "nothing changed" report can be told apart
    // from a mapping that was never reached.
    static bool sLogged = false;
    if (!sLogged) {
        sLogged = true;
        const int mode = g_skyMode;
        SkyLog("[Skybox] first frame: mode=%d (%s) top=(%.0f,%.0f,%.0f) bot=(%.0f,%.0f,%.0f) viewY=%.4f height=%.0f camZ=%.1f weather=%d\n",
            mode, SkyModeName(mode), topR, topG, topB, botR, botG, botB,
            vcViewY, vcHeight, cz, (int)GetNewWeatherType());
        auto showElev = [&](const char* label, float deg) {
            const float e = deg * (float)(M_PI / 180.0);
            const auto c = VCSkyProfile::ClassicGradient(e, { botR, botG, botB }, { topR, topG, topB },
                g_skyGradientCenter);
            SkyLog("[Skybox]   classic @%+6.1f deg = (%.0f,%.0f,%.0f)\n", deg, c.r, c.g, c.b);
        };
        showElev("zenith", 90.0f);
        showElev("up", 27.7f);   // where the reVC banding went solid SkyTop
        showElev("horizon", 0.0f);
        showElev("down", -27.7f);
        showElev("nadir", -90.0f);
        const VCSkyProfile::Profile vp(vcViewY, vcHeight, cz,
            { topR, topG, topB }, { botR, botG, botB },
            { *(float*)0x978D18, *(float*)0xA0D8CC, *(float*)0xA0FCA8 });
        SkyLog("[Skybox]   originalvc horizon=%+.3f deg ground=%+.3f deg stripe=%+.3f deg\n",
            vp.horizon * (180.0 / M_PI), vp.ground * (180.0 / M_PI), vp.stripe * (180.0 / M_PI));
    }

    // Target fog colour; final band colours are weather-blended below.
    float rawTopR = (float)std::clamp(m_nCurrentSkyTopRed, 0, 255);
    float rawTopG = (float)std::clamp(m_nCurrentSkyTopGreen, 0, 255);
    float rawTopB = (float)std::clamp(m_nCurrentSkyTopBlue, 0, 255);
    float rawBotR = (float)std::clamp(m_nCurrentSkyBottomRed, 0, 255);
    float rawBotG = (float)std::clamp(m_nCurrentSkyBottomGreen, 0, 255);
    float rawBotB = (float)std::clamp(m_nCurrentSkyBottomBlue, 0, 255);

    float fogR = (rawTopR + 2.0f * rawBotR) / 3.0f;
    float fogG = (rawTopG + 2.0f * rawBotG) / 3.0f;
    float fogB = (rawTopB + 2.0f * rawBotB) / 3.0f;

    // VC 1.0 EN ambient addresses (also used by skygfx_vc/src/leeds.cpp).
    const VCSkyProfile::Profile vcProfile(vcViewY, vcHeight, cz,
        { rawTopR, rawTopG, rawTopB }, { rawBotR, rawBotG, rawBotB },
        { *(float*)0x978D18, *(float*)0xA0D8CC, *(float*)0xA0FCA8 });
    static_assert(SKY_RINGS == 48, "VC profile row layout requires 48 rings");
    const int skyMode = g_skyMode;
    // ---- sin thresholds ----
    float sinHorizon = sinf(g_horizonAngle * (float)(M_PI / 180.0));
    float sinGlow = sinf(g_skyGlowAngle * (float)(M_PI / 180.0));

    // Build target band colours and geometry before weather blending.
    SkyColorTransition<SKY_RINGS + 1>::Colors targetColors{};
    int v = 0;
    for (int ring = 0; ring <= SKY_RINGS; ring++)
    {
        float t = (float)ring / (float)SKY_RINGS;

        float elevation = (skyMode == (int)VCSkyProfile::SkyMode::OriginalVC)
            ? vcProfile.Elevation(ring)
            : -((float)M_PI / 2.0f) + t * (float)M_PI;
        float cosE = cosf(elevation);
        float sinE = sinf(elevation);

        float r, g, b;

        if (skyMode == (int)VCSkyProfile::SkyMode::ClassicGradient) {
            // Whole sphere: SkyBottom at the south pole, SkyTop at the zenith,
            // one smooth ramp between them.
            const auto color = VCSkyProfile::ClassicGradient(
                elevation, { botR, botG, botB }, { topR, topG, topB },
                g_skyGradientCenter);
            r = color.r; g = color.g; b = color.b;
        }
        else if (skyMode == (int)VCSkyProfile::SkyMode::OriginalVC) {
            const auto color = vcProfile.Sample(ring);
            r = color.r; g = color.g; b = color.b;
        }
        else if (sinE >= sinHorizon) {
            float ss = (sinE - sinHorizon) / (1.0f - sinHorizon);
            ss = ss * ss * (3.0f - 2.0f * ss);
            r = Lerp(botR, topR, ss);
            g = Lerp(botG, topG, ss);
            b = Lerp(botB, topB, ss);

            if (doSunBlend && timeFactor > 0.0f && sinE < sinGlow) {
                float glowBlend = (1.0f - (sinE - sinHorizon) / (sinGlow - sinHorizon))
                    * timeFactor * (1.0f - g_skyBotBlendFactor);
                r = Lerp(r, sunR255, glowBlend);
                g = Lerp(g, sunG255, glowBlend);
                b = Lerp(b, sunB255, glowBlend);
            }
        }
        else {
            // Legacy mode: the original fog-below-horizon band.
            float blend = (sinE - (-1.0f)) / (sinHorizon - (-1.0f));
            r = Lerp(fogR, botR, blend);
            g = Lerp(fogG, botG, blend);
            b = Lerp(fogB, botB, blend);
        }

        targetColors[ring] = { r, g, b };
        RwUInt8 rb = ClampByte((int)r);
        RwUInt8 gb = ClampByte((int)g);
        RwUInt8 bb = ClampByte((int)b);

        for (int seg = 0; seg <= SKY_SEGMENTS; seg++)
        {
            float azimuth = (float)seg / (float)SKY_SEGMENTS * (float)(2.0 * M_PI);
            float cosA = cosf(azimuth);
            float sinA = sinf(azimuth);

            float px = cx + SKY_RADIUS * cosE * cosA;
            float py = cy + SKY_RADIUS * cosE * sinA;
            float pz = cz + SKY_RADIUS * sinE;

            RwIm3DVertexSetPos(&gSkyVerts[v], px, py, pz);
            RwIm3DVertexSetRGBA(&gSkyVerts[v], rb, gb, bb, 255);

            float u = (float)seg / (float)SKY_SEGMENTS;
            float vv = 0.5f - elevation / (float)M_PI;
            RwIm3DVertexSetU(&gSkyVerts[v], u);
            RwIm3DVertexSetV(&gSkyVerts[v], vv);

            v++;
        }
    }
    // Both sky modes transition the final colours, so no strip snaps to the
    // new weather while the rest of the sphere is still fading.
    static SkyColorTransition<SKY_RINGS + 1> transition;
    const auto& colors = transition.Update(GetNewWeatherType(),
        CTimer::ms_fTimeStep / 50.0f, g_weatherTransitionDuration, targetColors);
    for (int ring = 0; ring <= SKY_RINGS; ++ring) {
        const auto& c = colors[ring];
        for (int seg = 0; seg <= SKY_SEGMENTS; ++seg)
            RwIm3DVertexSetRGBA(&gSkyVerts[ring * (SKY_SEGMENTS + 1) + seg],
                ClampByte((int)c.r), ClampByte((int)c.g), ClampByte((int)c.b), 255);
    }
}

static bool IsDiscWeatherVisible()
{
    int weather = GetNewWeatherType();
    return weather == 0 || weather == 4;
}

static bool IsSunDiscVisible(float timeOfDay)
{
    return timeOfDay >= 4.0f && timeOfDay < 20.0f;
}

static bool IsMoonDiscVisible(float timeOfDay)
{
    return timeOfDay >= 18.5f || timeOfDay < 5.5f;
}

static bool BuildBillboardDisc(const RwV3d& center, float radius, RwUInt8 r, RwUInt8 g, RwUInt8 b, float feather, float opacity)
{
    if (radius <= 0.0f)
        return false;

    CVector* camPos = GetCamPos();
    RwV3d normal = { center.x - camPos->x, center.y - camPos->y, center.z - camPos->z };
    normal = Normalize3(normal);
    if (Length3(normal) < 0.0001f)
        return false;

    const RwV3d worldUp = { 0.0f, 0.0f, 1.0f };
    const RwV3d fallbackUp = { 0.0f, 1.0f, 0.0f };

    RwV3d right = Cross3(worldUp, normal);
    if (Length3(right) < 0.0001f)
        right = Cross3(fallbackUp, normal);
    right = Normalize3(right);
    if (Length3(right) < 0.0001f)
        return false;

    RwV3d up = Normalize3(Cross3(normal, right));
    if (Length3(up) < 0.0001f)
        return false;

    RwIm3DVertexSetPos(&gDiscVerts[0], center.x, center.y, center.z);
    const float coreOpacity = opacity * Lerp(1.0f, 0.94f, feather);
    RwIm3DVertexSetRGBA(&gDiscVerts[0], r, g, b, ClampByte((int)std::lround(255.0f * coreOpacity)));
    RwIm3DVertexSetU(&gDiscVerts[0], 0.5f);
    RwIm3DVertexSetV(&gDiscVerts[0], 0.5f);

    const int rings = feather > 0.0f ? SUN_FEATHER_RINGS : 1;
    for (int i = 0; i <= DISC_SEGMENTS; ++i)
    {
        const float angle = ((float)i / (float)DISC_SEGMENTS) * (float)(2.0 * M_PI);
        const float ca = cosf(angle);
        const float sa = sinf(angle);
        const RwV3d offset = {
            (right.x * ca + up.x * sa) * radius,
            (right.y * ca + up.y * sa) * radius,
            (right.z * ca + up.z * sa) * radius
        };

        for (int ring = 0; ring < rings; ++ring) {
            const float fraction = rings == 1 ? 1.0f : SUN_FEATHER_RADII[ring];
            const auto alpha = ClampByte((int)std::lround(255.0f * opacity * Lerp(1.0f, SUN_FEATHER_OPACITY[ring], feather)));
            auto* vertex = &gDiscVerts[1 + ring * DISC_RING_VERTS + i];
            RwIm3DVertexSetPos(vertex, center.x + offset.x * fraction, center.y + offset.y * fraction, center.z + offset.z * fraction);
            RwIm3DVertexSetRGBA(vertex, r, g, b, alpha);
            RwIm3DVertexSetU(vertex, 0.5f + ca * fraction * 0.5f);
            RwIm3DVertexSetV(vertex, 0.5f + sa * fraction * 0.5f);
        }
    }

    return true;
}

static void RenderDiscAt(const RwV3d& center, float radius, RwTexture* tex, RwUInt8 r, RwUInt8 g, RwUInt8 b, float feather = 0.0f, float opacity = 1.0f)
{
    if (opacity <= 0.0f || !BuildBillboardDisc(center, radius, r, g, b, feather, opacity))
        return;

    const bool softEdge = feather > 0.0f;
    if (softEdge) {
        // The dome uses opaque replacement. Blend the fading solar rim into its matte locally.
        RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
        RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDSRCALPHA);
        RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDINVSRCALPHA);
    }

    void* oldAddr = nullptr;
    RwRenderStateGet(rwRENDERSTATETEXTUREADDRESS, &oldAddr);
    RwRenderStateSet(rwRENDERSTATETEXTUREADDRESS, (void*)rwTEXTUREADDRESSCLAMP);
    RwRenderStateSet(rwRENDERSTATETEXTURERASTER, tex ? RwTextureGetRaster(tex) : nullptr);
    const int rings = softEdge ? SUN_FEATHER_RINGS : 1;
    if (RwIm3DTransform(gDiscVerts, 1 + rings * DISC_RING_VERTS, nullptr, rwIM3D_VERTEXRGBA | rwIM3D_VERTEXXYZ | rwIM3D_VERTEXUV))
    {
        RwIm3DRenderIndexedPrimitive(rwPRIMTYPETRILIST, gDiscIndices, softEdge ? SUN_FEATHER_INDICES : DISC_FAN_INDICES);
        RwIm3DEnd();
    }
    RwRenderStateSet(rwRENDERSTATETEXTURERASTER, nullptr);
    RwRenderStateSet(rwRENDERSTATETEXTUREADDRESS, oldAddr);
    if (softEdge) {
        RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)FALSE);
        RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDONE);
        RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDZERO);
    }
}

static bool GetDiscSunDirection(RwV3d& sunDir)
{
    int tcIdx = *(int*)0xA0CFF8;
    tcIdx = std::clamp(tcIdx, 0, 15);

    RwV3d* vecToSunArr = (RwV3d*)0x792C70;
    sunDir = vecToSunArr[tcIdx];
    if (Length3(sunDir) < 0.01f)
        return false;
    sunDir = Normalize3(sunDir);
    return true;
}

static void PublishTwilightGradient(bool drawSky)
{
    if (!g_remixInitialized || !g_remixInterface.SetGameValue)
        return;

    static char previous[80] = "off";
    char value[sizeof(previous)] = "off";
    const int minute = 60 * CClock::ms_nGameClockHours + CClock::ms_nGameClockMinutes;
    const bool drawDawn = g_sunriseGradient && minute > 5 * 60 && minute < 6 * 60;
    const bool drawDusk = g_sunsetGradient && minute > 18 * 60 && minute < 19 * 60;
    RwV3d sun{};
    if (drawSky && (drawDawn || drawDusk) && GetDiscSunDirection(sun)) {
        // Quantize to game minutes and use the same within-hour weather blend as VC.
        // Use the rendered disk's direction and radius, independently of distant lighting.
        const int weatherBlend = (1000 * CClock::ms_nGameClockMinutes + 30) / 60;
        const int disk = IsSunDiscVisible(GetSkyTimeOfDay()) && IsDiscWeatherVisible() &&
            g_sunDiscRadius > 0.0f && g_sunDiscDistance > 0.0f
            ? (int)std::lround(std::atan(g_sunDiscRadius / g_sunDiscDistance) * 10000.0f) : 0;
        _snprintf_s(value, sizeof(value), _TRUNCATE, "%d %d %d %d %d %d %d %d",
            minute, (int)CWeather::OldWeatherType, (int)GetNewWeatherType(), weatherBlend,
            (int)std::lround(sun.x * 10000.0f), (int)std::lround(sun.y * 10000.0f),
            (int)std::lround(sun.z * 10000.0f), disk);
    }

    if (strcmp(previous, value) == 0)
        return;
    // The game value is display-only; it never changes the API solar light or timecycle.
    if (g_remixInterface.SetGameValue("__vc.skyboxSunset.v1", value) == REMIXAPI_ERROR_CODE_SUCCESS)
        strcpy_s(previous, value);
}

static void PublishSunDustColor(bool drawSky)
{
    static char previous[16]{};
    if (!g_remixInitialized || !g_remixInterface.SetGameValue) {
        previous[0] = '\0';
        return;
    }

    char value[sizeof(previous)] = "off";
    RwV3d sun{};
    if (drawSky && g_sunDustUseOriginalColor && IsDiscWeatherVisible() &&
        IsSunDiscVisible(GetSkyTimeOfDay()) && g_sunDiscRadius > 0.0f && g_sunDiscDistance > 0.0f &&
        std::isfinite(g_sunDiscRadius) && std::isfinite(g_sunDiscDistance) && GetDiscSunDirection(sun) &&
        std::isfinite(sun.x) && std::isfinite(sun.y) && std::isfinite(sun.z))
        _snprintf_s(value, sizeof(value), _TRUNCATE, "%d %d %d",
            static_cast<int>(m_nCurrentSunCoronaRed), static_cast<int>(m_nCurrentSunCoronaGreen),
            static_cast<int>(m_nCurrentSunCoronaBlue));

    if (strcmp(previous, value) != 0 &&
        g_remixInterface.SetGameValue("__vc.sunCoronaColor.v1", value) == REMIXAPI_ERROR_CODE_SUCCESS)
        strcpy_s(previous, value);
}

bool GetClassicMoonAimDirection(CVector& direction)
{
    RwV3d sunDir;
    if (!gSkyEnabled || !corebench::enabled(corebench::SkyDome) || !IsDiscWeatherVisible() ||
        !IsMoonDiscVisible(GetSkyTimeOfDay()) || g_moonDiscRadius <= 0.0f ||
        g_moonDiscDistance <= 0.0f || !GetDiscSunDirection(sunDir))
        return false;
    direction = CVector(-sunDir.x, -sunDir.y, -sunDir.z);
    return true;
}

static float SmoothDiscRamp(float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

static void RenderSunMoonDiscs()
{
    RwV3d sunDir;
    if (!IsDiscWeatherVisible() || !GetDiscSunDirection(sunDir))
        return;

    BuildDiscIndices();

    CVector* camPos = GetCamPos();
    float timeOfDay = GetSkyTimeOfDay();

    if (IsSunDiscVisible(timeOfDay))
    {
        float sunR, sunG, sunB;
        GetSunColor(sunR, sunG, sunB);
        RwV3d sunCenter = {
            camPos->x + sunDir.x * g_sunDiscDistance,
            camPos->y + sunDir.y * g_sunDiscDistance,
            camPos->z + sunDir.z * g_sunDiscDistance
        };
        const float dusk = SmoothDiscRamp((timeOfDay - 17.9f) / 0.35f);
        const float feather = dusk * (1.0f - SmoothDiscRamp((sunDir.z - 0.018f) / 0.078f));
        const float opacity = Lerp(1.0f, SmoothDiscRamp((sunDir.z + 0.033f) / 0.042f), dusk);
        if (feather > 0.0f) {
            // Keep the authored color as the intensity reference, and grade the visible disk
            // toward the surrounding warm sky. The distant light reads the original table.
            const float crest = (std::max)({sunR, sunG, sunB});
            const float hourlyBlend = CClock::ms_nGameClockMinutes / 60.0f;
            const float extraSunny = Lerp(CWeather::OldWeatherType == 4 ? 1.0f : 0.0f,
                GetNewWeatherType() == 4 ? 1.0f : 0.0f, hourlyBlend);
            const float ember = 1.0f - SmoothDiscRamp((sunDir.z + 0.026f) / 0.062f);
            const float green = Lerp(0.97f, 0.79f, ember) - 0.035f * extraSunny;
            const float blue = Lerp(0.88f, 0.60f, ember) + 0.055f * extraSunny;
            sunR = Lerp(sunR, crest, feather);
            sunG = Lerp(sunG, crest * green, feather);
            sunB = Lerp(sunB, crest * blue, feather);
        }
        RenderDiscAt(sunCenter, g_sunDiscRadius, gSunTexture,
            ClampByte((int)(std::clamp(sunR, 0.0f, 1.0f) * 255.0f)),
            ClampByte((int)(std::clamp(sunG, 0.0f, 1.0f) * 255.0f)),
            ClampByte((int)(std::clamp(sunB, 0.0f, 1.0f) * 255.0f)),
            feather, opacity);
    }

    if (IsMoonDiscVisible(timeOfDay))
    {
        RwV3d moonCenter = {
            camPos->x - sunDir.x * g_moonDiscDistance,
            camPos->y - sunDir.y * g_moonDiscDistance,
            camPos->z - sunDir.z * g_moonDiscDistance
        };
        RenderDiscAt(moonCenter, g_moonDiscRadius * GetVcMoonSizeScale(), gMoonTexture, 201, 192, 149);
    }
}

// ============================================================================
// Render
// ============================================================================
static void RenderSkyDome()
{
    if (!gSkyEnabled) return;

    if (!gTexLoaded)
        LoadSkyTexture();

    BuildIndices();
    UpdateSkyDome();

    const RwRenderState states[] = {
        rwRENDERSTATETEXTURERASTER, rwRENDERSTATEZWRITEENABLE,
        rwRENDERSTATEZTESTENABLE, rwRENDERSTATEVERTEXALPHAENABLE,
        rwRENDERSTATESRCBLEND, rwRENDERSTATEDESTBLEND,
        rwRENDERSTATEFOGENABLE, rwRENDERSTATECULLMODE
    };
    void* saved[sizeof(states) / sizeof(states[0])] = {};
    for (unsigned i = 0; i < sizeof(states) / sizeof(states[0]); ++i)
        RwRenderStateGet(states[i], &saved[i]);
    RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)FALSE);
    RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)rwCULLMODECULLNONE);

    if (g_useSkyTexture && gSkyTexture)
        RwRenderStateSet(rwRENDERSTATETEXTURERASTER, RwTextureGetRaster(gSkyTexture));
    else
        RwRenderStateSet(rwRENDERSTATETEXTURERASTER, nullptr);

    RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)FALSE);
    RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)TRUE);
    RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)FALSE);
    RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDONE);
    RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDZERO);

    if (RwIm3DTransform(gSkyVerts, NUM_VERTS, nullptr, rwIM3D_VERTEXRGBA | rwIM3D_VERTEXXYZ | rwIM3D_VERTEXUV))
    {
        RwIm3DRenderIndexedPrimitive(rwPRIMTYPETRILIST, gSkyIndices, NUM_INDICES);
        RwIm3DEnd();
    }

    RwRenderStateSet(rwRENDERSTATETEXTURERASTER, nullptr);
    RenderSunMoonDiscs();

    for (unsigned i = 0; i < sizeof(states) / sizeof(states[0]); ++i)
        RwRenderStateSet(states[i], saved[i]);
}

// ============================================================================
// Plugin
// ============================================================================
class SkyDomePlugin
{
public:
    SkyDomePlugin()
    {
        plugin::Events::initGameEvent += []()
            {
                LoadSkyboxINI();
            };

        plugin::Events::drawingEvent += []()
            {
                const bool drawSky = gSkyEnabled && corebench::enabled(corebench::SkyDome);
                PublishTwilightGradient(drawSky);
                PublishSunDustColor(drawSky);
                if (drawSky) RenderSkyDome();
            };
        plugin::Events::shutdownRwEvent.before += [] { PublishSunDustColor(false); };
    }
} skyDomePlugin;

void CoreReloadSkybox() { LoadSkyboxINI(); }
int CoreCurrentSkyMode() { return g_skyMode; }
