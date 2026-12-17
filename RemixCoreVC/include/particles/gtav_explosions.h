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
#include <cstring>

// GTA V-inspired unified multi-layer GPU explosion system + Molotov sky-fire fix.
//
// 1) Molotov Sky-Fire Fix (VC 1.0 root cause):
//    Retail CExplosion::AddExplosion (0x5C5AC2) starts FindGroundZFor3DCoord at
//    pos.z + 3.0f, and CExplosion::Update (0x5C523B) starts ProcessVerticalLine
//    at pos.z + 5.0f. Whenever an awning, roof, balcony, overpass, or tree branch
//    is 0.5m..5.0m above impact, both probes hit the overhead object and spawn the
//    Molotov fire and explosion ring in the sky. We patch both probe offsets to
//    +0.35m AND clamp newly spawned Molotov CFire.z and gaExplosion[].m_fZshift
//    using an upward-clearance-aware floor probe.
//
// 2) GTA V Unified 6-Layer GPU Explosion System (Grenade / Rocket / Car / Boat /
//    Heli / Mine / Barrel / Tank / HeliBomb + organic ground-locked Molotov flash):
//    - 5-ray surface probe (down + +/-X/+/-Y 2.5m) aligns blast to ground/wall
//      normal or switches to spherical mid-air / water-column mode (exp_water).
//    - Core Fireball uses BlendType::kAlpha (0) + vc_explosion.dds (albedo + solid
//      soot alpha) + vc_explosion_emissive.dds (GTA V ptfx_sprite.fx luminance-gated
//      HDR fire core/cracks), recreating GTA V's dark opaque soot wrapping glowing
//      molten fire instead of blown-out additive blobs.
//    - Fixed immutable per-tier GPU descriptors strictly obey dxvk-remix's
//      spawnRatePerSecond < maxNumParticles rule (avoiding constant-count mode)
//      and reuse a small bounded pool of ParticleSystem hashes (zero VRAM leaks).
//    - Layered with instant starburst flash, surface-hugging shockwave dust ring,
//      velocity-aligned bouncing sparks with motion trails, tumbling bouncing debris
//      chunks, turbulent rising black smoke plume, slow drifting hot embers, and a
//      smooth blackbody-decaying dynamic RTX Sphere Light (ptxu_Light equivalent).
namespace gtavexplosions {

// Retail VC 1.0 eExplosionType values (verified from reVC Explosion.h & 0x5C5720)
enum ExpType : int {
    kExpGrenade     = 0,
    kExpMolotov     = 1,
    kExpRocket      = 2,
    kExpCar         = 3,
    kExpCarQuick    = 4,
    kExpBoat        = 5,
    kExpHeli        = 6,
    kExpHeli2       = 7,
    kExpMine        = 8,
    kExpBarrel      = 9,
    kExpTankGrenade = 10,
    kExpHeliBomb    = 11,
};

enum BlastTier : unsigned {
    kTierMolotov = 0,
    kTierSmall   = 1,
    kTierMedium  = 2,
    kTierLarge   = 3,
    kTierCount   = 4,
};

// Retail VC 1.0 CExplosion layout (0x38 bytes, 48 slots at 0x780C88)
struct RetailCExplosion {
    int32_t  m_ExplosionType;       // +0x00
    CVector  m_vecPosition;         // +0x04
    float    m_fRadius;             // +0x10
    float    m_fPropagationRate;    // +0x14
    CEntity* m_pCreatorEntity;      // +0x18
    CEntity* m_pVictimEntity;       // +0x1C
    float    m_fStopTime;           // +0x20
    uint8_t  m_nIteration;          // +0x24
    uint8_t  m_nActiveCounter;      // +0x25
    uint8_t  m_bIsBoat;             // +0x26
    uint8_t  m_bMakeSound;          // +0x27
    float    m_fStartTime;          // +0x28
    uint32_t m_nParticlesExpireTime;// +0x2C
    float    m_fPower;              // +0x30
    float    m_fZshift;             // +0x34
};
static_assert(sizeof(RetailCExplosion) == 0x38, "VC 1.0 CExplosion size mismatch");

// Retail VC 1.0 CFire layout inside gFireManager (0x97F8A0 + 4, 40 slots, stride 0x30)
constexpr uintptr_t kFireManagerAddr    = 0x0097F8A0;
constexpr unsigned  kFireSlotCount      = 40;
constexpr uintptr_t kFireSlotStride     = 0x30;
constexpr uintptr_t kExplosionArrayAddr = 0x00780C88;
constexpr unsigned  kExplosionSlotCount = 48;

constexpr uintptr_t kAddExplosionAddr    = 0x005C5720;
constexpr uintptr_t kUpdateExplosionAddr = 0x005C4BA0;
constexpr uintptr_t kGetWaterNoWavesAddr = 0x005C2BE0;

// Constant referenced by patched Molotov ground/vertical probes (never modify VC's shared 3.0f/5.0f!)
alignas(4) inline const float kMolotovProbeUpZ = 0.35f;

constexpr unsigned kMaxSlots           = 12; // Concurrent tracked blast instances
constexpr unsigned kFlashBuckets       = 8;  // Quantized alpha buckets for instant blast flash
constexpr unsigned kParticleLayerCount = 7;  // Fireball, DustRing, Smoke, Sparks, Debris, Embers, WaterCol

enum ParticleLayer : unsigned {
    kLayerFireball = 0,
    kLayerDustRing = 1,
    kLayerSmoke    = 2,
    kLayerSparks   = 3,
    kLayerDebris   = 4,
    kLayerEmbers   = 5,
    kLayerWaterCol = 6,
};

struct Config {
    bool  enabled          = true;
    bool  molotovSkyFix    = true;
    bool  dustRing         = true;
    bool  debris           = true;
    bool  waterColumn      = true;
    float scale            = 1.0f;
    float fireballEmissive = 8.5f;
    float flashEmissive    = 18.0f;
    float lightIntensity   = 1.0f;
    float maxDistance      = 140.0f;
};

struct ActiveBlast {
    bool      active           = false;
    bool      detonated        = false;
    bool      isAir            = false;
    bool      isGround         = true;
    bool      isWater          = false;
    bool      isBoat           = false;
    bool      isSecondary      = false;
    bool      secondarySpawned = false;
    bool      wantsSecondary   = false;
    int       type             = kExpGrenade;
    BlastTier tier             = kTierSmall;
    CVector   pos{};
    CVector   surfPos{};
    CVector   surfNormal{0.f, 0.f, 1.f};
    float     waterLevel       = 0.f;
    float     scale            = 1.0f;
    float     fireMult         = 1.0f;
    uint32_t  detonateMs       = 0;
    uint32_t  seed             = 0;
};

struct LayerResource {
    remixapi_MaterialHandle material{};
    remixapi_MeshHandle     emitterMesh{};
};

struct ParticleDescSlot {
    remixapi_Float2D minSz[2]{};
    remixapi_Float2D maxSz[2]{};
    remixapi_InstanceInfoParticleSystemEXT desc{};
};

inline Config cfg{};
inline bool installed = false;
inline bool molotovPatchApplied = false;
inline bool assetsReady = false;
inline bool assetsFailed = false;
inline uint32_t lastRenderFrame = ~0u;
inline uint32_t lastLightFrame = ~0u;
inline uint32_t triggeredCount = 0;
inline uint32_t molotovRescuedCount = 0;
inline unsigned nextSlot = 0;

inline std::array<ActiveBlast, kMaxSlots> blasts{};
inline std::array<LayerResource, kParticleLayerCount> layerRes{};
inline remixapi_MaterialHandle flashMaterial{};
inline std::array<remixapi_MeshHandle, kFlashBuckets> flashMeshes{};

// Pre-built immutable particle descriptors (reused across all explosions -> bounded GPU buffers)
inline ParticleDescSlot fireballDescs[kTierCount][2]{}; // [tier][0=surface, 1=air]
inline ParticleDescSlot dustDescs[kTierCount][2]{};     // [tier][0=ground,  1=wall]
inline ParticleDescSlot smokeDescs[kTierCount][2]{};    // [tier][0=surface, 1=air]
inline ParticleDescSlot sparksDescs[kTierCount][2]{};   // [tier][0=surface, 1=air]
inline ParticleDescSlot debrisDescs[kTierCount][2]{};   // [tier][0=surface, 1=air]
inline ParticleDescSlot embersDescs[kTierCount]{};      // [tier]
inline ParticleDescSlot waterColDesc{};
inline ParticleDescSlot waterFoamDesc{};

// Persistent static curve arrays referenced by pre-built descriptors
inline remixapi_Float4D kFireColor[9] = {
    { 1.00f, 0.90f, 0.76f, 0.00f },
    { 0.98f, 0.86f, 0.70f, 0.96f },
    { 0.92f, 0.78f, 0.62f, 1.00f },
    { 0.76f, 0.64f, 0.52f, 0.98f },
    { 0.48f, 0.42f, 0.37f, 0.95f },
    { 0.24f, 0.22f, 0.21f, 0.88f },
    { 0.13f, 0.125f, 0.12f, 0.68f },
    { 0.09f, 0.09f, 0.09f, 0.32f },
    { 0.08f, 0.08f, 0.08f, 0.00f },
};
inline remixapi_Float4D kDustColor[9] = {
    { 0.64f, 0.58f, 0.49f, 0.00f },
    { 0.62f, 0.56f, 0.47f, 0.66f },
    { 0.58f, 0.53f, 0.45f, 0.68f },
    { 0.53f, 0.49f, 0.42f, 0.56f },
    { 0.48f, 0.45f, 0.39f, 0.42f },
    { 0.44f, 0.42f, 0.37f, 0.28f },
    { 0.40f, 0.39f, 0.36f, 0.16f },
    { 0.38f, 0.37f, 0.35f, 0.07f },
    { 0.36f, 0.36f, 0.35f, 0.00f },
};
inline remixapi_Float4D kSmokeColor[9] = {
    { 0.12f, 0.10f, 0.085f, 0.00f },
    { 0.095f, 0.088f, 0.082f, 0.74f },
    { 0.082f, 0.080f, 0.078f, 0.88f },
    { 0.078f, 0.076f, 0.076f, 0.84f },
    { 0.085f, 0.084f, 0.084f, 0.72f },
    { 0.10f, 0.10f, 0.10f, 0.54f },
    { 0.12f, 0.12f, 0.12f, 0.34f },
    { 0.14f, 0.14f, 0.14f, 0.14f },
    { 0.15f, 0.15f, 0.15f, 0.00f },
};
inline remixapi_Float4D kSparkColor[9] = {
    { 1.00f, 0.94f, 0.72f, 0.95f },
    { 1.00f, 0.82f, 0.44f, 1.00f },
    { 1.00f, 0.65f, 0.22f, 0.95f },
    { 1.00f, 0.50f, 0.10f, 0.85f },
    { 0.96f, 0.36f, 0.06f, 0.70f },
    { 0.86f, 0.24f, 0.03f, 0.50f },
    { 0.74f, 0.15f, 0.02f, 0.32f },
    { 0.58f, 0.08f, 0.01f, 0.14f },
    { 0.38f, 0.04f, 0.00f, 0.00f },
};
inline remixapi_Float4D kDebrisColor[9] = {
    { 0.48f, 0.45f, 0.42f, 0.95f },
    { 0.46f, 0.43f, 0.40f, 1.00f },
    { 0.44f, 0.42f, 0.39f, 1.00f },
    { 0.42f, 0.40f, 0.38f, 1.00f },
    { 0.40f, 0.38f, 0.36f, 0.95f },
    { 0.38f, 0.36f, 0.34f, 0.85f },
    { 0.36f, 0.34f, 0.32f, 0.60f },
    { 0.34f, 0.32f, 0.30f, 0.28f },
    { 0.34f, 0.32f, 0.30f, 0.00f },
};
inline remixapi_Float4D kEmberColor[9] = {
    { 1.00f, 0.80f, 0.38f, 0.00f },
    { 1.00f, 0.72f, 0.30f, 0.90f },
    { 1.00f, 0.58f, 0.16f, 0.95f },
    { 0.96f, 0.44f, 0.09f, 0.86f },
    { 0.90f, 0.32f, 0.05f, 0.74f },
    { 0.80f, 0.20f, 0.03f, 0.56f },
    { 0.66f, 0.13f, 0.02f, 0.36f },
    { 0.48f, 0.07f, 0.01f, 0.15f },
    { 0.28f, 0.03f, 0.00f, 0.00f },
};
inline remixapi_Float4D kWaterColor[9] = {
    { 0.92f, 0.97f, 1.00f, 0.00f },
    { 0.94f, 0.98f, 1.00f, 0.88f },
    { 0.95f, 0.98f, 1.00f, 0.92f },
    { 0.94f, 0.97f, 1.00f, 0.84f },
    { 0.92f, 0.96f, 0.99f, 0.70f },
    { 0.90f, 0.95f, 0.98f, 0.52f },
    { 0.88f, 0.94f, 0.98f, 0.34f },
    { 0.86f, 0.93f, 0.97f, 0.15f },
    { 0.85f, 0.92f, 0.96f, 0.00f },
};
inline remixapi_Float3D kMaxVel[1] = { { -1.f, -1.f, -1.f } };
inline float kFireRotMin[1]   = { -0.65f }, kFireRotMax[1]   = { 0.65f };
inline float kSmokeRotMin[1]  = { -0.45f }, kSmokeRotMax[1]  = { 0.45f };
inline float kDebrisRotMin[1] = { -8.5f  }, kDebrisRotMax[1] = { 8.5f  };

inline uintptr_t runtimeExplosionArrayAddr = kExplosionArrayAddr;
inline thread_local bool tl_inAddExplosion = false;
inline bool (__cdecl* originalAddExplosion)(CEntity*, CEntity*, int, const CVector&, uint32_t, bool) = nullptr;
inline void (__cdecl* originalExplosionUpdate)() = nullptr;

inline bool IsActive() {
    return cfg.enabled && installed && assetsReady && !assetsFailed && engineparticles::enabled;
}

inline uint32_t NextRand(uint32_t& s) {
    s = s * 1664525u + 1013904223u;
    return s;
}

inline float RandRange(uint32_t& s, float lo, float hi) {
    return lo + (hi - lo) * ((NextRand(s) >> 8) / 16777215.0f);
}

inline bool QueryWaterLevelNoWaves(float x, float y, float z, float& outLevel) {
    using Fn = bool(__cdecl*)(float, float, float, float*);
    return reinterpret_cast<Fn>(kGetWaterNoWavesAddr)(x, y, z, &outLevel);
}

// Upward-clearance-aware floor probe for Molotov explosions.
// Never pokes through overhead awnings, roofs, balconies, bridges, or trees!
inline float FindSafeFloorZ(const CVector& pos, bool* outFound = nullptr) {
    float startZ = pos.z + 0.35f;
    CColPoint cp{};
    CEntity* hitEnt = nullptr;
    CVector upStart(pos.x, pos.y, pos.z + 0.04f);
    CVector upEnd(pos.x, pos.y, pos.z + 0.45f);
    if (CWorld::ProcessLineOfSight(upStart, upEnd, cp, hitEnt, true, true, false, true, false, false, false, false)) {
        startZ = (std::min)(startZ, cp.m_vecPoint.z - 0.04f);
    }
    if (startZ < pos.z + 0.02f) startZ = pos.z + 0.02f;

    CVector downStart(pos.x, pos.y, startZ);
    hitEnt = nullptr;
    if (CWorld::ProcessVerticalLine(downStart, pos.z - 25.0f, cp, hitEnt, true, false, false, true, false, false, nullptr)) {
        if (cp.m_vecPoint.z <= pos.z + 0.45f) {
            if (outFound) *outFound = true;
            return cp.m_vecPoint.z;
        }
    }
    bool found = false;
    float gz = CWorld::FindGroundZFor3DCoord(pos.x, pos.y, startZ, &found);
    if (found && gz <= pos.z + 0.45f) {
        if (outFound) *outFound = true;
        return gz;
    }
    if (outFound) *outFound = false;
    return pos.z;
}

inline void LoadConfig() {
    static bool loaded = false;
    if (loaded) return;
    loaded = true;
    const auto anchorIni = engineparticles::Path(L"VCRTXRemix\\ParticleAnchors.ini");
    const bool anchorEnabled = coreini::readIntW(L"EngineParticles", L"GtaVExplosions", 1, anchorIni.c_str()) != 0;
    const auto& ini = particlecfg::settings();
    cfg.enabled          = anchorEnabled && ini.boolean("GtaVExplosions", "Enabled", true);
    cfg.molotovSkyFix    = ini.boolean("GtaVExplosions", "MolotovSkyFix", true);
    cfg.dustRing         = ini.boolean("GtaVExplosions", "DustRing", true);
    cfg.debris           = ini.boolean("GtaVExplosions", "Debris", true);
    cfg.waterColumn      = ini.boolean("GtaVExplosions", "WaterColumn", true);
    cfg.scale            = ini.value("GtaVExplosions", "Scale", 1.0f, 0.25f, 3.0f);
    cfg.fireballEmissive = ini.value("GtaVExplosions", "FireballEmissive", 8.5f, 1.0f, 150.0f);
    cfg.flashEmissive    = ini.value("GtaVExplosions", "FlashEmissive", 18.0f, 0.0f, 300.0f);
    cfg.lightIntensity   = ini.value("GtaVExplosions", "LightIntensity", 1.0f, 0.0f, 5.0f);
    cfg.maxDistance      = ini.value("GtaVExplosions", "Distance", 140.0f, 30.0f, 350.0f);
}

inline bool ApplyMolotovOffsetPatches() {
    if (molotovPatchApplied) return true;
    const unsigned char sigAdd[6] = { 0xD9, 0x05, 0x64, 0xD0, 0x69, 0x00 };
    const unsigned char sigUpd[6] = { 0xD8, 0x05, 0x38, 0xD0, 0x69, 0x00 };
    if (memcmp((const void*)0x005C5AC2, sigAdd, 6) != 0 ||
        memcmp((const void*)0x005C523B, sigUpd, 6) != 0) {
        engineparticles::Log("GtaVExplosions: Molotov +3.0f/+5.0f byte signature mismatch; relying on hook clamp only.");
        return false;
    }
    const uint32_t targetPtr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&kMolotovProbeUpZ));
    DWORD oldProt = 0;
    if (VirtualProtect((void*)0x005C5AC4, 4, PAGE_EXECUTE_READWRITE, &oldProt)) {
        memcpy((void*)0x005C5AC4, &targetPtr, 4);
        VirtualProtect((void*)0x005C5AC4, 4, oldProt, &oldProt);
    }
    if (VirtualProtect((void*)0x005C523D, 4, PAGE_EXECUTE_READWRITE, &oldProt)) {
        memcpy((void*)0x005C523D, &targetPtr, 4);
        VirtualProtect((void*)0x005C523D, 4, oldProt, &oldProt);
    }
    molotovPatchApplied = true;
    engineparticles::Log("GtaVExplosions: Molotov overhead-probe offsets patched (+3.0f/+5.0f -> +0.35f) + floor clamp active.");
    return true;
}

