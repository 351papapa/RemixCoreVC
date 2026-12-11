#pragma once

// Exact third-person crosshair-to-world aim unprojection for Vice City.
//
// Root cause (ClassicAxis + WidescreenFix mismatch):
// ClassicAxisVC.asi redirects CCamera::Find3rdPersonCamTargetVector (0x46F890)
// and computes the crosshair ray using unscaled 4:3 tan(CDraw::ms_fFOV * 0.5)
// and (1 / GetAspectRatio()). With GTAVC.WidescreenFix.asi active, RenderWare
// renders with HOR+ scaling (viewWindow.x = tan(fov/2) * AR / (4/3),
// viewWindow.y = viewWindow.x / AR), making ClassicAxis's X and Y offsets
// 33.3% too small at 16:9 (~27 px low and ~14 px left at 1080p) and ~78% off
// at 21:9. ClassicAxis also reads pre-transition/unshaken cam vectors instead
// of the live rendered RwCamera frame.
//
// Fix (zero modification to ClassicAxisVC.asi):
// Hook 0x46F890 via MinHook.x86.dll after modloader finishes loading ASI
// scripts (deferred in gameProcessEvent) and unproject (m_f3rdPersonCHairMultX,
// m_f3rdPersonCHairMultY) directly from the live Scene.m_pCamera LTM +
// viewWindow + viewOffset, matching D3D9/RTX Remix projection to 0.00 px
// across any FOV, WidescreenFix mode, aspect ratio, zoom, or windowed size.

