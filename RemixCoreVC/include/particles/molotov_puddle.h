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

// World-space ground-projected iridescent spilled-petrol puddles for Molotov cocktails.
//
// Instead of submitting a floating flat quad decal (which sticks out horizontally over
// steep ramps, ramp creases, curbs, and rails), RemixCoreVC pushes active puddle centers
// and radii to dxvk-remix's runtime option `rtx.wetness.petrolPuddles` ONCE on spawn/clear.
// dxvk-remix evaluates the puddles directly inside the raytraced opaque material shader
// (petrol_puddle_helpers.slangh) so every pixel conforms to real world geometry with
// organic indented edges, damp capillary shore transition, mirror-wet roughness, and
// view-dependent thin-film petrol iridescence — with zero per-frame bridge IPC overhead.
namespace molotovpuddle {

constexpr unsigned kMaxPuddles = 8;

struct Config {
    bool  enabled     = true;
    float radius      = 6.0f;   // Matches VC CExplosion::EXPLOSION_MOLOTOV SetPedsOnFire 6.0m radius
    float durationSec = 24.0f;  // Hold during burn, then evaporate smoothly
    float opacity     = 0.92f;  // Overall puddle strength (0..1)
    float maxDistance = 120.0f;
};

struct Puddle {
    bool     active = false;
    CVector  pos{};
    float    radius = 6.0f;
    float    seed   = 1.0f;
    uint32_t bornMs = 0;
};

inline Config cfg{};
inline bool assetsReady = false;
inline bool dirty = false;
inline bool runtimeHasActive = false;
inline uint32_t lastTimeMs = 0;
inline uint32_t lastFrame = ~0u;
inline uint32_t spawnedCount = 0;
inline uint32_t activeCount = 0;
inline uint32_t drawCallsTotal = 0; // Successful runtime config syncs
inline uint32_t drawFailCount = 0;  // Failed runtime config syncs
inline unsigned nextSlot = 0;
inline std::array<Puddle, kMaxPuddles> pool{};

inline void LoadConfig() {
    static bool loaded = false;
    if (loaded) return;
    loaded = true;
    const auto anchorIni = engineparticles::Path(L"VCRTXRemix\\ParticleAnchors.ini");
    const bool anchorEnabled = coreini::readIntW(L"EngineParticles", L"MolotovPuddle", 1, anchorIni.c_str()) != 0;
    const auto& ini = particlecfg::settings();
    cfg.enabled     = anchorEnabled && ini.boolean("MolotovPuddle", "Enabled", true);
    cfg.radius      = ini.value("MolotovPuddle", "Radius", 6.0f, 1.0f, 14.0f);
    cfg.durationSec = ini.value("MolotovPuddle", "DurationSec", 24.0f, 4.0f, 90.0f);
    cfg.opacity     = ini.value("MolotovPuddle", "Opacity", 0.92f, 0.1f, 1.0f);
    cfg.maxDistance = ini.value("MolotovPuddle", "Distance", 120.0f, 20.0f, 250.0f);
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
    if (assetsReady) return true;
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
    return true;
}

// Upward-clearance-aware floor probe matching gtavexplosions::FindSafeFloorZ
inline bool SampleLocalFloor(float x, float y, float refZ, float& outZ) {
    float startZ = refZ + 0.35f;
    CColPoint cp{};
    CEntity* ent = nullptr;
    if (CWorld::ProcessLineOfSight(CVector(x, y, refZ + 0.04f), CVector(x, y, refZ + 0.45f),
                                   cp, ent, true, true, false, true, false, false, false, false)) {
        startZ = (std::min)(startZ, cp.m_vecPoint.z - 0.04f);
    }
    if (startZ < refZ + 0.02f) startZ = refZ + 0.02f;
    ent = nullptr;
    if (CWorld::ProcessVerticalLine(CVector(x, y, startZ), refZ - 3.5f, cp, ent,
                                    true, false, false, true, false, false, nullptr)) {
        if (cp.m_vecPoint.z <= refZ + 0.45f) {
            outZ = cp.m_vecPoint.z;
            return true;
        }
    }
    return false;
}

inline void Spawn(const CVector& impactPos, float safeFloorZ) {
    LoadConfig();
    if (!cfg.enabled) return;
    if (!std::isfinite(impactPos.x) || !std::isfinite(impactPos.y) || !std::isfinite(safeFloorZ)) return;

    float centerZ = safeFloorZ;
    SampleLocalFloor(impactPos.x, impactPos.y, safeFloorZ, centerZ);

    // Skip spawning a petrol puddle directly underwater / on open ocean
    {
        using WaterFn = bool(__cdecl*)(float, float, float, float*);
        float wl = 0.f;
        if (reinterpret_cast<WaterFn>(0x005C2BE0)(impactPos.x, impactPos.y, centerZ + 1.5f, &wl) &&
            wl >= centerZ - 0.08f) {
            return;
        }
    }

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
    ++spawnedCount;
    dirty = true;

    if (BuildAssets()) {
        SyncToRuntime(now);
    }

    if (spawnedCount <= 24u) {
        char msg[256];
        snprintf(msg, sizeof(msg),
            "MolotovPuddle: spawn #%u slot=%u pos=(%.2f,%.2f,%.2f) r=%.2fm seed=%.2f t=%u",
            spawnedCount, slot, p.pos.x, p.pos.y, p.pos.z, p.radius, p.seed, now);
        engineparticles::Log(msg);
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
        } else {
            ++liveCount;
        }
    }
    activeCount = liveCount;

    // Clear the runtime list once when the last active puddle expires
    if (liveCount == 0 && runtimeHasActive) {
        dirty = true;
    }

    if (!dirty) return;
    if (!BuildAssets()) return;
    SyncToRuntime(now);
}

} // namespace molotovpuddle
