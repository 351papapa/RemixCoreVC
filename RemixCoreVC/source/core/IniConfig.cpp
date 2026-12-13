#include "CoreIni.h"
#include "Config.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>

// ============================================================
// Global Variable Definitions (defaults match original constexpr values)
// ============================================================
float kAddLightRadianceScale = 15.0f;
float kAddLightRadiusScale = 0.04f;
float kCoronaRadianceScale = 100.0f;
float kCoronaRadiusScale = 0.2f;
float kCoronaRadiusMin = 0.05f;

float kMaxLightDist = 10000.0f;
float kMaxCoronaDist = 10000.0f;

float k2dfxRadianceScale = 150.0f;
float k2dfxMaxDist = 50000.0f;
float k2dfxFixedRadius = 0.2f;
float k2dfxAdditionalRadiusMultiplier = 1.0f;

int   kLightKeepFrames = 30;

bool  g_enable2DFX = true;

bool  g_lightCullingEnabled = true;
float kCullNearKeepRadius = 50.0f;
float kCullNearExitRadius = 75.0f;
float kCullFrustumMarginDegrees = 12.0f;
float kCullSphereInfluenceRadius = 60.0f;
float kCullDiskInfluenceRadius = 100.0f;
float kCullRectInfluenceRadius = 150.0f;
int   kCullExitGraceMs = 100;

bool  g_enableCityLights = true;
float kCityRadianceScale = 100.0f;
float kCityRadiusScale = 0.2f;
float kCityMaxDist = 5000.0f;
float g_cityVolumetric = 1.0f;
bool  g_cityBlinking = true;
bool  g_cityTrafficLights = true;
bool  g_cityAdditionalCoronas = true;
bool  g_cityTakeOver = true;
float kCityNearFadeDist = 70.0f;
float kCityNearFadeReappearDist = 300.0f;

bool  g_preloadLODs = true;

bool  g_heliSearchlightDisk = true;
bool  g_heliSearchlightGobo = true;
float kSearchlightDiskSize = 0.5f;
float kSearchlightConeDeg = 15.0f;
float kSearchlightRadiance = 2500.0f;
float kSearchlightVolumetric = 5.0f;
float kSearchlightHeadForward = 2.5f;
float kSearchlightHeadBelow = 2.0f;

bool  g_aimSpotlightEnabled = true;
float kAimSpotlightConeDeg = 18.0f;
float kAimSpotlightRadiance = 800.0f;
float kAimSpotlightHeliRadiance = 2500.0f;
float kAimSpotlightVolumetric = 0.2f;

float g_fixedFarClip = 10000.0f;
float g_lodDistScale = 150.0f;

float g_pointLightVolumetric = 1.0f;
float g_corona2DFXVolumetric = 1.0f;
float g_dimmedLightVolumetric = 1.0f;