// GTA V VfxExplosion.cpp 5-ray surface probe: down + +/-X/+/-Y (2.5m)
inline void ProbeBlastEnvironment(ActiveBlast& b) {
    b.surfPos = b.pos;
    b.surfNormal = CVector(0.f, 0.f, 1.f);
    b.isAir = true;
    b.isGround = false;
    b.isWater = false;
    b.isBoat = (b.type == kExpBoat);
    if (b.type == kExpMolotov) {
        b.isAir = false;
        b.isGround = true;
        return;
    }

    float wl = 0.f;
    if (cfg.waterColumn && QueryWaterLevelNoWaves(b.pos.x, b.pos.y, b.pos.z + 2.0f, wl)) {
        const float depth = wl - b.pos.z;
        if (b.isBoat || (depth > -0.65f && depth < 10.0f)) {
            b.isWater = true;
            b.waterLevel = wl;
            b.surfPos = CVector(b.pos.x, b.pos.y, wl + 0.08f);
            b.surfNormal = CVector(0.f, 0.f, 1.f);
            b.isAir = false;
            b.isGround = false;
            return;
        }
    }

    constexpr float kReach = 2.5f;
    const CVector dirs[5] = {
        {  0.f,  0.f, -1.f },
        {  1.f,  0.f,  0.f },
        { -1.f,  0.f,  0.f },
        {  0.f,  1.f,  0.f },
        {  0.f, -1.f,  0.f },
    };
    float bestDistSq = 1e9f;
    bool hitAny = false;
    for (int i = 0; i < 5; ++i) {
        CVector origin = b.pos - dirs[i] * 0.06f;
        CVector target = b.pos + dirs[i] * kReach;
        CColPoint cp{};
        CEntity* ent = nullptr;
        if (CWorld::ProcessLineOfSight(origin, target, cp, ent, true, false, false, true, false, false, false, false)) {
            const float dx = cp.m_vecPoint.x - b.pos.x;
            const float dy = cp.m_vecPoint.y - b.pos.y;
            const float dz = cp.m_vecPoint.z - b.pos.z;
            const float dsq = dx * dx + dy * dy + dz * dz;
            const float weighted = (i == 0) ? dsq * 0.72f : dsq;
            if (weighted < bestDistSq) {
                bestDistSq = weighted;
                b.surfPos = cp.m_vecPoint;
                b.surfNormal = cp.m_vNormal;
                const float nlen = std::sqrt(b.surfNormal.x * b.surfNormal.x + b.surfNormal.y * b.surfNormal.y + b.surfNormal.z * b.surfNormal.z);
                if (nlen > 0.001f) { b.surfNormal.x /= nlen; b.surfNormal.y /= nlen; b.surfNormal.z /= nlen; }
                else b.surfNormal = CVector(0.f, 0.f, 1.f);
                hitAny = true;
            }
        }
    }
    if (hitAny) {
        b.isAir = false;
        b.isGround = (b.surfNormal.z > 0.55f);
    }
}

