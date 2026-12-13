#include "CoreIni.h"
#include "GameLogPath.h"
#include "CoronaBoard.h"
#include "CoronaBoardMath.h"
#include "VehicleLightBasis.h"
#pragma once

#include "config.h"

/**
 * @file vehicle_remix_bridge_plus.h
 * @brief Bridge between vehlights and RTX Remix light sources.
 *        Supports sphere lights and disc lights (for headlights).
 *        Parameters are loaded from VehLightsRTX.ini next to the game executable.
 */

#include <bridge_remix_api.h>
#include <remix_c.h>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cmath>
#include <windows.h>
#include <unordered_map>
#include <algorithm>
#include <vector>

// WIC：把用户提供的 rtx_smoke_basecolor.png 解码为 RGBA 再写 DDS
// （Remix API 材质路径只接受 .dds，PNG 需运行时转换）
#include <wincodec.h>
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

#include "game_vc/rw/rwcore.h"
#include "game_vc/enums/eModelID.h"

namespace vehremix {
    // Flare eligibility uses the same resolved switches as the bulb textures.
    // No persistent vehicle pointers: this context is consumed during one render callback.
    struct FlareSourceState {
        CVehicle* vehicle = nullptr;
        unsigned frame = ~0u;
        CVector forward;
        bool head = false, tail = false, brake = false, reverse = false;
        bool tailFlareOnly = false;
    };
    static FlareSourceState s_flareSource;
    inline void SetFlareSourceState(CVehicle* vehicle, const CVector& forward,
        bool head, bool tail, bool brake, bool reverse) {
        s_flareSource = {vehicle, CTimer::m_FrameCounter, forward, head, tail, brake, reverse};
    }
    inline bool FlareSourceOn(CVehicle* vehicle, coronaboard::VehicleBulb bulb) {
        if (s_flareSource.vehicle != vehicle || s_flareSource.frame != CTimer::m_FrameCounter) return false;
        return coronaboard::VehicleFlareSourceOn(bulb, s_flareSource.head, s_flareSource.tail,
            s_flareSource.brake, s_flareSource.reverse);
    }

    inline void SetTailFlareOnly(CVehicle* vehicle, bool enabled) {
        if (s_flareSource.vehicle == vehicle && s_flareSource.frame == CTimer::m_FrameCounter)
            s_flareSource.tailFlareOnly = enabled;
    }
    inline bool TailFlareOnly(CVehicle* vehicle, unsigned id) {
        return s_flareSource.vehicle == vehicle && s_flareSource.frame == CTimer::m_FrameCounter
            && s_flareSource.tailFlareOnly
            && coronaboard::VehicleBulbForId(id) == coronaboard::VehicleBulb::Tail;
    }
    static constexpr float kPositionChangeThresholdSq = 0.0025f; // 0.05^2
    static constexpr float kColorChangeThreshold = 0.05f;
    static constexpr float kRadiusChangeThreshold = 0.01f;
    static constexpr float kDimmedLightRadius = 0.01f;
    static constexpr int kDimAfterFrames = 0;      // Black out on the first frame without submission
    static constexpr int kEvictAfterFrames = 3; // Evict only after several unused frames

    static remixapi_Interface s_iface = { 0 };
    static bool s_ready = false;
    static bool s_initAttempted = false;
    static bool s_apiUnavailable = false;
    static bool s_configLoaded = false;

    // bridge_initRemixApi may return a function table even when the bridge
    // has not exposed the Remix API.  In that state every call blocks and
    // fails.  Latch the first failure so the drawing hooks become no-ops for
    // the rest of this process instead of retrying once per frame.
    inline void DisableRemixApi() {
        s_apiUnavailable = true;
        s_ready = false;
        memset(&s_iface, 0, sizeof(s_iface));
    }

    inline bool ApiSucceeded(remixapi_ErrorCode status) {
        if (status == REMIXAPI_ERROR_CODE_NOT_INITIALIZED) {
            DisableRemixApi();
            return false;
        }
        return status == REMIXAPI_ERROR_CODE_SUCCESS;
    }

    struct CachedLight {
        remixapi_LightHandle handle;
        int frameLastUsed;
        float px, py, pz, cr, cg, cb, sphereRadius;
        remixapi_LightInfoSphereEXT sphere{};
        remixapi_LightInfoDiskEXT disk{};
        bool isDisk=false;
        int zeroedFrame=-1;
    };
    static std::unordered_map<uint64_t, CachedLight> s_cache;
    static int s_frameCounter = 0;

    // --- Legacy global fallback (unused when per-type values are set) ---
    static float s_radianceScale = 100.0f;
    static float s_sphereRadius = 0.1f;

    // --- Special vehicle headlight disc light ---
    static float s_hlRadianceScale = 100.0f;
    static float s_hlDiscXRadius = 0.15f;
    static float s_hlDiscYRadius = 0.10f;
    static float s_hlConeAngle = 70.0f;
    static float s_hlConeSoftness = 0.2f;
    static float s_hlFocusExponent = 2.0f;
    static bool s_hlGoboEnabled = true;
    static bool s_hlGoboChecked = false;
    static bool s_hlGoboSupported = false;
    static bool s_hlGoboTrace = false;

    // --- Special vehicle taillight sphere ---
    static float s_tlRadianceScale = 50.0f;
    static float s_tlSphereRadius = 0.08f;

    // --- Special vehicle brakelight sphere ---
    static float s_blRadianceScale = 80.0f;
    static float s_blSphereRadius = 0.08f;

    // --- Special vehicle reversing light sphere ---
    static float s_rvRadianceScale = 60.0f;
    static float s_rvSphereRadius = 0.08f;

    // --- Indicator (turn signal) sphere ---
    static float s_indRadianceScale = 40.0f;
    static float s_indSphereRadius = 0.06f;

    // --- Foglight sphere ---
    static float s_fogRadianceScale = 60.0f;
    static float s_fogSphereRadius = 0.08f;

    // --- Carplate sphere ---
    static float s_cpRadianceScale = 20.0f;
    static float s_cpSphereRadius = 0.05f;

    // --- Volumetric radiance scale per light type ---
    static float s_vol_Headlight = 1.0f;
    static float s_vol_Taillight = 1.0f;
    static float s_vol_Brakelight = 1.0f;
    static float s_vol_Reversing = 1.0f;
    static float s_vol_Indicator = 1.0f;
    static float s_vol_Foglight = 1.0f;
    static float s_vol_Carplate = 1.0f;
    static float s_vol_Dimmed = 1.0f;


    // --- Exhaust smoke particle tuning ---
    static bool  s_exhaustEnable = true;
    static int   s_exhaustMaxParticles = 256;
    static float s_exhaustSpawnRate = 30.0f;
    static float s_exhaustMinTTL = 0.6f;
    static float s_exhaustMaxTTL = 1.5f;
    static float s_exhaustGravityForce = 0.3f;
    static float s_exhaustVelFromNormal = 0.5f;
    static float s_exhaustVelFromMotion = 0.3f;
    static float s_exhaustConeAngle = 15.0f;
    static float s_exhaustTurbulenceForce = 3.0f;
    static float s_exhaustTurbulenceFrequency = 0.1f;
    static float s_exhaustSizeStart = 0.1f;
    static float s_exhaustSizeEnd = 0.5f;
    static float s_exhaustColorMin = 0.3f;
    static float s_exhaustColorMax = 0.5f;
    static float s_exhaustAlphaMin = 0.6f;
    static float s_exhaustAlphaMax = 0.7f;
    static remixapi_MaterialHandle s_exhaustMaterialHandle = nullptr;
    static remixapi_MeshHandle s_exhaustMeshHandle = nullptr;
    static remixapi_InstanceInfoParticleSystemEXT s_exhaustParticleExt = {};
    static bool s_exhaustParticleExtReady = false;
    static bool s_exhaustAssetsCreated = false;

    // --- Exhaust Remix emitter（完整参数，键名对齐 Remix Toolkit UI）---
    // 曲线约定：SPAWN=关键帧0(出生)，TARGET=关键帧1(寿终)，中间由引擎插值。
    static bool  s_exhaustEmitterEnable = true;
    static float s_exhaustEmitterMaxDist = 120.0f;

    // ★ 双排气管对称间距(米)：某些车型(尤其摩托)的 exhaust dummy 在中心线附近
    //   (x≈0)，镜像板会与主板重叠看起来只有一个排气口。
    //   >0 时主/镜像板对称摆到 ±PipeOffsetX（x 用该值，y/z 沿用 dummy），0 用镜像默认。
    static float s_exhaustPipeOffsetX = 0.0f;

    // ★ 摩托强制双板：VC 摩托(exhaust dummy 常在一侧，如 Angel/PCJ 在左)实际上
    //   是双排气管，但 handling 的 DBL_EXHAUST 位被 modded 运行时改动时有时无，
    //   导致右侧管有时没板。=1 时摩托无视 flag 总挂镜像板(±dummy.x)。
    static bool  s_exhaustBikeAlwaysDouble = false;
    static unsigned int s_exhaustEmitterCategoryBit = 512u;   // PARTICLE=512 / PARTICLE_EMITTER=8388608
    static int   s_exhaustHideEmitter = 1;
    static int   s_exhaustUseSpawnTexcoords = 0;
    static float s_exhaustBurstDuration = 0.0f;
    static float s_exhaustMaxVelocity[2][3] = { {-1,-1,-1},{-1,-1,-1} };  // -1=不限制
    static float s_exhaustInitialRotDev = 0.0f;
    static float s_exhaustMinColor[2][4];      // [帧][RGBA]
    static float s_exhaustMaxColor[2][4];
    static float s_exhaustMinSize[2][2];       // [帧][宽,高]
    static float s_exhaustMaxSize[2][2];
    static float s_exhaustMinRotSpeed[2] = { 0,0 };
    static float s_exhaustMaxRotSpeed[2] = { 0,0 };
    static int   s_exhaustRestrictVelX = 0;
    static int   s_exhaustRestrictVelY = 0;
    static int   s_exhaustRestrictVelZ = 0;
    static int   s_exhaustAlignToVelocity = 0;
    static float s_exhaustAttractorPos[3] = { 0,0,0 };
    static float s_exhaustAttractorRadius = 0.0f;
    static float s_exhaustAttractorForce = 0.0f;
    static int   s_exhaustEnableCollision = 0;
    static int   s_exhaustCollisionMode = 0;
    static float s_exhaustCollisionThickness = 5.0f;
    static float s_exhaustCollisionRestitution = 0.5f;
    static int   s_exhaustMotionTrail = 0;
    static float s_exhaustMotionTrailMult = 1.0f;
    static int   s_exhaustRandomFlipAxis = 0;
    static int   s_exhaustBillboardType = 0;
    static float s_exhaustDragCoefficient = 0.0f;
    static int   s_exhaustSpriteRow = 1;
    static int   s_exhaustSpriteCol = 1;
    static int   s_exhaustSpriteFps = 0;

    // --- Flamethrower emitter quad ---
    static bool  s_flameEnable = true;
    static float s_flameMuzzleQuadSize = 0.3f;   // 枪口 quad 尺寸(米)

