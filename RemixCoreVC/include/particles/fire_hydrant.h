#pragma once
#include "CoreIni.h"
#include "particle_effect_settings.h"
#include "CTimer.h"
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

// GTA V-inspired 3-layer GPU fire hydrant water jet rendered via RTX Remix's
// native GPU particle system (remixapi_InstanceInfoParticleSystemEXT):
//   Layer 0 (FireHydrantJet)   : Velocity-aligned pressurized core column (vc_hydrant_jet.dds)
//   Layer 1 (FireHydrantSplash): Apex crown breakup + gravity droplets with GPU collision bounce (vc_water_splash.dds)
//   Layer 2 (FireHydrantMist)  : Nozzle spray mist & base haze (vc_hydrant_mist.dds)
//
// Reads active POBJECT_FIRE_HYDRANT nodes directly from CParticleObject::pCloseListHead
// so the water jet works at ALL distances (fixing vanilla VC's 5m camera cutoff bug),
// preserves vanilla CAudioHydrant audio, and suppresses vanilla PARTICLE_WATER_HYDRANT's
// broken 2D screen-space CMBlur::AddRenderFx(FXTYPE_SPLASH1) quads.
namespace firehydrant {

constexpr unsigned kLayerCount = 3;
constexpr unsigned kMaxSlots = 4; // Independent persistent GPU particle pools for simultaneous hydrants
constexpr int32_t kPObjectFireHydrant = 5;    // Verified in retail VC 1.0 switch table @ 0x691990
constexpr uint16_t kStateUpdateClose = 1;     // POBJECTSTATE_UPDATE_CLOSE
constexpr uintptr_t kCloseListHeadAddr = 0x009B48AC; // Verified from CParticleObject::UpdateAll @ 0x4E8300

// Retail VC 1.0 CParticleObject::UpdateClose POBJECT_FIRE_HYDRANT AddParticle return sites:
// First 4 push PARTICLE_CAR_SPLASH (46 = 0x2E), 5th pushes m_ParticleType (PARTICLE_WATER_HYDRANT = 49 = 0x31).
constexpr uintptr_t kHydrantNativeCalls[5] = {
    0x004E756B, 0x004E76A1, 0x004E77D7, 0x004E78FA, 0x004E7936
};

struct LayerAsset {
    particlecfg::Curves configuredCurves;
    remixapi_MaterialHandle material{};
    std::array<remixapi_MeshHandle, kMaxSlots> slotMeshes{};
    remixapi_InstanceInfoParticleSystemEXT desc{};
    remixapi_Float4D color[9]{};
    remixapi_Float2D minSize[2]{};
    remixapi_Float2D maxSize[2]{};
    remixapi_Float3D velocity[1]{{-1.f, -1.f, -1.f}};
    float range = 75.f;
};

struct HydrantSlot {
    const void* owner = nullptr;
    uint32_t lastSeenFrame = 0;
};

inline bool enabled = true;
inline bool sitesVerified = false;
inline bool assetsReady = false;
inline bool assetsFailed = false;
inline float nozzleOffsetZ = 0.10f;
inline float rangeLimit = 75.0f;
inline float taperMs = 1200.0f;
inline uint32_t activeCount = 0;
inline uint32_t suppressedNativeCount = 0;
inline std::array<LayerAsset, kLayerCount> layers{};
inline std::array<HydrantSlot, kMaxSlots> slots{};

inline void LoadConfig() {
    static bool loaded = false;
    if (loaded) return;
    loaded = true;
    const auto anchorIni = engineparticles::Path(L"VCRTXRemix\\ParticleAnchors.ini");
    const bool anchorEnabled = coreini::readIntW(L"EngineParticles", L"FireHydrant", 1, anchorIni.c_str()) != 0;
    const auto& ini = particlecfg::settings();
    enabled = anchorEnabled && ini.boolean("FireHydrantJet", "Enabled", true);
    nozzleOffsetZ = ini.value("FireHydrantJet", "NozzleOffsetZ", 0.10f, -0.5f, 2.0f);
    rangeLimit = ini.value("FireHydrantJet", "Distance", 75.0f, 15.0f, 200.0f);
    taperMs = ini.value("FireHydrantJet", "TaperMs", 1200.0f, 0.0f, 5000.0f);
}

inline bool VerifyRetailSites() {
    // Verify CParticleObject::UpdateAll loads pCloseListHead from 0x009B48AC:
    //   0x4E8300: 8b 0d ac 48 9b 00  (mov ecx, [0x009B48AC])
    const unsigned char updateAllSig[] = {0x8b, 0x0d, 0xac, 0x48, 0x9b, 0x00, 0x53, 0x56, 0x57, 0x55};
    if (memcmp((void*)0x004E8300, updateAllSig, sizeof(updateAllSig)) != 0) {
        return false;
    }
    // Verify all 5 AddParticle calls inside UpdateClose's POBJECT_FIRE_HYDRANT case.
    for (unsigned i = 0; i < 5; ++i) {
        const uintptr_t ret = kHydrantNativeCalls[i];
        const auto* callSite = reinterpret_cast<const unsigned char*>(ret - 5);
        int disp = 0;
        memcpy(&disp, callSite + 1, 4);
        if (callSite[0] != 0xE8 || uintptr_t(ret + disp) != 0x00563CC0) return false;
        if (i < 4) {
            const auto* pushType = reinterpret_cast<const unsigned char*>(ret - 7);
            if (pushType[0] != 0x6A || pushType[1] != 0x2E) return false; // push 46 (PARTICLE_CAR_SPLASH)
        } else {
            const auto* loadType = reinterpret_cast<const unsigned char*>(ret - 10);
            // 8b 43 5c 51 50 (mov eax, [ebx+0x5c]; push ecx; push eax)
            if (loadType[0] != 0x8B || loadType[1] != 0x43 || loadType[2] != 0x5C) return false;
        }
    }
    return true;
}

inline bool BuildAssets() {
    if (assetsReady) return true;
    if (assetsFailed || !vehremix::IsReady()) return false;

    static const auto jetTex = engineparticles::Path(L"VCRTXRemix\\Textures\\vc_hydrant_jet.dds");
    static const auto splashTex = engineparticles::Path(L"VCRTXRemix\\Textures\\vc_water_splash.dds");
    static const auto mistTex = engineparticles::Path(L"VCRTXRemix\\Textures\\vc_hydrant_mist.dds");

    // Fall back gracefully to vc_water_splash.dds if optional jet/mist textures are missing.
    if (splashTex.empty() || GetFileAttributesW(splashTex.c_str()) == INVALID_FILE_ATTRIBUTES) {
        assetsFailed = true;
        engineparticles::Log("FireHydrant: missing vc_water_splash.dds; native hydrant retained.");
        return false;
    }
    const wchar_t* layerTex[kLayerCount] = {
        (!jetTex.empty() && GetFileAttributesW(jetTex.c_str()) != INVALID_FILE_ATTRIBUTES) ? jetTex.c_str() : splashTex.c_str(),
        splashTex.c_str(),
        (!mistTex.empty() && GetFileAttributesW(mistTex.c_str()) != INVALID_FILE_ATTRIBUTES) ? mistTex.c_str() : splashTex.c_str(),
    };
    const char* sections[kLayerCount] = {"FireHydrantJet", "FireHydrantSplash", "FireHydrantMist"};
    const auto& ini = particlecfg::settings();

    for (unsigned layer = 0; layer < kLayerCount; ++layer) {
        auto& asset = layers[layer];
        const char* section = sections[layer];
        asset.range = ini.value(section, "Distance", rangeLimit, 15.f, 200.f);

        if (!asset.material) {
            remixapi_MaterialInfoOpaqueEXT opaque{};
            opaque.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
            opaque.albedoConstant = {1.f, 1.f, 1.f};
            opaque.opacityConstant = 1.f;
            opaque.roughnessConstant = 0.65f;
            opaque.useDrawCallAlphaState = false;
            opaque.blendType_hasvalue = true;
            opaque.blendType_value = 0; // Alpha-blended sunlit water & mist
            opaque.alphaTestType = 7;   // AlphaTestType::kAlways

            remixapi_MaterialInfo mat{};
            mat.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;
            mat.pNext = &opaque;
            mat.hash = 0x564348594D000000ULL + layer;
            mat.albedoTexture = layerTex[layer];
            mat.spriteSheetCol = 2;
            mat.spriteSheetRow = 2;
            mat.spriteSheetFps = 0;
            particlecfg::material(ini, section, mat, opaque, layerTex[layer], false);

            asset.material = vehremix::CreateMaterial(&mat);
            if (!asset.material) return false;
        }

        // Small emitter quad (12cm across for core jet, 18cm for crown splash, 30cm for base mist).
        const float halfExtent = layer == 0 ? 0.06f : layer == 1 ? 0.09f : 0.16f;
        for (unsigned slot = 0; slot < kMaxSlots; ++slot) {
            if (asset.slotMeshes[slot]) continue;
            remixapi_HardcodedVertex vertices[4]{};
            for (int i = 0; i < 4; ++i) {
                vertices[i].position[0] = (i & 1) ? halfExtent : -halfExtent;
                vertices[i].position[1] = (i & 2) ? halfExtent : -halfExtent;
                vertices[i].normal[2] = 1.f;
                vertices[i].texcoord[0] = (i & 1) ? 1.f : 0.f;
                vertices[i].texcoord[1] = (i & 2) ? 1.f : 0.f;
                vertices[i].color = 0xffffffff;
            }
            static const uint32_t indices[6] = {0, 1, 2, 2, 1, 3};
            remixapi_MeshInfoSurfaceTriangles surf{};
            surf.vertices_values = vertices;
            surf.vertices_count = 4;
            surf.indices_values = indices;
            surf.indices_count = 6;
            surf.material = asset.material;

            remixapi_MeshInfo mesh{};
            mesh.sType = REMIXAPI_STRUCT_TYPE_MESH_INFO;
            mesh.hash = 0x5643485947000000ULL + uint64_t(layer) * 16ULL + slot;
            mesh.surfaces_values = &surf;
            mesh.surfaces_count = 1;
            asset.slotMeshes[slot] = vehremix::CreateMesh(&mesh);
            if (!asset.slotMeshes[slot]) return false;
        }

        auto& d = asset.desc;
        d = {};
        d.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_PARTICLE_SYSTEM_EXT;
        d.hideEmitter = true;
        d.billboardType = 2;    // FaceCamera_Position
        d.spriteSheetMode = 2;  // OverrideMaterial_Random (each particle picks 1 of 4 atlas cells)
        d.maxVelocity = {asset.velocity, 1};

        if (layer == 0) {
            // Layer 0: High-pressure vertical core water column (velocity-aligned stretched jets).
            constexpr float alpha[9] = {0.f, .78f, .92f, .86f, .72f, .52f, .30f, .12f, 0.f};
            for (int i = 0; i < 9; ++i) asset.color[i] = {.93f, .97f, 1.f, alpha[i] * .74f};
            asset.minSize[0] = {26.f, 64.f};  asset.minSize[1] = {64.f, 140.f};
            asset.maxSize[0] = {36.f, 86.f};  asset.maxSize[1] = {88.f, 185.f};
            d.maxNumParticles = 450;
            d.spawnRatePerSecond = 175.f;
            d.minTimeToLive = 0.72f;
            d.maxTimeToLive = 1.08f;
            d.initialVelocityFromNormal = 1150.f; // ~11.5 m/s -> ~6.5m peak column height
            d.initialVelocityConeAngleDegrees = 4.5f;
            d.gravityForce = -981.f;
            d.dragCoefficient = 0.04f;
            d.alignParticlesToVelocity = true;
            d.initialRotationDeviationDegrees = 0.f;
            d.randomFlipAxis = 1; // Horizontal flip preserves upward spray direction
        } else if (layer == 1) {
            // Layer 1: Crown breakup & gravity-arcing splash droplets with GPU surface bounce.
            constexpr float alpha[9] = {0.f, .62f, .88f, .95f, .84f, .66f, .44f, .20f, 0.f};
            for (int i = 0; i < 9; ++i) asset.color[i] = {.92f, .97f, 1.f, alpha[i] * .62f};
            asset.minSize[0] = {30.f, 30.f};  asset.minSize[1] = {125.f, 125.f};
            asset.maxSize[0] = {44.f, 44.f};  asset.maxSize[1] = {175.f, 175.f};
            d.maxNumParticles = 512;
            d.spawnRatePerSecond = 135.f;
            d.minTimeToLive = 1.65f;
            d.maxTimeToLive = 2.45f;
            d.initialVelocityFromNormal = 1080.f;
            d.initialVelocityConeAngleDegrees = 13.5f;
            d.gravityForce = -981.f;
            d.dragCoefficient = 0.08f;
            d.useTurbulence = true;
            d.turbulenceFrequency = 0.85f;
            d.turbulenceForce = 18.f;
            d.enableCollisionDetection = true;
            d.collisionMode = 0; // Bounce off streets, curbs, and cars
            d.collisionThickness = 8.f;
            d.collisionRestitution = 0.22f;
            d.initialRotationDeviationDegrees = 180.f;
            d.randomFlipAxis = 3;
        } else {
            // Layer 2: Pressurized base spray cloud & backlit water mist.
            constexpr float alpha[9] = {0.f, .55f, .85f, .90f, .74f, .52f, .32f, .14f, 0.f};
            for (int i = 0; i < 9; ++i) asset.color[i] = {.94f, .97f, 1.f, alpha[i] * .28f};
            asset.minSize[0] = {48.f, 48.f};  asset.minSize[1] = {195.f, 195.f};
            asset.maxSize[0] = {72.f, 72.f};  asset.maxSize[1] = {265.f, 265.f};
            d.maxNumParticles = 240;
            d.spawnRatePerSecond = 55.f;
            d.minTimeToLive = 0.65f;
            d.maxTimeToLive = 1.35f;
            d.initialVelocityFromNormal = 320.f;
            d.initialVelocityConeAngleDegrees = 38.f;
            d.gravityForce = -220.f;
            d.dragCoefficient = 0.45f;
            d.useTurbulence = true;
            d.turbulenceFrequency = 0.55f;
            d.turbulenceForce = 14.f;
            d.initialRotationDeviationDegrees = 180.f;
            d.randomFlipAxis = 3;
        }

        d.minColor = d.maxColor = {asset.color, 9};
        d.minSize = {asset.minSize, 2};
        d.maxSize = {asset.maxSize, 2};
        particlecfg::particle(ini, section, d, asset.configuredCurves);
    }

    particlecfg::report();
    assetsReady = true;
    engineparticles::Log("FireHydrant: 3-layer GPU water jet assets ready (Jet + CrownSplash + BaseMist).");
    return true;
}

inline bool ShouldSuppressNative(int type, uintptr_t caller) {
    if (!sitesVerified || !enabled || !engineparticles::enabled || !assetsReady) return false;
    if (type == 46) {
        for (unsigned i = 0; i < 4; ++i) {
            if (caller == kHydrantNativeCalls[i]) {
                ++suppressedNativeCount;
                return true;
            }
        }
    } else if (type == 49 && caller == kHydrantNativeCalls[4]) {
        ++suppressedNativeCount;
        return true;
    }
    return false;
}

inline unsigned AcquireSlot(const void* owner, uint32_t frame) {
    unsigned freeSlot = kMaxSlots;
    unsigned oldestSlot = 0;
    for (unsigned i = 0; i < kMaxSlots; ++i) {
        if (slots[i].owner == owner) {
            slots[i].lastSeenFrame = frame;
            return i;
        }
        if (slots[i].owner == nullptr || uint32_t(frame - slots[i].lastSeenFrame) > 2u) {
            if (freeSlot == kMaxSlots) freeSlot = i;
        }
        if (slots[i].lastSeenFrame < slots[oldestSlot].lastSeenFrame) oldestSlot = i;
    }
    const unsigned chosen = freeSlot < kMaxSlots ? freeSlot : oldestSlot;
    slots[chosen] = {owner, frame};
    return chosen;
}

inline void SubmitHydrant(unsigned slot, const CVector& pos, float pressure, const CVector& camPos) {
    const float dx = pos.x - camPos.x, dy = pos.y - camPos.y, dz = pos.z - camPos.z;
    const float distSq = dx * dx + dy * dy + dz * dz;
    if (distSq > rangeLimit * rangeLimit) return;

    const float speedMult = 0.45f + 0.55f * pressure;
    const float rateMult = 0.25f + 0.75f * pressure;

    for (unsigned layer = 0; layer < kLayerCount; ++layer) {
        const auto& asset = layers[layer];
        if (distSq > asset.range * asset.range || !asset.slotMeshes[slot]) continue;

        auto desc = asset.desc;
        desc.initialVelocityFromNormal *= speedMult;
        desc.spawnRatePerSecond = (std::min)(float(desc.maxNumParticles - 1u), desc.spawnRatePerSecond * rateMult);

        remixapi_InstanceInfo inst{};
        inst.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
        inst.pNext = &desc;
        inst.mesh = asset.slotMeshes[slot];
        inst.doubleSided = true;
        // Identity basis: emitter normal +Z points straight up along world +Z.
        inst.transform.matrix[0][0] = 1.f;
        inst.transform.matrix[1][1] = 1.f;
        inst.transform.matrix[2][2] = 1.f;
        inst.transform.matrix[0][3] = pos.x;
        inst.transform.matrix[1][3] = pos.y;
        inst.transform.matrix[2][3] = pos.z + nozzleOffsetZ + (layer == 2 ? 0.12f : 0.0f);

        if (!vehremix::DrawInstance(&inst)) return;
    }
}

inline void Render() {
    if (!sitesVerified || !enabled || !engineparticles::enabled) return;
    if (CTimer::m_UserPause || CTimer::m_CodePause) return;
    if (!Scene.m_pCamera || !BuildAssets()) return;

    auto* camFrame = RwCameraGetFrame(Scene.m_pCamera);
    if (!camFrame) return;
    const auto& camPosRw = RwFrameGetLTM(camFrame)->pos;
    const CVector camPos(camPosRw.x, camPosRw.y, camPosRw.z);

    const uint32_t now = uint32_t(CTimer::m_snTimeInMilliseconds);
    const uint32_t frame = CTimer::m_FrameCounter;

    // Walk VC's CParticleObject::pCloseListHead safely (bounded by MAX_PARTICLEOBJECTS = 70).
    const unsigned char* node = *reinterpret_cast<const unsigned char* const*>(kCloseListHeadAddr);
    unsigned visited = 0;
    unsigned rendered = 0;
    while (node && visited < 70u && rendered < kMaxSlots) {
        ++visited;
        const auto* next = *reinterpret_cast<const unsigned char* const*>(node + 0x48);
        const int32_t type = *reinterpret_cast<const int32_t*>(node + 0x58);
        const uint16_t state = *reinterpret_cast<const uint16_t*>(node + 0x64);
        if (type == kPObjectFireHydrant && state == kStateUpdateClose) {
            const CVector pos(
                *reinterpret_cast<const float*>(node + 0x30),
                *reinterpret_cast<const float*>(node + 0x34),
                *reinterpret_cast<const float*>(node + 0x38));
            if (std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z)) {
                const float dx = pos.x - camPos.x, dy = pos.y - camPos.y, dz = pos.z - camPos.z;
                if (dx * dx + dy * dy + dz * dz <= rangeLimit * rangeLimit) {
                    const uint32_t removeTimer = *reinterpret_cast<const uint32_t*>(node + 0x54);
                    float pressure = 1.0f;
                    if (removeTimer != 0u && taperMs > 1.0f) {
                        const int32_t remaining = int32_t(removeTimer - now);
                        if (remaining <= 0) {
                            node = next;
                            continue;
                        }
                        if (float(remaining) < taperMs) {
                            pressure = (std::max)(0.15f, float(remaining) / taperMs);
                        }
                    }
                    const unsigned slot = AcquireSlot(node, frame);
                    SubmitHydrant(slot, pos, pressure, camPos);
                    ++rendered;
                }
            }
        }
        node = next;
    }
    activeCount = rendered;
}

inline void Install() {
    static bool attempted = false;
    if (attempted) return;
    attempted = true;
    LoadConfig();
    if (!enabled) return;
    sitesVerified = VerifyRetailSites();
    engineparticles::Log(sitesVerified
        ? "FireHydrant: retail VC 1.0 CParticleObject::pCloseListHead & 5 hydrant call sites verified; 3-layer GPU jet active (5m cutoff removed)."
        : "FireHydrant: call-site verification failed; native hydrant retained.");
}

} // namespace firehydrant
