#include "CoreIni.h"
#include "CoreBisection.h"
#define REMIXCORE_HOST_API_EXPORTS 1
#include "../../include/worldmesh/core_host_api.h"
#undef REMIXCORE_HOST_API_EXPORTS
#include "GameLogPath.h"
#include "Config.h"
#include "remix_queued_frame_state.h"
/**
 * GTA Vice City - RTX Remix Vehicle Color Fix  v10 (merged into ColorFixRemixPlus)
 *
 * 并入 ColorFixRemixPlus (RTXSphere.asi) 后不再自带 DllMain，
 * 由主插件在 initGameEvent 时调用 ColorFix_Install() 安装钩子。
 *
 * v8: 同时处理半透明材质（车窗等），判断条件加入 Alpha 通道检测。
 *
 * v9: 爆炸(烧毁)后载具颜色修正 —— 原方案监控 D3DRS_AMBIENT，
 *     经反汇编确认该游戏的环境光写入不经过 RwD3D8SetRenderState，
 *     检测失效，废弃。
 *
 * v10: 直接检测载具状态。依据 reVC 确认：载具爆炸后游戏设置
 *     bRenderScorched = true (BlowUpCar)，原版靠把环境光压到 0.1
 *     模拟烧毁变黑 (src/vehicles/Vehicle.cpp:232-233)。RTX Remix
 *     没有逐物体环境光，所以本版由主插件在 Events::vehicleRenderEvent
 *     里读取 CVehicle::bRenderScorched 并通过 ColorFix_SetScorchedFlag
 *     传入；绘制载具原子时把材质颜色 RGB 乘 ScorchScale（默认 0.1，
 *     可在 RTXLights.ini [ColorFix] 分区配置）模拟变黑。
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstddef>
#include <atomic>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <cstdarg>
#include <charconv>
#include <unordered_map>
#include <vector>

#include "colorfix.h"
#include "WorldMeshModule.h"
#include "DiagnosticLog.h"
#include "CEntity.h"
#include "CVehicle.h"
#include "CVehicleModelInfo.h"
#include "CSimpleModelInfo.h"
#include "plugin.h"

static_assert(offsetof(RpMaterial, color) == 4 && offsetof(RpMaterial, surfaceProps) == 12,
    "RpMaterial layout mismatch for RwD3D8SetSurfaceProperties car-paint lookup");

// ============================================================
// 诊断日志（测试用，可随时移除）
// 写到游戏目录 logs/RTXSphere_colorfix.log
// ============================================================
static void CF_Log(const char* fmt, ...)
{
    static const bool enabled = [] {
        wchar_t exe[MAX_PATH]{};
        const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        if (length == 0 || length >= MAX_PATH) return true;
        const auto ini = vcconfig::path(std::filesystem::path(exe).parent_path(), L"PluginLogging.ini");
        return coreini::readIntW(L"RTXSphere", L"EnableLog", 1, ini.c_str()) != 0;
    }();
    if (!enabled) return;
    static DiagnosticLog log(GameLogPath("RTXSphere_colorfix.log"));
    va_list ap;
    va_start(ap, fmt);
    log.appendV(fmt, ap);
    va_end(ap);
}

 // ============================================================
 // D3D 常量
 // ============================================================
#define D3DRS_TEXTUREFACTOR       60
// Reserved D3D9 render state carrying the per-drawcall wet tag
// (see I:\0822\DrawcallWetnessTag_PORT_GUIDE.md). Passed through d3d8to9
// unchanged and stored by the REMIX PLUS runtime (D3D9DeviceEx).
#define D3DRS_WET_TAG             210
#define D3DTSS_COLOROP            1
#define D3DTSS_COLORARG1          2
#define D3DTSS_COLORARG2          3
#define D3DTSS_ALPHAOP            4
#define D3DTSS_ALPHAARG1          5
#define D3DTSS_ALPHAARG2          6
#define D3DTOP_MODULATE           4
#define D3DTA_TEXTURE             2
#define D3DTA_TFACTOR             3
#define D3DTA_CURRENT             1

// ============================================================
// 烧毁(爆炸)常量与配置
//
// 依据 reVC (src/vehicles/Vehicle.cpp:232-233)：
//     if (bRenderScorched)
//         WorldReplaceNormalLightsWithScorched(Scene.world, 0.1f);
// 原版把环境光压到 0.1 模拟变黑；Remix 没有逐物体环境光，
// 因此用材质颜色乘 g_scorchScale 直接模拟同样的效果。
// 该值可在 RTXLights.ini 的 [ColorFix] ScorchScale 中配置。
// ============================================================
static float g_scorchScale = 0.1f;   // 烧毁时材质颜色 RGB 乘数（与原版环境光 0.1 一致）

// ============================================================
// RenderWare D3D8 Set 函数
// ============================================================
typedef int(__cdecl* tSetRS)(unsigned int state, unsigned int value);
typedef int(__cdecl* tSetTSS)(unsigned int stage, unsigned int type, unsigned int value);

static tSetRS  RwSetRS = (tSetRS)0x6582A0;
static tSetTSS RwSetTSS = (tSetTSS)0x658310;

// ============================================================
// WetTagProbe (Milestone 0): device-direct write of renderstate 210.
//
// The in-exe RwD3D8SetRenderState wrapper (0x6582A0) only caches states into
// RenderWare's internal dirty list (table 0x7885A8, flush skips states the RW
// D3D8 driver does not recognise - observed 2026-09-04: plugin publishes the
// tag, bridge client never receives SetRenderState(210)). The D3D8 device
// vtable approach also failed (0x65F140 is not a device getter; crashed).
// Working route: call the custom d3d8to9 export D3D8to9_SetDirectRenderState
// which forwards straight to the underlying IDirect3DDevice9 (bridge client).
// ============================================================
typedef long (__stdcall* tD3D8DirectRS)(unsigned int state, unsigned int value);
static tD3D8DirectRS s_directRS = nullptr;
static bool s_directRSResolved = false;
static unsigned int s_devSet210Count = 0;

static int SetWetTagDev(unsigned int value)
{
    if (!s_directRSResolved)
    {
        s_directRSResolved = true;
        HMODULE h = GetModuleHandleA("d3d8.dll");
        if (h)
            s_directRS = (tD3D8DirectRS)GetProcAddress(h, "D3D8to9_SetDirectRenderState");
        if (!s_directRS)
            CF_Log("[wettag] d3d8to9 direct RS export NOT FOUND (need fork build of d3d8.dll)\n");
    }
    if (!s_directRS) return -1;
    long hr = s_directRS(D3DRS_WET_TAG, value);
    ++s_devSet210Count;
    if (s_devSet210Count <= 8 || (hr != 0 && (s_devSet210Count & 0x3F) == 0))
        CF_Log("[wettag] d3d8direct(210, 0x%08X) hr=%d (#%u)\n", value, hr, s_devSet210Count);
    return (int)hr;
}

// The old runtime already ignored the retired 211/212 car-paint states.
static int SetDirectRSDev(unsigned int state, unsigned int value)
{
    (void)state; (void)value; return -1; // No consumer exists in either runtime.
}

// ============================================================
// MinHook
// ============================================================
typedef int (WINAPI* tMH_Initialize)();
typedef int (WINAPI* tMH_CreateHook)(void* target, void* detour, void** original);
typedef int (WINAPI* tMH_EnableHook)(void* target);

static bool g_colorFixInstalled = false;

// ============================================================
// ColorFixRGBA
// ============================================================
#pragma pack(push, 1)
struct ColorFixRGBA { unsigned char r, g, b, a; };
#pragma pack(pop)

// ============================================================
// 状态
// ============================================================
static bool g_colored = false;
static unsigned char g_R, g_G, g_B, g_A;

// 当前是否正在渲染"烧毁(爆炸)"的载具。
// 由主插件在 Events::vehicleRenderEvent 中设置：
//   vehicleRenderEvent  -> v->bRenderScorched
//   pedRenderEvent      -> false
//   objectRenderEvent   -> false
//   renderSceneEvent    -> false
// Every non-vehicle class transition also clears this flag. Buildings and
// roads do not pass through pedRenderEvent/objectRenderEvent.
// 渲染线程与游戏主线程是同一线程，无需加锁。
static bool g_scorched = false;

// WetTagProbe (M1/M2 - REMOVE AFTER VERIFICATION):
// rain strength published by RTXLights.asi (ColorFix_SetWetTag) combined with
// the current render-window class (ColorFix_SetRenderClass: 1 = vehicle,
// 2 = world/road) into a composed tag. Pushed to reserved renderstate 210 only
// when the composed value changes (see SyncWetTag below).
static unsigned int g_rainStrength = 0;
static unsigned int g_wetClass = 2;
static unsigned int g_wetSurfaceFlags = 0x200u;
static constexpr unsigned int kGlobalWetStrength = 0x00100000u;
static constexpr unsigned int kWetTagVehiclePaintPrimary = 0x00010000u;
static constexpr unsigned int kWetTagVehiclePaintSecondary = 0x00020000u;
static constexpr unsigned int kUnpublishedWetStrength = 256u;

// Per-material primary/secondary vehicle car-paint registry (1 = primary, 2 = secondary).
// Populated from CVehicleModelInfo::m_apMaterialsPrimary / m_apMaterialsSecondary via
// FindEditableMaterialList + lazy vehicle-model scans (covers vanilla + MVL + detached parts)
// and pruned in RpMaterialDestroy when a material is actually freed.
static std::unordered_map<const void*, uint8_t> g_paintMaterials;
static std::unordered_map<const void*, const void*> g_scannedVehicleClumps;
static bool g_vehiclePaintTagEnabled = true;
static unsigned int g_currentPaintFlags = 0;
static unsigned int s_paintPrimaryHits = 0;
static unsigned int s_paintSecondaryHits = 0;

static void RegisterVehiclePaintMaterials(CVehicleModelInfo* vmi)
{
    if (!vmi) return;
    g_scannedVehicleClumps[vmi] = vmi->m_pClump;
    unsigned int addedPrimary = 0;
    unsigned int addedSecondary = 0;
    for (int i = 0; i < 24; ++i) {
        RpMaterial* mat = vmi->m_apMaterialsPrimary[i];
        if (!mat) break;
        auto it = g_paintMaterials.find(mat);
        if (it == g_paintMaterials.end() || it->second != 1u) {
            g_paintMaterials[mat] = 1u;
            ++addedPrimary;
        }
    }
    for (int i = 0; i < 20; ++i) {
        RpMaterial* mat = vmi->m_apMaterialsSecondary[i];
        if (!mat) break;
        auto it = g_paintMaterials.find(mat);
        if (it == g_paintMaterials.end()) {
            g_paintMaterials[mat] = 2u;
            ++addedSecondary;
        }
    }
    if (addedPrimary || addedSecondary) {
        static unsigned int s_loggedModels = 0;
        if (++s_loggedModels <= 24) {
            CF_Log("[carpaint] registered model='%.10s' primary=+%u secondary=+%u (tracked=%zu)\n",
                vmi->m_szGameName, addedPrimary, addedSecondary, g_paintMaterials.size());
        }
    }
}

typedef int(__fastcall* tFindEditableMaterialList)(CVehicleModelInfo* self, void* edx);
static tFindEditableMaterialList oFindEditableMaterialList = nullptr;

static int __fastcall hkFindEditableMaterialList(CVehicleModelInfo* self, void* edx)
{
    int result = oFindEditableMaterialList(self, edx);
    RegisterVehiclePaintMaterials(self);
    return result;
}

typedef RwBool(__cdecl* tRpMaterialDestroy)(RpMaterial* material);
static tRpMaterialDestroy oRpMaterialDestroy = nullptr;

static RwBool __cdecl hkRpMaterialDestroy(RpMaterial* material)
{
    if (material && material->refCount <= 1 && !g_paintMaterials.empty()) {
        g_paintMaterials.erase(material);
    }
    return oRpMaterialDestroy(material);
}
enum class WetStrengthCapability { Unknown, Supported, Unsupported };
static WetStrengthCapability s_wetStrengthCapability = WetStrengthCapability::Unknown;
static unsigned int s_publishedWetStrength = kUnpublishedWetStrength;
static ULONGLONG s_wetStrengthRetryAfter = 0;

// API mesh submissions share the exact entity classification and rain state.
extern "C" __declspec(dllexport) unsigned int __cdecl RemixCoreVC_GetCurrentWetTag()
{
    if (!corebench::enabled(corebench::WetTags)) return 0;
    return (g_wetClass << 24) | g_wetSurfaceFlags | (g_rainStrength & 0xFFu);
}


// Change-driven sync: only pushes the wet tag over IPC when the value changed.
// Per-drawcall set/reset would do two synchronous client<->server round trips
// PER draw (thousands per frame) which collapsed the frame rate (observed
// 2026-09-04). The final design will do the same: push on class-window
// transitions (vehicle/road), not per drawcall.
static unsigned int s_lastSentWetTag = 0xFFFFFFFFu;

static void ResetWetTagDevice()
{
    s_lastSentWetTag = 0xFFFFFFFFu;
    s_wetStrengthCapability = WetStrengthCapability::Unknown;
    s_publishedWetStrength = kUnpublishedWetStrength;
    s_wetStrengthRetryAfter = 0;
}

static void PublishWetStrength(unsigned int strength)
{
    if (!corebench::enabled(corebench::WetTags) || !g_remixInitialized || !g_remixInterface.GetGameValue || !g_remixInterface.SetGameValue) {
        s_publishedWetStrength = kUnpublishedWetStrength;
        return;
    }
    if (s_wetStrengthCapability == WetStrengthCapability::Unsupported || strength == s_publishedWetStrength)
        return;

    const ULONGLONG now = GetTickCount64();
    if (now < s_wetStrengthRetryAfter)
        return;
    // Until the exact current byte is acknowledged, the draw keeps carrying its legacy strength.
    s_publishedWetStrength = kUnpublishedWetStrength;
    if (s_wetStrengthCapability == WetStrengthCapability::Unknown) {
        char version[16] = {};
        uint32_t bytes = 0;
        const auto result = g_remixInterface.GetGameValue("__vc.wetness.globalStrengthVersion", version, sizeof(version), &bytes);
        if (result == REMIXAPI_ERROR_CODE_INCOMPATIBLE_VERSION || (result == REMIXAPI_ERROR_CODE_SUCCESS && bytes == 0)) {
            s_wetStrengthCapability = WetStrengthCapability::Unsupported;
            return;
        }
        if (result != REMIXAPI_ERROR_CODE_SUCCESS || bytes != 2 || version[0] != '1' || version[1] != '\0') {
            s_wetStrengthRetryAfter = now + 1000;
            return;
        }
        s_wetStrengthCapability = WetStrengthCapability::Supported;
    }

    char value[4] = {};
    std::to_chars(value, value + 3, strength);
    static RemixQueuedFrameState s_wetStrengthChannel;
    if (s_wetStrengthChannel.Send(g_remixInterface, "__vc.wetness.globalStrength", value, "__vc.queuedGameValues.version") != REMIXAPI_ERROR_CODE_SUCCESS) {
        s_wetStrengthRetryAfter = now + 1000;
        return;
    }
    s_publishedWetStrength = strength;
    s_wetStrengthRetryAfter = 0;
}

unsigned int __cdecl ColorFix_GetSubmissionWetTag()
{
    unsigned int tag = RemixCoreVC_GetCurrentWetTag();
    // The runtime resolves the frame's exact strength for flagged surfaces.
    // Keep the strength on each draw until that value has been published.
    if (tag && s_publishedWetStrength == g_rainStrength)
        tag = (tag & ~0xFFu) | kGlobalWetStrength;
    if (g_vehiclePaintTagEnabled && g_currentPaintFlags)
        tag |= g_currentPaintFlags;
    return tag;
}

static void SyncWetTag()
{
    const unsigned int composed = ColorFix_GetSubmissionWetTag();
    if (composed != s_lastSentWetTag)
    {
        long hr = SetWetTagDev(composed);
        static long lastError = 0;
        static DWORD lastErrorAt = 0;
        if (hr == 0) {
            s_lastSentWetTag = composed;
            lastError = 0;
            return;
        }
        const DWORD now = GetTickCount();
        if (hr != lastError || now - lastErrorAt >= 1000) {
            lastError = hr;
            lastErrorAt = now;
            CF_Log("[wettag] sync failed for 0x%08X (class=%u strength=%u) hr=%ld\n",
                composed, g_wetClass, g_rainStrength, hr);
        }
    }
}

// ============================================================
// 判断材质是否被"着色"（非默认白色不透明）
//
// 默认材质:  R=255, G=255, B=255, A=255
// 车身颜色:  R≠255 或 G≠255 或 B≠255       ← RGB 被修改
// 车窗玻璃:  R=255, G=255, B=255, A=100     ← Alpha 被修改
// 有色车窗:  R=50,  G=50,  B=50,  A=100     ← 两者都被修改
//
// 只要 RGBA 任一通道不是 255，就需要桥接给 Remix
// ============================================================
static bool IsModifiedColor(const ColorFixRGBA* c)
{
    if (!c) return false;
    return (c->r < 250 || c->g < 250 || c->b < 250 || c->a < 250);
}

// ============================================================
// 设置"正在渲染烧毁载具"标志（主插件的事件回调调用）
// ============================================================
void ColorFix_SetScorchedFlag(bool scorched)
{
    g_scorched = scorched && corebench::enabled(corebench::Color);
    if (g_scorched)
        g_currentPaintFlags = 0u;
}

// ============================================================
// 强制下一次绘制的材质颜色（RTXLights.asi 的 2DFX corona 调用）
// ============================================================
void ColorFix_SetForcedColor(unsigned char r, unsigned char g, unsigned char b, unsigned char a)
{
    g_colored = corebench::enabled(corebench::Color);
    g_currentPaintFlags = 0u;
    g_R = r;
    g_G = g;
    g_B = b;
    g_A = a;
}

// ============================================================
// 发布雨天强度（RTXLights.asi 每帧按天气调用；0 = 干燥）
// ============================================================
void ColorFix_SetWetTag(unsigned int strength)
{
    if (strength > 255) strength = 255;
    if (strength != g_rainStrength)
    {
        CF_Log("[wettag] SetWetTag strength -> %u\n", strength);
        g_rainStrength = strength;
    }
    PublishWetStrength(strength);
}

// Publish the VC IPL area selected by CGame::currArea. Runtime vegetation and
// procedural grass consume this state; 0 is exterior and any nonzero value is
// an interior area id. This is the same game-side convention used by
// WetTagProbe, RoughnessControl and CityLights.
void ColorFix_SetAreaTag(unsigned int area)
{
    static unsigned int s_lastArea = 0xFFFFFFFFu;
    if (area == s_lastArea)
        return;
    s_lastArea = area;
    const int hr = SetDirectRSDev(211u, area);
    CF_Log("[area] currArea=%u directRS(211) hr=%d\n", area, hr);
}

// ============================================================
// 设置当前渲染窗口类别（SkyBrightness 事件回调调用）
// 1 = 载具, 2 = 世界/路面
// ============================================================
void ColorFix_SetRenderClass(unsigned int cls)
{
    // class: 1 = vehicle, 2 = world/road. Per-window class toggling is safe now
    // that the runtime stamps each drawcall with its own tag at draw time
    // (DrawCallState::wetTag) - no more whole-frame class races.
    g_wetClass = (cls == 1) ? 1 : 2;
    if (g_wetClass != 1)
        g_scorched = false;
    g_wetSurfaceFlags = 0x200u;
    g_currentPaintFlags = 0u;
}

// ============================================================
// Hook: RwD3D8SetSurfaceProperties @ 0x65F7F0
// ============================================================
typedef int(__cdecl* tSurfProps)(const ColorFixRGBA*, const void*, int);
static tSurfProps oSurfProps = nullptr;

static int __cdecl hkSurfProps(const ColorFixRGBA* color, const void* sp, int mod)
{
    int result = oSurfProps(color, sp, mod);

    g_currentPaintFlags = 0u;
    // 始终记录最近一次材质颜色（烧毁变黑需要覆盖所有材质，即使颜色为白色）
    if (color)
    {
        g_R = color->r;
        g_G = color->g;
        g_B = color->b;
        g_A = color->a;
        g_colored = corebench::enabled(corebench::Color) && IsModifiedColor(color);

        if (g_vehiclePaintTagEnabled && sp && !g_scorched && color->a >= 250u && !g_paintMaterials.empty())
        {
            const uintptr_t colorAddr = reinterpret_cast<uintptr_t>(color);
            const uintptr_t spAddr = reinterpret_cast<uintptr_t>(sp);
            if (spAddr - colorAddr == (offsetof(RpMaterial, surfaceProps) - offsetof(RpMaterial, color)))
            {
                const void* mat = reinterpret_cast<const void*>(colorAddr - offsetof(RpMaterial, color));
                auto it = g_paintMaterials.find(mat);
                if (it != g_paintMaterials.end())
                {
                    if (it->second == 1u) {
                        g_currentPaintFlags = kWetTagVehiclePaintPrimary;
                        if (++s_paintPrimaryHits <= 8) {
                            CF_Log("[carpaint] primary draw hit #%u (mat=%p rgba=%u,%u,%u,%u cls=%u)\n",
                                s_paintPrimaryHits, mat, color->r, color->g, color->b, color->a, g_wetClass);
                        }
                    } else if (it->second == 2u) {
                        g_currentPaintFlags = kWetTagVehiclePaintSecondary;
                        if (++s_paintSecondaryHits <= 8) {
                            CF_Log("[carpaint] secondary draw hit #%u (mat=%p rgba=%u,%u,%u,%u cls=%u)\n",
                                s_paintSecondaryHits, mat, color->r, color->g, color->b, color->a, g_wetClass);
                        }
                    }
                }
            }
        }
    }

    return result;
}

// ============================================================
// 计算 TEXTUREFACTOR 颜色
//
// 普通着色：直接使用材质颜色（v8 逻辑）。
// 烧毁状态：材质颜色 RGB 分别乘 0.1 模拟原版"爆炸后变黑"
//   （原版靠把环境光压到 0.1；Remix 没有逐物体环境光，所以
//   直接在材质颜色上复现）；Alpha 保持原值，车窗透明度不受影响。
// ============================================================
static unsigned int FactorForColor(const ColorFixRGBA& color, bool scorched)
{
    unsigned int r = color.r, g = color.g, b = color.b;
    if (scorched)
    {
        r = (unsigned int)((float)color.r * g_scorchScale);
        g = (unsigned int)((float)color.g * g_scorchScale);
        b = (unsigned int)((float)color.b * g_scorchScale);
    }
    return ((unsigned int)color.a << 24) | (r << 16) | (g << 8) | b;
}

static unsigned int MakeFactorColor()
{
    return FactorForColor({g_R, g_G, g_B, g_A}, g_scorched && g_wetClass == 1);
}

struct NativeMaterialOverride {
    bool active = false;
    bool consumeColored = false;
    unsigned int textureFactor = 0xFFFFFFFFu;
    unsigned int colorOp = 0;
    unsigned int colorArg1 = 0;
    unsigned int colorArg2 = 0;
    unsigned int alphaOp = 0;
    unsigned int alphaArg1 = 0;
    unsigned int alphaArg2 = 0;
};

// The VC 1.0 RenderWare table stores stage state at
// 0x7876F8 + ((stage * 32 + type) * 8). The SDK declares a getter but the
// shipped plugin_vc.lib does not export it, so read the cache entry directly.
static unsigned int GetNativeTextureStageState(unsigned int stage, unsigned int type)
{
    return *reinterpret_cast<const unsigned int*>(0x7876F8u + ((stage << 5) + type) * 8u);
}

// Native draws can nest through alpha lists and entity callbacks. Restore the
// exact incoming state instead of assuming the game's default texture stages.
static NativeMaterialOverride BeginNativeMaterialOverride()
{
    NativeMaterialOverride saved;
    saved.active = g_colored || g_scorched;
    if (!saved.active)
        return saved;

    saved.consumeColored = g_colored;
    RwD3D8GetRenderState(D3DRS_TEXTUREFACTOR, &saved.textureFactor);
    saved.colorOp = GetNativeTextureStageState(0, D3DTSS_COLOROP);
    saved.colorArg1 = GetNativeTextureStageState(0, D3DTSS_COLORARG1);
    saved.colorArg2 = GetNativeTextureStageState(0, D3DTSS_COLORARG2);
    saved.alphaOp = GetNativeTextureStageState(0, D3DTSS_ALPHAOP);
    saved.alphaArg1 = GetNativeTextureStageState(0, D3DTSS_ALPHAARG1);
    saved.alphaArg2 = GetNativeTextureStageState(0, D3DTSS_ALPHAARG2);

    RwSetRS(D3DRS_TEXTUREFACTOR, MakeFactorColor());
    RwSetTSS(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    RwSetTSS(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    RwSetTSS(0, D3DTSS_COLORARG2, D3DTA_TFACTOR);
    RwSetTSS(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    RwSetTSS(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    RwSetTSS(0, D3DTSS_ALPHAARG2, D3DTA_TFACTOR);
    return saved;
}

static void EndNativeMaterialOverride(const NativeMaterialOverride& saved)
{
    if (!saved.active)
        return;

    RwSetRS(D3DRS_TEXTUREFACTOR, saved.textureFactor);
    RwSetTSS(0, D3DTSS_COLOROP, saved.colorOp);
    RwSetTSS(0, D3DTSS_COLORARG1, saved.colorArg1);
    RwSetTSS(0, D3DTSS_COLORARG2, saved.colorArg2);
    RwSetTSS(0, D3DTSS_ALPHAOP, saved.alphaOp);
    RwSetTSS(0, D3DTSS_ALPHAARG1, saved.alphaArg1);
    RwSetTSS(0, D3DTSS_ALPHAARG2, saved.alphaArg2);
    if (saved.consumeColored)
        g_colored = false;
}

// Direct mesh ownership bypasses the native draw hooks. Return their exact
// material-color override without mutating the native renderer's current state.
// flags: bit0=scorched, bit1=vehicle. Return -1 for ABI error, 0 for no override,
// 1 for Texture*TFactor in both color and alpha. No game pointers are retained.
extern "C" __declspec(dllexport) int __cdecl RemixCoreVC_EvaluateMaterialColorV1(
    unsigned version, const ColorFixRGBA* color, unsigned flags, unsigned* factor)
{
    if (version != 1 || !color || !factor || (flags & ~3u)) return -1;
    if (!corebench::enabled(corebench::Color)) { *factor = 0xFFFFFFFF; return 0; }
    const bool scorched = (flags & 3u) == 3u;
    *factor = FactorForColor(*color, scorched);
    return IsModifiedColor(color) || scorched ? 1 : 0;
}

// The direct owner executes only the material state portion of a native draw.
// Keep completion identical to both original draw hooks, including its predicate.
static void CompleteMaterialDraw()
{
    g_currentPaintFlags = 0u;
    if (g_colored || g_scorched)
    {
        RwSetRS(D3DRS_TEXTUREFACTOR, 0xFFFFFFFF);
        RwSetTSS(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
        RwSetTSS(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        RwSetTSS(0, D3DTSS_COLORARG2, D3DTA_CURRENT);
        RwSetTSS(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
        RwSetTSS(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
        RwSetTSS(0, D3DTSS_ALPHAARG2, D3DTA_CURRENT);
        g_colored = false;
    }
}
static_assert(sizeof(DirectMaterialSnapshotV1) == 28, "Direct material ABI");
extern "C" __declspec(dllexport) int __cdecl RemixCoreVC_BeginDirectMaterialStateV1(
    unsigned version, DirectMaterialSnapshotV1* snapshot)
{
    if (version != 1 || !snapshot || snapshot->size != sizeof(*snapshot)) return -1;
    *snapshot = {sizeof(*snapshot), 1,
        unsigned(g_R) | (unsigned(g_G) << 8) | (unsigned(g_B) << 16) | (unsigned(g_A) << 24),
        unsigned(g_colored), unsigned(g_scorched), g_wetClass, g_wetSurfaceFlags};
    return 1;
}
extern "C" __declspec(dllexport) int __cdecl RemixCoreVC_RestoreDirectMaterialStateV1(
    unsigned version, const DirectMaterialSnapshotV1* snapshot)
{
    if (version != 1 || !snapshot || snapshot->size != sizeof(*snapshot) || snapshot->version != 1 ||
        snapshot->colored > 1 || snapshot->scorched > 1) return -1;
    g_R = (unsigned char)snapshot->rgba; g_G = (unsigned char)(snapshot->rgba >> 8);
    g_B = (unsigned char)(snapshot->rgba >> 16); g_A = (unsigned char)(snapshot->rgba >> 24);
    g_colored = snapshot->colored != 0; g_scorched = snapshot->scorched != 0;
    g_wetClass = snapshot->wetClass; g_wetSurfaceFlags = snapshot->wetSurfaceFlags;
    return 1;
}
extern "C" __declspec(dllexport) int __cdecl RemixCoreVC_EvaluatePendingMaterialColorV1(
    unsigned version, unsigned* factor)
{
    if (version != 1 || !factor) return -1;
    if (!corebench::enabled(corebench::Color)) { *factor = 0xFFFFFFFF; return 0; }
    *factor = MakeFactorColor();
    return g_colored || g_scorched ? 1 : 0;
}
extern "C" __declspec(dllexport) int __cdecl RemixCoreVC_CompleteDirectMaterialDrawV1(unsigned version)
{
    if (version != 1) return -1;
    CompleteMaterialDraw();
    return 1;
}

// ============================================================
// Hook: RwD3D8DrawIndexedPrimitive @ 0x65F410
// ============================================================
typedef int(__cdecl* tDrawIP)(unsigned int, unsigned int, unsigned int,
    unsigned int, unsigned int);
static tDrawIP oDrawIP = nullptr;

static int __cdecl hkDrawIP(unsigned int pt, unsigned int mi,
    unsigned int nv, unsigned int si, unsigned int ni)
{
    worldmesh::flushOrdered();
    // WetTagProbe (Milestone 0): push wet tag over IPC only when it changes.
    SyncWetTag();

    const NativeMaterialOverride saved = BeginNativeMaterialOverride();

    int result = oDrawIP(pt, mi, nv, si, ni);

    EndNativeMaterialOverride(saved);
    g_currentPaintFlags = 0u;

    return result;
}

// ============================================================
// Hook: RwD3D8DrawPrimitive @ 0x65F4A0
// ============================================================
typedef int(__cdecl* tDrawP)(unsigned int, unsigned int, unsigned int);
static tDrawP oDrawP = nullptr;

static int __cdecl hkDrawP(unsigned int pt, unsigned int sv, unsigned int nv)
{
    worldmesh::flushOrdered();
    // WetTagProbe (Milestone 0): push wet tag over IPC only when it changes.
    SyncWetTag();

    const NativeMaterialOverride saved = BeginNativeMaterialOverride();

    int result = oDrawP(pt, sv, nv);

    EndNativeMaterialOverride(saved);
    g_currentPaintFlags = 0u;

    return result;
}

// ============================================================
// Hook: CEntity::Render @ 0x4887D0 (VC 1.0)
// The funnel every entity render passes through: virtual dispatch from
// CRenderer loops AND the direct qualified calls inside the vehicle/ped/
// object Render overrides all land here. Per-entity wetness classification:
//   type == 2 (ENTITY_TYPE_VEHICLE) -> class 1, everything else -> class 2.
// This closes the alpha-pass class leak (foliage rendered after a vehicle in
// RenderFadingInEntities inherited class 1 and turned red). Vehicle alpha
// atomics (deferred to RenderAlphaAtomics) do not pass through here, so they
// keep the class the owning vehicle just set - correct.
// m_nType layout (matches plugin-sdk compiled layout): byte at +0x50, low 3
// bits; verified against the exe (m_pRwObject at +0x4C, bImBeingRendered bit
// 0x02 at +0x54).
// ============================================================
typedef void(__fastcall* tEntityRender)(void* _this, void* edx);
static tEntityRender oEntityRender = nullptr;
using EntityRenderInterceptor = void(__cdecl*)(void*, tEntityRender);
static std::atomic<EntityRenderInterceptor> s_entityRenderInterceptor{nullptr};

extern "C" __declspec(dllexport) int __cdecl RemixCoreVC_RegisterEntityRenderV1(
    unsigned version, EntityRenderInterceptor interceptor)
{
    if (version != 1 || !interceptor) return 0;
    auto expected = static_cast<EntityRenderInterceptor>(nullptr);
    return s_entityRenderInterceptor.compare_exchange_strong(expected, interceptor) || expected == interceptor;
}

extern "C" __declspec(dllexport) void __cdecl RemixCoreVC_ClassifyEntityV1(void* _this)
{
    unsigned int entType = 0;
    if (_this)
        entType = (*((const unsigned char*)_this + 0x50)) & 0x07u;
    ColorFix_SetRenderClass(entType == 2u ? 1u : 2u);
    // Derive scorch from the entity actually being drawn, not the last
    // vehicle event. Leave it live for this vehicle's deferred alpha atomics;
    // the next entity/effects/world transition clears it.
    ColorFix_SetScorchedFlag(_this && entType == 2u &&
        static_cast<CVehicle*>(_this)->bRenderScorched);
    if (_this) {
        const int model = static_cast<CEntity*>(_this)->m_nModelIndex;
        const int count = *reinterpret_cast<const int*>(0x40B818);
        auto** models = *reinterpret_cast<CBaseModelInfo***>(0x40B824);
        if (models && model >= 0 && model < count) {
            CBaseModelInfo* info = models[model];
            if (entType == 2u) {
                if (info && info->m_nType == MODEL_INFO_VEHICLE) {
                    auto* vmi = static_cast<CVehicleModelInfo*>(info);
                    auto it = g_scannedVehicleClumps.find(vmi);
                    if (it == g_scannedVehicleClumps.end() || it->second != vmi->m_pClump) {
                        RegisterVehiclePaintMaterials(vmi);
                    }
                }
            } else if (info && (info->m_nType == MODEL_INFO_SIMPLE || info->m_nType == MODEL_INFO_TIME) &&
                static_cast<CSimpleModelInfo*>(info)->m_nFlags.bIsRoad) {
                g_wetSurfaceFlags |= 0x100u;
            }
        }
    }
 }

namespace lighthouse { bool ShouldHide(const void* entity); }

// Helicopter / Skimmer rotor atomics: VC's CAutomobile::Render / CBoat::Render
// fade static/moving rotors via CVehicle::SetComponentAtomicAlpha(atomic, 0)
// without clearing rpATOMICRENDER, so alpha=0 rotor geometry is still submitted
// to D3D9/RTX Remix. When static and moving rotors share identical DE blade
// meshes at angle=0 (e.g. parked rcgoblin / rcraider), the coplanar alpha=0
// mesh occludes/clips the opaque alpha=255 rotor in RTX. Temporarily clear
// rpATOMICRENDER when alpha <= 0 and restore right after CEntity::Render so
// VC's GetCurrentAtomicObjectCB (0x59F1E0) still finds the atomic next frame.
static std::vector<RpAtomic*> s_hiddenZeroAlphaAtomics;

static void RestoreZeroAlphaAtomics()
{
    for (RpAtomic* a : s_hiddenZeroAlphaAtomics) {
        if (a) a->object.object.flags |= rpATOMICRENDER;
    }
    s_hiddenZeroAlphaAtomics.clear();
}

typedef void(__fastcall* tSetComponentAtomicAlpha)(CVehicle* self, void* edx, RpAtomic* atomic, int alpha);
static tSetComponentAtomicAlpha oSetComponentAtomicAlpha = nullptr;

static void __fastcall hkSetComponentAtomicAlpha(CVehicle* self, void* edx, RpAtomic* atomic, int alpha)
{
    oSetComponentAtomicAlpha(self, edx, atomic, alpha);
    if (atomic && alpha <= 0 && (atomic->object.object.flags & rpATOMICRENDER)) {
        atomic->object.object.flags &= ~rpATOMICRENDER;
        s_hiddenZeroAlphaAtomics.push_back(atomic);
    }
}

static void __fastcall hkEntityRender(void* _this, void*)
{
    if (lighthouse::ShouldHide(_this)) {
        RestoreZeroAlphaAtomics();
        return;
    }
    RemixCoreVC_ClassifyEntityV1(_this);
    // Classification precedes interception; the supplied trampoline retains native render lifetime handling.
    if (const auto interceptor = s_entityRenderInterceptor.load(std::memory_order_acquire))
        interceptor(_this, oEntityRender);
    else
        oEntityRender(_this, nullptr);
    RestoreZeroAlphaAtomics();
}

bool ColorFix_OwnsEntityRender()
{
    const auto* entry = reinterpret_cast<const unsigned char*>(0x4887D0);
    if (!oEntityRender || entry[0] != 0xE9) return false;
    int32_t offset;
    std::memcpy(&offset, entry + 1, sizeof(offset));
    return reinterpret_cast<uintptr_t>(entry) + 5u + uint32_t(offset) == reinterpret_cast<uintptr_t>(&hkEntityRender);
}

// The caller can bypass this funnel only when its own interceptor is the one
// installed here and the live game entry still jumps directly to our hook.
// The caller also checks the returned native trampoline and game code.
extern "C" __declspec(dllexport) tEntityRender __cdecl RemixCoreVC_GetOwnedEntityRenderV1(
    EntityRenderInterceptor expected)
{
    if (!expected || s_entityRenderInterceptor.load(std::memory_order_acquire) != expected || !ColorFix_OwnsEntityRender())
        return nullptr;
    return oEntityRender;
}

// ============================================================
// Hook: CRubbish::Render @ 0x567F20 (VC 1.0)
// Rubbish (newspapers, leaves on the ground) renders its atomics directly,
// without CEntity::Render, so the entity funnel hook never classifies them
// and they would inherit the vehicle class (they turned red). Force world
// class before rubbish draws.
// ============================================================
typedef void(__cdecl* tRubbishRender)();
static tRubbishRender oRubbishRender = nullptr;

static void __cdecl hkRubbishRender()
{
    ColorFix_SetRenderClass(2);
    oRubbishRender();
}

// ============================================================
// 读取 RTXLights.ini 配置（与 SunMoon.cpp 同路径：ASI 所在目录）
//   [ColorFix]
//   ScorchScale=0.1     ; 爆炸后材质颜色 RGB 乘数 (0.01 ~ 1.0)
// ============================================================
static void ColorFix_LoadINI()
{
    char dllPath[MAX_PATH] = { 0 };
    gameroot::copyDirA(dllPath, sizeof(dllPath));

    char iniPath[MAX_PATH];
    _snprintf_s(iniPath, sizeof(iniPath), _TRUNCATE, "%sVCRTXRemix\\RTXLights.ini", dllPath);

    char buf[64];
    coreini::readStringA("ColorFix", "ScorchScale", "0.1", buf, sizeof(buf), iniPath);
    float v = (float)atof(buf);
    if (v < 0.01f) v = 0.01f;
    if (v > 1.0f)  v = 1.0f;
    g_scorchScale = v;
    g_vehiclePaintTagEnabled = coreini::readIntA("ColorFix", "VehiclePaintCoat", 1, iniPath) != 0;
    if (!g_vehiclePaintTagEnabled)
        g_currentPaintFlags = 0u;
    if (g_remixInitialized && g_remixInterface.SetConfigVariable) {
        g_remixInterface.SetConfigVariable(
            "rtx.opaqueMaterial.vehiclePaintCoat.enabled",
            g_vehiclePaintTagEnabled ? "True" : "False");
    }

    CF_Log("[colorfix] ScorchScale=%.3f VehiclePaintCoat=%d (from %s)\n",
        g_scorchScale, g_vehiclePaintTagEnabled ? 1 : 0, iniPath);
}

// ============================================================
// 安装钩子（由主插件在 initGameEvent 时调用，可重复调用安全）
// ============================================================
void ColorFix_Install()
{
    if (g_colorFixInstalled) return;
    g_colorFixInstalled = true;
    plugin::Events::d3dLostEvent.before += ResetWetTagDevice;
    plugin::Events::d3dResetEvent.after += ResetWetTagDevice;
    plugin::Events::shutdownRwEvent.before += ResetWetTagDevice;
    plugin::Events::vehicleRenderEvent.after += [](CVehicle*) { RestoreZeroAlphaAtomics(); };
    plugin::Events::renderSceneEvent.after += RestoreZeroAlphaAtomics;

    CF_Log("[colorfix] Install begin\n");
    ColorFix_LoadINI();

    HMODULE mh = GetModuleHandleA("MinHook.x86.dll");
    if (!mh) mh = LoadLibraryA("MinHook.x86.dll");
    if (!mh) { CF_Log("[colorfix] MinHook.x86.dll NOT FOUND\n"); return; }
    CF_Log("[colorfix] MinHook.x86.dll loaded\n");

    auto fnInit = (tMH_Initialize)GetProcAddress(mh, "MH_Initialize");
    auto fnCreate = (tMH_CreateHook)GetProcAddress(mh, "MH_CreateHook");
    auto fnEnable = (tMH_EnableHook)GetProcAddress(mh, "MH_EnableHook");
    if (!fnInit || !fnCreate || !fnEnable) { CF_Log("[colorfix] MinHook exports missing\n"); return; }

    int r;
    r = fnInit();
    CF_Log("[colorfix] MH_Initialize=%d\n", r);
    r = fnCreate((void*)0x65F7F0, (void*)hkSurfProps, (void**)&oSurfProps);
    CF_Log("[colorfix] MH_CreateHook(SurfProps)=%d\n", r);
    r = fnCreate((void*)0x65F410, (void*)hkDrawIP, (void**)&oDrawIP);
    CF_Log("[colorfix] MH_CreateHook(DrawIP)=%d\n", r);
    r = fnCreate((void*)0x65F4A0, (void*)hkDrawP, (void**)&oDrawP);
    CF_Log("[colorfix] MH_CreateHook(DrawP)=%d\n", r);
    r = fnCreate((void*)0x4887D0, (void*)hkEntityRender, (void**)&oEntityRender);
    CF_Log("[colorfix] MH_CreateHook(EntityRender)=%d\n", r);
    r = fnCreate((void*)0x567F20, (void*)hkRubbishRender, (void**)&oRubbishRender);
    CF_Log("[colorfix] MH_CreateHook(RubbishRender)=%d\n", r);
    r = fnCreate((void*)0x579390, (void*)hkFindEditableMaterialList, (void**)&oFindEditableMaterialList);
    CF_Log("[colorfix] MH_CreateHook(FindEditableMaterialList)=%d\n", r);
    r = fnCreate((void*)0x655830, (void*)hkRpMaterialDestroy, (void**)&oRpMaterialDestroy);
    CF_Log("[colorfix] MH_CreateHook(RpMaterialDestroy)=%d\n", r);
    r = fnCreate((void*)0x5B45D0, (void*)hkSetComponentAtomicAlpha, (void**)&oSetComponentAtomicAlpha);
    CF_Log("[colorfix] MH_CreateHook(SetComponentAtomicAlpha)=%d\n", r);
    r = fnEnable(nullptr);
    CF_Log("[colorfix] MH_EnableHook(all)=%d\n", r);
}

void CoreReloadColorFix() { ColorFix_LoadINI(); }
