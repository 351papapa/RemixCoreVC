#include "plugin.h"
#include "CRGBA.h"
#include "CRect.h"
#include "CSprite2d.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <windows.h>

namespace {

// GTA Vice City 1.0 EN addresses
constexpr std::uintptr_t kRender2dSniperBordersStart = 0x4A6337; // fild dword ptr [0x9b48e4] (6 bytes)
constexpr std::uintptr_t kRender2dSniperBordersEnd   = 0x4A64B4; // mov ecx, 0x980038; call 0x5f9ee0
constexpr std::uintptr_t kHudSniperScaleXInstr       = 0x557C3E; // fmul dword ptr [0x697a70]
constexpr std::uintptr_t kHudSniperScaleYInstr       = 0x557C52; // fmul dword ptr [0x697a68]
constexpr std::uintptr_t kHudCameraScaleXInstr       = 0x557CE2; // fmul dword ptr [0x697a70]
constexpr std::uintptr_t kHudCameraScaleYInstr       = 0x557CF6; // fmul dword ptr [0x697a68]
constexpr std::uintptr_t kHudOuterUvMinFloat         = 0x697B38; // 0.01f outer UV inset for scope/camera

// Maxo's Vehicle Loader 0.99d (mvl\vehmod_retail.dll) offsets inside its CHud::DrawCrossHairs scope drawer
constexpr std::uintptr_t kMvlScopeMarginsRva = 0x9D8D4; // movd xmm3, [0x9b48e4]; movd xmm4, [0x9b48e8]
constexpr std::uintptr_t kMvlScopeResumeRva  = 0x9D9B1; // mov dword ptr [ebp-0x10], 0xffffffff
constexpr std::uintptr_t kMvlUvPatchStartRva = 0x9DA46; // 4-quadrant Draw calls
constexpr std::uintptr_t kMvlUvPatchEndRva   = 0x9DC44;
constexpr std::uintptr_t kMvlExtraBarsJbeRva = 0x9DC6B; // jbe +0x69 -> +0x9DCD6 (skip hardcoded 329.5px side bars)

constexpr int kWeaponTypeCamera = 0x24;
constexpr float kExactOuterUvMin = 0.00390625f; // 0.5 / 128.0: exact outer texel center (zero wrap bleed, zero edge clip)
constexpr std::uint32_t kOldOuterUvBits = 0x3C23D70Au; // 0.01f
constexpr std::uint32_t kNewOuterUvBits = 0x3B800000u; // 0.00390625f

struct MvlScopeLayout {
    float w;
    float h;
    float cx;
    float cy;
    float marginX;
    float marginY;
};

MvlScopeLayout g_mvlLayout{};
std::uintptr_t g_mvlResumeAddr = 0;

float g_sniperScaleX = 1.0f / 853.333333f;
float g_sniperScaleY = 1.0f / 480.0f;
float g_cameraScaleX = 1.0f / 853.333333f;
float g_cameraScaleY = 1.0f / 480.0f;

bool g_borderHookInstalled = false;
bool g_mvlPatched = false;
bool g_mvlPatchCheckedNoMatch = false;
bool g_uvPatched = false;

void __cdecl DrawSniperScopeBorders() {
    const float w = static_cast<float>(RsGlobal.maximumWidth);
    const float h = static_cast<float>(RsGlobal.maximumHeight);
    if (w <= 0.0f || h <= 0.0f) {
        return;
    }

    const float cx = w * 0.5f;
    const float cy = h * 0.5f;
    const float radius = (std::min)(w, h) * 0.5f;
    const CRGBA black(0, 0, 0, 255);

    // Full-height 1:1 circular scope: draw exact left/right pillarbars with 1px inward overlap (zero seam)
    // and zero top/bottom black bars on landscape displays.
    if (cx - radius > 0.5f) {
        const float leftEdge = (std::min)(w, cx - radius + 1.0f);
        const float rightEdge = (std::max)(0.0f, cx + radius - 1.0f);
        CSprite2d::DrawRect(CRect(0.0f, 0.0f, leftEdge, h), black);
        CSprite2d::DrawRect(CRect(rightEdge, 0.0f, w, h), black);
    }
    if (cy - radius > 0.5f) {
        const float topEdge = (std::min)(h, cy - radius + 1.0f);
        const float botEdge = (std::max)(0.0f, cy + radius - 1.0f);
        CSprite2d::DrawRect(CRect(0.0f, 0.0f, w, topEdge), black);
        CSprite2d::DrawRect(CRect(0.0f, botEdge, w, h), black);
    }
}

__declspec(naked) void Render2dSniperBordersHook() {
    __asm {
        pushad
        pushfd
        call DrawSniperScopeBorders
        popfd
        popad
        push kRender2dSniperBordersEnd
        ret
    }
}

void __cdecl ComputeMvlScopeLayout(int weaponType, int isFullscreenScope, MvlScopeLayout* out) {
    const float w = static_cast<float>(RsGlobal.maximumWidth);
    const float h = static_cast<float>(RsGlobal.maximumHeight);
    out->w = w;
    out->h = h;
    out->cx = w * 0.5f;
    out->cy = h * 0.5f;

    if (isFullscreenScope != 0 || w <= 0.0f || h <= 0.0f) {
        out->marginX = 0.0f;
        out->marginY = 0.0f;
        return;
    }

    if (weaponType == kWeaponTypeCamera) {
        // Canonical centered 4:3 camera viewfinder (80% of 4:3 height & width -> 1152x864 at 1920x1080).
        const float boxW = (std::min)(w, h * (4.0f / 3.0f));
        const float boxH = boxW * 0.75f;
        const float halfW = boxW * (256.0f / 640.0f);
        const float halfH = boxH * (192.0f / 480.0f);
        out->marginX = out->cx - halfW;
        out->marginY = out->cy - halfH;
        return;
    }

    // Sniper Rifle (28), Laser Scope (29), or MVL custom non-fullscreen sniper:
    // Full-height 1:1 circular aperture matching DrawSniperScopeBorders() with zero top/bottom black bars.
    const float radius = (std::min)(w, h) * 0.5f;
    out->marginX = out->cx - radius;
    out->marginY = out->cy - radius;
}

__declspec(naked) void MvlScopeMarginsHook() {
    __asm {
        pushad
        pushfd
        movzx eax, bl
        push offset g_mvlLayout
        push eax
        push edi
        call ComputeMvlScopeLayout
        add esp, 12
        popfd
        popad

        movss xmm3, dword ptr [g_mvlLayout.w]
        movss xmm4, dword ptr [g_mvlLayout.h]
        movss xmm6, dword ptr [g_mvlLayout.cx]
        movss xmm7, dword ptr [g_mvlLayout.cy]
        movss xmm1, dword ptr [g_mvlLayout.marginX]
        movss xmm2, dword ptr [g_mvlLayout.marginY]

        movss dword ptr [ebp - 0x44], xmm3
        movss dword ptr [ebp - 0x3c], xmm4
        movss dword ptr [ebp - 0x20], xmm6
        movss dword ptr [ebp - 0x24], xmm7
        movss dword ptr [ebp - 0x14], xmm1
        movss dword ptr [ebp - 0x1c], xmm2

        jmp dword ptr [g_mvlResumeAddr]
    }
}

void UpdateVanillaScaleFloats() {
    const float w = static_cast<float>(RsGlobal.maximumWidth);
    const float h = static_cast<float>(RsGlobal.maximumHeight);
    if (w <= 0.0f || h <= 0.0f) {
        return;
    }

    const float radius = (std::min)(w, h) * 0.5f;
    g_sniperScaleX = radius / (w * 210.0f);
    g_sniperScaleY = radius / (h * 210.0f);

    const float boxW = (std::min)(w, h * (4.0f / 3.0f));
    const float boxH = boxW * 0.75f;
    const float halfW = boxW * (256.0f / 640.0f);
    const float halfH = boxH * (192.0f / 480.0f);
    g_cameraScaleX = halfW / (w * 256.0f);
    g_cameraScaleY = halfH / (h * 192.0f);
}

void EnsureFmulOperand(std::uintptr_t instrAddr, const float* targetPtr) {
    const auto* bytes = reinterpret_cast<const unsigned char*>(instrAddr);
    if (bytes[0] != 0xD8u || bytes[1] != 0x0Du) {
        return;
    }
    const std::uintptr_t desired = reinterpret_cast<std::uintptr_t>(targetPtr);
    std::uintptr_t current = 0;
    std::memcpy(&current, bytes + 2, sizeof(current));
    if (current != desired) {
        plugin::patch::SetPointer(instrAddr + 2, const_cast<float*>(targetPtr));
    }
}

void TryPatchMvlScope() {
    if (g_mvlPatched || g_mvlPatchCheckedNoMatch) {
        return;
    }
    HMODULE hMvl = GetModuleHandleA("vehmod_retail.dll");
    if (!hMvl) {
        return;
    }

    const auto base = reinterpret_cast<std::uintptr_t>(hMvl);
    const std::uintptr_t marginsAddr = base + kMvlScopeMarginsRva;
    const std::uintptr_t resumeAddr = base + kMvlScopeResumeRva;
    const std::uintptr_t extraBarsJbeAddr = base + kMvlExtraBarsJbeRva;

    static constexpr unsigned char kExpectedMarginsSig[16] = {
        0x66, 0x0F, 0x6E, 0x1D, 0xE4, 0x48, 0x9B, 0x00,
        0x66, 0x0F, 0x6E, 0x25, 0xE8, 0x48, 0x9B, 0x00,
    };
    static constexpr unsigned char kExpectedResumeSig[7] = {
        0xC7, 0x45, 0xF0, 0xFF, 0xFF, 0xFF, 0xFF,
    };
    static constexpr unsigned char kExpectedJbeSig[2] = { 0x76, 0x69 };

    if (std::memcmp(reinterpret_cast<const void*>(marginsAddr), kExpectedMarginsSig, sizeof(kExpectedMarginsSig)) != 0 ||
        std::memcmp(reinterpret_cast<const void*>(resumeAddr), kExpectedResumeSig, sizeof(kExpectedResumeSig)) != 0 ||
        std::memcmp(reinterpret_cast<const void*>(extraBarsJbeAddr), kExpectedJbeSig, sizeof(kExpectedJbeSig)) != 0) {
        g_mvlPatchCheckedNoMatch = true;
        OutputDebugStringA("RemixCoreVC: MVL scope signature mismatch; skipped MVL scope patch.\n");
        return;
    }

    g_mvlResumeAddr = resumeAddr;
    plugin::patch::RedirectJump(marginsAddr, MvlScopeMarginsHook);
    plugin::patch::SetUChar(extraBarsJbeAddr, 0xEBu); // jbe -> jmp (skip hardcoded 329.5px side bars)

    // Refine outer UV edge inset from 0.01f -> 0.5/128.0 inside MVL's 4-quadrant scope draw loop
    // so full-height sniper scope kisses top/bottom cleanly without wrap bleed or edge clipping.
    for (std::uintptr_t addr = base + kMvlUvPatchStartRva + 3; addr + 4 <= base + kMvlUvPatchEndRva; ++addr) {
        const auto* p = reinterpret_cast<const unsigned char*>(addr);
        if (p[-3] != 0xC7u || p[-2] != 0x45u) {
            continue;
        }
        std::uint32_t bits = 0;
        std::memcpy(&bits, p, sizeof(bits));
        if (bits == kOldOuterUvBits) {
            plugin::patch::SetUInt(addr, kNewOuterUvBits);
        }
    }

    g_mvlPatched = true;
    OutputDebugStringA("RemixCoreVC: MVL sniper scope & camera viewfinder aspect/border fix installed.\n");
}

void EnsureRuntimePatches() {
    if (reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)) != 0x400000u ||
        plugin::GetGameVersion() != GAME_10EN) {
        return;
    }

    if (!g_borderHookInstalled) {
        static constexpr unsigned char kExpectedBorderSig[6] = { 0xDB, 0x05, 0xE4, 0x48, 0x9B, 0x00 };
        if (std::memcmp(reinterpret_cast<const void*>(kRender2dSniperBordersStart),
                        kExpectedBorderSig, sizeof(kExpectedBorderSig)) == 0) {
            plugin::patch::RedirectJump(kRender2dSniperBordersStart, Render2dSniperBordersHook);
            plugin::patch::SetUChar(kRender2dSniperBordersStart + 5, 0x90u);
            g_borderHookInstalled = true;
            OutputDebugStringA("RemixCoreVC: Sniper scope border hook installed.\n");
        }
    }

    if (!g_uvPatched) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, reinterpret_cast<const void*>(kHudOuterUvMinFloat), sizeof(bits));
        if (bits == kOldOuterUvBits) {
            plugin::patch::SetFloat(kHudOuterUvMinFloat, kExactOuterUvMin);
        }
        g_uvPatched = true;
    }

    UpdateVanillaScaleFloats();
    EnsureFmulOperand(kHudSniperScaleXInstr, &g_sniperScaleX);
    EnsureFmulOperand(kHudSniperScaleYInstr, &g_sniperScaleY);
    EnsureFmulOperand(kHudCameraScaleXInstr, &g_cameraScaleX);
    EnsureFmulOperand(kHudCameraScaleYInstr, &g_cameraScaleY);

    TryPatchMvlScope();
}

struct ScopeViewfinderFix {
    ScopeViewfinderFix() {
        // Defer until drawHudEvent (after GTAVC.WidescreenFix onGameInitEvent finishes scanning
        // CHud 1/640 & 1/448 operand indices so radar/HUD exclusions stay 100% intact).
        plugin::Events::drawHudEvent += EnsureRuntimePatches;
    }
} scopeViewfinderFix;

} // namespace