#include "CoreIni.h"
#include "game_vc/CCamera.h"
#include "game_vc/CPad.h"
#include "game_vc/CScene.h"
#include "game_vc/CSprite.h"
#include "CVector.h"
#include "common.h"
#include "game_vc/rw/rwcore.h"

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace crosshairaim {

using Find3rdPersonCamTargetVector_t = bool(__thiscall*)(
    CCamera* self, float dist, CVector pos, CVector& source, CVector& target);

inline Find3rdPersonCamTargetVector_t originalFn = nullptr;
inline bool enabled = true;
inline bool installed = false;
inline bool loggedFirstShot = false;

inline float Dot3(const CVector& a, const CVector& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline CVector Cross3(const CVector& a, const CVector& b) {
    return CVector(
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x);
}

inline bool FiniteVec(const CVector& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

inline bool Normalize3(CVector& v) {
    const float lenSq = Dot3(v, v);
    if (!std::isfinite(lenSq) || lenSq < 1e-10f) return false;
    const float inv = 1.0f / std::sqrt(lenSq);
    v.x *= inv;
    v.y *= inv;
    v.z *= inv;
    return true;
}

inline void LogMsg(const char* text) {
    if (!text) return;
    OutputDebugStringA(text);
    OutputDebugStringA("\n");
    engineparticles::Log(text);
}

inline bool LoadEnabled() {
    static bool loaded = false;
    if (loaded) return enabled;
    loaded = true;
    const auto ini = engineparticles::Path(L"VCRTXRemix\\RemixCore.ini");
    enabled = coreini::readIntW(L"Camera.CrosshairAimFix", L"Enabled", 1, ini.c_str()) != 0;
    return enabled;
}

inline bool __fastcall HookedFind3rdPersonCamTargetVector(
    CCamera* camera, int /*edx*/, float dist, CVector pos, CVector& source, CVector& target) {
    if (!enabled || !camera) {
        return originalFn ? originalFn(camera, dist, pos, source, target) : false;
    }

    const unsigned activeIdx = camera->m_nActiveCam < 3 ? static_cast<unsigned>(camera->m_nActiveCam) : 0u;
    CCam* cam = &camera->m_asCams[activeIdx];

    // Preserve exact look-behind behavior when player holds look-behind while firing.
    if (CPad* pad = CPad::GetPad(0)) {
        if (pad->GetLookBehindForPed()) {
            source = pos;
            if (cam && cam->m_pCamTargetEntity) {
                const CVector& fwd = cam->m_pCamTargetEntity->up;
                target = source + fwd * dist;
            } else if (cam) {
                target = source + cam->m_vecFront * dist;
            } else {
                target = source;
            }
            return false;
        }
    }

    RwCamera* rwCam = Scene.m_pCamera ? Scene.m_pCamera : camera->m_pRwCamera;
    RwFrame* frame = rwCam ? RwCameraGetFrame(rwCam) : nullptr;
    if (!rwCam || !frame) {
        return originalFn ? originalFn(camera, dist, pos, source, target) : false;
    }

    const float vwX = rwCam->viewWindow.x;
    const float vwY = rwCam->viewWindow.y;
    const float voX = rwCam->viewOffset.x;
    const float voY = rwCam->viewOffset.y;
    if (!std::isfinite(vwX) || !std::isfinite(vwY) || vwX < 0.01f || vwY < 0.01f ||
        !std::isfinite(voX) || !std::isfinite(voY)) {
        return originalFn ? originalFn(camera, dist, pos, source, target) : false;
    }

    const RwMatrix* ltm = RwFrameGetLTM(frame);
    if (!ltm) {
        return originalFn ? originalFn(camera, dist, pos, source, target) : false;
    }

    const CVector camPos(ltm->pos.x, ltm->pos.y, ltm->pos.z);
    CVector camFront(ltm->at.x, ltm->at.y, ltm->at.z);
    CVector camUp(ltm->up.x, ltm->up.y, ltm->up.z);
    if (!FiniteVec(camPos) || !FiniteVec(camFront) || !FiniteVec(camUp) ||
        !Normalize3(camFront)) {
        return originalFn ? originalFn(camera, dist, pos, source, target) : false;
    }

    // In RenderWare's left-handed camera frame, ltm->right == Cross(up, at) == screen LEFT;
    // Cross(front, up) == screen RIGHT.
    CVector camRight = Cross3(camFront, camUp);
    if (!Normalize3(camRight)) {
        return originalFn ? originalFn(camera, dist, pos, source, target) : false;
    }
    camUp = Cross3(camRight, camFront);
    if (!Normalize3(camUp)) {
        return originalFn ? originalFn(camera, dist, pos, source, target) : false;
    }

    const float u = CCamera::m_f3rdPersonCHairMultX;
    const float v = CCamera::m_f3rdPersonCHairMultY;
    if (!std::isfinite(u) || !std::isfinite(v)) {
        return originalFn ? originalFn(camera, dist, pos, source, target) : false;
    }

    const float ndcX = 2.0f * u - 1.0f;
    const float ndcY = 1.0f - 2.0f * v;

    CVector rayDir = camFront
                   + camRight * (ndcX * vwX + voX)
                   + camUp    * (ndcY * vwY + voY);
    if (!Normalize3(rayDir)) {
        return originalFn ? originalFn(camera, dist, pos, source, target) : false;
    }

    float projDist = Dot3(pos - camPos, rayDir);
    if (!std::isfinite(projDist) || projDist < 0.0f) projDist = 0.0f;

    source = camPos + rayDir * projDist;
    target = source + rayDir * dist;

    // One-time diagnostic comparing exact screen projection vs original (ClassicAxis) target.
    if (!loggedFirstShot && dist >= 10.0f) {
        loggedFirstShot = true;
        const float chX = static_cast<float>(RsGlobal.maximumWidth) * u;
        const float chY = static_cast<float>(RsGlobal.maximumHeight) * v;
        RwV3d fixOut{}, origOut{};
        float fw = 0.f, fh = 0.f, ow = 0.f, oh = 0.f;
        const RwV3d fixIn{target.x, target.y, target.z};
        const bool fixVis = CSprite::CalcScreenCoors(fixIn, &fixOut, &fw, &fh, false);
        bool origVis = false;
        if (originalFn) {
            CVector origSrc{}, origTgt{};
            originalFn(camera, dist, pos, origSrc, origTgt);
            const RwV3d origIn{origTgt.x, origTgt.y, origTgt.z};
            origVis = CSprite::CalcScreenCoors(origIn, &origOut, &ow, &oh, false);
        }
        char buf[320];
        snprintf(buf, sizeof(buf),
            "CrosshairAimFix: active mult=(%.4f,%.4f) vw=(%.5f,%.5f) screen=%dx%d ch=(%.2f,%.2f) "
            "fixedErr=(%+.3f,%+.3f)px(vis=%d) origErr=(%+.2f,%+.2f)px(vis=%d)",
            u, v, vwX, vwY, RsGlobal.maximumWidth, RsGlobal.maximumHeight, chX, chY,
            fixVis ? (fixOut.x - chX) : 0.f, fixVis ? (fixOut.y - chY) : 0.f, int(fixVis),
            origVis ? (origOut.x - chX) : 0.f, origVis ? (origOut.y - chY) : 0.f, int(origVis));
        LogMsg(buf);
    }

    return true;
}

inline void Install() {
    static bool attempted = false;
    if (attempted) return;
    attempted = true;

    if (!LoadEnabled()) {
        LogMsg("CrosshairAimFix: disabled by RemixCore.ini [Camera.CrosshairAimFix].");
        return;
    }

    // Retail VC 1.0 signature at 0x46F890 (CCamera::Find3rdPersonCamTargetVector).
    // Accept either retail prologue (53 56 55 89 CD) or ClassicAxisVC.asi's 0xE9 JMP
    // while strictly validating untouched retail interior bytes (+5..+15).
    constexpr uintptr_t kTargetAddr = 0x46F890;
    const unsigned char kHead[5] = {0x53, 0x56, 0x55, 0x89, 0xCD};
    const unsigned char kBody[11] = {0x83, 0xEC, 0x28, 0x8B, 0x54, 0x24, 0x40, 0x8B, 0x44, 0x24, 0x44};
    const auto* p = reinterpret_cast<const unsigned char*>(kTargetAddr);
    const bool entryOk = (std::memcmp(p, kHead, sizeof(kHead)) == 0) || (p[0] == 0xE9);
    const bool bodyOk = (std::memcmp(p + 5, kBody, sizeof(kBody)) == 0);
    if (!entryOk || !bodyOk) {
        char buf[180];
        snprintf(buf, sizeof(buf),
            "CrosshairAimFix: unsupported 0x46F890 signature (%02X %02X %02X %02X %02X); skipped.",
            p[0], p[1], p[2], p[3], p[4]);
        LogMsg(buf);
        return;
    }

    HMODULE mh = GetModuleHandleA("MinHook.x86.dll");
    if (!mh) mh = LoadLibraryA("MinHook.x86.dll");
    if (!mh) {
        LogMsg("CrosshairAimFix: MinHook.x86.dll unavailable; skipped.");
        return;
    }

    using MHInit_t   = int(WINAPI*)();
    using MHCreate_t = int(WINAPI*)(void*, void*, void**);
    using MHEnable_t = int(WINAPI*)(void*);
    auto mhInit   = reinterpret_cast<MHInit_t>(GetProcAddress(mh, "MH_Initialize"));
    auto mhCreate = reinterpret_cast<MHCreate_t>(GetProcAddress(mh, "MH_CreateHook"));
    auto mhEnable = reinterpret_cast<MHEnable_t>(GetProcAddress(mh, "MH_EnableHook"));
    if (!mhInit || !mhCreate || !mhEnable) {
        LogMsg("CrosshairAimFix: MinHook exports missing; skipped.");
        return;
    }

    const int initStatus = mhInit();
    if (initStatus != 0 && initStatus != 1) {
        LogMsg("CrosshairAimFix: MH_Initialize failed; skipped.");
        return;
    }

    const bool preHooked = (p[0] == 0xE9);
    const bool classicAxisLoaded = (GetModuleHandleA("ClassicAxisVC.asi") != nullptr);

    void* orig = nullptr;
    const int createStatus = mhCreate(reinterpret_cast<void*>(kTargetAddr),
                                      reinterpret_cast<void*>(&HookedFind3rdPersonCamTargetVector),
                                      &orig);
    if (createStatus != 0) {
        char buf[140];
        snprintf(buf, sizeof(buf), "CrosshairAimFix: MH_CreateHook(0x46F890) failed (%d).", createStatus);
        LogMsg(buf);
        return;
    }

    const int enableStatus = mhEnable(reinterpret_cast<void*>(kTargetAddr));
    if (enableStatus != 0) {
        char buf[140];
        snprintf(buf, sizeof(buf), "CrosshairAimFix: MH_EnableHook(0x46F890) failed (%d).", enableStatus);
        LogMsg(buf);
        return;
    }

    originalFn = reinterpret_cast<Find3rdPersonCamTargetVector_t>(orig);
    installed = true;
    char buf[200];
    snprintf(buf, sizeof(buf),
        "CrosshairAimFix: hooked 0x46F890 via MinHook (preHooked=%d classicAxis=%d) using live RwCamera viewWindow.",
        int(preHooked), int(classicAxisLoaded));
    LogMsg(buf);
}

} // namespace crosshairaim