inline void ConfigureProfile(ActiveBlast& b, int type, float extraScale) {
    b.type = type;
    b.scale = 1.0f;
    b.fireMult = 1.0f;
    b.wantsSecondary = false;
    switch (type) {
    case kExpMolotov:
        b.tier = kTierMolotov; b.scale = 0.72f; b.fireMult = 0.90f;
        break;
    case kExpGrenade:
    case kExpMine:
        b.tier = kTierSmall; b.scale = 0.88f; b.fireMult = 0.92f;
        break;
    case kExpRocket:
    case kExpTankGrenade:
        b.tier = kTierMedium; b.scale = 1.12f; b.fireMult = 1.10f;
        break;
    case kExpBarrel:
        b.tier = kTierMedium; b.scale = 1.05f; b.fireMult = 1.18f;
        break;
    case kExpCar:
    case kExpCarQuick:
        b.tier = kTierMedium; b.scale = 1.22f; b.fireMult = 1.18f;
        b.wantsSecondary = true;
        break;
    case kExpBoat:
        b.tier = kTierMedium; b.scale = 1.18f; b.fireMult = 1.05f;
        b.wantsSecondary = true;
        break;
    case kExpHeli:
        b.tier = kTierLarge; b.scale = 1.35f; b.fireMult = 1.22f;
        b.wantsSecondary = true;
        break;
    case kExpHeli2:
    case kExpHeliBomb:
        b.tier = kTierLarge; b.scale = 1.50f; b.fireMult = 1.30f;
        b.wantsSecondary = true;
        break;
    default:
        b.tier = kTierSmall; b.scale = 1.0f;
        break;
    }
    if (extraScale < 0.85f && b.tier > kTierSmall) {
        b.tier = kTierSmall;
    }
    b.scale *= cfg.scale * extraScale;
}

inline void TriggerBlast(const CVector& pos, int type, uint32_t delayMs = 0, float extraScale = 1.0f, bool allowSecondary = true) {
    if (!cfg.enabled) return;
    if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) return;
    const uint32_t now = uint32_t(CTimer::m_snTimeInMilliseconds);
    const uint32_t detMs = now + delayMs;

    if (allowSecondary) {
        for (const auto& existing : blasts) {
            if (!existing.active) continue;
            const int32_t dt = int32_t(detMs - existing.detonateMs);
            if (std::abs(dt) > 180) continue;
            const float dx = existing.pos.x - pos.x;
            const float dy = existing.pos.y - pos.y;
            const float dz = existing.pos.z - pos.z;
            if (dx * dx + dy * dy + dz * dz < 16.0f) return;
        }
    }

    unsigned chosen = nextSlot % kMaxSlots;
    bool foundFree = false;
    for (unsigned i = 0; i < kMaxSlots; ++i) {
        unsigned idx = (nextSlot + i) % kMaxSlots;
        if (!blasts[idx].active) { chosen = idx; foundFree = true; break; }
    }
    if (!foundFree) {
        uint32_t oldestAge = 0;
        for (unsigned i = 0; i < kMaxSlots; ++i) {
            if (blasts[i].detonated) {
                uint32_t age = now - blasts[i].detonateMs;
                if (age >= oldestAge) { oldestAge = age; chosen = i; }
            }
        }
    }
    nextSlot = (chosen + 1) % kMaxSlots;

    ActiveBlast& b = blasts[chosen];
    b = ActiveBlast{};
    b.active = true;
    b.detonated = (delayMs == 0);
    b.pos = pos;
    b.detonateMs = detMs;
    b.seed = (now * 2654435761u) ^ uint32_t(int(pos.x * 131.f)) ^ uint32_t(int(pos.y * 977.f)) ^ (chosen * 7919u);
    b.isSecondary = !allowSecondary;
    ConfigureProfile(b, type, extraScale);
    if (!allowSecondary) b.wantsSecondary = false;
    if (b.detonated) ProbeBlastEnvironment(b);
    ++triggeredCount;
}

inline bool IsNearActiveBlast(const CVector& pos, float radius) {
    if (!IsActive()) return false;
    if (tl_inAddExplosion) return true;
    const uint32_t now = uint32_t(CTimer::m_snTimeInMilliseconds);
    const float rsq = radius * radius;
    for (const auto& b : blasts) {
        if (!b.active) continue;
        // Molotovs keep VC's native circular PARTICLE_EXPLOSION_MEDIUM ring & ground fire;
        // do not let Molotov slots suppress native fire/ring particles or coronas.
        if (b.type == kExpMolotov) continue;
        if (b.detonated && uint32_t(now - b.detonateMs) > 4200u) continue;
        const float dx = b.pos.x - pos.x;
        const float dy = b.pos.y - pos.y;
        const float dz = b.pos.z - pos.z;
        if (dx * dx + dy * dy + dz * dz <= rsq) return true;
    }
    return false;
}

