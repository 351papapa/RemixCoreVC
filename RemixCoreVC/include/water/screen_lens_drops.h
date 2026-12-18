// Copyright 2026 Remix Plus contributors
// SPDX-License-Identifier: MIT
#pragma once
#include "CoreIni.h"
#include "boat_screen_drops.h"
#include "CParticle.h"
#include "CTimer.h"
#include "RenderWare.h"
#include "screen_lens_drop_wire.h"
#include <array>
#include <cmath>
#include <filesystem>
#include <locale>
#include <sstream>
#include <string>

// Included after vehicle_remix_bridge.h. The existing Render detour owns all interception.
namespace screenlens {
inline unsigned configuredMask = 0;
inline bool loaded = false;
inline bool configPending = true;
inline uint64_t epoch = 0, sequence = 0;
inline uint64_t nextCapabilityMs = 0;
inline uint32_t previousGameFrame = 0;
inline bool hasGameFrame = false;
inline uint32_t previousSubmissionFrame = 0;
inline uint64_t previousDeviceToken = 0;
inline unsigned previousHideMask = 0;
inline bool cachedCapsValid = false;
inline unsigned cachedCapsMask = 0;
inline uint64_t cachedCapsDeviceToken = 0;
inline uint64_t cachedCapsRefreshMs = 0;
inline std::string wireRecordsScratch;

enum class QueuedSubmit { Unknown, Supported, Unsupported };
inline QueuedSubmit queuedSubmit = QueuedSubmit::Unknown;

enum class CaptureProtocol { Unknown, Submission, Ordered };
inline CaptureProtocol captureProtocol = CaptureProtocol::Unknown;

inline void ResetCaptureDevice() {
    captureProtocol = CaptureProtocol::Unknown;
    queuedSubmit = QueuedSubmit::Unknown;
    hasGameFrame = false;
    previousDeviceToken = 0;
    previousHideMask = 0;
    cachedCapsValid = false;
    cachedCapsMask = 0;
    cachedCapsDeviceToken = 0;
    cachedCapsRefreshMs = 0;
}

inline void Reload() {
    const bool wasConfigured = configuredMask != 0;
    wchar_t exe[32768]{};
    const DWORD length = GetModuleFileNameW(nullptr, exe, 32768);
    configuredMask = 0;
    if (length && length < 32768) {
        const auto path = std::filesystem::path(exe).parent_path() / L"VCRTXRemix" / L"ParticleEffects.ini";
        if (coreini::readIntW(L"ScreenDrops", L"WaterEnabled", 0, path.c_str())) configuredMask |= 1;
        if (coreini::readIntW(L"ScreenDrops", L"BloodEnabled", 0, path.c_str())) configuredMask |= 2;
        boatdrops::Reload(path, (configuredMask & 1) != 0);
    }
    loaded = true;
    configPending = wasConfigured || configuredMask != 0;
    nextCapabilityMs = 0;
    cachedCapsValid = false;
    cachedCapsRefreshMs = 0;
    // Keep an already accepted frame's ownership until its render frame completes.
}

enum class CapabilityRead { Ready, Unsupported, Failed };

inline CapabilityRead ReadCapabilities(const char* key, unsigned& mask, uint32_t& frame, uint64_t& deviceToken) {
    if (!vehremix::IsReady() || !vehremix::s_iface.GetGameValue) return CapabilityRead::Failed;
    char wire[256]{};
    uint32_t bytes = 0;
    const auto status = vehremix::s_iface.GetGameValue(key, wire, sizeof(wire), &bytes);
    if (status == REMIXAPI_ERROR_CODE_INCOMPATIBLE_VERSION || (status == REMIXAPI_ERROR_CODE_SUCCESS && !bytes))
        return CapabilityRead::Unsupported;
    if (status != REMIXAPI_ERROR_CODE_SUCCESS || bytes >= sizeof(wire) || wire[bytes - 1] != '\0')
        return CapabilityRead::Failed;
    unsigned version = 0;
    std::istringstream stream(std::string(wire, bytes - 1));
    stream.imbue(std::locale::classic());
    if (!(stream >> version >> mask >> frame >> deviceToken) || version != 1 || mask > 3 || !deviceToken)
        return CapabilityRead::Failed;
    stream >> std::ws;
    return stream.eof() ? CapabilityRead::Ready : CapabilityRead::Failed;
}

inline bool CaptureCapabilities(unsigned& mask, uint32_t& frame, uint64_t& deviceToken) {
    if (captureProtocol != CaptureProtocol::Ordered) {
        const auto result = ReadCapabilities("__lensDrops.submissionCapability_v1", mask, frame, deviceToken);
        if (result == CapabilityRead::Ready) {
            captureProtocol = CaptureProtocol::Submission;
            return true;
        }
        // Old runtimes have no result for the new key. A failed or malformed read already has a native fallback.
        if (captureProtocol != CaptureProtocol::Unknown || result != CapabilityRead::Unsupported)
            return false;
    }
    if (ReadCapabilities("__lensDrops.orderedCapability_v1", mask, frame, deviceToken) != CapabilityRead::Ready)
        return false;
    captureProtocol = CaptureProtocol::Ordered;
    return true;
}

inline void Poll() {
    if (!loaded) Reload();
    if (!configPending || !vehremix::IsReady()) return;
    const uint64_t now = GetTickCount64();
    if (now < nextCapabilityMs) return;
    nextCapabilityMs = now + 250;
    unsigned mask = 0; uint32_t frame = 0; uint64_t token = 0;
    if (ReadCapabilities("__lensDrops.capability_v1", mask, frame, token) != CapabilityRead::Ready) {
        if (!configuredMask) configPending = false;
        return;
    }
    // Apply a changed plugin setting once; subsequent runtime UI edits are respected.
    if (configPending && vehremix::s_iface.SetConfigVariable) {
        const auto water = vehremix::s_iface.SetConfigVariable("rtx.lensRain.gameWaterDropsEnable", (configuredMask & 1) ? "True" : "False");
        const auto blood = vehremix::s_iface.SetConfigVariable("rtx.lensRain.gameBloodDropsEnable", (configuredMask & 2) ? "True" : "False");
        configPending = configuredMask != 0 && (water != REMIXAPI_ERROR_CODE_SUCCESS || blood != REMIXAPI_ERROR_CODE_SUCCESS);
    }
}

inline bool Requested() { if (!loaded) Reload(); return configuredMask != 0; }

inline bool ValidParticle(const CParticle* p, size_t& index) {
    const uintptr_t base = reinterpret_cast<uintptr_t>(&gParticles[0]);
    const uintptr_t value = reinterpret_cast<uintptr_t>(p);
    if (value < base || value >= base + sizeof(gParticles) || (value - base) % sizeof(CParticle)) return false;
    index = (value - base) / sizeof(CParticle);
    return true;
}

inline unsigned Capture(tParticleSystemData* systems) {
    Poll();
    const uint64_t now = GetTickCount64();
    const uint32_t gameFrame = CTimer::m_FrameCounter;
    const bool paused = CTimer::m_UserPause || CTimer::m_CodePause;
    constexpr uint64_t kCapabilityRefreshIntervalMs = 10000;
    unsigned mask = 0; uint32_t submissionFrame = 0; uint64_t token = 0;
    bool haveCapabilities = false;
    if (previousHideMask && hasGameFrame && gameFrame == previousGameFrame && systems && vehremix::IsReady()) {
        if (!paused && cachedCapsValid && cachedCapsDeviceToken == previousDeviceToken &&
            (now - cachedCapsRefreshMs) < kCapabilityRefreshIntervalMs) {
            return previousHideMask;
        }
        if (!CaptureCapabilities(mask, submissionFrame, token)) return 0;
        haveCapabilities = true;
        if (submissionFrame == previousSubmissionFrame && token == previousDeviceToken) return previousHideMask;
    }
    if (!configuredMask || !systems || !vehremix::IsReady() || configPending) {
        previousHideMask = 0;
        return 0;
    }
    // No serialization, publication, or GPU snapshot is needed for an empty event frame.
    if (!(((configuredMask & 1) && systems[40].field_90) || ((configuredMask & 2) && systems[41].field_90))) {
        previousHideMask = 0;
        return 0;
    }
    if (!haveCapabilities) {
        if (cachedCapsValid && (now - cachedCapsRefreshMs) < kCapabilityRefreshIntervalMs) {
            mask = cachedCapsMask;
            token = cachedCapsDeviceToken;
            submissionFrame = previousSubmissionFrame;
            haveCapabilities = true;
        } else {
            if (!CaptureCapabilities(mask, submissionFrame, token)) {
                cachedCapsValid = false;
                previousHideMask = 0;
                return 0;
            }
            cachedCapsValid = true;
            cachedCapsMask = mask;
            cachedCapsDeviceToken = token;
            cachedCapsRefreshMs = now;
            haveCapabilities = true;
        }
    } else {
        cachedCapsValid = true;
        cachedCapsMask = mask;
        cachedCapsDeviceToken = token;
        cachedCapsRefreshMs = now;
    }
    // A previously accepted frame is a drawing promise, even if the live UI is toggled now.
    if (hasGameFrame && gameFrame == previousGameFrame && submissionFrame == previousSubmissionFrame && token == previousDeviceToken) {
        return previousHideMask;
    }
    mask &= configuredMask;
    if (!mask) { previousHideMask = 0; return 0; }
    if (!epoch || token != previousDeviceToken || (hasGameFrame && gameFrame < previousGameFrame)) {
        epoch = epoch ? epoch + 1 : (uint64_t(GetCurrentProcessId()) << 32) ^ now;
        if (!epoch) epoch = 1;
        sequence = 0;
    }
    const int width = RsGlobal.maximumWidth;
    const int height = RsGlobal.maximumHeight;
    if (width <= 0 || height <= 0 || width > 32768 || height > 32768) return 0;
    wireRecordsScratch.clear();
    if (wireRecordsScratch.capacity() < 750 * 96) {
        wireRecordsScratch.reserve(750 * 96);
    }
    std::string& records = wireRecordsScratch;
    std::array<bool, 750> visited{};
    unsigned count = 0;
    for (unsigned kind = 1; kind <= 2; ++kind) {
        if (!(mask & (1u << (kind - 1)))) continue;
        const unsigned type = kind == 1 ? 40 : 41;
        if (systems[type].m_nId != type) return 0;
        for (const CParticle* p = systems[type].field_90; p; p = p->m_pNext) {
            size_t index = 0;
            if (!ValidParticle(p, index) || visited[index]) return 0;
            visited[index] = true;
            const float u = p->m_vecPosition.x / float(width);
            const float v = p->m_vecPosition.y / float(height);
            const float size = p->m_fSize;
            if (!std::isfinite(u) || !std::isfinite(v) || !std::isfinite(size)
                || u < -4 || u > 5 || v < -4 || v > 5 || size <= 0 || p->m_nFadeAlphaIntensity == 0) continue;
            // Native screen drops use a roughly 64-pixel reference lobe. Preserve each particle's size and aspect.
            const float stretchX = systems[type].m_fTextureStretchValueX;
            const float stretchY = systems[type].m_fTextureStretchValueY;
            if (!std::isfinite(stretchX) || !std::isfinite(stretchY)) return 0;
            const float radiusX = size * (63.0f + 0.55f * stretchX) / 640.0f * (float(width) / height);
            const float radiusY = size * (63.0f + 1.55f * stretchY) / 448.0f;
            if (!(radiusX > 0 && radiusY > 0) || radiusX > 1 || radiusY > 1) return 0;
            // The source simulation remains authoritative. Do not integrate native velocity a second time.
            screenlenswire::appendDrop(records, uint32_t(index), kind, u, v, radiusX, radiusY,
                float(p->m_nFadeAlphaIntensity) / 255.0f, p->m_nCurrentFrame & 1);
            ++count;
        }
    }
    const auto wire = screenlenswire::makeFrame(epoch, ++sequence, gameFrame, CTimer::m_snTimeInMilliseconds,
        paused, uint32_t(width), uint32_t(height), mask, count, records);
    bool submitted = false;
    if (wire.size() <= 192 * 1024) {
        if (queuedSubmit == QueuedSubmit::Unknown && vehremix::s_iface.GetGameValue && vehremix::s_iface.SetConfigVariable) {
            char qver[8]{};
            uint32_t qbytes = 0;
            const auto qst = vehremix::s_iface.GetGameValue("__vc.queuedLensDrops.version", qver, sizeof(qver), &qbytes);
            if (qst == REMIXAPI_ERROR_CODE_SUCCESS) {
                queuedSubmit = (qbytes == 2 && qver[0] == '1' && qver[1] == '\0')
                    ? QueuedSubmit::Supported : QueuedSubmit::Unsupported;
            } else if (qst == REMIXAPI_ERROR_CODE_INCOMPATIBLE_VERSION) {
                queuedSubmit = QueuedSubmit::Unsupported;
            }
        }
        if (queuedSubmit == QueuedSubmit::Supported && vehremix::s_iface.SetConfigVariable) {
            submitted = vehremix::s_iface.SetConfigVariable("__lensDrops.frame_v1", wire.c_str()) == REMIXAPI_ERROR_CODE_SUCCESS;
        } else {
            submitted = vehremix::SetGameValue("__lensDrops.frame_v1", wire.c_str());
        }
    }
    if (!submitted) {
        cachedCapsValid = false;
        previousHideMask = 0;
        return 0;
    }
    hasGameFrame = true;
    previousGameFrame = gameFrame;
    previousSubmissionFrame = submissionFrame;
    previousDeviceToken = token;
    // This exact SetGameValue key synchronously validates and commits the whole frame.
    // Generic key storage success is not sufficient: Capabilities must identify this protocol.
    previousHideMask = mask;
    return previousHideMask;
}

inline void Render(void (__cdecl* original)(), tParticleSystemData* systems) {
    boatdrops::Emit();
    const unsigned mask = Capture(systems);
    CParticle* water = systems && (mask & 1) ? systems[40].field_90 : nullptr;
    CParticle* blood = systems && (mask & 2) ? systems[41].field_90 : nullptr;
    if (mask & 1) systems[40].field_90 = nullptr;
    if (mask & 2) systems[41].field_90 = nullptr;
    __try { original(); }
    __finally {
        if (mask & 1) systems[40].field_90 = water;
        if (mask & 2) systems[41].field_90 = blood;
    }
}
}
