#pragma once

#include <vector>
#include <unordered_map>
#include <cstdint>
#include <windows.h>
#include <bridge_remix_api.h>
#include <remix_c.h>
#include "CWorld.h"

// ============================================================
// Tuning Constants (runtime, loaded from RTXLights.ini)
// ============================================================
extern float kAddLightRadianceScale;   // Scales AddLight radiance
extern float kAddLightRadiusScale;     // Scales AddLight sphere radius
extern float kCoronaRadianceScale;     // Scales native corona radiance
extern float kCoronaRadiusScale;       // Scales native corona radius
extern float kCoronaRadiusMin;         // Minimum native corona sphere radius

extern float kMaxLightDist;            // Max distance to process AddLight
extern float kMaxCoronaDist;           // Max distance to process coronas

extern float k2dfxRadianceScale;               // Scales 2DFX corona radiance
extern float k2dfxMaxDist;                     // Max distance for 2DFX coronas
extern float k2dfxFixedRadius;                 // Fixed sphere radius for 2DFX
extern float k2dfxAdditionalRadiusMultiplier;  // Multiplier for customSize when matched to additional_corona

// Number of frames a dimmed light may remain cached before it is destroyed.
// The value is clamped by the eviction policy in RemixLights.cpp.
extern int   kLightKeepFrames;

extern bool  g_enable2DFX;             // Whether to capture 2DFX plugin lights

// ============================================================
// Light culling (loaded from [LightCulling])
// ============================================================
extern bool  g_lightCullingEnabled;
extern float kCullNearKeepRadius;
extern float kCullNearExitRadius;
extern float kCullFrustumMarginDegrees;
extern float kCullSphereInfluenceRadius;
extern float kCullDiskInfluenceRadius;
extern float kCullRectInfluenceRadius;
extern int   kCullExitGraceMs;

// ============================================================
// City-wide lights (from VCLodLights.dat, no plugin dependency)
// ============================================================
extern bool  g_enableCityLights;       // Master switch
extern float kCityRadianceScale;       // Radiance scale for city lamp spheres
extern float kCityRadiusScale;         // Corona radius -> Remix sphere radius
extern float kCityMaxDist;             // Max distance to emit city lights
extern float g_cityVolumetric;         // Volumetric radiance scale
extern bool  g_cityBlinking;           // Honor coronaShowMode blink patterns
extern bool  g_cityTrafficLights;      // Animate traffic-light phases (customSize 0.45)
extern bool  g_cityAdditionalCoronas;  // Emit world-anchored additional_coronas
extern bool  g_cityTakeOver;           // CityLights replaces the 2DFX capture path
extern float kCityNearFadeDist;        // NoDistance=0 lamps disappear within this distance
extern float kCityNearFadeReappearDist; // NoDistance=0 lamps stay hidden until this distance (hysteresis)

// ============================================================
// Heli searchlight (from CHeli searchlight state, no plugin dependency)
// ============================================================
extern bool  g_heliSearchlightDisk;   // Master switch: RTX helicopter searchlight
extern bool  g_heliSearchlightGobo;   // Use shaped sphere light with Gobo projection (0x4C474207)
extern float kSearchlightDiskSize;     // Emitter radius at the heli head (m)
extern float kSearchlightConeDeg;      // Beam half-cone angle (degrees)
extern float kSearchlightRadiance;     // Radiance scale (white light)
extern float kSearchlightVolumetric;   // Volumetric radiance scale
extern float kSearchlightHeadForward;  // Beam origin along the heli forward axis (m)
extern float kSearchlightHeadBelow;    // Beam origin below the heli (m)

// ============================================================
// Aiming spotlight (1st-person Ruger/M4/M60/Heli + ClassicAxis on-foot RMB aiming, night/rain/fog only)
// ============================================================
extern bool  g_aimSpotlightEnabled;    // Master switch (menu toggle)
extern float kAimSpotlightConeDeg;     // Beam half-cone angle (degrees)
extern float kAimSpotlightRadiance;    // On-foot / boat radiance scale
extern float kAimSpotlightHeliRadiance;// Heli gunner (Phnom Penh '86) radiance scale
extern float kAimSpotlightVolumetric;  // Volumetric radiance scale

// ============================================================
// Preload LOD models (ported from Project2DFX SA LodLights)
// ============================================================
extern bool  g_preloadLODs;            // Request + keep every LOD model in memory

// ============================================================
// Fixed far clip (overrides the weather-dependent game far clip)
// and minimum LOD distance scale (replaces CLEO ULTRA DRAW DISTANCE.cs)
// ============================================================
extern float g_fixedFarClip;           // 0 = disabled (keep game behaviour)
extern float g_lodDistScale;           // 0 = disabled (minimum CRenderer::ms_lodDistScale, default 150.0)

// ============================================================
// Volumetric Radiance Scale (loaded from [Volumetric] INI section)
// ============================================================
extern float g_pointLightVolumetric;   // AddLight / PointLight volumetric scale
extern float g_corona2DFXVolumetric;   // Native corona & 2DFX corona volumetric scale
extern float g_dimmedLightVolumetric;  // Dimmed / off-state light volumetric scale

void LoadINIConfig();

// ============================================================
// Data Structures
// ============================================================
struct DatLight {
    float offX, offY, offZ;
    float customSize;
    unsigned char r, g, b, a;
    int coronaShowMode;
    int noDistance;
    int drawSearchlight;
};