// ============================================================
// INI loading helpers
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
// LoadINIConfig
// ============================================================
void LoadINIConfig()
{
    // Resolve INI path relative to the game executable directory (works from game root or modloader\)
    char dllPath[MAX_PATH] = { 0 };
    gameroot::copyDirA(dllPath, sizeof(dllPath));

    char iniPath[MAX_PATH];
    _snprintf_s(iniPath, sizeof(iniPath), _TRUNCATE, "%sVCRTXRemix\\RTXLights.ini", dllPath);

    // Read [Lights] section
    kAddLightRadianceScale = ReadFloat("Lights", "AddLightRadianceScale", 15.0f, iniPath);
    kAddLightRadiusScale = ReadFloat("Lights", "AddLightRadiusScale", 0.04f, iniPath);
    kCoronaRadianceScale = ReadFloat("Lights", "CoronaRadianceScale", 100.0f, iniPath);
    kCoronaRadiusScale = ReadFloat("Lights", "CoronaRadiusScale", 0.2f, iniPath);
    kCoronaRadiusMin = ReadFloat("Lights", "CoronaRadiusMin", 0.05f, iniPath);
    kMaxLightDist = ReadFloat("Lights", "MaxLightDist", 10000.0f, iniPath);
    kMaxCoronaDist = ReadFloat("Lights", "MaxCoronaDist", 10000.0f, iniPath);
    k2dfxRadianceScale = ReadFloat("Lights", "2dfxRadianceScale", 150.0f, iniPath);
    k2dfxMaxDist = ReadFloat("Lights", "2dfxMaxDist", 50000.0f, iniPath);
    k2dfxFixedRadius = ReadFloat("Lights", "2dfxFixedRadius", 0.2f, iniPath);
    k2dfxAdditionalRadiusMultiplier = ReadFloat("Lights", "2dfxAdditionalRadiusMultiplier", 1.0f, iniPath);
    kLightKeepFrames = coreini::readIntA("Lights", "LightKeepFrames", 30, iniPath);

    // Read [2DFX] section
    g_enable2DFX = (coreini::readIntA("2DFX Extension", "Enable2DFX", 1, iniPath) != 0);

    // Read [LightCulling] section. These keys exist in the stock RTXLights.ini; the merged host must consume them before submitting lights.
    g_lightCullingEnabled = (coreini::readIntA("LightCulling", "Enabled", 1, iniPath) != 0);
    kCullNearKeepRadius = ReadFloat("LightCulling", "NearKeepRadius", 50.0f, iniPath);
    kCullNearExitRadius = ReadFloat("LightCulling", "NearExitRadius", 75.0f, iniPath);
    kCullFrustumMarginDegrees = ReadFloat("LightCulling", "FrustumMarginDegrees", 12.0f, iniPath);
    kCullSphereInfluenceRadius = ReadFloat("LightCulling", "SphereInfluenceRadius", 60.0f, iniPath);
    kCullDiskInfluenceRadius = ReadFloat("LightCulling", "DiskInfluenceRadius", 100.0f, iniPath);
    kCullRectInfluenceRadius = ReadFloat("LightCulling", "RectInfluenceRadius", 150.0f, iniPath);
    kCullExitGraceMs = coreini::readIntA("LightCulling", "ExitGraceMs", 100, iniPath);
    if (kCullNearKeepRadius < 0.0f) kCullNearKeepRadius = 0.0f;
    if (kCullNearExitRadius < kCullNearKeepRadius) kCullNearExitRadius = kCullNearKeepRadius;
    if (kCullFrustumMarginDegrees < 0.0f) kCullFrustumMarginDegrees = 0.0f;
    if (kCullSphereInfluenceRadius < 0.05f) kCullSphereInfluenceRadius = 0.05f;
    if (kCullDiskInfluenceRadius < 0.05f) kCullDiskInfluenceRadius = 0.05f;
    if (kCullRectInfluenceRadius < 0.05f) kCullRectInfluenceRadius = 0.05f;
    if (kCullExitGraceMs < 0) kCullExitGraceMs = 0;

    // Read [CityLights] section
    g_enableCityLights = (coreini::readIntA("CityLights", "EnableCityLights", 1, iniPath) != 0);
    kCityRadianceScale = ReadFloat("CityLights", "RadianceScale", 100.0f, iniPath);
    kCityRadiusScale = ReadFloat("CityLights", "RadiusScale", 0.2f, iniPath);
    kCityMaxDist = ReadFloat("CityLights", "MaxDist", 5000.0f, iniPath);
    g_cityVolumetric = ReadFloat("CityLights", "VolumetricScale", 1.0f, iniPath);
    g_cityBlinking = (coreini::readIntA("CityLights", "Blinking", 1, iniPath) != 0);
    g_cityTrafficLights = (coreini::readIntA("CityLights", "TrafficLights", 1, iniPath) != 0);
    g_cityAdditionalCoronas = (coreini::readIntA("CityLights", "AdditionalCoronas", 1, iniPath) != 0);
    g_cityTakeOver = (coreini::readIntA("CityLights", "TakeOver", 1, iniPath) != 0);
    kCityNearFadeDist = ReadFloat("CityLights", "NearFadeDist", 70.0f, iniPath);
    kCityNearFadeReappearDist = ReadFloat("CityLights", "NearFadeReappearDist", 300.0f, iniPath);
    g_preloadLODs = (coreini::readIntA("CityLights", "PreloadLODs", 1, iniPath) != 0);

    // Read [FarClip] section
    g_fixedFarClip = ReadFloat("FarClip", "FixedFarClip", 10000.0f, iniPath);
    g_lodDistScale = ReadFloat("FarClip", "LodDistScale", 150.0f, iniPath);

    // Read [Searchlight] section
    g_heliSearchlightDisk = (coreini::readIntA("Searchlight", "Enabled", 1, iniPath) != 0);
    g_heliSearchlightGobo = (coreini::readIntA("Searchlight", "UseGobo", 1, iniPath) != 0);
    kSearchlightDiskSize = ReadFloat("Searchlight", "DiskSize", 0.5f, iniPath);
    kSearchlightConeDeg = ReadFloat("Searchlight", "ConeDeg", 15.0f, iniPath);
    kSearchlightRadiance = ReadFloat("Searchlight", "RadianceScale", 2500.0f, iniPath);
    kSearchlightVolumetric = ReadFloat("Searchlight", "VolumetricScale", 5.0f, iniPath);
    kSearchlightHeadForward = ReadFloat("Searchlight", "HeadForward", 2.5f, iniPath);
    kSearchlightHeadBelow = ReadFloat("Searchlight", "HeadBelow", 2.0f, iniPath);

    // Read [AimSpotlight] section
    g_aimSpotlightEnabled = (coreini::readIntA("AimSpotlight", "Enabled", 1, iniPath) != 0);
    kAimSpotlightConeDeg = ReadFloat("AimSpotlight", "ConeDeg", 18.0f, iniPath);
    kAimSpotlightRadiance = ReadFloat("AimSpotlight", "RadianceScale", 800.0f, iniPath);
    kAimSpotlightHeliRadiance = ReadFloat("AimSpotlight", "HeliRadianceScale", 2500.0f, iniPath);
    kAimSpotlightVolumetric = ReadFloat("AimSpotlight", "VolumetricScale", 0.2f, iniPath);

    // Read [Volumetric] section
    g_pointLightVolumetric = ReadFloat("Volumetric", "PointLightVolumetricScale", 1.0f, iniPath);
    g_corona2DFXVolumetric = ReadFloat("Volumetric", "Corona2DFXVolumetricScale", 1.0f, iniPath);
    g_dimmedLightVolumetric = ReadFloat("Volumetric", "DimmedLightVolumetricScale", 1.0f, iniPath);

    // Read [DiskLights] section
    // Format: Disk<N> = sentR, sentG, sentB,  dirX, dirY, dirZ,  xRadius, yRadius,
    //                   coneDeg, coneSoft, focusExp,  radScale,  emitR, emitG, emitB,
    //                   volScale,  rollDeg
    // emitR/G/B = 0,0,0 means reuse the corona's own colour.
    // volScale = per-preset volumetric radiance scale (decoupled from Corona2DFXVolumetricScale).
    // rollDeg = roll around the direction axis (deg), rotates the disk's xAxis/yAxis;
    //           0 = default basis (missing column in old lines defaults to 0).
    g_diskPresets.clear();
    g_diskDumpHits = (coreini::readIntA("DiskLights", "DumpHits", 0, iniPath) != 0);
    // 自动扫描 Disk0, Disk1, ... 直到某个键缺失 (不再需要 Count)
    for (int i = 0; i < 512; i++) {
        char keyName[32];
        _snprintf_s(keyName, sizeof(keyName), _TRUNCATE, "Disk%d", i);
        char valStr[256] = { 0 };
        coreini::readStringA("DiskLights", keyName, "", valStr, sizeof(valStr), iniPath);
        if (!valStr[0]) break;

        DiskPreset p;
        unsigned int sr, sg, sb, er, eg, eb;
        p.volScale = 0.f;
        p.rollDeg = 0.f;
        int parsed = sscanf(valStr, "%u , %u , %u , %f , %f , %f , %f , %f , %f , %f , %f , %f , %u , %u , %u , %f , %f",
            &sr, &sg, &sb,
            &p.dirX, &p.dirY, &p.dirZ,
            &p.xRadius, &p.yRadius,
            &p.coneDeg, &p.coneSoft, &p.focusExp,
            &p.radScale,
            &er, &eg, &eb,
            &p.volScale,
            &p.rollDeg);
        if (parsed < 15) continue;
        if (parsed < 16) {
            char warnBuf[128];
            _snprintf_s(warnBuf, sizeof(warnBuf), _TRUNCATE,
                "[RemixLights] DiskLight preset %d: expected 16 values, got %d; using volScale=0", i, parsed);
            OutputDebugStringA(warnBuf);
            p.volScale = 0.f;
        }
        if (parsed < 17) {
            char warnBuf[128];
            _snprintf_s(warnBuf, sizeof(warnBuf), _TRUNCATE,
                "[RemixLights] DiskLight preset %d: missing rollDeg column; using roll=0", i);
            OutputDebugStringA(warnBuf);
            p.rollDeg = 0.f;
        }
        p.sentR = (uint8_t)sr; p.sentG = (uint8_t)sg; p.sentB = (uint8_t)sb;
        p.emitR = (uint8_t)er; p.emitG = (uint8_t)eg; p.emitB = (uint8_t)eb;
        g_diskPresets.push_back(p);
    }
    {
        char diskBuf[128];
        _snprintf_s(diskBuf, sizeof(diskBuf), _TRUNCATE,
            "[RemixLights] DiskLight presets loaded: %d", (int)g_diskPresets.size());
        OutputDebugStringA(diskBuf);
    }

    // Read [RectLights] section
    // Position-based (unlike [DiskLights] colour sentinels):
    //   MatchRadius = match tolerance in meters (global)
    //   Rect<N> = posX, posY, posZ,  posX1, posY1, posZ1,  dirX, dirY, dirZ,
    //             xSize, ySize,  coneDeg, coneSoft, focusExp,  radScale,
    //             emitR, emitG, emitB,  volScale,  rollDeg
    // A corona / city light whose position is within MatchRadius of
    // posX/Y/Z is emitted as a RectLight, re-output at posX1/Y1/Z1.
    // rollDeg rotates the rect's xAxis/yAxis around the direction axis
    // (0 = default basis).
    // (16-value legacy lines without posX1/Y1/Z1 fall back to output = match;
    //  19-value lines without rollDeg fall back to roll = 0.)
    g_rectPresets.clear();
    g_rectDumpHits = (coreini::readIntA("RectLights", "DumpHits", 0, iniPath) != 0);
    g_rectMatchRadius = ReadFloat("RectLights", "MatchRadius", 3.0f, iniPath);
    g_rectEmulationMode = coreini::readIntA("RectLights", "EmulationMode", 0, iniPath);
    if (g_rectEmulationMode < 0 || g_rectEmulationMode > 2) g_rectEmulationMode = 0;
    // 自动扫描 Rect0, Rect1, ... 直到某个键缺失 (不再需要 Count)
    for (int i = 0; i < 512; i++) {
        char keyName[32];
        _snprintf_s(keyName, sizeof(keyName), _TRUNCATE, "Rect%d", i);
        char valStr[256] = { 0 };
        coreini::readStringA("RectLights", keyName, "", valStr, sizeof(valStr), iniPath);
        if (!valStr[0]) break;

        RectPreset p;
        unsigned int er, eg, eb;
        p.volScale = 0.f;
        p.rollDeg = 0.f;
        int parsed = sscanf(valStr, "%f , %f , %f , %f , %f , %f , %f , %f , %f , %f , %f , %f , %f , %f , %f , %u , %u , %u , %f , %f",
            &p.posX, &p.posY, &p.posZ,
            &p.outX, &p.outY, &p.outZ,
            &p.dirX, &p.dirY, &p.dirZ,
            &p.xSize, &p.ySize,
            &p.coneDeg, &p.coneSoft, &p.focusExp,
            &p.radScale,
            &er, &eg, &eb,
            &p.volScale, &p.rollDeg);
        if (parsed < 16) continue;
        if (parsed < 19) {
            // 旧格式(16列): 输出位置回退为匹配位置
            p.outX = p.posX; p.outY = p.posY; p.outZ = p.posZ;
            if (parsed < 18) p.volScale = 0.f;
            char warnBuf[160];
            _snprintf_s(warnBuf, sizeof(warnBuf), _TRUNCATE,
                "[RemixLights] RectLight preset %d: expected 20 values, got %d; output pos = match pos", i, parsed);
            OutputDebugStringA(warnBuf);
        }
        else if (parsed < 20) {
            // 19列旧格式: 无 rollDeg
            p.rollDeg = 0.f;
            char warnBuf[160];
            _snprintf_s(warnBuf, sizeof(warnBuf), _TRUNCATE,
                "[RemixLights] RectLight preset %d: expected 20 values, got %d; rollDeg=0", i, parsed);
            OutputDebugStringA(warnBuf);
        }
        p.emitR = (uint8_t)er; p.emitG = (uint8_t)eg; p.emitB = (uint8_t)eb;
        g_rectPresets.push_back(p);
    }
    {
        char rectBuf[128];
        _snprintf_s(rectBuf, sizeof(rectBuf), _TRUNCATE,
            "[RemixLights] RectLight presets loaded: %d (MatchRadius=%.2f)", (int)g_rectPresets.size(), g_rectMatchRadius);
        OutputDebugStringA(rectBuf);
    }

    // Debug log
    char buf[512];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE,
        "[RemixLights] INI loaded from: %s\n"
        "  AddLightRadianceScale=%.4g  AddLightRadiusScale=%.4g\n"
        "  CoronaRadianceScale=%.4g  CoronaRadiusScale=%.4g  CoronaRadiusMin=%.4g\n"
        "  MaxLightDist=%.4g  MaxCoronaDist=%.4g\n"
        "  2dfxRadianceScale=%.4g  2dfxMaxDist=%.4g  2dfxFixedRadius=%.4g\n"
        "  2dfxAdditionalRadiusMultiplier=%.4g\n"
        "  LightKeepFrames=%d  Enable2DFX=%d\n"
        "  EnableCityLights=%d  CityRadianceScale=%.4g  CityRadiusScale=%.4g  CityMaxDist=%.4g\n"
        "  CityVolumetricScale=%.4g  CityBlinking=%d  CityTrafficLights=%d  CityAdditionalCoronas=%d  CityTakeOver=%d\n"
        "  PointLightVolumetricScale=%.4g  Corona2DFXVolumetricScale=%.4g  DimmedLightVolumetricScale=%.4g\n"
        "  HeliSearchlight=%d  SLDiskSize=%.4g  SLConeDeg=%.4g  SLRadiance=%.4g  SLVolumetric=%.4g  SLHeadFwd=%.4g  SLHeadBelow=%.4g",
        iniPath,
        kAddLightRadianceScale, kAddLightRadiusScale,
        kCoronaRadianceScale, kCoronaRadiusScale, kCoronaRadiusMin,
        kMaxLightDist, kMaxCoronaDist,
        k2dfxRadianceScale, k2dfxMaxDist, k2dfxFixedRadius,
        k2dfxAdditionalRadiusMultiplier,
        kLightKeepFrames, (int)g_enable2DFX,
        (int)g_enableCityLights, kCityRadianceScale, kCityRadiusScale, kCityMaxDist,
        g_cityVolumetric, (int)g_cityBlinking, (int)g_cityTrafficLights, (int)g_cityAdditionalCoronas, (int)g_cityTakeOver,
        g_pointLightVolumetric, g_corona2DFXVolumetric, g_dimmedLightVolumetric,
        (int)g_heliSearchlightDisk, kSearchlightDiskSize, kSearchlightConeDeg, kSearchlightRadiance, kSearchlightVolumetric,
        kSearchlightHeadForward, kSearchlightHeadBelow);
    OutputDebugStringA(buf);
}

