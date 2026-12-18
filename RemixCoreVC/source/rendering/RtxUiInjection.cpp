#include "rendering/RtxUiInjection.h"

#include "CScene.h"
#include "RenderWare.h"
#include "plugin.h"

#include <cstdint>
#include <cstring>
#include <iterator>
#include <windows.h>

#include "d3d8.hpp"

namespace {

// GTA Vice City 1.0 EN call sites bracketing 2D UI submission and frame present.
constexpr std::uintptr_t kRenderPickupTextCall = 0x4A61DB;     // Render2dStuff, immediately after drawingEvent (0x4A61D6)
constexpr std::uintptr_t kDrawAfterFadeIdleCall = 0x4A6138;    // Idle -> CHud::DrawAfterFade
constexpr std::uintptr_t kDrawAfterFadeFrontendCall = 0x4A5D3D;// FrontendIdle -> CHud::DrawAfterFade
constexpr std::uintptr_t kLoadingDefinedStateCall = 0x4A6A21;  // LoadingScreen -> DefinedState (before splash & bar)
constexpr std::uintptr_t kSplashDrawRectCall = 0x4A6966;       // Splash helper -> CSprite2d::DrawRect

constexpr std::uintptr_t kShowRasterCalls[5] = {
    0x4A5D6D, // FrontendIdle
    0x4A6168, // Idle
    0x4A69B7, // Splash helper
    0x4A6D68, // LoadingScreen
    0x4A704C, // Generic splash/present helper
};

constexpr std::uintptr_t kCachedPixelShaderAddr = 0x6DDE2C;

constexpr RwUInt32 kD3DTransformProjection = 3;
constexpr RwUInt32 kD3DRsZWriteEnable = 14;
constexpr RwUInt32 kD3DRsAlphaTestEnable = 15;
constexpr RwUInt32 kD3DRsAlphaBlendEnable = 27;
constexpr RwUInt32 kD3DRsFogEnable = 28;
constexpr RwUInt32 kD3DRsStencilEnable = 52;
constexpr RwUInt32 kD3DRsColorWriteEnable = 168;
constexpr RwUInt32 kColorWriteRgba = 0x0Fu;

struct Matrix4x4 {
    float m[4][4];
};

constexpr Matrix4x4 kIdentityMatrix = {{
    {1.0f, 0.0f, 0.0f, 0.0f},
    {0.0f, 1.0f, 0.0f, 0.0f},
    {0.0f, 0.0f, 1.0f, 0.0f},
    {0.0f, 0.0f, 0.0f, 1.0f},
}};

using VoidCdecl = void(__cdecl*)();
using DrawRectFn = void(__cdecl*)(const void*, const void*);
using ShowRasterFn = RwCamera*(__cdecl*)(RwCamera*);

bool g_installed = false;
bool g_deviceLost = false;
bool g_injectedThisFrame = false;
bool g_loggedFirstTrigger = false;

VoidCdecl g_origRenderPickupText = nullptr;
VoidCdecl g_origDrawAfterFadeIdle = nullptr;
VoidCdecl g_origDrawAfterFadeFrontend = nullptr;
VoidCdecl g_origLoadingDefinedState = nullptr;
DrawRectFn g_origSplashDrawRect = nullptr;
ShowRasterFn g_origShowRaster[5] = {};

bool isCallInstruction(std::uintptr_t address) {
    return *reinterpret_cast<const unsigned char*>(address) == 0xE8u;
}

template <typename Fn>
bool hookCall(std::uintptr_t address, Fn detour, Fn& original) {
    if (!isCallInstruction(address)) {
        return false;
    }
    std::int32_t rel = 0;
    std::memcpy(&rel, reinterpret_cast<const void*>(address + 1), sizeof(rel));
    original = reinterpret_cast<Fn>(static_cast<std::uintptr_t>(address + 5 + rel));
    plugin::patch::RedirectCall(address, detour);
    return original != nullptr;
}

void __cdecl onRenderPickupText() {
    rtx_ui_injection::ensureInjected();
    g_origRenderPickupText();
}

void __cdecl onDrawAfterFadeIdle() {
    rtx_ui_injection::ensureInjected();
    g_origDrawAfterFadeIdle();
}

void __cdecl onDrawAfterFadeFrontend() {
    rtx_ui_injection::ensureInjected();
    g_origDrawAfterFadeFrontend();
}

void __cdecl onLoadingDefinedState() {
    g_origLoadingDefinedState();
    rtx_ui_injection::ensureInjected();
}

void __cdecl onSplashDrawRect(const void* rect, const void* color) {
    rtx_ui_injection::ensureInjected();
    g_origSplashDrawRect(rect, color);
}

template <std::size_t Index>
RwCamera* __cdecl onShowRaster(RwCamera* camera) {
    RwCamera* result = g_origShowRaster[Index](camera);
    g_injectedThisFrame = false;
    return result;
}

} // namespace