    // --- Explosion quads ---
    static float s_exploFireQuadLifeMs = 2000.0f;  // 火球(explo01)/蘑菇云(explo02) 生命周期(ms)

    // --- Siren (警笛灯: siren_<组>_<[序号]_><颜色序列>) ---
    static bool  s_sirenEnable = true;   // 总开关
    static int   s_sirenStepMs = 256;    // 每步时长(ms)，原版警灯即 256ms
    static bool  s_sirenLightEnable = true;      // 灯位 RTX 球灯
    static float s_taxiRadiance=20.f, s_taxiRadius=0.12f, s_taxiVolumetric=1.f;
    static float s_sirenRadianceScale = 60.0f;   // 球灯亮度
    static float s_sirenSphereRadius = 0.12f;    // 球灯半径(m)
    static float s_sirenVolumetricScale = 1.0f;  // 体积光强度

    // -------------------------------------------------------
    // INI helpers
    // -------------------------------------------------------
    inline const char* GetINIPath() {
        static char s_iniPath[MAX_PATH] = {};
        if (s_iniPath[0] == '\0') {
            GetModuleFileNameA(nullptr, s_iniPath, MAX_PATH);
            char* p = strrchr(s_iniPath, '\\');
            if (p) strcpy_s(p + 1, MAX_PATH - (p - s_iniPath) - 1, "VCRTXRemix\\VehLightsRTX.ini");
            else   strcpy_s(s_iniPath, MAX_PATH, "VCRTXRemix\\VehLightsRTX.ini");
        }
        return s_iniPath;
    }

    inline float ReadFloatINI(const char* section, const char* key, float def, const char* iniPath) {
        char buf[64];
        char defStr[32];
        _snprintf_s(defStr, sizeof(defStr), _TRUNCATE, "%g", def);
        coreini::readStringA(section, key, defStr, buf, sizeof(buf), iniPath);
        return (float)atof(buf);
    }

    inline int ReadIntINI(const char* section, const char* key, int def, const char* iniPath) {
        char buf[64];
        char defStr[32];
        _snprintf_s(defStr, sizeof(defStr), _TRUNCATE, "%d", def);
        coreini::readStringA(section, key, defStr, buf, sizeof(buf), iniPath);
        return atoi(buf);
    }

    // 解析逗号分隔的 float 列表（如 "1,1,1,1" / "-1,-1,-1"）。
    // 不足 n 个时用最后一个已解析值补齐；一个都没有时填 0。
    inline void ReadFloatsINI(const char* section, const char* key, const char* defCsv,
        float* out, int n, const char* iniPath) {
        char buf[256];
        coreini::readStringA(section, key, defCsv, buf, sizeof(buf), iniPath);
        int c = 0;
        char* ctx = nullptr;
        char* tok = strtok_s(buf, ",; ", &ctx);
        while (tok && c < n) {
            out[c++] = (float)atof(tok);
            tok = strtok_s(nullptr, ",; ", &ctx);
        }
        for (int i = c; i < n; i++) out[i] = (c > 0) ? out[c - 1] : 0.0f;
    }

    inline void LoadConfig() {
        if (s_configLoaded) return;
        s_configLoaded = true;

        const char* ini = GetINIPath();

        s_hlRadianceScale = ReadFloatINI("RTXLights", "HeadlightRadianceScale", s_hlRadianceScale, ini);
        s_hlDiscXRadius = ReadFloatINI("RTXLights", "HeadlightDiscXRadius", s_hlDiscXRadius, ini);
        s_hlDiscYRadius = ReadFloatINI("RTXLights", "HeadlightDiscYRadius", s_hlDiscYRadius, ini);
        s_hlConeAngle = ReadFloatINI("RTXLights", "HeadlightShapingConeAngle", s_hlConeAngle, ini);
        s_hlConeSoftness = ReadFloatINI("RTXLights", "HeadlightShapingConeSoftness", s_hlConeSoftness, ini);
        s_hlFocusExponent = ReadFloatINI("RTXLights", "HeadlightShapingFocusExponent", s_hlFocusExponent, ini);
        s_hlGoboEnabled = ReadIntINI("RTXLights", "HeadlightGobo", 1, ini) != 0;
        s_hlGoboTrace = s_hlGoboEnabled && GetEnvironmentVariableA("REMIXCORE_HEADLIGHT_GOBO_TRACE", nullptr, 0) != 0;

        s_tlRadianceScale = ReadFloatINI("RTXLights", "TaillightRadianceScale", s_tlRadianceScale, ini);
        s_tlSphereRadius = ReadFloatINI("RTXLights", "TaillightSphereRadius", s_tlSphereRadius, ini);

        s_blRadianceScale = ReadFloatINI("RTXLights", "BrakelightRadianceScale", s_blRadianceScale, ini);
        s_blSphereRadius = ReadFloatINI("RTXLights", "BrakelightSphereRadius", s_blSphereRadius, ini);

        s_rvRadianceScale = ReadFloatINI("RTXLights", "ReversingRadianceScale", s_rvRadianceScale, ini);
        s_rvSphereRadius = ReadFloatINI("RTXLights", "ReversingSphereRadius", s_rvSphereRadius, ini);

        s_indRadianceScale = ReadFloatINI("RTXLights", "IndicatorRadianceScale", s_indRadianceScale, ini);
        s_indSphereRadius = ReadFloatINI("RTXLights", "IndicatorSphereRadius", s_indSphereRadius, ini);
        s_fogRadianceScale = ReadFloatINI("RTXLights", "FoglightRadianceScale", s_fogRadianceScale, ini);
        s_fogSphereRadius = ReadFloatINI("RTXLights", "FoglightSphereRadius", s_fogSphereRadius, ini);
        s_cpRadianceScale = ReadFloatINI("RTXLights", "CarplateRadianceScale", s_cpRadianceScale, ini);
        s_cpSphereRadius = ReadFloatINI("RTXLights", "CarplateSphereRadius", s_cpSphereRadius, ini);

        s_vol_Headlight = ReadFloatINI("VolumetricRadiance", "Headlight", s_vol_Headlight, ini);
        s_vol_Taillight = ReadFloatINI("VolumetricRadiance", "Taillight", s_vol_Taillight, ini);
        s_vol_Brakelight = ReadFloatINI("VolumetricRadiance", "Brakelight", s_vol_Brakelight, ini);
        s_vol_Reversing = ReadFloatINI("VolumetricRadiance", "Reversing", s_vol_Reversing, ini);
        s_vol_Indicator = ReadFloatINI("VolumetricRadiance", "Indicator", s_vol_Indicator, ini);
        s_vol_Foglight = ReadFloatINI("VolumetricRadiance", "Foglight", s_vol_Foglight, ini);
        s_vol_Carplate = ReadFloatINI("VolumetricRadiance", "Carplate", s_vol_Carplate, ini);
        s_vol_Dimmed = ReadFloatINI("VolumetricRadiance", "Dimmed", s_vol_Dimmed, ini);

        s_exhaustEnable = ReadIntINI("ExhaustSmoke", "Enable", s_exhaustEnable ? 1 : 0, ini) != 0;
        s_exhaustSpawnRate = ReadFloatINI("ExhaustSmoke", "SpawnRate", s_exhaustSpawnRate, ini);
        s_exhaustMinTTL = ReadFloatINI("ExhaustSmoke", "MinTTL", s_exhaustMinTTL, ini);
        s_exhaustMaxTTL = ReadFloatINI("ExhaustSmoke", "MaxTTL", s_exhaustMaxTTL, ini);
        s_exhaustGravityForce = ReadFloatINI("ExhaustSmoke", "GravityForce", s_exhaustGravityForce, ini);
        s_exhaustVelFromNormal = ReadFloatINI("ExhaustSmoke", "VelFromNormal", s_exhaustVelFromNormal, ini);
        s_exhaustVelFromMotion = ReadFloatINI("ExhaustSmoke", "VelFromMotion", s_exhaustVelFromMotion, ini);
        s_exhaustConeAngle = ReadFloatINI("ExhaustSmoke", "ConeAngle", s_exhaustConeAngle, ini);
        s_exhaustTurbulenceForce = ReadFloatINI("ExhaustSmoke", "TurbulenceForce", s_exhaustTurbulenceForce, ini);
        s_exhaustTurbulenceFrequency = ReadFloatINI("ExhaustSmoke", "TurbulenceFrequency", s_exhaustTurbulenceFrequency, ini);
        s_exhaustMaxParticles = ReadIntINI("ExhaustSmoke", "MaxParticles", s_exhaustMaxParticles, ini);
        s_exhaustSizeStart = ReadFloatINI("ExhaustSmoke", "SizeStart", s_exhaustSizeStart, ini);
        s_exhaustSizeEnd = ReadFloatINI("ExhaustSmoke", "SizeEnd", s_exhaustSizeEnd, ini);
        s_exhaustColorMin = ReadFloatINI("ExhaustSmoke", "ColorMin", s_exhaustColorMin, ini);
        s_exhaustColorMax = ReadFloatINI("ExhaustSmoke", "ColorMax", s_exhaustColorMax, ini);
        s_exhaustAlphaMin = ReadFloatINI("ExhaustSmoke", "AlphaMin", s_exhaustAlphaMin, ini);
        s_exhaustAlphaMax = ReadFloatINI("ExhaustSmoke", "AlphaMax", s_exhaustAlphaMax, ini);

        // --- Exhaust Remix emitter（键名对齐 Toolkit UI；SPAWN/TARGET 曲线）---
        s_exhaustEmitterEnable = ReadIntINI("ExhaustSmoke", "EmitterEnable", s_exhaustEmitterEnable ? 1 : 0, ini) != 0;
        s_exhaustEmitterMaxDist = ReadFloatINI("ExhaustSmoke", "EmitterMaxDist", s_exhaustEmitterMaxDist, ini);
        s_exhaustPipeOffsetX = ReadFloatINI("ExhaustSmoke", "PipeOffsetX", s_exhaustPipeOffsetX, ini);
        s_exhaustBikeAlwaysDouble = ReadIntINI("ExhaustSmoke", "BikeAlwaysDouble", s_exhaustBikeAlwaysDouble ? 1 : 0, ini) != 0;
        {
            float bit = 512.0f;
            ReadFloatsINI("ExhaustSmoke", "EmitterCategoryBit", "512", &bit, 1, ini);
            s_exhaustEmitterCategoryBit = (unsigned int)bit;
        }
        s_exhaustHideEmitter = ReadIntINI("ExhaustSmoke", "HideEmitter", s_exhaustHideEmitter, ini);
        s_exhaustUseSpawnTexcoords = ReadIntINI("ExhaustSmoke", "UseSpawnTexcoords", s_exhaustUseSpawnTexcoords, ini);
        s_exhaustBurstDuration = ReadFloatINI("ExhaustSmoke", "BurstDuration", s_exhaustBurstDuration, ini);
        ReadFloatsINI("ExhaustSmoke", "SpawnMaxVelocity", "-1,-1,-1", s_exhaustMaxVelocity[0], 3, ini);
        ReadFloatsINI("ExhaustSmoke", "TargetMaxVelocity", "-1,-1,-1", s_exhaustMaxVelocity[1], 3, ini);
        s_exhaustInitialRotDev = ReadFloatINI("ExhaustSmoke", "InitialRotationDeviation", s_exhaustInitialRotDev, ini);
        ReadFloatsINI("ExhaustSmoke", "SpawnMinColor", "1,1,1,1", s_exhaustMinColor[0], 4, ini);
        ReadFloatsINI("ExhaustSmoke", "SpawnMaxColor", "1,1,1,1", s_exhaustMaxColor[0], 4, ini);
        ReadFloatsINI("ExhaustSmoke", "TargetMinColor", "0,0,0,1", s_exhaustMinColor[1], 4, ini);
        ReadFloatsINI("ExhaustSmoke", "TargetMaxColor", "0,0,0,1", s_exhaustMaxColor[1], 4, ini);
        ReadFloatsINI("ExhaustSmoke", "SpawnMinSize", "10,10", s_exhaustMinSize[0], 2, ini);
        ReadFloatsINI("ExhaustSmoke", "SpawnMaxSize", "20,20", s_exhaustMaxSize[0], 2, ini);
        ReadFloatsINI("ExhaustSmoke", "TargetMinSize", "30,30", s_exhaustMinSize[1], 2, ini);
        ReadFloatsINI("ExhaustSmoke", "TargetMaxSize", "40,40", s_exhaustMaxSize[1], 2, ini);
        s_exhaustMinRotSpeed[0] = ReadFloatINI("ExhaustSmoke", "SpawnMinRotationSpeed", 0.0f, ini);
        s_exhaustMaxRotSpeed[0] = ReadFloatINI("ExhaustSmoke", "SpawnMaxRotationSpeed", 0.0f, ini);
        s_exhaustMinRotSpeed[1] = ReadFloatINI("ExhaustSmoke", "TargetMinRotationSpeed", 0.0f, ini);
        s_exhaustMaxRotSpeed[1] = ReadFloatINI("ExhaustSmoke", "TargetMaxRotationSpeed", 0.0f, ini);
        s_exhaustRestrictVelX = ReadIntINI("ExhaustSmoke", "RestrictVelocityX", 0, ini);
        s_exhaustRestrictVelY = ReadIntINI("ExhaustSmoke", "RestrictVelocityY", 0, ini);
        s_exhaustRestrictVelZ = ReadIntINI("ExhaustSmoke", "RestrictVelocityZ", 0, ini);
        s_exhaustAlignToVelocity = ReadIntINI("ExhaustSmoke", "AlignParticlesToVelocity", 0, ini);
        ReadFloatsINI("ExhaustSmoke", "AttractorPosition", "0,0,0", s_exhaustAttractorPos, 3, ini);
        s_exhaustAttractorRadius = ReadFloatINI("ExhaustSmoke", "AttractorRadius", 0.0f, ini);
        s_exhaustAttractorForce = ReadFloatINI("ExhaustSmoke", "AttractorForce", 0.0f, ini);
        s_exhaustEnableCollision = ReadIntINI("ExhaustSmoke", "EnableCollisionDetection", 0, ini);
        s_exhaustCollisionMode = ReadIntINI("ExhaustSmoke", "CollisionMode", 0, ini);
        s_exhaustCollisionThickness = ReadFloatINI("ExhaustSmoke", "CollisionThickness", 5.0f, ini);
        s_exhaustCollisionRestitution = ReadFloatINI("ExhaustSmoke", "CollisionRestitution", 0.5f, ini);
        s_exhaustMotionTrail = ReadIntINI("ExhaustSmoke", "EnableMotionTrail", 0, ini);
        s_exhaustMotionTrailMult = ReadFloatINI("ExhaustSmoke", "MotionTrailMultiplier", 1.0f, ini);
        s_exhaustRandomFlipAxis = ReadIntINI("ExhaustSmoke", "RandomFlipAxis", 0, ini);
        s_exhaustBillboardType = ReadIntINI("ExhaustSmoke", "BillboardType", 0, ini);
        s_exhaustDragCoefficient = ReadFloatINI("ExhaustSmoke", "DragCoefficient", 0.0f, ini);
        s_exhaustSpriteRow = ReadIntINI("ExhaustSmoke", "SpriteSheetRow", 1, ini);
        s_exhaustSpriteCol = ReadIntINI("ExhaustSmoke", "SpriteSheetCol", 1, ini);
        s_exhaustSpriteFps = ReadIntINI("ExhaustSmoke", "SpriteSheetFps", 0, ini);

        // --- Flamethrower emitter quads ---
        // 仿照原版喷火器逻辑 (reVC)：
        //   起点 = 玩家右手骨骼(PED_HANDR) × weapon.dat 的 m_vecFireOffset(1.30,0,0.56)
        //   最远点 = 起点 + 瞄准方向 × 理论最远距离(默认17.2)
        s_flameEnable = ReadIntINI("Flamethrower", "Enable", s_flameEnable ? 1 : 0, ini) != 0;
        s_flameMuzzleQuadSize = ReadFloatINI("Flamethrower", "MuzzleQuadSize", s_flameMuzzleQuadSize, ini);

        // --- Explosion quads ---
        s_exploFireQuadLifeMs = ReadFloatINI("Explosion", "FireQuadLifeMs", s_exploFireQuadLifeMs, ini);

        // --- Siren (警笛灯) ---
        s_sirenEnable = ReadIntINI("Siren", "Enable", s_sirenEnable ? 1 : 0, ini) != 0;
        s_sirenStepMs = ReadIntINI("Siren", "StepMs", s_sirenStepMs, ini);
        if (s_sirenStepMs < 50) s_sirenStepMs = 50;
        s_sirenLightEnable = ReadIntINI("Siren", "LightEnable", s_sirenLightEnable ? 1 : 0, ini) != 0;
        s_taxiRadiance=ReadFloatINI("TaxiLight","RadianceScale",s_taxiRadiance,ini);
        s_taxiRadius=ReadFloatINI("TaxiLight","SphereRadius",s_taxiRadius,ini);
        s_taxiVolumetric=ReadFloatINI("TaxiLight","VolumetricScale",s_taxiVolumetric,ini);
        s_sirenRadianceScale = ReadFloatINI("Siren", "LightRadianceScale", s_sirenRadianceScale, ini);
        s_sirenSphereRadius = ReadFloatINI("Siren", "LightSphereRadius", s_sirenSphereRadius, ini);
        s_sirenVolumetricScale = ReadFloatINI("Siren", "LightVolumetricScale", s_sirenVolumetricScale, ini);

        char dbgbuf[512];
        _snprintf_s(dbgbuf, sizeof(dbgbuf), _TRUNCATE,
            "[VehLightsRTX] INI loaded from: %s\n"
            "  [VolumetricRadiance] Headlight=%.4g Taillight=%.4g Brakelight=%.4g "
            "Reversing=%.4g Indicator=%.4g Foglight=%.4g Carplate=%.4g Dimmed=%.4g",
            ini,
            s_vol_Headlight, s_vol_Taillight, s_vol_Brakelight, s_vol_Reversing,
            s_vol_Indicator, s_vol_Foglight, s_vol_Carplate, s_vol_Dimmed);
        OutputDebugStringA(dbgbuf);
    }

