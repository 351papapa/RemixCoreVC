// Copyright 2026 Remix Plus contributors
// SPDX-License-Identifier: MIT
#pragma once
#include "boat_screen_drops_math.h"
#include "boat_particle_context.h"
#include "CoreIni.h"
#include "CGame.h"
#include "CCamera.h"
#include "CParticle.h"
#include "CTimer.h"
#include "common.h"
#include <cstdlib>
#include <filesystem>

namespace boatdrops {
inline Settings settings;
inline Budget budget;
inline uint32_t randomState = 0x42b7a15du;
inline float randomUnit() {
    randomState ^= randomState << 13; randomState ^= randomState >> 17; randomState ^= randomState << 5;
    return float(randomState >> 8) * (1.0f / 16777216.0f);
}
inline float readSetting(const std::filesystem::path& path, const char* key, float fallback, float low, float high) {
    char value[80]{};
    coreini::readStringA("ScreenDrops", key, "", value, sizeof(value), path.string().c_str());
    char* end = nullptr;
    const float parsed = std::strtof(value, &end);
    if (end == value || *end || !std::isfinite(parsed)) return fallback;
    return (std::max)(low, (std::min)(high, parsed));
}
inline void Reload(const std::filesystem::path& path, bool waterEnabled) {
    settings.enabled = waterEnabled && coreini::readIntW(L"ScreenDrops", L"BoatSprayEnabled", 0, path.c_str()) != 0;
    settings.rate = readSetting(path, "BoatDropsPerSecond", 24, 0, 60);
    settings.fullSpeedMeters = readSetting(path, "BoatFullRateSpeedMeters", 25, 1, 100);
    settings.cameraRange = readSetting(path, "BoatCameraRangeMeters", 18, 1, 50);
    settings.limit = static_cast<unsigned>(readSetting(path, "BoatMaxWaterDrops", 32, 1, 63));
    budget = {};
}
inline bool cameraPosition(CVector& result) {
    if (!Scene.m_pCamera) return false;
    auto* frame = RwCameraGetFrame(Scene.m_pCamera);
    if (!frame) return false;
    const auto* matrix = RwFrameGetLTM(frame);
    if (!matrix) return false;
    result = CVector(matrix->pos.x, matrix->pos.y, matrix->pos.z);
    return std::isfinite(result.x) && std::isfinite(result.y) && std::isfinite(result.z);
}
inline void Observe(int type, uintptr_t caller, const CVector* position, float splashSize, const CParticle* created) {
    if (!settings.enabled || !created || !position || !boatparticles::hullSide(type, caller) ||
        CTimer::m_UserPause || CTimer::m_CodePause || CGame::currArea != 0) return;
    CBoat* boat = boatparticles::currentBoat();
    if (!boat || boat != FindPlayerVehicle()) return;
    CVector camera;
    if (!cameraPosition(camera)) return;
    const auto& velocity = boat->m_vecMoveSpeed;
    const CVector delta = camera - *position;
    const float speed = std::sqrt(velocity.x * velocity.x + velocity.y * velocity.y + velocity.z * velocity.z);
    const float distance = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
    budget.observe(CTimer::m_FrameCounter, sourceRate(settings, speed, splashSize, distance));
}
inline void Emit() {
    const bool enabled = settings.enabled && !CTimer::m_UserPause && !CTimer::m_CodePause && CGame::currArea == 0;
    const unsigned count = budget.take(CTimer::m_FrameCounter, CTimer::ms_fTimeStep * 0.02f,
        numWaterDropOnScreen, settings.limit, enabled);
    if (!count || RsGlobal.maximumWidth < 1 || RsGlobal.maximumHeight < 1) return;
    for (unsigned i = 0; i < count; ++i) {
        if (numWaterDropOnScreen >= settings.limit || numWaterDropOnScreen >= 63) break;
        const CVector position((0.08f + 0.84f * randomUnit()) * RsGlobal.maximumWidth,
            (0.45f + 0.50f * randomUnit()) * RsGlobal.maximumHeight, 2.0f);
        const CVector direction(-0.25f + 0.50f * randomUnit(), 0.1f + 0.65f * randomUnit(), -0.01f);
        // Native type 40 owns the lifecycle and counter. The normal full-list
        // snapshot renders it through RTX or leaves native drawing available.
        if (CParticle::AddParticle(PARTICLE_WATERDROP, position, direction, nullptr,
            0.1f + 0.05f * randomUnit(), 0, 0, int(randomUnit() * 2), 0)) ++numWaterDropOnScreen;
        else break;
    }
}
}
