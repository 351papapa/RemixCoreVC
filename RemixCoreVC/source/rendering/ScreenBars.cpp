#include "plugin.h"
#include "CDraw.h"
#include "CMenuManager.h"
#include "CRGBA.h"
#include "CRect.h"
#include "CSprite2d.h"
#include "RenderWare.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr uintptr_t kCameraFadeDrawRectCall = 0x4A7233;
constexpr uintptr_t kIntroSplashDrawCall = 0x4A72AE;
constexpr uintptr_t kOutroLogoDrawCall = 0x4958F9;
constexpr uintptr_t kOutroSplashDrawCall = 0x495951;
constexpr uintptr_t kDrawRect = 0x577B00;
constexpr uintptr_t kDrawGradientSprite = 0x578640;
constexpr uintptr_t kDrawColoredSprite = 0x578710;
constexpr uintptr_t kDrawRectIm2DCall = 0x577B64;
constexpr uintptr_t kIm2DRenderPrimitive = 0x649C10;
constexpr RwUInt32 kD3DTransformProjection = 3;
constexpr float kScreenEdgeTolerance = 2.0f;
constexpr RwUInt32 kOpaqueBlack = 0xff000000;

struct Projection {
    float rows[4][4];
};

using DrawRect = void(__cdecl*)(const CRect&, const CRGBA&);
using DrawGradientSprite = void(__thiscall*)(CSprite2d*, const CRect&, const CRGBA&, const CRGBA&, const CRGBA&, const CRGBA&);
using DrawColoredSprite = void(__thiscall*)(CSprite2d*, const CRect&, const CRGBA&);
using RenderPrimitive = RwBool(__cdecl*)(RwPrimitiveType, RwIm2DVertex*, RwInt32);

class ScopedUiProjection {
public:
    ScopedUiProjection() {
        // Remix recognizes this projection marker with depth writes off.
        // The native XYZRHW vertices already carry screen coordinates.
        RwD3D8GetTransform(kD3DTransformProjection, &previous);
        changed = previous.rows[3][3] != 1.0f;
        if (changed) {
            Projection projection = previous;
            projection.rows[3][3] = 1.0f;
            RwD3D8SetTransform(kD3DTransformProjection, &projection);
        }
    }

    ~ScopedUiProjection() {
        if (changed) {
            RwD3D8SetTransform(kD3DTransformProjection, &previous);
        }
    }

private:
    Projection previous{};
    bool changed = false;
};

class ScopedSplashRendering {
public:
    ScopedSplashRendering() {
        // Textured sprites inherit RenderWare state from their caller. DoFade can
        // leave depth writes on after its black rectangle, which defeats UI detection.
        for (auto& state : states) {
            if (RwRenderStateGet(state.name, &state.previous) && state.previous != state.value)
                state.changed = RwRenderStateSet(state.name, reinterpret_cast<void*>(state.value));
        }
    }

    ~ScopedSplashRendering() {
        for (const auto& state : states) {
            if (state.changed)
                RwRenderStateSet(state.name, reinterpret_cast<void*>(state.previous));
        }
    }

private:
    ScopedUiProjection ui;
    struct State {
        RwRenderState name;
        RwUInt32 value;
        RwUInt32 previous = 0;
        RwBool changed = false;
    } states[5] = {
        {rwRENDERSTATEZTESTENABLE, FALSE},
        {rwRENDERSTATEZWRITEENABLE, FALSE},
        {rwRENDERSTATEVERTEXALPHAENABLE, TRUE},
        {rwRENDERSTATESRCBLEND, rwBLENDSRCALPHA},
        {rwRENDERSTATEDESTBLEND, rwBLENDINVSRCALPHA},
    };
};

bool HasVisibleFadeRect(const CRect& rect) {
    const float width = static_cast<float>(RsGlobal.maximumWidth);
    const float height = static_cast<float>(RsGlobal.maximumHeight);
    if (width <= 0.0f || height <= 0.0f ||
        !std::isfinite(rect.left) || !std::isfinite(rect.right) ||
        !std::isfinite(rect.top) || !std::isfinite(rect.bottom)) {
        return false;
    }

    const float left = (std::min)(rect.left, rect.right);
    const float right = (std::max)(rect.left, rect.right);
    const float top = (std::min)(rect.top, rect.bottom);
    const float bottom = (std::max)(rect.top, rect.bottom);
    return (std::max)(left, 0.0f) < (std::min)(right, width) &&
           (std::max)(top, 0.0f) < (std::min)(bottom, height);
}

void __cdecl DrawCameraFade(const CRect& rect, const CRGBA& color) {
    const auto draw = reinterpret_cast<DrawRect>(kDrawRect);
    if (FrontEndMenuManager.m_bMenuActive || CDraw::FadeValue == 0 || color.a == 0 || !HasVisibleFadeRect(rect)) {
        draw(rect, color);
        return;
    }

    const ScopedUiProjection ui;
    draw(rect, color);
}

void __fastcall DrawIntroSplash(CSprite2d* sprite, void*, const CRect& rect,
    const CRGBA& a, const CRGBA& b, const CRGBA& c, const CRGBA& d) {
    const ScopedSplashRendering ui;
    reinterpret_cast<DrawGradientSprite>(kDrawGradientSprite)(sprite, rect, a, b, c, d);
}