    // -------------------------------------------------------
    // Remix API init
    // -------------------------------------------------------
    inline bool Init() {
        if (s_ready) return true;
        if (s_apiUnavailable || s_initAttempted) return false;
        s_initAttempted = true;
        remixapi_ErrorCode st = remixapi::bridge_initRemixApi(&s_iface);
        if (st == REMIXAPI_ERROR_CODE_SUCCESS) {
            s_ready = true;
        } else {
            DisableRemixApi();
        }
        {
            FILE* dbg = nullptr;
            PluginLogFopenS(&dbg, GameLogPath("VehLightsDebug.txt"), "a");
            if (dbg) {
                fprintf(dbg, "[Init] bridge result=%d ready=%d\n", (int)st, s_ready ? 1 : 0);
                fclose(dbg);
            }
        }
        return s_ready;
    }

    inline bool IsReady() { return s_ready; }

    inline bool IsExhaustSmokeEnabled() { return s_exhaustEnable; }
    inline remixapi_MaterialHandle CreateMaterial(const remixapi_MaterialInfo* info) {
        if (!s_ready || s_apiUnavailable || !s_iface.CreateMaterial || !info) return nullptr;
        remixapi_MaterialHandle handle = nullptr;
        if (!ApiSucceeded(s_iface.CreateMaterial(info, &handle))) return nullptr;
        return handle;
    }
    inline remixapi_MeshHandle CreateMesh(const remixapi_MeshInfo* info) {
        if (!s_ready || s_apiUnavailable || !s_iface.CreateMesh || !info) return nullptr;
        remixapi_MeshHandle handle = nullptr;
        if (!ApiSucceeded(s_iface.CreateMesh(info, &handle))) return nullptr;
        return handle;
    }
    inline bool DrawInstance(const remixapi_InstanceInfo* info) {
        if (!s_ready || s_apiUnavailable || !s_iface.DrawInstance || !info) return false;
        return ApiSucceeded(s_iface.DrawInstance(info));
    }
    inline bool SetGameValue(const char* key, const char* value) {
        if (!s_ready || s_apiUnavailable || !s_iface.SetGameValue || !key || !value) return false;
        return ApiSucceeded(s_iface.SetGameValue(key, value));
    }
inline void BuildExhaustParticleDescriptorOnce() {
        if (s_exhaustParticleExtReady) return;
        if (!s_configLoaded) return;
        static remixapi_Float4D s_minColorKeys[2];
        static remixapi_Float4D s_maxColorKeys[2];
        static remixapi_Float2D s_minSizeKeys[2];
        static remixapi_Float2D s_maxSizeKeys[2];
        static float s_minRotationSpeedKeys[2] = { 0.0f, 0.0f };
        static float s_maxRotationSpeedKeys[2] = { 0.0f, 0.0f };
        static remixapi_Float3D s_maxVelocityKeys[2];

        // SPAWN(帧0) → TARGET(帧1) 曲线：全部来自 [ExhaustSmoke] INI
        for (int i = 0; i < 2; i++) {
            s_minColorKeys[i] = { s_exhaustMinColor[i][0], s_exhaustMinColor[i][1],
                                  s_exhaustMinColor[i][2], s_exhaustMinColor[i][3] };
            s_maxColorKeys[i] = { s_exhaustMaxColor[i][0], s_exhaustMaxColor[i][1],
                                  s_exhaustMaxColor[i][2], s_exhaustMaxColor[i][3] };
            s_minSizeKeys[i]  = { s_exhaustMinSize[i][0], s_exhaustMinSize[i][1] };
            s_maxSizeKeys[i]  = { s_exhaustMaxSize[i][0], s_exhaustMaxSize[i][1] };
            s_minRotationSpeedKeys[i] = s_exhaustMinRotSpeed[i];
            s_maxRotationSpeedKeys[i] = s_exhaustMaxRotSpeed[i];
            s_maxVelocityKeys[i] = { s_exhaustMaxVelocity[i][0],
                                     s_exhaustMaxVelocity[i][1],
                                     s_exhaustMaxVelocity[i][2] };
        }

        memset(&s_exhaustParticleExt, 0, sizeof(s_exhaustParticleExt));
        s_exhaustParticleExt.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_PARTICLE_SYSTEM_EXT;
        s_exhaustParticleExt.maxNumParticles = static_cast<uint32_t>(std::max(1, s_exhaustMaxParticles));
        s_exhaustParticleExt.useTurbulence = true;
        s_exhaustParticleExt.alignParticlesToVelocity = s_exhaustAlignToVelocity != 0;
        s_exhaustParticleExt.useSpawnTexcoords = s_exhaustUseSpawnTexcoords != 0;
        s_exhaustParticleExt.enableCollisionDetection = s_exhaustEnableCollision != 0;
        s_exhaustParticleExt.enableMotionTrail = s_exhaustMotionTrail != 0;
        s_exhaustParticleExt.hideEmitter = s_exhaustHideEmitter != 0;
        s_exhaustParticleExt.restrictVelocityX = s_exhaustRestrictVelX != 0;
        s_exhaustParticleExt.restrictVelocityY = s_exhaustRestrictVelY != 0;
        s_exhaustParticleExt.restrictVelocityZ = s_exhaustRestrictVelZ != 0;
        s_exhaustParticleExt.minColor = { s_minColorKeys, 2 };
        s_exhaustParticleExt.maxColor = { s_maxColorKeys, 2 };
        s_exhaustParticleExt.minRotationSpeed = { s_minRotationSpeedKeys, 2 };
        s_exhaustParticleExt.maxRotationSpeed = { s_maxRotationSpeedKeys, 2 };
        s_exhaustParticleExt.minSize = { s_minSizeKeys, 2 };
        s_exhaustParticleExt.maxSize = { s_maxSizeKeys, 2 };
        s_exhaustParticleExt.maxVelocity = { s_maxVelocityKeys, 2 };
        s_exhaustParticleExt.attractorPosition = { s_exhaustAttractorPos[0],
                                                   s_exhaustAttractorPos[1],
                                                   s_exhaustAttractorPos[2] };
        s_exhaustParticleExt.minTimeToLive = std::max(0.1f, s_exhaustMinTTL);
        s_exhaustParticleExt.maxTimeToLive = std::max(s_exhaustParticleExt.minTimeToLive, s_exhaustMaxTTL);
        s_exhaustParticleExt.initialVelocityFromNormal = s_exhaustVelFromNormal;
        s_exhaustParticleExt.initialVelocityConeAngleDegrees = s_exhaustConeAngle;
        s_exhaustParticleExt.dragCoefficient = s_exhaustDragCoefficient;
        s_exhaustParticleExt.initialRotationDeviationDegrees = s_exhaustInitialRotDev;
        s_exhaustParticleExt.gravityForce = s_exhaustGravityForce;
        s_exhaustParticleExt.turbulenceFrequency = s_exhaustTurbulenceFrequency;
        s_exhaustParticleExt.turbulenceForce = s_exhaustTurbulenceForce;
        s_exhaustParticleExt.spawnRatePerSecond = std::max(0.0f, s_exhaustSpawnRate);
        s_exhaustParticleExt.collisionThickness = s_exhaustCollisionThickness;
        s_exhaustParticleExt.collisionRestitution = s_exhaustCollisionRestitution;
        s_exhaustParticleExt.motionTrailMultiplier = s_exhaustMotionTrailMult;
        s_exhaustParticleExt.initialVelocityFromMotion = s_exhaustVelFromMotion;
        s_exhaustParticleExt.spawnBurstDuration = s_exhaustBurstDuration;
        s_exhaustParticleExt.attractorRadius = s_exhaustAttractorRadius;
        s_exhaustParticleExt.attractorForce = s_exhaustAttractorForce;
        s_exhaustParticleExt.billboardType = (uint8_t)s_exhaustBillboardType;
        s_exhaustParticleExt.spriteSheetMode = 0;
        s_exhaustParticleExt.collisionMode = (uint8_t)s_exhaustCollisionMode;
        s_exhaustParticleExt.randomFlipAxis = (uint8_t)s_exhaustRandomFlipAxis;
        s_exhaustParticleExtReady = true;
    }
    // -------------------------------------------------------
    // Minimal uncompressed 32-bit BGRA DDS writer (no deps).
    // Remix Plus's AssetDataManager only accepts .dds files, and the
    // Opaque material's albedo (diffuse_texture) is the only texture slot
    // that accepts the particle puff, so we export smoke1 as an RGBA DDS.
    // -------------------------------------------------------
    static bool SmokeWriteDDS(const wchar_t* path, const unsigned char* rgba, int w, int h) {
        FILE* f = nullptr;
        _wfopen_s(&f, path, L"wb");
        if (!f) return false;

        struct {
            uint32_t magic;
            uint32_t size;
            uint32_t flags;
            uint32_t height;
            uint32_t width;
            uint32_t pitchOrLinearSize;
            uint32_t depth;
            uint32_t mipMapCount;
            uint32_t reserved1[11];
            uint32_t pfSize;
            uint32_t pfFlags;
            uint32_t fourCC;
            uint32_t rgbBitCount;
            uint32_t rBitMask;
            uint32_t gBitMask;
            uint32_t bBitMask;
            uint32_t aBitMask;
            uint32_t caps;
            uint32_t caps2;
            uint32_t caps3;
            uint32_t caps4;
            uint32_t reserved2;
        } dds;
        memset(&dds, 0, sizeof(dds));
        dds.magic = 0x20534444u;   // 'DDS '
        dds.size = 124;
        dds.flags = 0x100Fu;       // CAPS|HEIGHT|WIDTH|PITCH|PIXELFORMAT
        dds.height = (uint32_t)h;
        dds.width = (uint32_t)w;
        dds.pitchOrLinearSize = (uint32_t)w * 4;
        dds.mipMapCount = 1;
        dds.pfSize = 32;
        dds.pfFlags = 0x41u;       // DDPF_ALPHAPIXELS | DDPF_RGB
        dds.rgbBitCount = 32;
        dds.rBitMask = 0x00FF0000u;
        dds.gBitMask = 0x0000FF00u;
        dds.bBitMask = 0x000000FFu;
        dds.aBitMask = 0xFF000000u;
        dds.caps = 0x1000u;        // DDSCAPS_TEXTURE
        fwrite(&dds, 1, sizeof(dds), f);

        // rgba is R,G,B,A; DDS A8R8G8B8 wants B,G,R,A in memory
        std::vector<unsigned char> bgra((size_t)w * h * 4);
        for (size_t i = 0; i < (size_t)w * h; i++) {
            bgra[i * 4 + 0] = rgba[i * 4 + 2];
            bgra[i * 4 + 1] = rgba[i * 4 + 1];
            bgra[i * 4 + 2] = rgba[i * 4 + 0];
            bgra[i * 4 + 3] = rgba[i * 4 + 3];
        }
        fwrite(bgra.data(), 1, bgra.size(), f);
        fclose(f);
        return true;
    }