namespace rtx_ui_injection {

void resetFrame() {
    g_injectedThisFrame = false;
}

void onDeviceLost() {
    g_injectedThisFrame = false;
    g_deviceLost = true;
}

void onDeviceReset() {
    g_injectedThisFrame = false;
    g_deviceLost = false;
}

void ensureInjected() {
    if (g_injectedThisFrame || g_deviceLost || !RwEngineInstance) {
        return;
    }
    if (RsGlobal.maximumWidth <= 0 || RsGlobal.maximumHeight <= 0) {
        return;
    }
    RwCamera* const mainCamera = Scene.m_pCamera;
    if (!mainCamera || RwCameraGetCurrentCameraMacro() != mainCamera || !RwCameraGetRaster(mainCamera)) {
        return;
    }

    // Trigger dxvk-remix's D3D9Rtx::isRenderingUI() deterministically once per frame
    // via a degenerate off-screen 2-triangle strip with fixed-function vertices,
    // orthographic projection (proj[3][3] == 1.0f), and ZWRITE disabled, while keeping
    // RenderWare 3.3's internal D3D8 state cache completely coherent.
    Matrix4x4 prevProjection{};
    RwD3D8GetTransform(kD3DTransformProjection, &prevProjection);
    const bool projectionChanged = std::memcmp(&prevProjection, &kIdentityMatrix, sizeof(Matrix4x4)) != 0;
    if (projectionChanged) {
        RwD3D8SetTransform(kD3DTransformProjection, &kIdentityMatrix);
    }

    void* prevRaster = nullptr;
    const bool hasPrevRaster = RwRenderStateGet(rwRENDERSTATETEXTURERASTER, &prevRaster) != FALSE;
    const bool rasterChanged = !hasPrevRaster || prevRaster != nullptr;
    if (rasterChanged) {
        RwRenderStateSet(rwRENDERSTATETEXTURERASTER, nullptr);
    }

    struct RwStateEntry {
        RwRenderState state;
        RwUInt32 desired;
        RwUInt32 previous;
        bool changed;
    } rwStates[] = {
        {rwRENDERSTATEZTESTENABLE, FALSE, 0, false},
        {rwRENDERSTATEZWRITEENABLE, FALSE, 0, false},
        {rwRENDERSTATEVERTEXALPHAENABLE, FALSE, 0, false},
        {rwRENDERSTATEFOGENABLE, FALSE, 0, false},
        {rwRENDERSTATECULLMODE, rwCULLMODECULLNONE, 0, false},
    };
    for (auto& entry : rwStates) {
        if (RwRenderStateGet(entry.state, &entry.previous) && entry.previous != entry.desired) {
            entry.changed = RwRenderStateSet(entry.state, reinterpret_cast<void*>(static_cast<std::uintptr_t>(entry.desired))) != FALSE;
        }
    }

    constexpr RwUInt32 kRwUnsetRenderState = 0xFFFFFFFFu;
    constexpr std::uintptr_t kRwD3DDeviceAddr = 0x7897A8u;
    IDirect3DDevice8* const d3dDevice = *reinterpret_cast<IDirect3DDevice8* const*>(kRwD3DDeviceAddr);

    struct D3DStateEntry {
        RwUInt32 state;
        RwUInt32 desired;
        RwUInt32 previous;
        bool changed;
        bool canRestore;
    } d3dStates[] = {
        {kD3DRsZWriteEnable, 0u, 0u, false, false},
        {kD3DRsAlphaTestEnable, 0u, 0u, false, false},
        {kD3DRsAlphaBlendEnable, 0u, 0u, false, false},
        {kD3DRsFogEnable, 0u, 0u, false, false},
        {kD3DRsStencilEnable, 0u, 0u, false, false},
        {kD3DRsColorWriteEnable, kColorWriteRgba, 0u, false, false},
    };
    const auto isPlausibleD3DState = [](RwUInt32 state, RwUInt32 value) {
        if (state == kD3DRsColorWriteEnable) {
            return (value & ~0x0Fu) == 0u;
        }
        return value <= 1u;
    };
    for (auto& entry : d3dStates) {
        RwUInt32 raw = kRwUnsetRenderState;
        RwD3D8GetRenderState(entry.state, &raw);
        RwUInt32 actual = raw;
        if (raw == kRwUnsetRenderState || !isPlausibleD3DState(entry.state, raw)) {
            DWORD devVal = 0;
            if (!d3dDevice ||
                FAILED(d3dDevice->GetRenderState(static_cast<D3DRENDERSTATETYPE>(entry.state), &devVal)) ||
                !isPlausibleD3DState(entry.state, static_cast<RwUInt32>(devVal))) {
                // Skip touching states whose live D3D value cannot be verified and restored.
                continue;
            }
            actual = static_cast<RwUInt32>(devVal);
        }
        entry.previous = actual;
        if (actual == entry.desired) {
            if (entry.state == kD3DRsColorWriteEnable && raw == kRwUnsetRenderState) {
                // Seed RW's cache once so per-atomic WorldMeshVC checks avoid device GetRenderState fallbacks.
                RwD3D8SetRenderState(kD3DRsColorWriteEnable, kColorWriteRgba);
            }
            continue;
        }
        entry.canRestore = true;
        entry.changed = RwD3D8SetRenderState(entry.state, entry.desired) != FALSE;
    }

    const RwUInt32 prevPixelShader = *reinterpret_cast<const RwUInt32*>(kCachedPixelShaderAddr);
    const bool pixelShaderChanged = prevPixelShader != 0u;
    if (pixelShaderChanged) {
        RwD3D8SetPixelShader(0u);
    }

    const RwReal nearZ = RwIm2DGetNearScreenZ();
    RwIm2DVertex vertices[4]{};
    for (auto& v : vertices) {
        RwIm2DVertexSetScreenX(&v, -2.0f);
        RwIm2DVertexSetScreenY(&v, -2.0f);
        RwIm2DVertexSetScreenZ(&v, nearZ);
        RwIm2DVertexSetRecipCameraZ(&v, 1.0f);
        RwIm2DVertexSetIntRGBA(&v, 0, 0, 0, 0);
        RwIm2DVertexSetU(&v, 0.0f, 1.0f);
        RwIm2DVertexSetV(&v, 0.0f, 1.0f);
    }

    if (RwIm2DRenderPrimitive(rwPRIMTYPETRISTRIP, vertices, 4)) {
        g_injectedThisFrame = true;
        if (!g_loggedFirstTrigger) {
            g_loggedFirstTrigger = true;
            OutputDebugStringA("RemixCoreVC: Deterministic RTX UI injection triggered.\n");
        }
    }

    if (pixelShaderChanged) {
        RwD3D8SetPixelShader(prevPixelShader);
    }
    for (std::size_t i = std::size(d3dStates); i-- > 0;) {
        if (d3dStates[i].changed && d3dStates[i].canRestore) {
            RwD3D8SetRenderState(d3dStates[i].state, d3dStates[i].previous);
        }
    }
    for (std::size_t i = std::size(rwStates); i-- > 0;) {
        if (rwStates[i].changed) {
            RwRenderStateSet(rwStates[i].state, reinterpret_cast<void*>(static_cast<std::uintptr_t>(rwStates[i].previous)));
        }
    }
    if (rasterChanged && hasPrevRaster) {
        RwRenderStateSet(rwRENDERSTATETEXTURERASTER, prevRaster);
    }
    if (projectionChanged) {
        RwD3D8SetTransform(kD3DTransformProjection, &prevProjection);
    }
}

void install() {
    g_deviceLost = false;
    g_injectedThisFrame = false;
    if (g_installed) {
        return;
    }
    if (reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)) != 0x400000u ||
        plugin::GetGameVersion() != GAME_10EN) {
        return;
    }
    g_installed = true;

    const bool okPickup = hookCall(kRenderPickupTextCall, onRenderPickupText, g_origRenderPickupText);
    const bool okAfterIdle = hookCall(kDrawAfterFadeIdleCall, onDrawAfterFadeIdle, g_origDrawAfterFadeIdle);
    const bool okAfterFe = hookCall(kDrawAfterFadeFrontendCall, onDrawAfterFadeFrontend, g_origDrawAfterFadeFrontend);
    const bool okLoading = hookCall(kLoadingDefinedStateCall, onLoadingDefinedState, g_origLoadingDefinedState);
    const bool okSplash = hookCall(kSplashDrawRectCall, onSplashDrawRect, g_origSplashDrawRect);

    hookCall(kShowRasterCalls[0], onShowRaster<0>, g_origShowRaster[0]);
    hookCall(kShowRasterCalls[1], onShowRaster<1>, g_origShowRaster[1]);
    hookCall(kShowRasterCalls[2], onShowRaster<2>, g_origShowRaster[2]);
    hookCall(kShowRasterCalls[3], onShowRaster<3>, g_origShowRaster[3]);
    hookCall(kShowRasterCalls[4], onShowRaster<4>, g_origShowRaster[4]);

    plugin::Events::menuDrawingEvent.before += [] { ensureInjected(); };
    plugin::Events::renderSceneEvent.before += [] { resetFrame(); };
    plugin::Events::restartGameEvent += [] { resetFrame(); };

    if (okPickup || okAfterIdle || okAfterFe || okLoading || okSplash) {
        OutputDebugStringA("RemixCoreVC: Deterministic RTX UI injection hooks installed.\n");
    }
}

} // namespace rtx_ui_injection

extern "C" __declspec(dllexport) void __cdecl VCRTX_EnsureRtxInjectedV1() {
    rtx_ui_injection::ensureInjected();
}