void __fastcall DrawOutroSprite(CSprite2d* sprite, void*, const CRect& rect, const CRGBA& color) {
    const ScopedSplashRendering ui;
    reinterpret_cast<DrawColoredSprite>(kDrawColoredSprite)(sprite, rect, color);
}

bool IsScreenBar(const RwIm2DVertex* vertices) {
    const float width = static_cast<float>(RsGlobal.maximumWidth);
    const float height = static_cast<float>(RsGlobal.maximumHeight);
    if (width <= 0.0f || height <= 0.0f)
        return false;

    float left = vertices[0].x, right = left;
    float top = vertices[0].y, bottom = top;
    for (unsigned i = 0; i < 4; ++i) {
        const auto& vertex = vertices[i];
        if (vertex.emissiveColor != kOpaqueBlack || !std::isfinite(vertex.x) || !std::isfinite(vertex.y))
            return false;
        left = (std::min)(left, vertex.x);
        right = (std::max)(right, vertex.x);
        top = (std::min)(top, vertex.y);
        bottom = (std::max)(bottom, vertex.y);
    }
    const float barWidth = right - left;
    const float barHeight = bottom - top;
    const bool touchesLeft = std::abs(left) <= kScreenEdgeTolerance;
    const bool touchesRight = std::abs(right - width) <= kScreenEdgeTolerance;
    const bool touchesTop = std::abs(top) <= kScreenEdgeTolerance;
    const bool touchesBottom = std::abs(bottom - height) <= kScreenEdgeTolerance;
    return (touchesLeft && touchesRight && (touchesTop || touchesBottom) &&
            barHeight > 0.0f && barHeight < height * 0.5f) ||
           (touchesTop && touchesBottom && (touchesLeft || touchesRight) &&
            barWidth > 0.0f && barWidth < width * 0.5f);
}

RwBool __cdecl RenderScreenBar(RwPrimitiveType primitive, RwIm2DVertex* vertices, RwInt32 count) {
    const auto render = reinterpret_cast<RenderPrimitive>(kIm2DRenderPrimitive);
    if (FrontEndMenuManager.m_bMenuActive || primitive != rwPRIMTYPETRIFAN ||
        count != 4 || !vertices || !IsScreenBar(vertices))
        return render(primitive, vertices, count);

    const ScopedUiProjection ui;
    return render(primitive, vertices, count);
}

void InstallScreenBars() {
    if (reinterpret_cast<UINT_PTR>(GetModuleHandleW(nullptr)) != 0x400000 ||
        plugin::GetGameVersion() != GAME_10EN)
        return;

    // DoFade has already selected the native or Widescreen Fix content rectangle.
    constexpr unsigned char nativeFadeCall[] = {0xe8, 0xc8, 0x08, 0x0d, 0x00};
    const auto* const fadeCall = reinterpret_cast<const void*>(kCameraFadeDrawRectCall);
    if (std::memcmp(fadeCall, nativeFadeCall, sizeof(nativeFadeCall)) == 0) {
        plugin::patch::RedirectCall(kCameraFadeDrawRectCall, DrawCameraFade);
        OutputDebugStringA("RemixCoreVC: Camera fade raster hook installed.\n");
    }

    // Preserve the native texture, timing, and corner colors. Hook the exact
    // callers so Widescreen Fix's inline sprite detours still run normally.
    constexpr unsigned char introDraw[] = {0xe8, 0x8d, 0x13, 0x0d, 0x00};
    constexpr unsigned char outroLogoDraw[] = {0xe8, 0x12, 0x2e, 0x0e, 0x00};
    constexpr unsigned char outroSplashDraw[] = {0xe8, 0xba, 0x2d, 0x0e, 0x00};
    if (std::memcmp(reinterpret_cast<const void*>(kIntroSplashDrawCall), introDraw, sizeof(introDraw)) == 0) {
        plugin::patch::RedirectCall(kIntroSplashDrawCall, DrawIntroSplash);
        OutputDebugStringA("RemixCoreVC: Textured intro fade hook installed.\n");
    }
    if (std::memcmp(reinterpret_cast<const void*>(kOutroLogoDrawCall), outroLogoDraw, sizeof(outroLogoDraw)) == 0 &&
        std::memcmp(reinterpret_cast<const void*>(kOutroSplashDrawCall), outroSplashDraw, sizeof(outroSplashDraw)) == 0) {
        plugin::patch::RedirectCall(kOutroLogoDrawCall, DrawOutroSprite);
        plugin::patch::RedirectCall(kOutroSplashDrawCall, DrawOutroSprite);
        OutputDebugStringA("RemixCoreVC: Textured outro fade hooks installed.\n");
    }

    // The call is inside the native DrawRect. Widescreen's animated
    // bars also reach this code through its original DrawRect trampoline.
    constexpr unsigned char nativeCall[] = {0xe8, 0xa7, 0x20, 0x0d, 0x00};
    const auto* const call = reinterpret_cast<const void*>(kDrawRectIm2DCall);
    if (std::memcmp(call, nativeCall, sizeof(nativeCall)) == 0)
        plugin::patch::RedirectCall(kDrawRectIm2DCall, RenderScreenBar);
}

struct ScreenBars {
    ScreenBars() { plugin::Events::initRwEvent += InstallScreenBars; }
} screenBars;

} // namespace