    // -------------------------------------------------------
    // DXT1 / DXT3 / DXT5 decode helpers
    // -------------------------------------------------------
    static void SmokeDecodeRGB565(unsigned short c, int& r, int& g, int& b) {
        r = (c >> 11) & 0x1F; g = (c >> 5) & 0x3F; b = c & 0x1F;
        r = (r << 3) | (r >> 2); g = (g << 2) | (g >> 4); b = (b << 3) | (b >> 2);
    }

    static void SmokeDecodeDXT1Block(const unsigned char* blk, unsigned char* out, int stride) {
        unsigned short c0 = (unsigned short)(blk[0] | (blk[1] << 8));
        unsigned short c1 = (unsigned short)(blk[2] | (blk[3] << 8));
        unsigned int idx = blk[4] | (blk[5] << 8) | (blk[6] << 16) | ((unsigned int)blk[7] << 24);
        unsigned char col[4][4];
        int r0, g0, b0, r1, g1, b1;
        SmokeDecodeRGB565(c0, r0, g0, b0);
        SmokeDecodeRGB565(c1, r1, g1, b1);
        if (c0 > c1) {
            col[0][0] = (unsigned char)r0; col[0][1] = (unsigned char)g0; col[0][2] = (unsigned char)b0; col[0][3] = 255;
            col[1][0] = (unsigned char)r1; col[1][1] = (unsigned char)g1; col[1][2] = (unsigned char)b1; col[1][3] = 255;
            col[2][0] = (unsigned char)((2 * r0 + r1) / 3); col[2][1] = (unsigned char)((2 * g0 + g1) / 3); col[2][2] = (unsigned char)((2 * b0 + b1) / 3); col[2][3] = 255;
            col[3][0] = (unsigned char)((r0 + 2 * r1) / 3); col[3][1] = (unsigned char)((g0 + 2 * g1) / 3); col[3][2] = (unsigned char)((b0 + 2 * b1) / 3); col[3][3] = 255;
        }
        else {
            col[0][0] = (unsigned char)r0; col[0][1] = (unsigned char)g0; col[0][2] = (unsigned char)b0; col[0][3] = 255;
            col[1][0] = (unsigned char)r1; col[1][1] = (unsigned char)g1; col[1][2] = (unsigned char)b1; col[1][3] = 255;
            col[2][0] = (unsigned char)((r0 + r1) / 2); col[2][1] = (unsigned char)((g0 + g1) / 2); col[2][2] = (unsigned char)((b0 + b1) / 2); col[2][3] = 255;
            col[3][0] = 0; col[3][1] = 0; col[3][2] = 0; col[3][3] = 0;   // transparent black
        }
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 4; x++) {
                int i = (idx >> (2 * (y * 4 + x))) & 3;
                unsigned char* p = out + y * stride + x * 4;
                p[0] = col[i][0]; p[1] = col[i][1]; p[2] = col[i][2]; p[3] = col[i][3];
            }
    }

    static void SmokeDecodeDXT3Block(const unsigned char* blk, unsigned char* out, int stride) {
        // first 8 bytes: 4-bit alpha per pixel
        unsigned char alpha[16];
        for (int i = 0; i < 16; i++) {
            int a = (blk[i / 2] >> ((i & 1) * 4)) & 0xF;
            alpha[i] = (unsigned char)(a * 17);
        }
        // next 8 bytes: DXT1-style color block (c0 > c1 always for DXT3)
        unsigned char fake[8];
        memcpy(fake, blk + 8, 8);
        SmokeDecodeDXT1Block(fake, out, stride);
        for (int i = 0; i < 16; i++) out[(i / 4) * stride + (i % 4) * 4 + 3] = alpha[i];
    }

    static void SmokeDecodeDXT5Block(const unsigned char* blk, unsigned char* out, int stride) {
        int a0 = blk[0], a1 = blk[1];
        unsigned long long idx = 0;
        for (int i = 0; i < 6; i++) idx |= (unsigned long long)blk[2 + i] << (8 * i);
        unsigned char alpha[8];
        alpha[0] = (unsigned char)a0; alpha[1] = (unsigned char)a1;
        if (a0 > a1) {
            alpha[2] = (unsigned char)((6 * a0 + 1 * a1) / 7); alpha[3] = (unsigned char)((5 * a0 + 2 * a1) / 7);
            alpha[4] = (unsigned char)((4 * a0 + 3 * a1) / 7); alpha[5] = (unsigned char)((3 * a0 + 4 * a1) / 7);
            alpha[6] = (unsigned char)((2 * a0 + 5 * a1) / 7); alpha[7] = (unsigned char)((1 * a0 + 6 * a1) / 7);
        }
        else {
            alpha[2] = (unsigned char)((4 * a0 + 1 * a1) / 5); alpha[3] = (unsigned char)((3 * a0 + 2 * a1) / 5);
            alpha[4] = (unsigned char)((2 * a0 + 3 * a1) / 5); alpha[5] = (unsigned char)((1 * a0 + 4 * a1) / 5);
            alpha[6] = 0; alpha[7] = 255;
        }
        SmokeDecodeDXT1Block(blk + 8, out, stride);
        for (int i = 0; i < 16; i++) out[(i / 4) * stride + (i % 4) * 4 + 3] = alpha[(idx >> (3 * i)) & 7];
    }

    // -------------------------------------------------------
    // WIC 解码 PNG → 原始 RGBA 缓冲区（供 SmokeWriteDDS 使用）
    // -------------------------------------------------------
    static bool LoadPngRGBA(const char* path, unsigned int& outW, unsigned int& outH,
        std::vector<unsigned char>& rgba) {
        WCHAR wpath[MAX_PATH];
        if (MultiByteToWideChar(CP_ACP, 0, path, -1, wpath, MAX_PATH) == 0) return false;
        HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        bool needUninit = (hrCo == S_OK || hrCo == S_FALSE);
        IWICImagingFactory* factory = nullptr;
        if (CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&factory)) != S_OK) {
            if (needUninit) CoUninitialize();
            return false;
        }
        IWICBitmapDecoder* decoder = nullptr;
        if (factory->CreateDecoderFromFilename(wpath, nullptr, GENERIC_READ,
            WICDecodeMetadataCacheOnLoad, &decoder) != S_OK) {
            factory->Release();
            if (needUninit) CoUninitialize();
            return false;
        }
        IWICBitmapFrameDecode* frame = nullptr;
        if (decoder->GetFrame(0, &frame) != S_OK) {
            decoder->Release(); factory->Release();
            if (needUninit) CoUninitialize();
            return false;
        }
        UINT w = 0, h = 0;
        frame->GetSize(&w, &h);
        if (w == 0 || h == 0 || w > 4096 || h > 4096) {
            frame->Release(); decoder->Release(); factory->Release();
            if (needUninit) CoUninitialize();
            return false;
        }
        bool ok = false;
        IWICFormatConverter* conv = nullptr;
        if (factory->CreateFormatConverter(&conv) == S_OK) {
            if (conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA,
                WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom) == S_OK) {
                std::vector<unsigned char> buf((size_t)w * h * 4);
                if (conv->CopyPixels(nullptr, w * 4, (UINT)buf.size(), buf.data()) == S_OK) {
                    rgba.assign((size_t)w * h * 4, 0);
                    // WIC 32bppBGRA → RGBA
                    for (size_t i = 0; i < (size_t)w * h; i++) {
                        rgba[i * 4 + 0] = buf[i * 4 + 2];
                        rgba[i * 4 + 1] = buf[i * 4 + 1];
                        rgba[i * 4 + 2] = buf[i * 4 + 0];
                        rgba[i * 4 + 3] = buf[i * 4 + 3];
                    }
                    outW = w; outH = h;
                    ok = true;
                }
            }
            conv->Release();
        }
        frame->Release(); decoder->Release(); factory->Release();
        if (needUninit) CoUninitialize();
        return ok;
    }

    // -------------------------------------------------------
    // 导出 emitter 材质贴图 rtx_smoke.dds：
    //   优先：WIC 解码用户自定义 rtx_smoke.png → 写 DDS
    //   失败：回退 particle.txd 的 smoke1（原有路径）
    // -------------------------------------------------------
    static bool ExportSmokeTexture(const wchar_t* outPath) {
        unsigned int pngW = 0, pngH = 0;
        std::vector<unsigned char> pngRGBA;
        const auto smokePng = gameroot::resolveA("VCRTXRemix\\Textures\\rtx_smoke.png");
        if (LoadPngRGBA(smokePng.c_str(), pngW, pngH, pngRGBA)) {
            if (SmokeWriteDDS(outPath, pngRGBA.data(), (int)pngW, (int)pngH)) {
                OutputDebugStringA("[VehLightsRTX] rtx_smoke.dds <- rtx_smoke.png OK");
                return true;
            }
        }
        const auto particleTxd = gameroot::resolveA("models\\particle.txd");
        RwStream* s = RwStreamOpen(rwSTREAMFILENAME, rwSTREAMREAD, particleTxd.c_str());
        if (!s) return false;
        RwTexDictionary* txd = nullptr;
        if (RwStreamFindChunk(s, rwID_TEXDICTIONARY, nullptr, nullptr))
            txd = RwTexDictionaryStreamRead(s);
        RwStreamClose(s, nullptr);
        if (!txd) return false;

        RwTexDictionary* prev = RwTexDictionaryGetCurrent();
        RwTexDictionarySetCurrent(txd);
        RwTexture* tex = RwTextureRead("smoke1", nullptr);
        RwTexDictionarySetCurrent(prev);
        if (!tex) { RwTexDictionaryDestroy(txd); return false; }

        RwRaster* rast = RwTextureGetRaster(tex);
        bool ok = false;
        if (rast) {
            RwInt32 w = RwRasterGetWidth(rast);
            RwInt32 h = RwRasterGetHeight(rast);
            RwInt32 fmt = RwRasterGetFormat(rast);
            RwInt32 stride = RwRasterGetStride(rast);
            if (stride <= 0) {
                // rwd3d9 can report stride 0; derive it from the pixel format.
                int bpp = 4;
                int pixelFmt = fmt & rwRASTERFORMATPIXELFORMATMASK;
                if (pixelFmt == rwRASTERFORMAT565 || pixelFmt == rwRASTERFORMAT555 ||
                    pixelFmt == rwRASTERFORMAT1555 || pixelFmt == rwRASTERFORMAT4444) bpp = 2;
                else if (pixelFmt == rwRASTERFORMAT888) bpp = 3;
                else if (pixelFmt == rwRASTERFORMATLUM8) bpp = 1;
                stride = w * bpp;
            }
            unsigned char* px = RwRasterLock(rast, 0, rwRASTERLOCKREAD);

            // Runtime diagnostics -> VehLightsDebug.txt next to the game exe
            {
                FILE* dbg = nullptr;
                PluginLogFopenS(&dbg, GameLogPath("VehLightsDebug.txt"), "a");
                if (dbg) {
                    fprintf(dbg, "smoke1: w=%d h=%d fmt=0x%X stride=%d px=%p\n", (int)w, (int)h, (unsigned)fmt, (int)stride, (void*)px);
                    if (px) {
                        fprintf(dbg, "  first16:");
                        for (int i = 0; i < 16 && i < 64; i++) fprintf(dbg, " %02X", px[i]);
                        fprintf(dbg, "\n");
                        int sum = 0;
                        for (int i = 0; i < 512 && i < w * h * 4; i++) sum += px[i];
                        fprintf(dbg, "  first512sum=%d\n", sum);
                    }
                    fclose(dbg);
                }
                if (px) {
                    FILE* raw = nullptr;
                    fopen_s(&raw, "smoke1_raw.bin", "wb");
                    if (raw) {
                        fwrite(px, 1, (size_t)w * h * 4, raw);
                        fclose(raw);
                    }
                }
            }

            if (px && w > 0 && h > 0) {
                std::vector<unsigned char> rgba((size_t)w * h * 4);
                int pixelFmt = fmt & rwRASTERFORMATPIXELFORMATMASK;
                bool converted = false;
                bool hasAlpha = false;
                if (pixelFmt == rwRASTERFORMAT8888) {
                    for (int y = 0; y < h; y++) {
                        const unsigned char* row = px + (size_t)y * stride;
                        unsigned char* dst = &rgba[(size_t)y * w * 4];
                        for (int x = 0; x < w; x++) {
                            dst[0] = row[2]; dst[1] = row[1]; dst[2] = row[0]; dst[3] = row[3];   // D3D A8R8G8B8 -> B,G,R,A in memory
                            row += 4; dst += 4;
                        }
                    }
                    converted = true;
                }
                else if (pixelFmt == rwRASTERFORMAT888) {
                    // RGB24 无 alpha: 用亮度推导 alpha（黑角→透明, 粒子才有形状）
                    for (int y = 0; y < h; y++) {
                        const unsigned char* row = px + (size_t)y * stride;
                        unsigned char* dst = &rgba[(size_t)y * w * 4];
                        for (int x = 0; x < w; x++) {
                            unsigned char l = row[0];
                            if (row[1] > l) l = row[1];
                            if (row[2] > l) l = row[2];
                            dst[0] = row[2]; dst[1] = row[1]; dst[2] = row[0]; dst[3] = l;
                            row += 3; dst += 4;
                        }
                    }
                    converted = true;
                }
                else if (pixelFmt == rwRASTERFORMAT565 || pixelFmt == rwRASTERFORMAT555 || pixelFmt == rwRASTERFORMAT1555 || pixelFmt == rwRASTERFORMAT4444) {
                    // VC's rwd3d9 reports 565 for these rasters, but the locked
                    // data is actually D3DFMT_A8L8 (byte0 = luminance, byte1 =
                    // alpha) for the gray smoke textures. Detect by alpha range.
                    bool isA8L8 = false;
                    {
                        int aMin = 255, aMax = 0;
                        for (int y = 0; y < h; y++) {
                            const unsigned char* row = px + (size_t)y * stride;
                            for (int x = 0; x < w; x++) {
                                unsigned char a = row[x * 2 + 1];
                                if (a < aMin) aMin = a;
                                if (a > aMax) aMax = a;
                            }
                        }
                        isA8L8 = (aMax - aMin) > 40;
                    }
                    if (isA8L8) {
                        // Luminance -> gray RGB, alpha from byte1 (真实 alpha,
                        // 粒子贴图靠它做透明裁剪, 否则黑角全是不透明方块)
                        for (int y = 0; y < h; y++) {
                            const unsigned char* row = px + (size_t)y * stride;
                            unsigned char* dst = &rgba[(size_t)y * w * 4];
                            for (int x = 0; x < w; x++) {
                                dst[0] = row[0]; dst[1] = row[0]; dst[2] = row[0]; dst[3] = row[1];
                                row += 2; dst += 4;
                            }
                        }
                        hasAlpha = true;
                    }
                    else {
                        for (int y = 0; y < h; y++) {
                            const unsigned char* row = px + (size_t)y * stride;
                            unsigned char* dst = &rgba[(size_t)y * w * 4];
                            for (int x = 0; x < w; x++) {
                                unsigned short c = (unsigned short)(row[0] | (row[1] << 8));
                                if (pixelFmt == rwRASTERFORMAT565) {
                                    int r, g, b; SmokeDecodeRGB565(c, r, g, b);
                                    unsigned char l = (unsigned char)((r > g ? r : g) > b ? (r > g ? r : g) : b);
                                    dst[0] = (unsigned char)b; dst[1] = (unsigned char)g; dst[2] = (unsigned char)r; dst[3] = l;
                                }
                                else if (pixelFmt == rwRASTERFORMAT1555) {
                                    dst[3] = (unsigned char)(((c >> 15) & 1) * 255);
                                    int r = (c >> 10) & 0x1F, g = (c >> 5) & 0x1F, b = c & 0x1F;
                                    dst[0] = (unsigned char)(b * 255 / 31); dst[1] = (unsigned char)(g * 255 / 31); dst[2] = (unsigned char)(r * 255 / 31);
                                }
                                else if (pixelFmt == rwRASTERFORMAT4444) {
                                    dst[3] = (unsigned char)(((c >> 12) & 0xF) * 17);
                                    dst[0] = (unsigned char)((c & 0xF) * 17); dst[1] = (unsigned char)(((c >> 4) & 0xF) * 17); dst[2] = (unsigned char)(((c >> 8) & 0xF) * 17);
                                }
                                else {   // 555
                                    int r = (c >> 10) & 0x1F, g = (c >> 5) & 0x1F, b = c & 0x1F;
                                    dst[0] = (unsigned char)(b * 255 / 31); dst[1] = (unsigned char)(g * 255 / 31); dst[2] = (unsigned char)(r * 255 / 31); dst[3] = 255;
                                }
                                row += 2; dst += 4;
                            }
                        }
                    }
                    converted = true;
                }
                else if (pixelFmt == rwRASTERFORMATLUM8) {
                    for (int y = 0; y < h; y++) {
                        const unsigned char* row = px + (size_t)y * stride;
                        unsigned char* dst = &rgba[(size_t)y * w * 4];
                        for (int x = 0; x < w; x++) {
                            dst[0] = row[0]; dst[1] = row[0]; dst[2] = row[0]; dst[3] = row[0];
                            row += 1; dst += 4;
                        }
                    }
                    converted = true;
                }
                else if (w % 4 == 0 && h % 4 == 0) {
                    // DXT1/3/5: raster format bits 0x3100/0x3200/0x3300 (not in rwcore.h).
                    // Fallback: detect by locked stride when the format bits are 0.
                    int dxtBpp = 0;
                    int dxtFmt = fmt & 0xFF00;
                    if (dxtFmt == 0x3100) dxtBpp = 8;
                    else if (dxtFmt == 0x3200 || dxtFmt == 0x3300) dxtBpp = 16;
                    else if (stride == (w / 4) * 8) { dxtBpp = 8; dxtFmt = 0x3100; }
                    else if (stride == (w / 4) * 16) { dxtBpp = 16; dxtFmt = 0x3200; }
                    if (dxtBpp && stride >= ((w / 4) * dxtBpp)) {
                        for (int by = 0; by < h / 4; by++)
                            for (int bx = 0; bx < w / 4; bx++) {
                                const unsigned char* blk = px + (size_t)by * stride + (size_t)bx * dxtBpp;
                                unsigned char* dst = &rgba[((size_t)by * 4) * w * 4 + (size_t)bx * 16];
                                if (dxtFmt == 0x3100) SmokeDecodeDXT1Block(blk, dst, w * 4);
                                else if (dxtFmt == 0x3200) SmokeDecodeDXT3Block(blk, dst, w * 4);
                                else SmokeDecodeDXT5Block(blk, dst, w * 4);
                            }
                        converted = true;
                    }
                }
                // No alpha manipulation: the exported DDS carries the original
                // image (fully opaque) exactly as requested.
                if (converted) {
                        FILE* dbg = nullptr;
                        PluginLogFopenS(&dbg, GameLogPath("VehLightsDebug.txt"), "a");
                        if (dbg) {
                            int aMin = 255, aMax = 0, aSum = 0;
                            for (size_t i = 0; i < (size_t)w * h; i++) {
                                unsigned char v = rgba[i * 4 + 3];
                                if (v < aMin) aMin = v;
                                if (v > aMax) aMax = v;
                                aSum += v;
                            }
                            fprintf(dbg, "  converted alpha: min=%d max=%d avg=%d\n",
                                aMin, aMax, aSum / (int)((size_t)w * h));
                            fclose(dbg);
                        }
                }
                if (converted) ok = SmokeWriteDDS(outPath, rgba.data(), w, h);
                RwRasterUnlock(rast);
            }
        }
        RwTexDictionaryDestroy(txd);
        return ok;
    }

    inline void BuildExhaustAssetsOnce() {
        if (s_exhaustAssetsCreated) return;
        if (!s_configLoaded) return;
        static constexpr uint64_t kExhaustMaterialHash = 0x455848534D415430ULL;
        static constexpr uint64_t kExhaustMeshHash = 0x455848534D455330ULL;
        static wchar_t s_smokeTexturePath[MAX_PATH] = {};
        if (s_smokeTexturePath[0] == L'\0') {
            GetModuleFileNameW(nullptr, s_smokeTexturePath, MAX_PATH);
            wchar_t* p = wcsrchr(s_smokeTexturePath, L'\\');
            if (p) wcscpy_s(p + 1, MAX_PATH - (p - s_smokeTexturePath) - 1, L"VCRTXRemix\\Textures\\rtx_smoke.dds");
            else wcscpy_s(s_smokeTexturePath, MAX_PATH, L"VCRTXRemix\\Textures\\rtx_smoke.dds");
        }
        // ★ 用户已提供 rtx_smoke.dds → 直接使用（Remix 自行从磁盘加载该文件），
        //   跳过运行时生成；文件缺失时才按 rtx_smoke.png → particle.txd smoke1 顺序生成。
        if (GetFileAttributesW(s_smokeTexturePath) == INVALID_FILE_ATTRIBUTES) {
            bool ex = ExportSmokeTexture(s_smokeTexturePath);
            char dbg[192];
            _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
                "[VehLightsRTX] rtx_smoke.dds export %s -> %ls", ex ? "OK" : "FAILED", s_smokeTexturePath);
            OutputDebugStringA(dbg);
            FILE* flog = nullptr;
            PluginLogFopenS(&flog, GameLogPath("VehLightsDebug.txt"), "a");
            if (flog) { fprintf(flog, "%s\n", dbg); fclose(flog); }
        }
        else {
            char dbg[192];
            _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
                "[VehLightsRTX] using user-provided rtx_smoke.dds");
            OutputDebugStringA(dbg);
            FILE* flog = nullptr;
            PluginLogFopenS(&flog, GameLogPath("VehLightsDebug.txt"), "a");
            if (flog) { fprintf(flog, "%s\n", dbg); fclose(flog); }
        }
        // Opaque material: OpaqueMaterial is the ONLY material type whose
        // albedo texture slot (diffuse_texture) is wired up by the fork
        // (rtx_material_data.h LIST_OPAQUE_MATERIAL_TEXTURES). Translucent
        // materials have no albedo slot, so smoke1 would never load there.
        remixapi_MaterialInfoOpaqueEXT opaque;
        memset(&opaque, 0, sizeof(opaque));
        opaque.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
        opaque.albedoConstant = { 1.0f, 1.0f, 1.0f };
        opaque.opacityConstant = 1.0f;   // opacity driven by texture alpha
        opaque.roughnessConstant = 1.0f;
        opaque.metallicConstant = 0.0f;

        remixapi_MaterialInfo mat;
        memset(&mat, 0, sizeof(mat));