struct CollectedPointLight {
    float x, y, z, r, g, b, intensity, range;
    uint8_t type;
};

struct CollectedCorona {
    float x, y, z, r, g, b, intensity, radius;
    unsigned int id;
    uint8_t alpha;
};

struct Collected2DFXCorona {
    float x, y, z;
    uint32_t identifier;
    uint8_t red, green, blue, intensity;
    float customSize;
};

enum LightShape {
    LIGHT_SHAPE_SPHERE = 0,
    LIGHT_SHAPE_DISK = 1,
    LIGHT_SHAPE_RECT = 2,
};

struct CachedLight {
    remixapi_LightHandle handle;
    int frameLastUsed;
    float px, py, pz, cr, cg, cb, sphereRadius;
    float volumetricScale;
    LightShape shape;
};

// Sentinel-color-based DiskLight preset (loaded from [DiskLights] INI section)
struct DiskPreset {
    uint8_t sentR, sentG, sentB;   // exact byte match
    float dirX, dirY, dirZ;        // light direction (normalised in world space)
    float xRadius, yRadius;        // disk size
    float coneDeg, coneSoft, focusExp; // shaping parameters
    float radScale;                // radiance multiplier
    uint8_t emitR, emitG, emitB;  // override color (0,0,0 = use corona colour)
    float volScale;                // per-preset volumetric radiance scale (decoupled from g_corona2DFXVolumetric)
    float rollDeg;                 // roll around the direction axis (degrees), rotates xAxis/yAxis
};

// Position-matched RectLight preset (loaded from [RectLights] INI section).
// Unlike [DiskLights] (colour sentinels), a light is matched by its world
// position: any corona/city light within MatchRadius of posX/Y/Z is emitted
// as a RectLight, re-output at the configured outX/outY/outZ.
struct RectPreset {
    float posX, posY, posZ;        // match position (world coords)
    float outX, outY, outZ;        // re-output position (world coords)
    float dirX, dirY, dirZ;        // light direction (normalised in world space)
    float xSize, ySize;            // rect size along its local X/Y axes
    float coneDeg, coneSoft, focusExp; // shaping parameters
    float radScale;                // radiance multiplier
    uint8_t emitR, emitG, emitB;  // override color (0,0,0 = use corona colour)
    float volScale;                // per-preset volumetric radiance scale
    float rollDeg;                 // roll around the direction axis (degrees), rotates xAxis/yAxis
};

// ============================================================
// Global State (extern declarations)
// ============================================================

// MinHook
typedef int (WINAPI* MH_Initialize_t)();
typedef int (WINAPI* MH_CreateHook_t)(void* pTarget, void* pDetour, void** ppOriginal);
typedef int (WINAPI* MH_EnableHook_t)(void* pTarget);
typedef int (WINAPI* MH_DisableHook_t)(void* pTarget);
typedef int (WINAPI* MH_Uninitialize_t)();

extern MH_Initialize_t   pMH_Initialize;
extern MH_CreateHook_t   pMH_CreateHook;
extern MH_EnableHook_t   pMH_EnableHook;
extern MH_DisableHook_t  pMH_DisableHook;
extern MH_Uninitialize_t pMH_Uninitialize;
extern bool g_minHookLoaded;

// Remix API
extern remixapi_Interface g_remixInterface;
extern bool g_remixInitialized;
extern bool g_remixInitAttempted;

// Collected data (per-frame)
extern std::vector<CollectedPointLight> g_collectedLights;
extern std::vector<CollectedCorona>     g_collectedCoronas;
extern std::vector<Collected2DFXCorona> g_collected2DFX;

// Light cache
extern std::unordered_map<uint64_t, CachedLight> g_lightCache;
extern int g_frameCounter;

// DAT data
extern std::vector<DatLight> g_additionalCoronas;
extern bool g_datLoaded;

// DiskLight presets (loaded from [DiskLights] INI section)
extern std::vector<DiskPreset> g_diskPresets;
extern bool g_diskDumpHits;

// RectLight presets (loaded from [RectLights] INI section)
extern std::vector<RectPreset> g_rectPresets;
extern bool g_rectDumpHits;
extern float g_rectMatchRadius;
extern int g_rectEmulationMode;    // 0 = real rect light, 1 = 3 collinear disks, 2 = 3 spheres
                                     // (some Remix forks fail to evaluate API-created rect/disk lights)

// Additional corona spatial index (for 2DFX customSize lookup)
struct AdditionalCoronaEntry {
    float x, y, z;
    float customSize;
};
extern std::vector<AdditionalCoronaEntry> g_additionalCoronaDB;
extern std::unordered_map<uint64_t, std::vector<int>> g_coronaSpatialGrid;
extern bool g_coronaGridBuilt;

// 2DFX state
extern uintptr_t g_2dfxModuleBase, g_2dfxModuleEnd;
extern bool g_2dfxModuleFound, g_2dfxModuleSearched;
extern bool  g_pending2DFX;
extern float g_pendingX, g_pendingY, g_pendingZ;
extern bool  g_have2DFXWorldPos;
extern float g_2dfxWorldX, g_2dfxWorldY, g_2dfxWorldZ;

// Camera helper
inline RwV3d& GetCameraPos() { return *(RwV3d*)0x975398; }