inline bool __cdecl HookedAddExplosion(CEntity* explodingEntity, CEntity* culprit, int type, const CVector& pos, uint32_t lifetime, bool makeSound) {
    uint8_t prevFireActive[kFireSlotCount]{};
    float safeFloorZ = pos.z;
    bool safeFloorFound = false;
    const bool isMolotov = (type == kExpMolotov);
    if (isMolotov && cfg.molotovSkyFix) {
        safeFloorZ = FindSafeFloorZ(pos, &safeFloorFound);
        __try {
            const auto* base = reinterpret_cast<const uint8_t*>(kFireManagerAddr + 4);
            for (unsigned i = 0; i < kFireSlotCount; ++i)
                prevFireActive[i] = base[i * kFireSlotStride];
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    const bool prevInAdd = tl_inAddExplosion;
    tl_inAddExplosion = (!isMolotov && IsActive());
    bool ok = false;
    __try {
        ok = originalAddExplosion(explodingEntity, culprit, type, pos, lifetime, makeSound);
    } __finally {
        tl_inAddExplosion = prevInAdd;
    }

    if (ok && isMolotov) {
        if (cfg.molotovSkyFix) {
            __try {
                auto* base = reinterpret_cast<uint8_t*>(kFireManagerAddr + 4);
                for (unsigned i = 0; i < kFireSlotCount; ++i) {
                    uint8_t* slot = base + i * kFireSlotStride;
                    if (*slot != 0 && prevFireActive[i] == 0) {
                        CEntity* target = *reinterpret_cast<CEntity**>(slot + 0x10);
                        if (!target) {
                            float* fpos = reinterpret_cast<float*>(slot + 0x04);
                            const float dx = fpos[0] - pos.x, dy = fpos[1] - pos.y;
                            if (dx * dx + dy * dy < 1.0f && fpos[2] > pos.z + 0.50f) {
                                fpos[2] = safeFloorZ;
                                ++molotovRescuedCount;
                            }
                            // Sync newly spawned Molotov center CFire lifetime (default 10.0s) with the
                            // petrol puddle burn-to-char end (~7.4s) so the center flame doesn't keep
                            // blazing alone after the surrounding gasoline has already turned black.
                            if (dx * dx + dy * dy < 2.25f && molotovpuddle::cfg.enabled && molotovpuddle::cfg.poolFireEnabled) {
                                const uint32_t nowMs = uint32_t(CTimer::m_snTimeInMilliseconds);
                                const float charEndSec = (std::min)(7.6f, molotovpuddle::cfg.durationSec * 0.36f);
                                const uint32_t targetEnd = nowMs + uint32_t((std::max)(3.5f, charEndSec - 1.05f) * 1000.f);
                                uint32_t* timeToBurn = reinterpret_cast<uint32_t*>(slot + 0x18);
                                if (*timeToBurn > targetEnd) {
                                    *timeToBurn = targetEnd;
                                }
                            }
                        }
                    }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        // Spawn organic iridescent spilled-petrol ground puddle over the Molotov blast area
        const float floorZ = safeFloorFound ? safeFloorZ : pos.z;
        molotovpuddle::Spawn(pos, floorZ);
        // Also fire GTA V Molotov burst (soot-wrapped molten fireball, rising dark smoke plume,
        // bouncing sparks, drifting embers, and blackbody RTX Sphere Light) anchored on the safe floor,
        // while keeping VC's original circular PARTICLE_EXPLOSION_MEDIUM ring intact!
        if (cfg.enabled) {
            TriggerBlast(CVector(pos.x, pos.y, floorZ), kExpMolotov, lifetime, 1.0f, false);
        }
    } else if (ok && !isMolotov && cfg.enabled) {
        TriggerBlast(pos, type, lifetime, 1.0f, true);
    }
    return ok;
}

inline void __cdecl HookedExplosionUpdate() {
    if (cfg.molotovSkyFix) {
        __try {
            auto* arr = reinterpret_cast<RetailCExplosion*>(runtimeExplosionArrayAddr);
            for (unsigned i = 0; i < kExplosionSlotCount; ++i) {
                auto& ex = arr[i];
                if (ex.m_nIteration != 0 && ex.m_ExplosionType == kExpMolotov) {
                    if (ex.m_nIteration > 1 && ex.m_fZshift > ex.m_vecPosition.z + 0.50f) {
                        ex.m_fZshift = FindSafeFloorZ(ex.m_vecPosition);
                        ++molotovRescuedCount;
                    }
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    originalExplosionUpdate();
    if (cfg.molotovSkyFix) {
        __try {
            auto* arr = reinterpret_cast<RetailCExplosion*>(runtimeExplosionArrayAddr);
            for (unsigned i = 0; i < kExplosionSlotCount; ++i) {
                auto& ex = arr[i];
                if (ex.m_nIteration != 0 && ex.m_ExplosionType == kExpMolotov) {
                    if (ex.m_fZshift > ex.m_vecPosition.z + 0.50f) {
                        ex.m_fZshift = FindSafeFloorZ(ex.m_vecPosition);
                        ++molotovRescuedCount;
                    }
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}

inline remixapi_MeshHandle BuildUnitQuadMesh(uint64_t hash, remixapi_MaterialHandle mat, float halfSizeM, uint32_t rgba = 0xffffffffu, bool horizontalRing = false) {
    if (horizontalRing) {
        remixapi_HardcodedVertex verts[12]{};
        uint32_t idx[12]{};
        constexpr float kRingR = 0.55f;
        constexpr float kTri = 0.04f;
        for (int arm = 0; arm < 4; ++arm) {
            const float a = float(arm) * 1.5707963268f;
            const float cx = std::cos(a) * kRingR;
            const float cy = std::sin(a) * kRingR;
            const int base = arm * 3;
            const float ox[3] = { -kTri, kTri, 0.f };
            const float oy[3] = { -kTri, -kTri, kTri };
            for (int v = 0; v < 3; ++v) {
                verts[base + v].position[0] = cx + ox[v];
                verts[base + v].position[1] = cy + oy[v];
                verts[base + v].position[2] = 0.f;
                verts[base + v].normal[2] = 1.f;
                verts[base + v].texcoord[0] = (v == 1) ? 1.f : 0.f;
                verts[base + v].texcoord[1] = (v == 2) ? 1.f : 0.f;
                verts[base + v].color = rgba;
                idx[base + v] = uint32_t(base + v);
            }
        }
        remixapi_MeshInfoSurfaceTriangles surf{};
        surf.vertices_values = verts; surf.vertices_count = 12;
        surf.indices_values = idx;    surf.indices_count = 12;
        surf.material = mat;
        remixapi_MeshInfo mi{};
        mi.sType = REMIXAPI_STRUCT_TYPE_MESH_INFO;
        mi.hash = hash;
        mi.surfaces_values = &surf; mi.surfaces_count = 1;
        return vehremix::CreateMesh(&mi);
    }

    remixapi_HardcodedVertex verts[4]{};
    for (int i = 0; i < 4; ++i) {
        verts[i].position[0] = (i & 1) ? halfSizeM : -halfSizeM;
        verts[i].position[1] = (i & 2) ? halfSizeM : -halfSizeM;
        verts[i].position[2] = 0.f;
        verts[i].normal[2] = 1.f;
        verts[i].texcoord[0] = (i & 1) ? 1.f : 0.f;
        verts[i].texcoord[1] = (i & 2) ? 0.f : 1.f;
        verts[i].color = rgba;
    }
    static const uint32_t idx[6] = { 0, 1, 2, 2, 1, 3 };
    remixapi_MeshInfoSurfaceTriangles surf{};
    surf.vertices_values = verts; surf.vertices_count = 4;
    surf.indices_values = idx;    surf.indices_count = 6;
    surf.material = mat;
    remixapi_MeshInfo mi{};
    mi.sType = REMIXAPI_STRUCT_TYPE_MESH_INFO;
    mi.hash = hash;
    mi.surfaces_values = &surf; mi.surfaces_count = 1;
    return vehremix::CreateMesh(&mi);
}

inline void BuildParticleDescs() {
    const float sc = cfg.scale;
    const float tierScale[kTierCount] = { 0.62f, 0.88f, 1.22f, 1.50f };
    const float fireRates[kTierCount] = { 95.f, 140.f, 185.f, 230.f };
    const float dustRates[kTierCount] = { 0.f,  230.f, 285.f, 320.f };
    const float smokeRates[kTierCount]= { 42.f, 60.f,  88.f,  115.f };
    const float sparkRates[kTierCount]= { 220.f, 380.f, 480.f, 540.f };
    const float debrisRates[kTierCount]={ 0.f,  260.f, 340.f, 380.f };
    const float emberRates[kTierCount]= { 36.f, 38.f,  50.f,  62.f  };

    for (unsigned t = 0; t < kTierCount; ++t) {
        const float ts = tierScale[t] * sc;
        const bool isMol = (t == kTierMolotov);

        for (unsigned air = 0; air < 2; ++air) {
            // LAYER 1: Alpha-soot + HDR Emissive Fireball
            {
                auto& slot = fireballDescs[t][air];
                slot.minSz[0] = { 92.f * ts,  92.f * ts  };
                slot.minSz[1] = { 330.f * ts, 330.f * ts };
                slot.maxSz[0] = { 148.f * ts, 148.f * ts };
                slot.maxSz[1] = { 460.f * ts, 460.f * ts };
                auto& d = slot.desc;
                d = {};
                d.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_PARTICLE_SYSTEM_EXT;
                d.maxNumParticles = 320; // strictly > fireRates[t]
                d.hideEmitter = true;
                d.useTurbulence = true;
                d.turbulenceFrequency = 0.72f;
                d.turbulenceForce = 34.f;
                d.minColor = d.maxColor = { kFireColor, 9 };
                d.minSize = { slot.minSz, 2 };
                d.maxSize = { slot.maxSz, 2 };
                d.minRotationSpeed = { kFireRotMin, 1 };
                d.maxRotationSpeed = { kFireRotMax, 1 };
                d.maxVelocity = { kMaxVel, 1 };
                d.minTimeToLive = isMol ? 0.54f : 0.75f;
                d.maxTimeToLive = isMol ? 0.92f : 1.24f;
                d.initialVelocityFromNormal = isMol ? (185.f * sc) : ((air ? 275.f : 335.f) * ts);
                d.initialVelocityConeAngleDegrees = isMol ? 80.f : (air ? 180.f : 68.f);
                d.gravityForce = isMol ? 62.f : 96.f;
                d.dragCoefficient = isMol ? 1.55f : 1.15f;
                d.initialRotationDeviationDegrees = 180.f;
                d.spawnRatePerSecond = fireRates[t];
                d.billboardType = 2;
                d.spriteSheetMode = 1; // Plays all 32 frames: fire -> cracks -> solid soot
                d.randomFlipAxis = 1;
            }

            // LAYER 2: Ground / Wall Shockwave Dust Ring (air=0 -> Ground, air=1 -> Wall)
            {
                auto& slot = dustDescs[t][air];
                slot.minSz[0] = { 62.f * ts,  62.f * ts  };
                slot.minSz[1] = { 215.f * ts, 215.f * ts };
                slot.maxSz[0] = { 96.f * ts,  96.f * ts  };
                slot.maxSz[1] = { 315.f * ts, 315.f * ts };
                auto& d = slot.desc;
                d = {};
                d.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_PARTICLE_SYSTEM_EXT;
                d.maxNumParticles = 384; // strictly > dustRates[t]
                d.hideEmitter = true;
                d.useTurbulence = true;
                d.turbulenceFrequency = 0.85f;
                d.turbulenceForce = 24.f;
                d.minColor = d.maxColor = { kDustColor, 9 };
                d.minSize = { slot.minSz, 2 };
                d.maxSize = { slot.maxSz, 2 };
                d.minRotationSpeed = { kSmokeRotMin, 1 };
                d.maxRotationSpeed = { kSmokeRotMax, 1 };
                d.maxVelocity = { kMaxVel, 1 };
                d.minTimeToLive = 0.60f;
                d.maxTimeToLive = 1.12f;
                d.initialVelocityFromNormal = 820.f * ts;
                d.initialVelocityConeAngleDegrees = (air == 0) ? 88.f : 80.f;
                d.restrictVelocityZ = (air == 0);
                d.gravityForce = (air == 0) ? 18.f : -35.f;
                d.dragCoefficient = 1.85f;
                d.initialRotationDeviationDegrees = 180.f;
                d.spawnRatePerSecond = dustRates[t];
                d.billboardType = 2;
                d.spriteSheetMode = 1;
                d.randomFlipAxis = 1;
            }

            // LAYER 3: Towering Dark Black Smoke Plume
            {
                auto& slot = smokeDescs[t][air];
                const float smScale = ts * (isMol ? 0.90f : 1.08f);
                slot.minSz[0] = { 135.f * smScale, 135.f * smScale };
                slot.minSz[1] = { 430.f * smScale, 430.f * smScale };
                slot.maxSz[0] = { 205.f * smScale, 205.f * smScale };
                slot.maxSz[1] = { 620.f * smScale, 620.f * smScale };
                auto& d = slot.desc;
                d = {};
                d.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_PARTICLE_SYSTEM_EXT;
                d.maxNumParticles = 320; // strictly > smokeRates[t]
                d.hideEmitter = true;
                d.useTurbulence = true;
                d.turbulenceFrequency = 0.45f;
                d.turbulenceForce = 46.f;
                d.minColor = d.maxColor = { kSmokeColor, 9 };
                d.minSize = { slot.minSz, 2 };
                d.maxSize = { slot.maxSz, 2 };
                d.minRotationSpeed = { kSmokeRotMin, 1 };
                d.maxRotationSpeed = { kSmokeRotMax, 1 };
                d.maxVelocity = { kMaxVel, 1 };
                d.minTimeToLive = isMol ? 1.55f : 2.35f;
                d.maxTimeToLive = isMol ? 2.45f : 3.95f;
                d.initialVelocityFromNormal = 275.f * smScale;
                d.initialVelocityConeAngleDegrees = air ? 150.f : 40.f;
                d.gravityForce = 74.f;
                d.dragCoefficient = 0.52f;
                d.initialRotationDeviationDegrees = 180.f;
                d.spawnRatePerSecond = smokeRates[t];
                d.billboardType = 2;
                d.spriteSheetMode = 1;
                d.randomFlipAxis = 1;
            }

            // LAYER 4: Velocity-Aligned Bouncing Sparks
            {
                auto& slot = sparksDescs[t][air];
                slot.minSz[0] = { 5.f, 13.f };
                slot.minSz[1] = { 2.f, 4.f  };
                slot.maxSz[0] = { 9.f, 24.f };
                slot.maxSz[1] = { 3.f, 6.f  };
                auto& d = slot.desc;
                d = {};
                d.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_PARTICLE_SYSTEM_EXT;
                d.maxNumParticles = 640; // strictly > sparkRates[t]
                d.hideEmitter = true;
                d.alignParticlesToVelocity = true;
                d.enableMotionTrail = true;
                d.motionTrailMultiplier = 2.0f;
                d.enableCollisionDetection = true;
                d.collisionThickness = 8.f;
                d.collisionRestitution = 0.45f;
                d.minColor = d.maxColor = { kSparkColor, 9 };
                d.minSize = { slot.minSz, 2 };
                d.maxSize = { slot.maxSz, 2 };
                d.maxVelocity = { kMaxVel, 1 };
                d.minTimeToLive = 0.44f;
                d.maxTimeToLive = 1.08f;
                d.initialVelocityFromNormal = isMol ? (520.f * sc) : (1080.f * ts);
                d.initialVelocityConeAngleDegrees = air ? 180.f : 82.f;
                d.gravityForce = -981.f;
                d.dragCoefficient = 0.35f;
                d.spawnRatePerSecond = sparkRates[t];
                d.billboardType = 2;
                d.spriteSheetMode = 1;
                d.randomFlipAxis = 1;
            }

            // LAYER 5: Tumbling Bouncing Debris Shrapnel
            {
                auto& slot = debrisDescs[t][air];
                slot.minSz[0] = { 12.f * ts, 12.f * ts };
                slot.minSz[1] = { 10.f * ts, 10.f * ts };
                slot.maxSz[0] = { 25.f * ts, 25.f * ts };
                slot.maxSz[1] = { 21.f * ts, 21.f * ts };
                auto& d = slot.desc;
                d = {};
                d.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_PARTICLE_SYSTEM_EXT;
                d.maxNumParticles = 448; // strictly > debrisRates[t]
                d.hideEmitter = true;
                d.enableCollisionDetection = true;
                d.collisionThickness = 10.f;
                d.collisionRestitution = 0.32f;
                d.minColor = d.maxColor = { kDebrisColor, 9 };
                d.minSize = { slot.minSz, 2 };
                d.maxSize = { slot.maxSz, 2 };
                d.minRotationSpeed = { kDebrisRotMin, 1 };
                d.maxRotationSpeed = { kDebrisRotMax, 1 };
                d.maxVelocity = { kMaxVel, 1 };
                d.minTimeToLive = 0.80f;
                d.maxTimeToLive = 1.68f;
                d.initialVelocityFromNormal = 860.f * ts;
                d.initialVelocityConeAngleDegrees = air ? 180.f : 72.f;
                d.gravityForce = -981.f;
                d.dragCoefficient = 0.18f;
                d.initialRotationDeviationDegrees = 180.f;
                d.spawnRatePerSecond = debrisRates[t];
                d.billboardType = 2;
                d.spriteSheetMode = 2; // Random fixed chunk from 4x4 sheet
                d.randomFlipAxis = 1;
            }
        }

        // LAYER 6: Slow Turbulent Rising Embers
        {
            auto& slot = embersDescs[t];
            slot.minSz[0] = { 7.f, 7.f };
            slot.minSz[1] = { 2.f, 2.f };
            slot.maxSz[0] = { 14.f, 14.f };
            slot.maxSz[1] = { 4.f, 4.f };
            auto& d = slot.desc;
            d = {};
            d.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_PARTICLE_SYSTEM_EXT;
            d.maxNumParticles = 192; // strictly > emberRates[t]
            d.hideEmitter = true;
            d.useTurbulence = true;
            d.turbulenceFrequency = 0.95f;
            d.turbulenceForce = 65.f;
            d.minColor = d.maxColor = { kEmberColor, 9 };
            d.minSize = { slot.minSz, 2 };
            d.maxSize = { slot.maxSz, 2 };
            d.maxVelocity = { kMaxVel, 1 };
            d.minTimeToLive = 1.40f;
            d.maxTimeToLive = 2.65f;
            d.initialVelocityFromNormal = 155.f * ts;
            d.initialVelocityConeAngleDegrees = 65.f;
            d.gravityForce = 42.f;
            d.dragCoefficient = 0.60f;
            d.initialRotationDeviationDegrees = 180.f;
            d.spawnRatePerSecond = emberRates[t];
            d.billboardType = 2;
            d.spriteSheetMode = 2;
            d.randomFlipAxis = 1;
        }
    }

    // Water Geyser Column & Foam Burst
    {
        waterColDesc.minSz[0] = { 115.f * sc, 155.f * sc };
        waterColDesc.minSz[1] = { 265.f * sc, 315.f * sc };
        waterColDesc.maxSz[0] = { 160.f * sc, 215.f * sc };
        waterColDesc.maxSz[1] = { 365.f * sc, 425.f * sc };
        auto& d = waterColDesc.desc;
        d = {};
        d.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_PARTICLE_SYSTEM_EXT;
        d.maxNumParticles = 384; // strictly > 260
        d.hideEmitter = true;
        d.minColor = d.maxColor = { kWaterColor, 9 };
        d.minSize = { waterColDesc.minSz, 2 };
        d.maxSize = { waterColDesc.maxSz, 2 };
        d.maxVelocity = { kMaxVel, 1 };
        d.minTimeToLive = 0.95f;
        d.maxTimeToLive = 1.75f;
        d.initialVelocityFromNormal = 1480.f * sc;
        d.initialVelocityConeAngleDegrees = 22.f;
        d.gravityForce = -981.f;
        d.dragCoefficient = 0.14f;
        d.initialRotationDeviationDegrees = 180.f;
        d.spawnRatePerSecond = 260.f;
        d.billboardType = 2;
        d.spriteSheetMode = 1;
        d.randomFlipAxis = 1;
    }
    {
        waterFoamDesc.minSz[0] = { 90.f * sc,  90.f * sc  };
        waterFoamDesc.minSz[1] = { 260.f * sc, 260.f * sc };
        waterFoamDesc.maxSz[0] = { 130.f * sc, 130.f * sc };
        waterFoamDesc.maxSz[1] = { 360.f * sc, 360.f * sc };
        auto& d = waterFoamDesc.desc;
        d = {};
        d.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_PARTICLE_SYSTEM_EXT;
        d.maxNumParticles = 256; // strictly > 180
        d.hideEmitter = true;
        d.minColor = d.maxColor = { kWaterColor, 9 };
        d.minSize = { waterFoamDesc.minSz, 2 };
        d.maxSize = { waterFoamDesc.maxSz, 2 };
        d.maxVelocity = { kMaxVel, 1 };
        d.minTimeToLive = 0.70f;
        d.maxTimeToLive = 1.25f;
        d.initialVelocityFromNormal = 720.f * sc;
        d.initialVelocityConeAngleDegrees = 84.f;
        d.restrictVelocityZ = true;
        d.gravityForce = -80.f;
        d.dragCoefficient = 1.4f;
        d.initialRotationDeviationDegrees = 180.f;
        d.spawnRatePerSecond = 180.f;
        d.billboardType = 2;
        d.spriteSheetMode = 1;
        d.randomFlipAxis = 1;
    }
}

inline bool BuildAssets() {
    if (assetsReady) return true;
    if (!cfg.enabled || !installed || assetsFailed || !vehremix::IsReady()) return false;

    static const auto texFireball  = engineparticles::Path(L"VCRTXRemix\\Textures\\vc_explosion.dds");
    static const auto texFireEmiss = engineparticles::Path(L"VCRTXRemix\\Textures\\vc_explosion_emissive.dds");
    static const auto texSmoke     = engineparticles::Path(L"VCRTXRemix\\Textures\\vc_engine_smoke.dds");
    static const auto texSparks    = engineparticles::Path(L"VCRTXRemix\\Textures\\vc_sparks.dds");
    static const auto texDebris    = engineparticles::Path(L"VCRTXRemix\\Textures\\vc_explosion_debris.dds");
    static const auto texEmbers    = engineparticles::Path(L"VCRTXRemix\\Textures\\vc_explosion_embers.dds");
    static const auto texFlash     = engineparticles::Path(L"VCRTXRemix\\Textures\\vc_explosion_flash.dds");
    static const auto texWater     = engineparticles::Path(L"VCRTXRemix\\Textures\\vc_water_splash.dds");

    auto exists = [](const std::wstring& p) {
        return !p.empty() && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
    };
    if (!exists(texFireball) || !exists(texSmoke)) {
        assetsFailed = true;
        engineparticles::Log("GtaVExplosions: core explosion textures missing; falling back to legacy.");
        return false;
    }
    const std::wstring& fireEmissPath = exists(texFireEmiss) ? texFireEmiss : texFireball;
    const std::wstring& debrisPath    = exists(texDebris) ? texDebris : engineparticles::Path(L"VCRTXRemix\\Textures\\vc_debris.dds");
    const std::wstring& embersPath    = exists(texEmbers) ? texEmbers : texSparks;
    const std::wstring& flashPath     = exists(texFlash)  ? texFlash  : texFireball;

    auto makeMat = [](uint64_t hash, const std::wstring& albedo, const std::wstring* emissive,
                      float emissiveIntensity, remixapi_Float3D emissiveCol,
                      uint8_t blendType, uint8_t cols, uint8_t rows, uint8_t fps) -> remixapi_MaterialHandle {
        remixapi_MaterialInfoOpaqueEXT o{};
        o.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
        o.albedoConstant = { 1.f, 1.f, 1.f };
        o.opacityConstant = 1.f;
        o.roughnessConstant = 1.f;
        o.useDrawCallAlphaState = false;
        o.blendType_hasvalue = true;
        o.blendType_value = blendType;
        o.alphaTestType = 7; // kAlways
        remixapi_MaterialInfo m{};
        m.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;
        m.pNext = &o;
        m.hash = hash;
        m.albedoTexture = albedo.c_str();
        if (emissive && emissiveIntensity > 0.f) {
            m.emissiveTexture = emissive->c_str();
            m.emissiveIntensity = emissiveIntensity;
            m.emissiveColorConstant = emissiveCol;
        }
        m.spriteSheetCol = cols;
        m.spriteSheetRow = rows;
        m.spriteSheetFps = fps;
        return vehremix::CreateMaterial(&m);
    };

    if (exists(flashPath)) {
        flashMaterial = makeMat(0x5643475645464C00ULL, flashPath, &flashPath,
            cfg.flashEmissive, { 1.f, 0.72f, 0.34f }, 1, 1, 1, 1);
        if (flashMaterial) {
            for (unsigned b = 0; b < kFlashBuckets; ++b) {
                const float a = float(b + 1) / float(kFlashBuckets);
                const uint32_t alphaByte = uint32_t((std::min)(255.f, (std::max)(1.f, a * 255.f)));
                const uint32_t rgba = (alphaByte << 24) | 0x00FFFFFFu;
                flashMeshes[b] = BuildUnitQuadMesh(0x5643475645464D00ULL + b, flashMaterial, 1.0f, rgba, false);
            }
        }
    }

    layerRes[kLayerFireball].material = makeMat(
        0x56434756454D0001ULL, texFireball, &fireEmissPath,
        cfg.fireballEmissive, { 1.f, 0.62f, 0.24f },
        exists(texFireEmiss) ? 0 : 1, 8, 4, 24);

    layerRes[kLayerDustRing].material = makeMat(
        0x56434756454D0002ULL, texSmoke, nullptr, 0.f, { 0, 0, 0 }, 0, 6, 6, 18);

    layerRes[kLayerSmoke].material = makeMat(
        0x56434756454D0003ULL, texSmoke, nullptr, 0.f, { 0, 0, 0 }, 0, 6, 6, 16);

    if (exists(texSparks)) {
        layerRes[kLayerSparks].material = makeMat(
            0x56434756454D0004ULL, texSparks, &texSparks, 18.f, { 1.f, 0.72f, 0.28f }, 1, 2, 2, 18);
    }

    if (exists(debrisPath)) {
        const uint8_t side = exists(texDebris) ? 4 : 1;
        layerRes[kLayerDebris].material = makeMat(
            0x56434756454D0005ULL, debrisPath, nullptr, 0.f, { 0, 0, 0 }, 0, side, side, 1);
    }

    if (exists(embersPath)) {
        layerRes[kLayerEmbers].material = makeMat(
            0x56434756454D0006ULL, embersPath, &embersPath, 14.f, { 1.f, 0.64f, 0.20f }, 1, 2, 2, 12);
    }

    if (exists(texWater)) {
        layerRes[kLayerWaterCol].material = makeMat(
            0x56434756454D0007ULL, texWater, nullptr, 0.f, { 0, 0, 0 }, 0, 2, 2, 16);
    }

    if (!layerRes[kLayerFireball].material || !layerRes[kLayerSmoke].material) {
        assetsFailed = true;
        engineparticles::Log("GtaVExplosions: failed to create core explosion materials.");
        return false;
    }

    for (unsigned L = 0; L < kParticleLayerCount; ++L) {
        if (!layerRes[L].material) continue;
        const bool isRing = (L == kLayerDustRing);
        const float halfM = (L == kLayerFireball) ? 0.35f : (L == kLayerSmoke) ? 0.45f : 0.14f;
        const uint64_t mhash = 0x5643475645500000ULL | uint64_t(L);
        layerRes[L].emitterMesh = BuildUnitQuadMesh(mhash, layerRes[L].material, halfM, 0xffffffffu, isRing);
    }

    BuildParticleDescs();
    assetsReady = true;
    engineparticles::Log("GtaVExplosions: 6-layer GPU explosion + blackbody RTX Sphere Light assets ready.");
    return true;
}

inline void BuildBasisFromNormal(const CVector& normal, const CVector& pos, remixapi_Transform& outT) {
    const float h = std::sqrt(normal.x * normal.x + normal.y * normal.y);
    const float rx = (h > 1e-4f) ? (-normal.y / h) : 1.f;
    const float ry = (h > 1e-4f) ? ( normal.x / h) : 0.f;
    outT.matrix[0][0] = rx;                     outT.matrix[0][1] = -normal.z * ry;              outT.matrix[0][2] = normal.x; outT.matrix[0][3] = pos.x;
    outT.matrix[1][0] = ry;                     outT.matrix[1][1] =  normal.z * rx;              outT.matrix[1][2] = normal.y; outT.matrix[1][3] = pos.y;
    outT.matrix[2][0] = 0.f;                    outT.matrix[2][1] = normal.x * ry - normal.y * rx; outT.matrix[2][2] = normal.z; outT.matrix[2][3] = pos.z;
}

// Smooth GTA V ptxu_Light-style blackbody sphere light for every active blast
inline void SubmitLights() {
    if (!IsActive() || cfg.lightIntensity <= 0.001f || !Scene.m_pCamera) return;
    if (lastLightFrame == CTimer::m_FrameCounter) return;
    lastLightFrame = CTimer::m_FrameCounter;
    auto* frame = RwCameraGetFrame(Scene.m_pCamera);
    if (!frame) return;
    const auto& camPos = RwFrameGetLTM(frame)->pos;
    const float maxDistSq = cfg.maxDistance * cfg.maxDistance;
    const uint32_t now = uint32_t(CTimer::m_snTimeInMilliseconds);

    for (unsigned s = 0; s < kMaxSlots; ++s) {
        const auto& b = blasts[s];
        if (!b.active || !b.detonated) continue;
        const uint32_t ageMs = now - b.detonateMs;
        const bool isMolotovBlast = (b.type == kExpMolotov);
        const uint32_t lightLife = isMolotovBlast ? 780u : 1150u;
        if (ageMs >= lightLife) continue;

        const float dx = b.pos.x - camPos.x, dy = b.pos.y - camPos.y, dz = b.pos.z - camPos.z;
        if (dx * dx + dy * dy + dz * dz > maxDistSq) continue;

        const float t = float(ageMs) / float(lightLife);
        float env = 0.f;
        float cr = 255.f, cg = 210.f, cb = 120.f;
        if (t < 0.06f) {
            const float u = t / 0.06f;
            env = (0.65f + 0.35f * std::sin(u * 1.5708f)) * 1.25f;
            cr = 255.f; cg = 218.f - 48.f * u; cb = 135.f - 82.f * u;
        } else if (t < 0.38f) {
            const float u = (t - 0.06f) / 0.32f;
            const float flicker = 1.0f + 0.11f * std::sin(float(ageMs) * 0.055f + float(b.seed & 255u));
            env = (1.0f - 0.55f * u) * flicker;
            cr = 255.f; cg = 170.f - 95.f * u; cb = 53.f - 41.f * u;
        } else {
            const float u = (t - 0.38f) / 0.62f;
            const float flicker = 1.0f + 0.14f * std::sin(float(ageMs) * 0.042f + float(b.seed & 127u));
            env = 0.45f * (1.0f - u) * (1.0f - u) * flicker;
            cr = 240.f - 30.f * u; cg = 75.f - 48.f * u; cb = 12.f - 10.f * u;
        }

        if (b.isWater && !b.isBoat) env *= 0.35f;
        if (isMolotovBlast) env *= 0.62f;
        // Photometric flux scaling: RTX SphereLight emits power proportional to radiance * r^2.
        // Dividing by r^2 prevents large-radius fireballs from bleaching the asphalt pure white!
        const float sphereRadius = (0.95f + 0.85f * std::sqrt(t)) * b.scale;
        const float power = 26.0f * env * b.scale * b.fireMult * cfg.lightIntensity;
        const float radiance = power / (std::max)(0.25f, sphereRadius * sphereRadius);
        if (radiance <= 0.15f) continue;

        const CVector lpos = b.surfPos + b.surfNormal * (0.95f + 1.10f * t) * b.scale;
        vehremix::DrawSphereLight(nullptr, 0xE5000u + s,
            lpos.x, lpos.y, lpos.z,
            cr, cg, cb, 255.f,
            radiance, sphereRadius, 0.70f);
    }
}

inline void Render() {
    if (!cfg.enabled || !installed || CTimer::m_UserPause || CTimer::m_CodePause) return;
    if (!BuildAssets() || !Scene.m_pCamera) return;
    if (lastRenderFrame == CTimer::m_FrameCounter) return;
    lastRenderFrame = CTimer::m_FrameCounter;

    auto* frame = RwCameraGetFrame(Scene.m_pCamera);
    if (!frame) return;
    const auto& view = *RwFrameGetLTM(frame);
    const auto& camPos = view.pos;
    const float maxDistSq = cfg.maxDistance * cfg.maxDistance;
    const uint32_t now = uint32_t(CTimer::m_snTimeInMilliseconds);

    for (auto& b : blasts) {
        if (!b.active) continue;
        if (!b.detonated) {
            if (int32_t(now - b.detonateMs) >= 0) {
                b.detonated = true;
                ProbeBlastEnvironment(b);
            } else {
                continue;
            }
        }
        const uint32_t age = now - b.detonateMs;
        if (age > 4200u) {
            b.active = false;
            continue;
        }
        if (b.wantsSecondary && !b.secondarySpawned && age >= 210u) {
            b.secondarySpawned = true;
            uint32_t s = b.seed ^ 0x517CC1B7u;
            CVector secPos = b.pos;
            secPos.x += RandRange(s, -1.1f, 1.1f);
            secPos.y += RandRange(s, -1.1f, 1.1f);
            secPos.z += RandRange(s,  0.2f, 0.8f);
            TriggerBlast(secPos, b.type, 0, 0.72f, false);
        }
    }

    auto submitEmitter = [](ParticleLayer L, const CVector& origin, const CVector& normal,
                            const remixapi_InstanceInfoParticleSystemEXT& desc) {
        if (!layerRes[L].emitterMesh) return;
        remixapi_InstanceInfo inst{};
        inst.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
        inst.pNext = const_cast<remixapi_InstanceInfoParticleSystemEXT*>(&desc);
        inst.mesh = layerRes[L].emitterMesh;
        inst.doubleSided = true;
        BuildBasisFromNormal(normal, origin, inst.transform);
        vehremix::DrawInstance(&inst);
    };

    for (unsigned s = 0; s < kMaxSlots; ++s) {
        const auto& b = blasts[s];
        if (!b.active || !b.detonated) continue;
        const float dx = b.pos.x - camPos.x, dy = b.pos.y - camPos.y, dz = b.pos.z - camPos.z;
        if (dx * dx + dy * dy + dz * dz > maxDistSq) continue;

        const uint32_t age = now - b.detonateMs;
        const float sc = b.scale;
        const unsigned tIdx = unsigned(b.tier);
        const unsigned airIdx = b.isAir ? 1u : 0u;
        const bool isMolotovBlast = (b.type == kExpMolotov);

        // LAYER 0: Instant Starburst Blast Flash (0 .. 90ms; primary non-Molotov blasts only)
        if (!isMolotovBlast && !b.isSecondary && age < 90u && flashMaterial && cfg.flashEmissive > 0.1f) {
            const float ft = float(age) / 90.f;
            const float radiusM = (ft < 0.28f)
                ? (0.45f + (ft / 0.28f) * 1.90f) * sc
                : (2.35f - ((ft - 0.28f) / 0.72f) * 0.90f) * sc;
            const float alpha = (ft < 0.20f) ? 1.0f : std::pow(1.0f - (ft - 0.20f) / 0.80f, 2.0f);
            unsigned bucket = unsigned(alpha * float(kFlashBuckets - 1) + 0.5f);
            if (bucket >= kFlashBuckets) bucket = kFlashBuckets - 1;
            if (flashMeshes[bucket]) {
                const float rot = float(b.seed & 1023u) * 0.0061359f + ft * 0.45f;
                const float cs = std::cos(rot), sn = std::sin(rot);
                const CVector fpos = b.surfPos + b.surfNormal * (0.65f * sc);
                remixapi_InstanceInfo inst{};
                inst.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
                inst.mesh = flashMeshes[bucket];
                inst.doubleSided = true;
                inst.categoryFlags = REMIXAPI_INSTANCE_CATEGORY_BIT_PARTICLE | REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_MOTION_BLUR;
                inst.transform.matrix[0][0] = (view.right.x * cs + view.up.x * sn) * radiusM;
                inst.transform.matrix[1][0] = (view.right.y * cs + view.up.y * sn) * radiusM;
                inst.transform.matrix[2][0] = (view.right.z * cs + view.up.z * sn) * radiusM;
                inst.transform.matrix[0][1] = (-view.right.x * sn + view.up.x * cs) * radiusM;
                inst.transform.matrix[1][1] = (-view.right.y * sn + view.up.y * cs) * radiusM;
                inst.transform.matrix[2][1] = (-view.right.z * sn + view.up.z * cs) * radiusM;
                inst.transform.matrix[0][2] = view.at.x;
                inst.transform.matrix[1][2] = view.at.y;
                inst.transform.matrix[2][2] = view.at.z;
                inst.transform.matrix[0][3] = fpos.x;
                inst.transform.matrix[1][3] = fpos.y;
                inst.transform.matrix[2][3] = fpos.z;
                vehremix::DrawInstance(&inst);
            }
        }

        // WATER MODE: GTA V exp_water towering geyser + foam ring
        if (b.isWater && layerRes[kLayerWaterCol].emitterMesh) {
            if (age < 220u) {
                submitEmitter(kLayerWaterCol, b.surfPos, CVector(0.f, 0.f, 1.f), waterColDesc.desc);
            }
            if (!b.isBoat) {
                if (age < 170u) {
                    submitEmitter(kLayerDustRing, b.surfPos, CVector(0.f, 0.f, 1.f), waterFoamDesc.desc);
                }
                continue;
            }
        }

        // LAYER 1: Alpha-Soot + Luminance-Gated HDR Fireball (0 .. 220ms)
        if (age < (isMolotovBlast ? 220u : 210u)) {
            const CVector origin = b.surfPos + b.surfNormal * (0.42f * sc);
            submitEmitter(kLayerFireball, origin, b.surfNormal, fireballDescs[tIdx][airIdx].desc);
        }

        // LAYER 2: Ground / Wall Shockwave Dust Ring (0 .. 150ms)
        if (!isMolotovBlast && age < 150u && cfg.dustRing && !b.isAir && !b.isWater) {
            const CVector origin = b.surfPos + b.surfNormal * 0.24f;
            submitEmitter(kLayerDustRing, origin, b.surfNormal, dustDescs[tIdx][b.isGround ? 0u : 1u].desc);
        }

        // LAYER 3: Towering Dark Black Smoke Plume (85 .. 920ms)
        if (age >= 85u && age < (isMolotovBlast ? 940u : 860u)) {
            const CVector origin = b.surfPos + b.surfNormal * (0.90f * sc);
            submitEmitter(kLayerSmoke, origin, b.surfNormal, smokeDescs[tIdx][airIdx].desc);
        }

        // LAYER 4: Velocity-Aligned Bouncing Molten Sparks (0 .. 135ms)
        if (age < (isMolotovBlast ? 135u : 115u)) {
            const CVector origin = b.surfPos + b.surfNormal * 0.35f;
            submitEmitter(kLayerSparks, origin, b.surfNormal, sparksDescs[tIdx][airIdx].desc);
        }

        // LAYER 5: Tumbling Bouncing Blast Debris Shrapnel (0 .. 95ms)
        if (!isMolotovBlast && age < 95u && cfg.debris && !b.isWater) {
            const CVector origin = b.surfPos + b.surfNormal * 0.35f;
            submitEmitter(kLayerDebris, origin, b.surfNormal, debrisDescs[tIdx][airIdx].desc);
        }

        // LAYER 6: Slow Turbulent Rising Embers (120 .. 820ms)
        if (age >= 120u && age < (isMolotovBlast ? 820u : 720u) && !b.isWater) {
            const CVector origin = b.surfPos + b.surfNormal * (0.75f * sc);
            submitEmitter(kLayerEmbers, origin, b.surfNormal, embersDescs[tIdx].desc);
        }
    }

    SubmitLights();
}

inline void Install(HMODULE mh) {
    static bool attempted = false;
    if (attempted) return;
    attempted = true;
    LoadConfig();
    if (!cfg.enabled && !cfg.molotovSkyFix) return;

    if (cfg.molotovSkyFix) {
        ApplyMolotovOffsetPatches();
    }

    if (!mh) return;
    auto create = reinterpret_cast<int(WINAPI*)(void*, void*, void**)>(GetProcAddress(mh, "MH_CreateHook"));
    auto enable = reinterpret_cast<int(WINAPI*)(void*)>(GetProcAddress(mh, "MH_EnableHook"));
    if (!create || !enable) return;

    // Retail VC 1.0 signatures verified against gta-vc.exe.
    // Accept either the unmodified entry OR an existing hook (0xE9 rel32 JMP / FF 25 / 68..C3)
    // installed by another ASI, as long as the untouched interior body matches.
    // Note: in CExplosion::Update (0x5C4BA0), +15 is `mov ebp, gaExplosion` (BD <ptr>) which
    // limit adjusters may relocate, so verify invariant bytes at +20..+31 instead!
    const unsigned char addHead[] = { 0xA1, 0x08, 0x17, 0x78, 0x00, 0x53, 0x56, 0x57, 0x55 };
    const unsigned char addBody[] = { 0x89, 0x44, 0x24, 0x3C, 0xA1, 0xFC, 0xCF, 0x69, 0x00 };
    const unsigned char updHead[] = { 0x53, 0x56, 0x57, 0x55, 0xA1, 0x0C, 0x17, 0x78, 0x00 };
    const unsigned char updBody[] = { 0x89, 0x44, 0x24, 0x3C, 0xC7, 0x44, 0x24, 0x18, 0x00, 0x00, 0x00, 0x00 };

    const auto matchEntryOrHook = [](uintptr_t addr, const unsigned char* head, size_t headLen,
                                     size_t bodyOff, const unsigned char* body, size_t bodyLen,
                                     bool& outPreHooked) -> bool {
        const auto* p = reinterpret_cast<const unsigned char*>(addr);
        const bool exact = (memcmp(p, head, headLen) == 0);
        const bool jmpHook = (p[0] == 0xE9) || (p[0] == 0xFF && p[1] == 0x25) || (p[0] == 0x68 && p[5] == 0xC3);
        outPreHooked = !exact && jmpHook;
        return (exact || jmpHook) && (memcmp(p + bodyOff, body, bodyLen) == 0);
    };

    bool preAdd = false, preUpd = false;
    const bool okAdd = matchEntryOrHook(kAddExplosionAddr, addHead, sizeof(addHead), 15, addBody, sizeof(addBody), preAdd);
    const bool okUpd = matchEntryOrHook(kUpdateExplosionAddr, updHead, sizeof(updHead), 20, updBody, sizeof(updBody), preUpd)
                    || (molotovPatchApplied && (*reinterpret_cast<const unsigned char*>(kUpdateExplosionAddr) == 0x53 || *reinterpret_cast<const unsigned char*>(kUpdateExplosionAddr) == 0xE9));
    if (!okAdd || !okUpd) {
        const auto* pa = reinterpret_cast<const unsigned char*>(kAddExplosionAddr);
        const auto* pu = reinterpret_cast<const unsigned char*>(kUpdateExplosionAddr);
        char msg[256];
        snprintf(msg, sizeof(msg),
            "GtaVExplosions: CExplosion signature mismatch (ok=%d/%d add=%02X%02X%02X%02X%02X upd=%02X%02X%02X%02X%02X upd15=%02X%02X%02X%02X%02X); hooks not installed.",
            int(okAdd), int(okUpd),
            pa[0], pa[1], pa[2], pa[3], pa[4],
            pu[0], pu[1], pu[2], pu[3], pu[4],
            pu[15], pu[16], pu[17], pu[18], pu[19]);
        engineparticles::Log(msg);
        return;
    }

    // Read runtime gaExplosion pointer if Update+15 still holds `mov ebp, imm32` (0xBD)
    const auto* pu = reinterpret_cast<const unsigned char*>(kUpdateExplosionAddr);
    if (pu[15] == 0xBD) {
        uint32_t ptr = 0;
        memcpy(&ptr, pu + 16, 4);
        if (ptr >= 0x00400000u) runtimeExplosionArrayAddr = ptr;
    }

    const int ca = create((void*)kAddExplosionAddr, (void*)&HookedAddExplosion, (void**)&originalAddExplosion);
    const int cu = create((void*)kUpdateExplosionAddr, (void*)&HookedExplosionUpdate, (void**)&originalExplosionUpdate);
    const int ea = (ca == 0) ? enable((void*)kAddExplosionAddr) : ca;
    const int eu = (cu == 0) ? enable((void*)kUpdateExplosionAddr) : cu;
    installed = (ca == 0 && cu == 0 && ea == 0 && eu == 0);
    char msg[256];
    if (installed) {
        snprintf(msg, sizeof(msg),
            "GtaVExplosions: CExplosion::AddExplosion + CExplosion::Update hooks installed (preAdd=%d preUpd=%d upd15=%02X gaExp=0x%08X).",
            int(preAdd), int(preUpd), pu[15], unsigned(runtimeExplosionArrayAddr));
    } else {
        snprintf(msg, sizeof(msg),
            "GtaVExplosions: MinHook failed (create=%d/%d enable=%d/%d); legacy fallback retained.",
            ca, cu, ea, eu);
    }
    engineparticles::Log(msg);
}

} // namespace gtavexplosions

extern "C" __declspec(dllexport) int __cdecl VCRTX_GtaVExplosionsActiveV1() {
    return gtavexplosions::IsActive() ? 1 : 0;
}