mat.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;
        mat.pNext = &opaque;
        mat.hash = kExhaustMaterialHash;
                mat.albedoTexture = s_smokeTexturePath;
        mat.emissiveIntensity = 0.0f;
        mat.emissiveColorConstant = { 1.0f, 1.0f, 1.0f };
        // ★ 序列帧（粒子贴图动画）来自 INI，缺省 1×1 单帧
        mat.spriteSheetRow = (uint8_t)std::max(1, s_exhaustSpriteRow);
        mat.spriteSheetCol = (uint8_t)std::max(1, s_exhaustSpriteCol);
        mat.spriteSheetFps = (uint8_t)std::max(0, s_exhaustSpriteFps);
        if (!s_exhaustMaterialHandle) {
            s_exhaustMaterialHandle = CreateMaterial(&mat);
        }
        static remixapi_HardcodedVertex s_vertices[4] = {
            { {-0.05f, 0.00f, 0.00f}, {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f}, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0 },
            { { 0.05f, 0.00f, 0.00f}, {0.0f, 1.0f, 0.0f}, {1.0f, 1.0f}, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0 },
            { { 0.05f, 0.10f, 0.00f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f}, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0 },
            { {-0.05f, 0.10f, 0.00f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f}, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0 }
        };
        static uint32_t s_indices[6] = { 0, 1, 2, 0, 2, 3 };
        remixapi_MeshInfoSurfaceTriangles surf;
        memset(&surf, 0, sizeof(surf));
        surf.vertices_values = s_vertices;
        surf.vertices_count = 4;
        surf.indices_values = s_indices;
        surf.indices_count = 6;
        surf.material = s_exhaustMaterialHandle;
        remixapi_MeshInfo mesh;
        memset(&mesh, 0, sizeof(mesh));
        mesh.sType = REMIXAPI_STRUCT_TYPE_MESH_INFO;
        mesh.hash = kExhaustMeshHash;
        mesh.surfaces_values = &surf;
        mesh.surfaces_count = 1;
        if (s_exhaustMaterialHandle && !s_exhaustMeshHandle) {
            s_exhaustMeshHandle = CreateMesh(&mesh);
        }
        s_exhaustAssetsCreated = (s_exhaustMaterialHandle != nullptr && s_exhaustMeshHandle != nullptr);
    }
    inline void DrawExhaustSmoke(CVehicle* v, unsigned int id, float px, float py, float pz, float nx, float ny, float nz, const RwMatrix* emitterMatrix = nullptr) {
        (void)v;
        // Intentionally unused: particle systems are keyed by material^descriptor
        // in Remix Plus, so id must not affect descriptor/material identity.
        (void)id;
        if (!s_exhaustEnable || !s_exhaustEmitterEnable || !s_ready) return;
        if (!s_configLoaded) LoadConfig();
        BuildExhaustParticleDescriptorOnce();
        BuildExhaustAssetsOnce();
        if (!s_exhaustAssetsCreated || !s_exhaustParticleExtReady) return;
        float len = sqrtf(nx * nx + ny * ny + nz * nz);
        if (len < 1e-6f) {
            nx = 0.0f; ny = -1.0f; nz = 0.0f;
        }
        else {
            nx /= len; ny /= len; nz /= len;
        }
        float upX = 0.0f, upY = 0.0f, upZ = 1.0f;
        if (fabsf(nx * upX + ny * upY + nz * upZ) > 0.98f) {
            upX = 1.0f; upY = 0.0f; upZ = 0.0f;
        }
        float rightX = upY * nz - upZ * ny;
        float rightY = upZ * nx - upX * nz;
        float rightZ = upX * ny - upY * nx;
        float rightLen = sqrtf(rightX * rightX + rightY * rightY + rightZ * rightZ);
        if (rightLen > 1e-6f) {
            rightX /= rightLen; rightY /= rightLen; rightZ /= rightLen;
        }
        float orthoUpX = ny * rightZ - nz * rightY;
        float orthoUpY = nz * rightX - nx * rightZ;
        float orthoUpZ = nx * rightY - ny * rightX;
        remixapi_InstanceInfo inst;
        memset(&inst, 0, sizeof(inst));
        inst.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
        inst.pNext = &s_exhaustParticleExt;
        inst.categoryFlags = (remixapi_InstanceCategoryFlags)s_exhaustEmitterCategoryBit;
        inst.mesh = s_exhaustMeshHandle;
        inst.doubleSided = false;
        inst.transform.matrix[0][0] = rightX;   inst.transform.matrix[0][1] = orthoUpX; inst.transform.matrix[0][2] = nx; inst.transform.matrix[0][3] = px;
        inst.transform.matrix[1][0] = rightY;   inst.transform.matrix[1][1] = orthoUpY; inst.transform.matrix[1][2] = ny; inst.transform.matrix[1][3] = py;
        inst.transform.matrix[2][0] = rightZ;   inst.transform.matrix[2][1] = orthoUpZ; inst.transform.matrix[2][2] = nz; inst.transform.matrix[2][3] = pz;
        if (emitterMatrix) {
            const auto& m=*emitterMatrix;
            inst.transform.matrix[0][0]=m.right.x;inst.transform.matrix[0][1]=m.up.x;inst.transform.matrix[0][2]=m.at.x;inst.transform.matrix[0][3]=m.pos.x;
            inst.transform.matrix[1][0]=m.right.y;inst.transform.matrix[1][1]=m.up.y;inst.transform.matrix[1][2]=m.at.y;inst.transform.matrix[1][3]=m.pos.y;
            inst.transform.matrix[2][0]=m.right.z;inst.transform.matrix[2][1]=m.up.z;inst.transform.matrix[2][2]=m.at.z;inst.transform.matrix[2][3]=m.pos.z;
        }
        bool ok = DrawInstance(&inst);
        {
            static int s_c = 0;
            if ((s_c++ % 120) == 0) {
                FILE* dbg = nullptr;
                PluginLogFopenS(&dbg, GameLogPath("VehLightsDebug.txt"), "a");
                if (dbg) {
                    fprintf(dbg, "[DrawExhaustSmoke] ok=%d mat=%p mesh=%p assets=%d ready=%d\n",
                        ok ? 1 : 0, (void*)s_exhaustMaterialHandle, (void*)s_exhaustMeshHandle,
                        s_exhaustAssetsCreated ? 1 : 0, s_ready ? 1 : 0);
                    fclose(dbg);
                }
            }
        }
    }

    // -------------------------------------------------------
    // Hash helper
    // -------------------------------------------------------
    inline uint64_t MakeHash(CVehicle* v, unsigned int id) {
        uint64_t h = 0x300000000ULL;
        h ^= (uint64_t)(uintptr_t)v * 2654435761ULL;
        h ^= (uint64_t)id * 73856093ULL;
        if (h == 0) h = 3;
        return h;
    }

    // -------------------------------------------------------
    // Internal cache submit helper
    // -------------------------------------------------------
    inline bool ParamsChanged(const CachedLight& c, float px, float py, float pz,
        float cr, float cg, float cb, float sr)
    {
        float dx = px - c.px, dy = py - c.py, dz = pz - c.pz;
        if (dx * dx + dy * dy + dz * dz > kPositionChangeThresholdSq) return true;
        if (fabsf(cr - c.cr) > kColorChangeThreshold || fabsf(cg - c.cg) > kColorChangeThreshold || fabsf(cb - c.cb) > kColorChangeThreshold) return true;
        return fabsf(sr - c.sphereRadius) > kRadiusChangeThreshold;
    }

    inline void DimLight(CachedLight& c, uint64_t hash) {
        if(!s_ready || s_apiUnavailable) return;
        if(c.cr==0.f&&c.cg==0.f&&c.cb==0.f){if(c.zeroedFrame<0)c.zeroedFrame=s_frameCounter;return;}
        if(!s_iface.CreateLight)return;
        remixapi_LightInfo info{};info.sType=REMIXAPI_STRUCT_TYPE_LIGHT_INFO;
        info.isDynamic=true;info.hash=hash;
        info.pNext=c.isDisk?static_cast<void*>(&c.disk):static_cast<void*>(&c.sphere);
        remixapi_LightHandle h=nullptr;
        const remixapi_ErrorCode status = s_iface.CreateLight(&info,&h);
        if (!ApiSucceeded(status)) return;
        if(h){c.handle=h;c.cr=c.cg=c.cb=0.f;c.zeroedFrame=s_frameCounter;if(s_iface.DrawLightInstance)ApiSucceeded(s_iface.DrawLightInstance(h));}
    }

    inline void SubmitLight(uint64_t hash, remixapi_LightInfo* info,
        float px,float py,float pz,float cr,float cg,float cb,float radius){
        if(!s_ready || s_apiUnavailable || !s_iface.CreateLight)return;
        auto& c=s_cache[hash];
        bool disk=(*static_cast<const remixapi_StructType*>(info->pNext)==REMIXAPI_STRUCT_TYPE_LIGHT_INFO_DISK_EXT);
        bool shapeChanged=c.isDisk!=disk;
        if(disk)shapeChanged|=memcmp(&c.disk,info->pNext,sizeof(c.disk))!=0;
        else shapeChanged|=memcmp(&c.sphere,info->pNext,sizeof(c.sphere))!=0;
        bool black=(cr==0.f&&cg==0.f&&cb==0.f),wasBlack=(c.cr==0.f&&c.cg==0.f&&c.cb==0.f);
        c.frameLastUsed=s_frameCounter;c.zeroedFrame=-1;
        if(!c.handle||shapeChanged||black!=wasBlack||ParamsChanged(c,px,py,pz,cr,cg,cb,radius)){
            remixapi_LightHandle h=nullptr;
            const remixapi_ErrorCode status = s_iface.CreateLight(info,&h);
            if (!ApiSucceeded(status)) return;
            if(h){c.handle=h;c.px=px;c.py=py;c.pz=pz;c.cr=cr;c.cg=cg;c.cb=cb;c.sphereRadius=radius;c.isDisk=disk;
                if(disk)c.disk=*static_cast<const remixapi_LightInfoDiskEXT*>(info->pNext);
                else c.sphere=*static_cast<const remixapi_LightInfoSphereEXT*>(info->pNext);
            }
        }
        if(c.handle&&s_iface.DrawLightInstance)ApiSucceeded(s_iface.DrawLightInstance(c.handle));
    }

    // -------------------------------------------------------
    // Sphere light �� explicit radiance scale and radius
    // -------------------------------------------------------
    inline void DrawSphereLight(CVehicle* v, unsigned int id,
        float px, float py, float pz,
        float r, float g, float b, float a,
        float radianceScale, float sphereRadius, float volumetricScale = 1.0f)
    {
        {
            static int s_logCounter = 0;
            if ((s_logCounter++ % 300) == 0) {
                char buf[256];
                _snprintf_s(buf, sizeof(buf), _TRUNCATE,
                    "[VehLightsRTX] DrawSphereLight id=%u volumetricScale=%.6g "
                    "radianceScale=%.4g sphereRadius=%.4g rgb=(%.1f,%.1f,%.1f)",
                    id, volumetricScale, radianceScale, sphereRadius, r, g, b);
                OutputDebugStringA(buf);
            }
        }
        uint64_t hash = MakeHash(v, id);
        const auto bulb = coronaboard::VehicleBulbForId(id);
        if (v && bulb != coronaboard::VehicleBulb::None && bulb != coronaboard::VehicleBulb::Head &&
            radianceScale > 0.f && a > 0.f && (r > 0.f || g > 0.f || b > 0.f) && FlareSourceOn(v, bulb)) {
            const CVector outward = coronaboard::VehicleBulbFacesRear(bulb) ? s_flareSource.forward * -1.f : s_flareSource.forward;
            coronaboard::PushVehicleFlare(hash, px, py, pz, outward.x, outward.y, outward.z,
                85.f, r, g, b, a, bulb, sphereRadius);
        }
        // At night a texture-switched tail housing already emits its own light.
        // Reuse the exact bulb selection for flare without adding a sphere light.
        if (TailFlareOnly(v, id)) return;
        float radR = (r / 255.0f) * (a / 255.0f) * radianceScale;
        float radG = (g / 255.0f) * (a / 255.0f) * radianceScale;
        float radB = (b / 255.0f) * (a / 255.0f) * radianceScale;

        remixapi_LightInfoSphereEXT sph;
        memset(&sph, 0, sizeof(sph));
        sph.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_SPHERE_EXT;
        sph.position.x = px;
        sph.position.y = py;
        sph.position.z = pz;
        sph.radius = sphereRadius;
        sph.shaping_hasvalue = 0;
        sph.volumetricRadianceScale = volumetricScale;

        {
            static int s_logCounter = 0;
            if ((s_logCounter++ % 300) == 0) {
                char buf[256];
                _snprintf_s(buf, sizeof(buf), _TRUNCATE,
                    "[VehLightsRTX]   -> sph.volumetricRadianceScale=%.6g "
                    "(addr=%p offset_in_struct=%td)",
                    sph.volumetricRadianceScale,
                    (void*)&sph.volumetricRadianceScale,
                    (char*)&sph.volumetricRadianceScale - (char*)&sph);
                OutputDebugStringA(buf);
            }
        }

        remixapi_LightInfo info;
        memset(&info, 0, sizeof(info));
        info.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO;
        info.isDynamic = true;
        info.ignoreViewModel = false;
        info.pNext = &sph;
        info.hash = hash;
        info.radiance.x = radR;
        info.radiance.y = radG;
        info.radiance.z = radB;

        SubmitLight(hash, &info, px, py, pz, radR, radG, radB, sphereRadius);
    }

    // Legacy wrapper �� uses global fallback values
    inline void DrawLight(CVehicle* v, unsigned int id,
        float px, float py, float pz,
        float r, float g, float b, float a)
    {
        DrawSphereLight(v, id, px, py, pz, r, g, b, a, s_radianceScale, s_sphereRadius);
    }

    enum class HeadlightGoboProfile : uint8_t {
        None, ClassicSquare, AntiqueRound, Utility, BikeRound, BikeSquare, BikeSport
    };

    inline HeadlightGoboProfile HeadlightProfile(const CVehicle& vehicle) {
        using Profile = HeadlightGoboProfile;
        const short model = vehicle.m_nModelIndex;
        if (vehicle.m_nVehicleClass == VEHICLE_BIKE) {
            switch (model) {
            case MODEL_PCJ600: return Profile::BikeSport;
            case MODEL_SANCHEZ: return Profile::BikeSquare;
            default: return Profile::BikeRound;
            }
        }
        if (vehicle.m_nVehicleClass != VEHICLE_AUTOMOBILE) return Profile::None;

        switch (model) {
        case MODEL_RCBANDIT: case MODEL_RCBARON: case MODEL_RCRAIDER: case MODEL_RCGOBLIN:
        case MODEL_CADDY: case MODEL_BAGGAGE:
            return Profile::None;
        case MODEL_IDAHO: case MODEL_VOODOO: case MODEL_BFINJECT: case MODEL_CUBAN:
        case MODEL_CABBIE: case MODEL_STALLION: case MODEL_GLENDALE: case MODEL_OCEANIC:
        case MODEL_HERMES: case MODEL_SABRE: case MODEL_SABRETUR: case MODEL_COMET:
            return Profile::AntiqueRound;
        case MODEL_LANDSTAL: case MODEL_LINERUN: case MODEL_FIRETRUCK: case MODEL_TRASH:
        case MODEL_PONY: case MODEL_MULE: case MODEL_AMBULAN: case MODEL_MOONBEAM: case MODEL_BOBCAT:
        case MODEL_MRWHOOP: case MODEL_ENFORCER: case MODEL_SECURICA: case MODEL_BUS: case MODEL_RHINO:
        case MODEL_BARRACKS: case MODEL_COACH: case MODEL_PACKER: case MODEL_GANGBUR: case MODEL_FLATBED:
        case MODEL_YANKEE: case MODEL_TOPFUN: case MODEL_PATRIOT: case MODEL_WALTON: case MODEL_BURRITO:
        case MODEL_RANCHER: case MODEL_FBIRANCH: case MODEL_SANDKING: case MODEL_BOXVILLE:
        case MODEL_BENSON: case MODEL_MESA:
            return Profile::Utility;
        default:
            return Profile::ClassicSquare;
        }
    }

    inline bool HeadlightGobosSupported() {
        if (!s_ready || s_apiUnavailable || !s_iface.GetGameValue) return false;
        if (s_hlGoboChecked) return s_hlGoboSupported;

        s_hlGoboChecked = true;
        char version[2]{};
        uint32_t size = 0;
        s_hlGoboSupported = s_iface.GetGameValue("__remix.lightGobos.apiProfileVersion",
            version, sizeof(version), &size) == REMIXAPI_ERROR_CODE_SUCCESS &&
            size == sizeof(version) && version[0] == '1' && version[1] == '\0';
        return s_hlGoboSupported;
    }

    inline void TraceHeadlightGobo(const CVehicle& vehicle, unsigned id, HeadlightGoboProfile profile, uint64_t hash) {
        static unsigned seenProfiles = 0;
        const auto number = static_cast<unsigned>(profile);
        const unsigned bit = 1u << number;
        if ((seenProfiles & bit) != 0) return;
        FILE* file = nullptr;
        if (fopen_s(&file, GameLogPath("VehLights_HeadlightGobo.log"), "a") != 0) return;
        std::fprintf(file, "frame=%u model=%d role=%u profile=%u hash=%016llx\n",
            CTimer::m_FrameCounter, int(vehicle.m_nModelIndex), id, number,
            static_cast<unsigned long long>(hash));
        std::fclose(file);
        seenProfiles |= bit;
    }

    // -------------------------------------------------------
    // Disc light �� for headlights (directional cone)
    // direction : disc surface normal (forward, points toward target)
    // xAxis     : disc orientation reference axis (vehicle right)
    // -------------------------------------------------------
    inline void DrawDiscLight(CVehicle* v, unsigned int id,
        float px, float py, float pz,
        float dirX, float dirY, float dirZ,
        float axX, float axY, float axZ,
        float r, float g, float b, float a,
        float radianceScale, float xRadius, float yRadius,
        float coneAngle, float coneSoftness, float focusExponent,
        float volumetricScale = 1.0f, bool roadHeadlight = false)
    {
        {
            static int s_logCounter = 0;
            if ((s_logCounter++ % 300) == 0) {
                char buf[256];
                _snprintf_s(buf, sizeof(buf), _TRUNCATE,
                    "[VehLightsRTX] DrawDiscLight  id=%u volumetricScale=%.6g "
                    "radianceScale=%.4g xR=%.4g yR=%.4g cone=%.2f",
                    id, volumetricScale, radianceScale, xRadius, yRadius, coneAngle);
                OutputDebugStringA(buf);
            }
        }
        uint64_t hash = MakeHash(v, id);
        if (v && coronaboard::VehicleBulbForId(id) == coronaboard::VehicleBulb::Head &&
            radianceScale > 0.f && FlareSourceOn(v, coronaboard::VehicleBulb::Head)) {
            // A model's dummy/mesh +Y can point into its housing. Bulb visibility
            // follows vehicle +Y (or the bike chassis), as VC's coronas do.
            const CVector& outward = s_flareSource.forward;
            coronaboard::PushVehicleFlare(hash, px, py, pz, outward.x, outward.y, outward.z,
                85.f, r, g, b, a, coronaboard::VehicleBulb::Head, 0.f);
        }
        float radR = (r / 255.0f) * (a / 255.0f) * radianceScale;
        float radG = (g / 255.0f) * (a / 255.0f) * radianceScale;
        float radB = (b / 255.0f) * (a / 255.0f) * radianceScale;

        lightbasis::Basis basis;
        if (!lightbasis::Build({dirX, dirY, dirZ}, {axX, axY, axZ}, basis)) return;

        remixapi_LightInfo info{};
        info.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO;
        info.isDynamic = true;
        info.hash = hash;
        info.radiance = {radR, radG, radB};

        if (roadHeadlight && s_hlGoboEnabled && v && (id == 5100u || id == 5101u) && xRadius > 0.f && yRadius > 0.f) {
            const auto profile = HeadlightProfile(*v);
            const auto vehicleAddress = reinterpret_cast<uintptr_t>(v);
            static_assert(sizeof(vehicleAddress) == sizeof(uint32_t), "Headlight light IDs use 32-bit vehicle addresses");
            if (profile != HeadlightGoboProfile::None && (vehicleAddress & 1u) == 0 && HeadlightGobosSupported()) {
                remixapi_LightInfoSphereEXT sphere;
                memset(&sphere, 0, sizeof(sphere));
                sphere.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_SPHERE_EXT;
                sphere.position = {px, py, pz};
                // Match the existing disk's projected emitter area looking into the beam.
                sphere.radius = std::sqrt(xRadius * yRadius);
                sphere.shaping_hasvalue = 1;
                sphere.shaping_value.direction = {basis.direction.x, basis.direction.y, basis.direction.z};
                sphere.shaping_value.coneAngleDegrees = coneAngle;
                sphere.shaping_value.coneSoftness = coneSoftness;
                sphere.shaping_value.focusExponent = focusExponent;
                sphere.volumetricRadianceScale = volumetricScale;

                constexpr uint64_t profileMarker = 0x4C4742ull << 40;
                const uint32_t lamp = static_cast<uint32_t>(vehicleAddress) | (id - 5100u);
                info.hash = profileMarker | (static_cast<uint64_t>(profile) << 32) | lamp;
                info.pNext = &sphere;
                SubmitLight(info.hash, &info, px, py, pz, radR, radG, radB, sphere.radius);
                if (s_hlGoboTrace) TraceHeadlightGobo(*v, id, profile, info.hash);
                return;
            }
        }

        remixapi_LightInfoDiskEXT disk;
        memset(&disk, 0, sizeof(disk));
        disk.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_DISK_EXT;
        disk.position.x = px;
        disk.position.y = py;
        disk.position.z = pz;
        disk.direction = {basis.direction.x, basis.direction.y, basis.direction.z};
        disk.xAxis = {basis.xAxis.x, basis.xAxis.y, basis.xAxis.z};
        disk.xRadius = xRadius;
        disk.yAxis = {basis.yAxis.x, basis.yAxis.y, basis.yAxis.z};
        disk.yRadius = yRadius;
        disk.shaping_hasvalue = 1;
        disk.shaping_value.direction = disk.direction;
        disk.shaping_value.coneAngleDegrees = coneAngle;
        disk.shaping_value.coneSoftness = coneSoftness;
        disk.shaping_value.focusExponent = focusExponent;
        disk.volumetricRadianceScale = volumetricScale;

        {
            static int s_logCounter = 0;
            if ((s_logCounter++ % 300) == 0) {
                char buf[256];
                _snprintf_s(buf, sizeof(buf), _TRUNCATE,
                    "[VehLightsRTX]   -> disk.volumetricRadianceScale=%.6g "
                    "(addr=%p offset_in_struct=%td sizeof_disk=%zu)",
                    disk.volumetricRadianceScale,
                    (void*)&disk.volumetricRadianceScale,
                    (char*)&disk.volumetricRadianceScale - (char*)&disk,
                    sizeof(disk));
                OutputDebugStringA(buf);
            }
        }

        info.pNext = &disk;

        SubmitLight(hash, &info, px, py, pz, radR, radG, radB, xRadius);
    }

    // -------------------------------------------------------
    // Frame lifecycle
    // -------------------------------------------------------
    inline void BeginFrame() {
        // Advance after drawing, so gameProcess and drawing submissions share one stamp.
    }

    inline void EndFrame() {
        if (!s_ready || s_apiUnavailable) return;

        auto it=s_cache.begin();
        while(it!=s_cache.end()){
            auto& c=it->second;int unused=s_frameCounter-c.frameLastUsed;
            if(unused>kDimAfterFrames)DimLight(c,it->first);
            if(unused>kEvictAfterFrames && c.zeroedFrame>=0 && s_frameCounter-c.zeroedFrame>=2){
                if(c.handle&&s_iface.DestroyLight)ApiSucceeded(s_iface.DestroyLight(c.handle));
                it=s_cache.erase(it);
            }else ++it;
        }

        // Re-emit every externally-created light handle this frame so that vehicles
        // which didn't run an update (culled, paused, off-screen) still keep their
        // lights alive. Required because Remix Plus garbage-collects isDynamic=true
        // lights after a single untouched frame.
        // Preserve the no-culling keep-alive policy with explicit submissions,
        // including bridges without auto-instance support, without duplicate draws.
        if (!g_lightCullingEnabled && s_iface.DrawLightInstance) {
            for (const auto& item : s_cache) {
                const auto& light = item.second;
                if (light.handle && light.frameLastUsed != s_frameCounter &&
                    light.zeroedFrame != s_frameCounter) {
                    if (!ApiSucceeded(s_iface.DrawLightInstance(light.handle))) return;
                }
            }
        }
        ++s_frameCounter;
    }

} // namespace vehremix