#include "settings_panel/LightingBindings.h"

vc_lighting::List vc_lighting::world() {
    static const Control items[] = {
        {"Lights", "AddLightRadianceScale", "游戏点光强度", "Game point light intensity", 15, 0, 1000, &kAddLightRadianceScale},
        {"Lights", "AddLightRadiusScale", "游戏点光半径倍率", "Game point light radius scale", .04f, .001f, 5, &kAddLightRadiusScale},
        {"Lights", "MaxLightDist", "游戏点光最大距离", "Game point light distance limit", 10000, 1, 50000, &kMaxLightDist},
        {"Lights", "CoronaRadianceScale", "光晕转光源强度", "Corona-derived light intensity", 100, 0, 2000, &kCoronaRadianceScale},
        {"Lights", "CoronaRadiusScale", "光晕转光源半径倍率", "Corona-derived light radius scale", .2f, .001f, 5, &kCoronaRadiusScale},
        {"Lights", "MaxCoronaDist", "光晕转光源最大距离", "Corona-derived light distance limit", 10000, 1, 50000, &kMaxCoronaDist},
        {"2DFX Extension", "Enable2DFX", "额外二维灯源", "Additional 2DFX lights", 1, 0, 1, &g_enable2DFX},
        {"Lights", "2dfxRadianceScale", "二维灯源强度", "2DFX light intensity", 150, 0, 2000, &k2dfxRadianceScale},
        {"Lights", "2dfxMaxDist", "二维灯源最大距离", "2DFX light distance limit", 50000, 1, 100000, &k2dfxMaxDist},
        {"Lights", "2dfxFixedRadius", "二维灯源固定半径", "2DFX fixed radius", .2f, .001f, 5, &k2dfxFixedRadius},
        {"CityLights", "EnableCityLights", "启用城市灯数据库", "Enable city light database", 1, 0, 1, &g_enableCityLights},
        {"CityLights", "RadianceScale", "城市灯默认强度", "City light default intensity", 100, 0, 2000, &kCityRadianceScale},
        {"CityLights", "RadiusScale", "城市灯默认半径倍率", "City light default radius scale", .2f, .001f, 5, &kCityRadiusScale},
        {"CityLights", "MaxDist", "城市灯最大距离", "City light distance limit", 5000, 1, 50000, &kCityMaxDist},
        {"CityLights", "VolumetricScale", "城市灯体积光", "City light volumetric scale", 1, 0, 50, &g_cityVolumetric},
        {"CityLights", "Blinking", "城市灯闪烁", "City light blinking", 1, 0, 1, &g_cityBlinking},
        {"CityLights", "TrafficLights", "交通信号灯", "Traffic lights", 1, 0, 1, &g_cityTrafficLights},
        {"CityLights", "AdditionalCoronas", "附加城市光晕", "Additional city coronas", 1, 0, 1, &g_cityAdditionalCoronas},
        {"LightCulling", "Enabled", "启用灯光剔除", "Enable light culling", 1, 0, 1, &g_lightCullingEnabled},
        {"LightCulling", "FrustumMarginDegrees", "剔除视锥余量（度）", "Culling frustum margin (degrees)", 12, 0, 45, &kCullFrustumMarginDegrees},
        {"Searchlight", "Enabled", "直升机探照灯", "Helicopter searchlight", 1, 0, 1, &g_heliSearchlightDisk},
        {"Searchlight", "UseGobo", "探照灯 Gobo 投影", "Searchlight Gobo projection", 1, 0, 1, &g_heliSearchlightGobo},
        {"Searchlight", "DiskSize", "探照灯发光尺寸", "Searchlight emitter size", .5f, .01f, 10, &kSearchlightDiskSize},
        {"Searchlight", "ConeDeg", "探照灯锥角（度）", "Searchlight cone (degrees)", 15, 1, 89, &kSearchlightConeDeg},
        {"Searchlight", "RadianceScale", "探照灯亮度", "Searchlight brightness", 2500, 0, 100000, &kSearchlightRadiance},
        {"Searchlight", "VolumetricScale", "探照灯体积光", "Searchlight volumetric scale", 5, 0, 100, &kSearchlightVolumetric},
        {"Searchlight", "HeadForward", "探照灯前移（米）", "Searchlight forward offset (m)", 2.5f, -10, 15, &kSearchlightHeadForward},
        {"Searchlight", "HeadBelow", "探照灯下移（米）", "Searchlight below offset (m)", 2.0f, -10, 15, &kSearchlightHeadBelow},
        {"AimSpotlight", "Enabled", "瞄准战术灯", "Aim spotlight", 1, 0, 1, &g_aimSpotlightEnabled},
        {"AimSpotlight", "ConeDeg", "瞄准灯锥角（度）", "Aim spotlight cone (degrees)", 18, 2, 60, &kAimSpotlightConeDeg},
        {"AimSpotlight", "RadianceScale", "瞄准灯亮度", "Aim spotlight brightness", 800, 0, 50000, &kAimSpotlightRadiance},
        {"AimSpotlight", "HeliRadianceScale", "直升机瞄准灯亮度", "Heli aim spotlight brightness", 2500, 0, 50000, &kAimSpotlightHeliRadiance},
        {"AimSpotlight", "VolumetricScale", "瞄准灯体积光", "Aim spotlight volumetric scale", .2f, 0, 20, &kAimSpotlightVolumetric},
    };
    return items;
}
