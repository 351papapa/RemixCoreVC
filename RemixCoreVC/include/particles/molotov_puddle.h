#pragma once
#include "CoreIni.h"
#include "particle_effect_settings.h"
#include "CTimer.h"
#include "CWorld.h"
#include "CColPoint.h"
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

// World-space ground-projected iridescent spilled-petrol puddles + conformal burning
// pool flames for Molotov cocktails.
//
// 1) Surface puddle -> charred soot: pushes active puddle centers/radii to dxvk-remix's
//    `rtx.wetness.petrolPuddles` ONCE on spawn/clear; `petrol_puddle_helpers.slangh`
//    evaluates organic irregular lobes, mirror-wet iridescence, and center-out charring
//    directly inside the raytraced opaque shader (zero per-frame IPC overhead).
// 2) CS2 / GTA V-inspired conformal pool fire: reproduces the exact deterministic
//    `edgeR` outline and `localLiquid` burn-down progression from `petrol_puddle_helpers.slangh`
//    at terrain-conforming sample nodes inside each puddle. Uses 2 persistent GPU particle
//    systems (bright white-gold incandescent core + violet-magenta/rose/amber outer licking rim)
//    with a tight-cropped 512x512 neutral flipbook (`vc_molotov_fire.dds`) and continuous
//    per-node emitter submission (zero frame-to-frame Poisson-thinning RtInstance churn) to
//    keep ray-traced `kAlphaEmissive` overdraw and BLAS rebuilds low while flames ignite
//    rapidly outward with the splash (0..0.85s), burn wherever wet petrol remains, and fade
//    out smoothly center-out as each patch chars to matte black (2.8..7.6s).
namespace molotovpuddle {

constexpr unsigned kMaxPuddles   = 8;
constexpr unsigned kMaxPoolNodes = 16;

struct Config {
    bool  enabled          = true;
    float radius           = 6.0f;   // Matches VC CExplosion::EXPLOSION_MOLOTOV SetPedsOnFire 6.0m radius
    float durationSec      = 24.0f;  // Hold during burn, then evaporate smoothly
    float opacity          = 0.92f;  // Overall puddle strength (0..1)
    float maxDistance      = 120.0f;
    bool  poolFireEnabled  = true;   // Conformal CS2/GTAV-style burning pool flames while petrol is wet
    bool  outerViolet      = true;   // Violet-magenta/rose-amber outer rim flames around bright gold core
    bool  groundCarpet     = false;  // Disabled by default: flat quads create rectangular glare on mirror-wet petrol
    bool  lightEnabled     = true;   // Dynamic flickering RTX SphereLight tracking remaining liquid fuel
    float poolFireScale    = 1.0f;
    float poolFireEmissive = 11.0f;
};

struct PoolNode {
    float   x = 0.f, y = 0.f, z = 0.f;
    float   radialNorm = 0.f;   // 0 at impact center .. 1 at irregular edgeR
    float   charOrder  = 0.f;   // Matches petrol_puddle_helpers.slangh L181
    float   phase      = 0.f;   // Deterministic golden-ratio offset for Poisson thinning
    uint8_t isOuter    = 0;     // 0 = bright warm-gold core, 1 = violet-magenta-amber outer rim
};

struct Puddle {
    bool     active    = false;
    CVector  pos{};
    float    radius    = 6.0f;
    float    seed      = 1.0f;
    uint32_t bornMs    = 0;
    uint32_t nodeCount = 0;
    std::array<PoolNode, kMaxPoolNodes> nodes{};
};

struct EmitterSlot {
    remixapi_MeshHandle mesh{};
    remixapi_InstanceInfoParticleSystemEXT desc{};
    remixapi_Float2D minSz[2]{};
    remixapi_Float2D maxSz[2]{};
};

// 9-stop RGBA curves (modulated against neutral white vc_molotov_fire.dds / vc_molotov_glow.dds)
// Bright incandescent warm-white / gold core (CS2 inner pool)
inline remixapi_Float4D kCoreFullColor[9] = {
    { 1.00f, 0.98f, 0.86f, 0.00f },
    { 1.00f, 0.96f, 0.78f, 0.54f },
    { 1.00f, 0.90f, 0.58f, 0.94f },
    { 1.00f, 0.82f, 0.38f, 0.98f },
    { 1.00f, 0.72f, 0.28f, 0.88f },
    { 1.00f, 0.60f, 0.20f, 0.64f },
    { 0.98f, 0.46f, 0.14f, 0.34f },
    { 0.86f, 0.32f, 0.10f, 0.11f },
    { 0.70f, 0.20f, 0.06f, 0.00f },
};
// Outer CS2 incendiary violet-magenta -> rose-pink -> warm peach-amber rim
inline remixapi_Float4D kOuterVioletFullColor[9] = {
    { 0.64f, 0.20f, 1.00f, 0.00f },
    { 0.76f, 0.26f, 1.00f, 0.52f },
    { 0.92f, 0.34f, 0.96f, 0.90f },
    { 1.00f, 0.42f, 0.82f, 0.96f },
    { 1.00f, 0.52f, 0.60f, 0.80f },
    { 1.00f, 0.62f, 0.38f, 0.54f },
    { 1.00f, 0.56f, 0.24f, 0.28f },
    { 0.90f, 0.36f, 0.16f, 0.09f },
    { 0.72f, 0.20f, 0.10f, 0.00f },
};
// Warm-orange fallback if OuterViolet=0
inline remixapi_Float4D kOuterWarmFullColor[9] = {
    { 1.00f, 0.86f, 0.46f, 0.00f },
    { 1.00f, 0.78f, 0.34f, 0.46f },
    { 1.00f, 0.66f, 0.22f, 0.82f },
    { 1.00f, 0.56f, 0.16f, 0.88f },
    { 0.98f, 0.46f, 0.12f, 0.72f },
    { 0.94f, 0.36f, 0.10f, 0.48f },
    { 0.86f, 0.26f, 0.08f, 0.24f },
    { 0.74f, 0.18f, 0.06f, 0.07f },
    { 0.58f, 0.12f, 0.04f, 0.00f },
};
// Horizontal FaceWorldUp ground glow carpet (decal-like animated burning pool sheen)
inline remixapi_Float4D kCarpetCoreColor[9] = {
    { 1.00f, 0.92f, 0.62f, 0.00f },
    { 1.00f, 0.86f, 0.48f, 0.32f },
    { 1.00f, 0.80f, 0.38f, 0.52f },
    { 1.00f, 0.74f, 0.32f, 0.54f },
    { 1.00f, 0.66f, 0.24f, 0.46f },
    { 0.96f, 0.54f, 0.18f, 0.34f },
    { 0.88f, 0.42f, 0.14f, 0.20f },
    { 0.74f, 0.28f, 0.10f, 0.07f },
    { 0.55f, 0.18f, 0.06f, 0.00f },
};
inline remixapi_Float4D kCarpetOuterVioletColor[9] = {
    { 0.68f, 0.22f, 1.00f, 0.00f },
    { 0.82f, 0.30f, 0.98f, 0.28f },
    { 0.96f, 0.38f, 0.84f, 0.46f },
    { 1.00f, 0.46f, 0.64f, 0.48f },
    { 1.00f, 0.54f, 0.42f, 0.40f },
    { 0.96f, 0.48f, 0.28f, 0.28f },
    { 0.88f, 0.36f, 0.20f, 0.16f },
    { 0.74f, 0.24f, 0.14f, 0.05f },
    { 0.55f, 0.16f, 0.10f, 0.00f },
};
inline remixapi_Float3D kMaxVel[1]       = { { 1200.f, 1200.f, 1200.f } };
inline float            kCarpetRotMin[1] = { -55.f };
inline float            kCarpetRotMax[1] = {  55.f };

inline Config cfg{};
inline bool assetsReady = false;
inline bool poolFireReady = false;
inline bool poolFireFailed = false;
inline bool dirty = false;
inline bool runtimeHasActive = false;
inline uint32_t lastTimeMs = 0;
inline uint32_t lastFrame = ~0u;
inline uint32_t lastLightFrame = ~0u;
inline uint32_t spawnedCount = 0;
inline uint32_t activeCount = 0;
inline uint32_t drawCallsTotal = 0; // Successful runtime config syncs
inline uint32_t drawFailCount = 0;  // Failed runtime config syncs
inline uint32_t poolFireDraws = 0;
inline unsigned nextSlot = 0;
inline std::array<Puddle, kMaxPuddles> pool{};

inline remixapi_MaterialHandle matCoreFire{};
inline remixapi_MaterialHandle matOuterFire{};
inline remixapi_MaterialHandle matCarpetCore{};
inline remixapi_MaterialHandle matCarpetOuter{};

inline EmitterSlot emCore{};
inline EmitterSlot emOuter{};
inline EmitterSlot emCarpetCore{};
inline EmitterSlot emCarpetOuter{};

// Exact CPU mirror of petrol_puddle_helpers.slangh (L14-35, L132-185) & wetness_args.h (L277-293)
inline float Smoothstep(float e0, float e1, float x) {
    const float t = (std::min)(1.f, (std::max)(0.f, (x - e0) / (std::max)(1e-5f, e1 - e0)));
    return t * t * (3.f - 2.f * t);
}
inline float PetrolHash21(int cx, int cy, uint32_t seedSalt) {
    uint32_t h = uint32_t(cx) * 374761393u ^ uint32_t(cy) * 668265263u ^ (seedSalt * 2246822519u);
    h = (h ^ (h >> 13u)) * 1274126177u;
    h = h ^ (h >> 16u);
    return float(h & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}
inline float PetrolNoise2D(float px, float py, uint32_t seedSalt) {
    const float flx = std::floor(px), fly = std::floor(py);
    const int cx = int(flx), cy = int(fly);
    const float fx = (std::min)(1.f, (std::max)(0.f, px - flx));
    const float fy = (std::min)(1.f, (std::max)(0.f, py - fly));
    const float ux = fx * fx * fx * (fx * (fx * 6.f - 15.f) + 10.f);
    const float uy = fy * fy * fy * (fy * (fy * 6.f - 15.f) + 10.f);
    const float a = PetrolHash21(cx,     cy,     seedSalt);
    const float b = PetrolHash21(cx + 1, cy,     seedSalt);
    const float c = PetrolHash21(cx,     cy + 1, seedSalt);
    const float d = PetrolHash21(cx + 1, cy + 1, seedSalt);
    const float ab = a + (b - a) * ux;
    const float cd = c + (d - c) * ux;
    return ab + (cd - ab) * uy;
}
inline float PuddleSpread(float ageSec, float lifeSec) {
    const float spreadDur = (std::min)(0.85f, lifeSec * 0.08f);
    if (ageSec >= spreadDur) return 1.f;
    const float u = (std::min)(1.f, (std::max)(0.f, ageSec / (std::max)(0.05f, spreadDur)));
    const float inv = 1.f - u;
    return 0.14f + 0.86f * (1.f - inv * inv * std::sqrt(inv));
}
inline float PuddleBurnChar(float ageSec, float lifeSec) {
    const float charStart = (std::min)(2.8f, lifeSec * 0.14f);
    const float charEnd   = (std::min)(7.6f, lifeSec * 0.36f);
    if (ageSec <= charStart) return 0.f;
    return Smoothstep(charStart, (std::max)(charStart + 0.25f, charEnd), ageSec);
}

inline void LoadConfig() {
    static bool loaded = false;
    if (loaded) return;
    loaded = true;
    const auto anchorIni = engineparticles::Path(L"VCRTXRemix\\ParticleAnchors.ini");
    const bool anchorEnabled = coreini::readIntW(L"EngineParticles", L"MolotovPuddle", 1, anchorIni.c_str()) != 0;
    const auto& ini = particlecfg::settings();
    cfg.enabled          = anchorEnabled && ini.boolean("MolotovPuddle", "Enabled", true);
    cfg.radius           = ini.value("MolotovPuddle", "Radius", 6.0f, 1.0f, 14.0f);
    cfg.durationSec      = ini.value("MolotovPuddle", "DurationSec", 24.0f, 4.0f, 90.0f);
    cfg.opacity          = ini.value("MolotovPuddle", "Opacity", 0.92f, 0.1f, 1.0f);
    cfg.maxDistance      = ini.value("MolotovPuddle", "Distance", 120.0f, 20.0f, 250.0f);
    cfg.poolFireEnabled  = ini.boolean("MolotovPuddle", "PoolFireEnabled", true);
    cfg.outerViolet      = ini.boolean("MolotovPuddle", "OuterViolet", true);
    cfg.groundCarpet     = ini.boolean("MolotovPuddle", "GroundCarpet", false);
    cfg.lightEnabled     = ini.boolean("MolotovPuddle", "LightEnabled", true);
    cfg.poolFireScale    = ini.value("MolotovPuddle", "PoolFireScale", 1.0f, 0.3f, 2.5f);
    cfg.poolFireEmissive = ini.value("MolotovPuddle", "PoolFireEmissive", 11.0f, 0.5f, 40.0f);
}

inline bool IsPoolFireActive() {
    LoadConfig();
    return cfg.enabled && cfg.poolFireEnabled && poolFireReady;
}

inline remixapi_MeshHandle BuildEmitterQuad(uint64_t hash, remixapi_MaterialHandle mat, float halfSizeM) {
    if (!mat) return nullptr;
    remixapi_HardcodedVertex verts[4]{};
    for (int i = 0; i < 4; ++i) {
        verts[i].position[0] = (i & 1) ? halfSizeM : -halfSizeM;
        verts[i].position[1] = (i & 2) ? halfSizeM : -halfSizeM;
        verts[i].position[2] = 0.f;
        verts[i].normal[2]   = 1.f;
        verts[i].texcoord[0] = (i & 1) ? 1.f : 0.f;
        verts[i].texcoord[1] = (i & 2) ? 0.f : 1.f;
        verts[i].color       = 0xffffffffu;
    }
    static const uint32_t indices[6] = { 0, 1, 2, 2, 1, 3 };
    remixapi_MeshInfoSurfaceTriangles surf{};
    surf.vertices_values = verts;   surf.vertices_count = 4;
    surf.indices_values  = indices; surf.indices_count  = 6;
    surf.material        = mat;
    remixapi_MeshInfo mi{};
    mi.sType          = REMIXAPI_STRUCT_TYPE_MESH_INFO;
    mi.hash           = hash;
    mi.surfaces_values = &surf;
    mi.surfaces_count  = 1;
    return vehremix::CreateMesh(&mi);
}

inline bool BuildPoolFireAssets() {
    if (poolFireReady) return true;
    if (poolFireFailed || !cfg.poolFireEnabled || !vehremix::IsReady()) return false;

    static const auto texNeutralFire  = engineparticles::Path(L"VCRTXRemix\\Textures\\vc_molotov_fire.dds");
    static const auto texAuthoredFire = engineparticles::Path(L"VCRTXRemix\\Textures\\api_authored_fire.dds");
    static const auto texGlow         = engineparticles::Path(L"VCRTXRemix\\Textures\\vc_molotov_glow.dds");
    static const auto texFlash        = engineparticles::Path(L"VCRTXRemix\\Textures\\vc_explosion_flash.dds");
    auto exists = [](const std::wstring& p) {
        return !p.empty() && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
    };

    const bool hasNeutral = exists(texNeutralFire);
    const std::wstring& firePath = hasNeutral ? texNeutralFire : texAuthoredFire;
    if (!exists(firePath)) {
        poolFireFailed = true;
        engineparticles::Log("MolotovPuddle: fire atlas missing; pool fire disabled.");
        return false;
    }
    const std::wstring& glowPath = exists(texGlow) ? texGlow : texFlash;

    auto makeMat = [](uint64_t hash, const std::wstring& tex, float emissive,
                      uint8_t cols, uint8_t rows, uint8_t fps) -> remixapi_MaterialHandle {
        remixapi_MaterialInfoOpaqueEXT o{};
        o.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
        o.albedoConstant        = { 1.f, 1.f, 1.f };
        o.opacityConstant       = 1.f;
        o.roughnessConstant     = 1.f;
        o.useDrawCallAlphaState = false;
        o.blendType_hasvalue    = true;
        o.blendType_value       = 1; // BlendType::kAlphaEmissive (additive glow gated by alpha)
        o.alphaTestType         = 7; // AlphaTestType::kAlways
        remixapi_MaterialInfo m{};
        m.sType                 = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;
        m.pNext                 = &o;
        m.hash                  = hash;
        m.albedoTexture         = tex.c_str();
        m.emissiveTexture       = tex.c_str();
        m.emissiveIntensity     = emissive;
        m.emissiveColorConstant = { 1.f, 1.f, 1.f }; // Pure vertex-color RGBA curves drive tint
        m.spriteSheetCol        = cols;
        m.spriteSheetRow        = rows;
        m.spriteSheetFps        = fps;
        return vehremix::CreateMaterial(&m);
    };

    const float em = cfg.poolFireEmissive;
    const float sc = cfg.poolFireScale;
    // vc_molotov_fire.dds is tight-cropped to u=[0.145,0.855] (w=0.710), v=[0.045,0.995] (h=0.950)
    // to strip ~33% empty transparent margin from every ray-traced billboard quad.
    const float cw = hasNeutral ? 0.710f : 1.0f;
    const float ch = hasNeutral ? 0.950f : 1.0f;
    matCoreFire  = makeMat(0x56434D4F4C464D01ULL, firePath, em,         5, 5, 28);
    matOuterFire = makeMat(0x56434D4F4C464D02ULL, firePath, em * 1.22f, 5, 5, 32);
    if (!matCoreFire || !matOuterFire) {
        poolFireFailed = true;
        return false;
    }

    remixapi_Float4D* outerFullCol = (cfg.outerViolet && hasNeutral) ? kOuterVioletFullColor : kOuterWarmFullColor;

    auto initFlame = [sc](EmitterSlot& s, uint64_t mhash, remixapi_MaterialHandle mat,
                          float emitHalfM, uint32_t maxP, float rate,
                          float ttlMin, float ttlMax, float speedCm, float coneDeg, float gravCm, float turb,
                          float w0, float h0, float w1, float h1, remixapi_Float4D* col) {
        s.mesh = BuildEmitterQuad(mhash, mat, emitHalfM);
        s.minSz[0] = { w0 * 0.80f * sc, h0 * 0.80f * sc };
        s.minSz[1] = { w1 * 0.78f * sc, h1 * 0.78f * sc };
        s.maxSz[0] = { w0 * 1.22f * sc, h0 * 1.22f * sc };
        s.maxSz[1] = { w1 * 1.20f * sc, h1 * 1.20f * sc };
        auto& d = s.desc;
        d = {};
        d.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_PARTICLE_SYSTEM_EXT;
        d.maxNumParticles = maxP;
        d.hideEmitter = true;
        d.useTurbulence = true;
        d.turbulenceFrequency = 0.95f;
        d.turbulenceForce = turb;
        d.minColor = d.maxColor = { col, 9 };
        d.minSize = { s.minSz, 2 };
        d.maxSize = { s.maxSz, 2 };
        d.maxVelocity = { kMaxVel, 1 };
        d.minTimeToLive = ttlMin;
        d.maxTimeToLive = ttlMax;
        d.initialVelocityFromNormal = speedCm * sc;
        d.initialVelocityConeAngleDegrees = coneDeg;
        d.gravityForce = gravCm;
        d.dragCoefficient = 0.90f;
        d.initialRotationDeviationDegrees = 18.f;
        d.spawnRatePerSecond = rate;
        d.billboardType = 2;   // FaceCamera_Position
        d.spriteSheetMode = 1; // OverrideMaterial_Lifetime
        d.randomFlipAxis = 1;
    };

    // 2 persistent BLASes (576 max slots total, down from 5 systems / 5,504 slots).
    // Wider emitHalfM (1.35m/1.30m) tiles the 6m puddle smoothly with <=16 stable nodes (~65 live quads peak,
    // down from ~350) while tight-cropped (cw, ch) keeps visual flame size broad with much less empty-alpha overdraw.
    initFlame(emCore,  0x56434D4F4C464701ULL, matCoreFire,  1.35f, 256, 6.5f, 0.52f, 0.92f, 66.f, 52.f, 44.f, 32.f,
              145.f * cw, 102.f * ch, 215.f * cw, 148.f * ch, kCoreFullColor);
    initFlame(emOuter, 0x56434D4F4C464703ULL, matOuterFire, 1.30f, 320, 6.2f, 0.44f, 0.80f, 54.f, 58.f, 36.f, 36.f,
              124.f * cw,  82.f * ch, 182.f * cw, 120.f * ch, outerFullCol);

    // Optional horizontal FaceWorldUp animated ground-glow carpet (decal-like burning floor sheen)
    if (cfg.groundCarpet && exists(glowPath)) {
        matCarpetCore  = makeMat(0x56434D4F4C464D03ULL, glowPath, em * 0.44f, 1, 1, 1);
        matCarpetOuter = makeMat(0x56434D4F4C464D04ULL, glowPath, em * 0.56f, 1, 1, 1);
        auto initCarpet = [sc](EmitterSlot& s, uint64_t mhash, remixapi_MaterialHandle mat,
                               float rate, float sz0, float sz1, remixapi_Float4D* col) {
            s.mesh = BuildEmitterQuad(mhash, mat, 0.36f);
            s.minSz[0] = { sz0 * 0.85f * sc, sz0 * 0.85f * sc };
            s.minSz[1] = { sz1 * 0.85f * sc, sz1 * 0.85f * sc };
            s.maxSz[0] = { sz0 * 1.18f * sc, sz0 * 1.18f * sc };
            s.maxSz[1] = { sz1 * 1.18f * sc, sz1 * 1.18f * sc };
            auto& d = s.desc;
            d = {};
            d.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_PARTICLE_SYSTEM_EXT;
            d.maxNumParticles = 640;
            d.hideEmitter = true;
            d.minColor = d.maxColor = { col, 9 };
            d.minSize = { s.minSz, 2 };
            d.maxSize = { s.maxSz, 2 };
            d.minRotationSpeed = { kCarpetRotMin, 1 };
            d.maxRotationSpeed = { kCarpetRotMax, 1 };
            d.maxVelocity = { kMaxVel, 1 };
            d.minTimeToLive = 0.65f;
            d.maxTimeToLive = 1.08f;
            d.initialVelocityFromNormal = 4.f;
            d.initialVelocityConeAngleDegrees = 20.f;
            d.gravityForce = 0.f;
            d.dragCoefficient = 1.2f;
            d.initialRotationDeviationDegrees = 180.f;
            d.spawnRatePerSecond = rate;
            d.billboardType = 3;   // ParticleBillboardType::FaceWorldUp (flat horizontal glow!)
            d.spriteSheetMode = 0;
            d.randomFlipAxis = 3;
        };
        initCarpet(emCarpetCore,  0x56434D4F4C464705ULL, matCarpetCore,  3.2f, 175.f, 235.f, kCarpetCoreColor);
        initCarpet(emCarpetOuter, 0x56434D4F4C464706ULL, matCarpetOuter, 2.6f, 145.f, 195.f,
                   cfg.outerViolet ? kCarpetOuterVioletColor : kCarpetCoreColor);
    }

    poolFireReady = (emCore.mesh && emOuter.mesh);
    if (poolFireReady) {
        char msg[220];
        snprintf(msg, sizeof(msg),
            "MolotovPuddle: conformal pool fire v3 ready (neutral=%d, violet=%d, carpet=%d, systems=2, maxP=256+320, maxNodes=%u, emissive=%.1f, scale=%.2f).",
            hasNeutral ? 1 : 0, cfg.outerViolet ? 1 : 0, emCarpetCore.mesh ? 1 : 0, kMaxPoolNodes, em, sc);
        engineparticles::Log(msg);
    }
    return poolFireReady;
}

inline bool SyncToRuntime(uint32_t nowMs) {
    if (!vehremix::IsReady() || !vehremix::s_iface.SetConfigVariable) {
        return false;
    }

    const uint32_t totalLifeMs = uint32_t(cfg.durationSec * 1000.f);
    std::string payload;
    payload.reserve(kMaxPuddles * 64);

    uint32_t liveCount = 0;
    for (unsigned slot = 0; slot < kMaxPuddles; ++slot) {
        const auto& p = pool[slot];
        if (!p.active) continue;
        const uint32_t ageMs = nowMs - p.bornMs;
        if (ageMs >= totalLifeMs) continue;

        if (!payload.empty()) payload.push_back('|');
        char entry[128];
        snprintf(entry, sizeof(entry), "%.3f,%.3f,%.3f,%.2f,%.2f,%.3f,%.2f,%.3f",
            p.pos.x, p.pos.y, p.pos.z, p.radius, p.seed,
            float(ageMs) * 0.001f, cfg.durationSec, cfg.opacity);
        payload.append(entry);
        ++liveCount;
    }

    const auto rc = vehremix::s_iface.SetConfigVariable("rtx.wetness.petrolPuddles", payload.c_str());
    if (rc == REMIXAPI_ERROR_CODE_SUCCESS) {
        dirty = false;
        runtimeHasActive = (liveCount > 0);
        ++drawCallsTotal;
        return true;
    }

    ++drawFailCount;
    return false;
}

inline bool BuildAssets() {
    if (!assetsReady) {
        LoadConfig();
        if (!cfg.enabled || !vehremix::IsReady() || !vehremix::s_iface.SetConfigVariable) return false;
        // Clear any stale puddles left from an earlier load/reset
        vehremix::s_iface.SetConfigVariable("rtx.wetness.petrolPuddles", "");
        runtimeHasActive = false;
        assetsReady = true;
        char msg[160];
        snprintf(msg, sizeof(msg),
            "MolotovPuddle: world-space conformal shader projection ready (radius=%.2fm, life=%.1fs, slots=%u).",
            cfg.radius, cfg.durationSec, kMaxPuddles);
        engineparticles::Log(msg);
    }
    if (cfg.poolFireEnabled && !poolFireReady && !poolFireFailed) {
        BuildPoolFireAssets();
    }
    return true;
}

// Upward-clearance-aware floor probe matching gtavexplosions::FindSafeFloorZ
inline bool SampleLocalFloor(float x, float y, float refZ, float& outZ) {
    float startZ = refZ + 0.45f;
    CColPoint cp{};
    CEntity* ent = nullptr;
    if (CWorld::ProcessLineOfSight(CVector(x, y, refZ + 0.04f), CVector(x, y, refZ + 0.55f),
                                   cp, ent, true, true, false, true, false, false, false, false)) {
        startZ = (std::min)(startZ, cp.m_vecPoint.z - 0.04f);
    }
    if (startZ < refZ + 0.02f) startZ = refZ + 0.02f;
    ent = nullptr;
    if (CWorld::ProcessVerticalLine(CVector(x, y, startZ), refZ - 3.5f, cp, ent,
                                    true, false, false, true, false, false, nullptr)) {
        if (cp.m_vecPoint.z <= refZ + 0.65f) {
            outZ = cp.m_vecPoint.z;
            return true;
        }
    }
    return false;
}

inline bool IsPointUnderwater(float x, float y, float z) {
    using WaterFn = bool(__cdecl*)(float, float, float, float*);
    float wl = 0.f;
    return reinterpret_cast<WaterFn>(0x005C2BE0)(x, y, z + 1.5f, &wl) && wl >= z - 0.08f;
}

inline void PopulatePoolNodes(Puddle& p) {
    p.nodeCount = 0;
    const float seed = p.seed;
    const float aspect = 0.90f + 0.20f * (seed * 0.3713f - std::floor(seed * 0.3713f));
    const float rot = seed * 2.39996f;
    const float cs = std::cos(rot), sn = std::sin(rot);
    const uint32_t seedSalt = uint32_t((std::max)(seed, 0.f) * 97.f) + 17u;
    constexpr float kGoldenAngle = 2.39996323f;

    // Sample a Vogel spiral up to 32 candidates spread evenly across the full disk (u up to ~1.05);
    // keep up to kMaxPoolNodes (16: ~6 core + ~10 outer) strictly inside `edgeR * 0.92`.
    for (unsigned i = 0; i < 32u && p.nodeCount < kMaxPoolNodes; ++i) {
        const float u = (std::min)(1.05f, (float(i) + 0.45f) / 26.0f);
        const float jitR = PetrolHash21(int(i * 13), 7, seedSalt);
        const float jitA = PetrolHash21(int(i * 19), 23, seedSalt);
        const float dist = p.radius * (0.06f + 0.98f * std::sqrt(u)) * (0.90f + 0.20f * jitR);
        const float ang  = float(i) * kGoldenAngle + seed * 1.13f + (jitA - 0.5f) * 0.38f;
        const float dx   = std::cos(ang) * dist;
        const float dy   = std::sin(ang) * dist;
        const float wx   = p.pos.x + dx;
        const float wy   = p.pos.y + dy;

        float wz = p.pos.z;
        if (!SampleLocalFloor(wx, wy, p.pos.z + (std::min)(1.8f, dist * 0.35f), wz)) continue;
        const float dZ = wz - p.pos.z;
        const float maxDz = 0.80f * dist + 0.65f;
        if (std::fabs(dZ) > maxDz) continue;
        if (IsPointUnderwater(wx, wy, wz)) continue;

        const float lx = (dx * cs - dy * sn) / aspect;
        const float ly = (dx * sn + dy * cs) * aspect;
        const float theta = std::atan2(ly, lx);
        const float angMod = 0.090f * std::sin(theta * 3.f + seed * 1.73f)
                           + 0.064f * std::sin(theta * 5.f - seed * 2.91f)
                           - 0.050f * std::sin(theta * 7.f + seed * 4.37f)
                           + 0.024f * std::sin(theta * 11.f - seed * 1.29f);
        const float nMacro = PetrolNoise2D(wx * 0.36f, wy * 0.36f, seedSalt ^ 0x13579BDFu) * 2.f - 1.f;
        const float nMid   = PetrolNoise2D(wx * 0.95f, wy * 0.95f, seedSalt ^ 0x2468ACE0u) * 2.f - 1.f;
        const float nFine  = PetrolNoise2D(wx * 2.40f, wy * 2.40f, seedSalt ^ 0x55AA33CCu) * 2.f - 1.f;
        const float edgeR  = p.radius * (1.f + angMod + nMacro * 0.115f + nMid * 0.052f + nFine * 0.020f);
        const float radialDist = std::sqrt(lx * lx + ly * ly + 0.25f * dZ * dZ);
        const float rNorm = radialDist / (std::max)(edgeR, 0.25f);
        if (rNorm > 0.92f) continue;

        const float charPatch = 0.5f + 0.5f * (nMacro * 0.65f + nMid * 0.35f);
        const float charOrder = (std::min)(1.f, (std::max)(0.f,
            rNorm * 0.46f + charPatch * 0.36f + (0.5f + 0.5f * nFine) * 0.18f));

        // Organic overlapping blend between bright warm-gold core (~6 nodes) and
        // violet-magenta/rose/amber outer rim (~10 nodes)
        const float zoneJitter = PetrolHash21(int(i * 31), 53, seedSalt ^ 0x9E3779B9u);
        const float split = 0.48f + 0.14f * zoneJitter;

        PoolNode& nd = p.nodes[p.nodeCount++];
        nd.x          = wx;
        nd.y          = wy;
        nd.z          = wz;
        nd.radialNorm = rNorm;
        nd.charOrder  = charOrder;
        nd.phase      = PetrolHash21(int(i * 41), 97, seedSalt ^ 0x517CC1B7u);
        nd.isOuter    = (rNorm >= split) ? 1u : 0u;
    }
}

inline void Spawn(const CVector& impactPos, float safeFloorZ) {
    LoadConfig();
    if (!cfg.enabled) return;
    if (!std::isfinite(impactPos.x) || !std::isfinite(impactPos.y) || !std::isfinite(safeFloorZ)) return;

    float centerZ = safeFloorZ;
    SampleLocalFloor(impactPos.x, impactPos.y, safeFloorZ, centerZ);
    if (IsPointUnderwater(impactPos.x, impactPos.y, centerZ)) return;

    const uint32_t now = uint32_t(CTimer::m_snTimeInMilliseconds);
    const uint32_t hash = (now * 2654435761u) ^ uint32_t(int(impactPos.x * 193.f))
                        ^ uint32_t(int(impactPos.y * 827.f)) ^ ((spawnedCount + 1u) * 7919u);
    const float seed = 1.0f + float(hash % 99700u) * 0.01f;

    const unsigned slot = nextSlot++ % kMaxPuddles;
    Puddle& p = pool[slot];
    p.active = true;
    p.pos    = CVector(impactPos.x, impactPos.y, centerZ);
    p.radius = cfg.radius;
    p.seed   = seed;
    p.bornMs = now;
    if (cfg.poolFireEnabled) {
        PopulatePoolNodes(p);
    } else {
        p.nodeCount = 0;
    }
    ++spawnedCount;
    dirty = true;

    if (BuildAssets()) {
        SyncToRuntime(now);
    }

    if (spawnedCount <= 24u) {
        char msg[256];
        snprintf(msg, sizeof(msg),
            "MolotovPuddle: spawn #%u slot=%u pos=(%.2f,%.2f,%.2f) r=%.2fm seed=%.2f nodes=%u t=%u",
            spawnedCount, slot, p.pos.x, p.pos.y, p.pos.z, p.radius, p.seed, p.nodeCount, now);
        engineparticles::Log(msg);
    }
}

inline void SubmitSlot(EmitterSlot& s, float x, float y, float z) {
    if (!s.mesh) return;
    remixapi_InstanceInfo inst{};
    inst.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
    inst.pNext = &s.desc;
    inst.mesh  = s.mesh;
    inst.doubleSided = true;
    inst.categoryFlags = REMIXAPI_INSTANCE_CATEGORY_BIT_PARTICLE |
                         REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_MOTION_BLUR;
    inst.transform.matrix[0][0] = 1.f;
    inst.transform.matrix[1][1] = 1.f;
    inst.transform.matrix[2][2] = 1.f;
    inst.transform.matrix[0][3] = x;
    inst.transform.matrix[1][3] = y;
    inst.transform.matrix[2][3] = z;
    if (vehremix::DrawInstance(&inst)) ++poolFireDraws;
}

inline void SubmitLights() {
    if (!cfg.enabled || !cfg.poolFireEnabled || !cfg.lightEnabled || !Scene.m_pCamera) return;
    if (CTimer::m_UserPause || CTimer::m_CodePause) return;
    if (lastLightFrame == CTimer::m_FrameCounter) return;
    lastLightFrame = CTimer::m_FrameCounter;

    auto* frame = RwCameraGetFrame(Scene.m_pCamera);
    if (!frame) return;
    const auto& camPos = RwFrameGetLTM(frame)->pos;
    const float maxDistSq = cfg.maxDistance * cfg.maxDistance;
    const uint32_t now = uint32_t(CTimer::m_snTimeInMilliseconds);
    const float charEnd = (std::min)(7.6f, cfg.durationSec * 0.36f);

    for (unsigned slot = 0; slot < kMaxPuddles; ++slot) {
        const auto& p = pool[slot];
        if (!p.active || p.nodeCount == 0) continue;
        const float ageSec = float(now - p.bornMs) * 0.001f;
        if (ageSec >= charEnd + 0.1f) continue;

        const float dx = p.pos.x - camPos.x, dy = p.pos.y - camPos.y, dz = p.pos.z - camPos.z;
        if (dx * dx + dy * dy + dz * dz > maxDistSq) continue;

        const float fadeIn = Smoothstep(0.0f, 0.45f, ageSec);
        const float burnChar = PuddleBurnChar(ageSec, cfg.durationSec);
        const float avgFuel = 1.0f - burnChar;
        const float flicker = 1.0f + 0.12f * std::sin(ageSec * 17.3f + p.seed * 2.1f)
                                   + 0.07f * std::sin(ageSec * 29.7f + p.seed * 5.3f);
        const float env = fadeIn * avgFuel * flicker;
        if (env <= 0.015f) continue;

        // Keep the sphere light well above the mirror-wet petrol plane (radius < height) so it
        // never intersects the floor and never creates a giant white clipped specular slab!
        const float sphereRadius = 0.40f + 0.12f * PuddleSpread(ageSec, cfg.durationSec);
        const float power = 5.2f * env;
        const float radiance = power / (std::max)(0.16f, sphereRadius * sphereRadius);
        vehremix::DrawSphereLight(nullptr, 0xE5200u + slot,
            p.pos.x, p.pos.y, p.pos.z + 1.45f,
            255.f, 168.f, 96.f, 255.f,
            radiance, sphereRadius, 0.55f);
    }
}

inline void RenderPoolFires(uint32_t now) {
    if (!cfg.poolFireEnabled || !poolFireReady || !Scene.m_pCamera) return;
    auto* frame = RwCameraGetFrame(Scene.m_pCamera);
    if (!frame) return;
    const auto& camPos = RwFrameGetLTM(frame)->pos;
    const float maxDistSq = cfg.maxDistance * cfg.maxDistance;
    const float charEnd = (std::min)(7.6f, cfg.durationSec * 0.36f);

    for (unsigned slot = 0; slot < kMaxPuddles; ++slot) {
        const auto& p = pool[slot];
        if (!p.active || p.nodeCount == 0) continue;
        const float ageSec = float(now - p.bornMs) * 0.001f;
        if (ageSec >= charEnd) continue;

        const float dx = p.pos.x - camPos.x, dy = p.pos.y - camPos.y, dz = p.pos.z - camPos.z;
        const float distSq = dx * dx + dy * dy + dz * dz;
        if (distSq > maxDistSq) continue;

        // Gentle LOD stride when far away so distant Molotovs stay super cheap
        const unsigned stride = (distSq > 50.f * 50.f) ? 2u : 1u;
        const float spread = PuddleSpread(ageSec, cfg.durationSec);
        const float burnChar = PuddleBurnChar(ageSec, cfg.durationSec);

        for (unsigned i = 0; i < p.nodeCount; i += stride) {
            const PoolNode& nd = p.nodes[i];
            // Wait until the spreading splash wave reaches this node
            if (nd.radialNorm > spread + 0.04f) continue;

            // Exact petrol_puddle_helpers.slangh L182 local charring progression
            float localChar = 0.f;
            if (burnChar > 0.001f) {
                localChar = Smoothstep(nd.charOrder * 0.68f, nd.charOrder * 0.68f + 0.36f, burnChar);
            }
            // Submit each active node continuously every frame until its staggered char cutoff
            // (eliminates frame-to-frame Poisson-thinning RtInstance churn / spawnContext drift).
            // Once a node stops emitting, its live GPU particles smoothly finish their 9-stop fade-out.
            const float charCutoff = (std::min)(0.88f, (std::max)(0.54f, 0.72f + (nd.phase - 0.5f) * 0.16f));
            if (localChar >= charCutoff) continue;

            if (nd.isOuter) {
                SubmitSlot(emOuter, nd.x, nd.y, nd.z + 0.28f);
            } else {
                SubmitSlot(emCore, nd.x, nd.y, nd.z + 0.34f);
            }

            // Optional horizontal FaceWorldUp glowing ground carpet (off by default)
            if (cfg.groundCarpet && emCarpetCore.mesh && localChar < charCutoff - 0.08f && (i & 1u) == 0u) {
                SubmitSlot(nd.isOuter ? emCarpetOuter : emCarpetCore, nd.x, nd.y, nd.z + 0.055f);
            }
        }
    }
}

inline void Render() {
    if (!cfg.enabled || !engineparticles::enabled || CTimer::m_UserPause || CTimer::m_CodePause) return;
    if (!Scene.m_pCamera) return;
    if (lastFrame == CTimer::m_FrameCounter) return;
    lastFrame = CTimer::m_FrameCounter;

    const uint32_t now = uint32_t(CTimer::m_snTimeInMilliseconds);
    if (now < lastTimeMs) {
        bool hadAny = false;
        for (auto& p : pool) {
            if (p.active) hadAny = true;
            p.active = false;
            p.nodeCount = 0;
        }
        if (hadAny || runtimeHasActive) dirty = true;
    }
    lastTimeMs = now;

    const uint32_t totalLifeMs = uint32_t(cfg.durationSec * 1000.f);
    uint32_t liveCount = 0;
    for (auto& p : pool) {
        if (!p.active) continue;
        if (uint32_t(now - p.bornMs) >= totalLifeMs) {
            p.active = false;
            p.nodeCount = 0;
        } else {
            ++liveCount;
        }
    }
    activeCount = liveCount;

    // Clear the runtime list once when the last active puddle expires
    if (liveCount == 0 && runtimeHasActive) {
        dirty = true;
    }

    if (dirty && BuildAssets()) {
        SyncToRuntime(now);
    }
    if (liveCount > 0 && BuildAssets()) {
        RenderPoolFires(now);
    }
}

inline bool IsNearActivePuddle(float x, float y, float z) {
    if (!cfg.enabled || !cfg.poolFireEnabled) return false;
    const uint32_t now = uint32_t(CTimer::m_snTimeInMilliseconds);
    const float charEnd = (std::min)(7.6f, cfg.durationSec * 0.36f) + 0.5f;
    for (const auto& p : pool) {
        if (!p.active) continue;
        if (float(now - p.bornMs) * 0.001f > charEnd) continue;
        const float dx = x - p.pos.x, dy = y - p.pos.y, dz = z - p.pos.z;
        if (dx * dx + dy * dy <= 4.0f && std::fabs(dz) <= 2.0f) return true;
    }
    return false;
}

} // namespace molotovpuddle

extern "C" __declspec(dllexport) int __cdecl VCRTX_IsNearMolotovPuddleV1(float x, float y, float z) {
    return molotovpuddle::IsNearActivePuddle(x, y, z) ? 1 : 0;
}
