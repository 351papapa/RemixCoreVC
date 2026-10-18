#include "../GameLogPath.h"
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
#include <cstdio>
#include <cstdlib>
#include <cstdarg>

#include "colorfix.h"
#include "CEntity.h"
#include "CVehicle.h"
#include "CSimpleModelInfo.h"

// ============================================================
// 诊断日志（测试用，可随时移除）
// 写到游戏目录 logs/RTXSphere_colorfix.log
// ============================================================
static void CF_Log(const char* fmt, ...)
{
    static char s_path[MAX_PATH] = { 0 };
    if (!s_path[0])
    {
        strcpy_s(s_path, GameLogPath("RTXSphere_colorfix.log"));
    }
    FILE* f = nullptr;
    PluginLogFopenS(&f, s_path, "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fclose(f);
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

// Generic direct renderstate push used by the plugin-to-runtime bridge.
static int SetDirectRSDev(unsigned int state, unsigned int value)
{
    if (!s_directRSResolved)
    {
        s_directRSResolved = true;
        HMODULE h = GetModuleHandleA("d3d8.dll");
        if (h)
            s_directRS = (tD3D8DirectRS)GetProcAddress(h, "D3D8to9_SetDirectRenderState");
    }
    if (!s_directRS) return -1;
    return (int)s_directRS(state, value);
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

// Change-driven sync: only pushes the wet tag over IPC when the value changed.
// Per-drawcall set/reset would do two synchronous client<->server round trips
// PER draw (thousands per frame) which collapsed the frame rate (observed
// 2026-09-04). The final design will do the same: push on class-window
// transitions (vehicle/road), not per drawcall.
static unsigned int s_lastSentWetTag = 0xFFFFFFFFu;

static void SyncWetTag()
{
    const unsigned int composed = (g_wetClass << 24) | g_wetSurfaceFlags | (g_rainStrength & 0xFFu);
    if (composed != s_lastSentWetTag)
    {
        s_lastSentWetTag = composed;
        long hr = SetWetTagDev(composed);
        CF_Log("[wettag] sync tag 0x%08X (class=%u strength=%u) hr=%d\n",
            composed, g_wetClass, g_rainStrength, hr);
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
    g_scorched = scorched;
}

// ============================================================
// 强制下一次绘制的材质颜色（RTXLights.asi 的 2DFX corona 调用）
// ============================================================
void ColorFix_SetForcedColor(unsigned char r, unsigned char g, unsigned char b, unsigned char a)
{
    g_colored = true;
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
}

// ============================================================
// Hook: RwD3D8SetSurfaceProperties @ 0x65F7F0
// ============================================================
typedef int(__cdecl* tSurfProps)(const ColorFixRGBA*, const void*, int);
static tSurfProps oSurfProps = nullptr;

static int __cdecl hkSurfProps(const ColorFixRGBA* color, const void* sp, int mod)
{
    int result = oSurfProps(color, sp, mod);

    // 始终记录最近一次材质颜色（烧毁变黑需要覆盖所有材质，即使颜色为白色）
    if (color)
    {
        g_R = color->r;
        g_G = color->g;
        g_B = color->b;
        g_A = color->a;
        g_colored = IsModifiedColor(color);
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
static unsigned int MakeFactorColor()
{
    unsigned int r = g_R, g = g_G, b = g_B;

    if (g_scorched && g_wetClass == 1)
    {
        r = (unsigned int)((float)g_R * g_scorchScale);
        g = (unsigned int)((float)g_G * g_scorchScale);
        b = (unsigned int)((float)g_B * g_scorchScale);
    }

    return ((unsigned int)g_A << 24) | (r << 16) | (g << 8) | b;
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
    // WetTagProbe (Milestone 0): push wet tag over IPC only when it changes.
    SyncWetTag();

    if (g_colored || g_scorched)
    {
        unsigned int c = MakeFactorColor();
        RwSetRS(D3DRS_TEXTUREFACTOR, c);
        RwSetTSS(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
        RwSetTSS(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        RwSetTSS(0, D3DTSS_COLORARG2, D3DTA_TFACTOR);
        RwSetTSS(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
        RwSetTSS(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
        RwSetTSS(0, D3DTSS_ALPHAARG2, D3DTA_TFACTOR);
    }

    int result = oDrawIP(pt, mi, nv, si, ni);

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

    return result;
}

// ============================================================
// Hook: RwD3D8DrawPrimitive @ 0x65F4A0
// ============================================================
typedef int(__cdecl* tDrawP)(unsigned int, unsigned int, unsigned int);
static tDrawP oDrawP = nullptr;

static int __cdecl hkDrawP(unsigned int pt, unsigned int sv, unsigned int nv)
{
    // WetTagProbe (Milestone 0): push wet tag over IPC only when it changes.
    SyncWetTag();

    if (g_colored || g_scorched)
    {
        unsigned int c = MakeFactorColor();
        RwSetRS(D3DRS_TEXTUREFACTOR, c);
        RwSetTSS(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
        RwSetTSS(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        RwSetTSS(0, D3DTSS_COLORARG2, D3DTA_TFACTOR);
        RwSetTSS(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
        RwSetTSS(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
        RwSetTSS(0, D3DTSS_ALPHAARG2, D3DTA_TFACTOR);
    }

    int result = oDrawP(pt, sv, nv);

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

static void __fastcall hkEntityRender(void* _this, void*)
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
    if (_this && entType != 2u) {
        const int model = static_cast<CEntity*>(_this)->m_nModelIndex;
        const int count = *reinterpret_cast<const int*>(0x40B818);
        auto** models = *reinterpret_cast<CBaseModelInfo***>(0x40B824);
        if (models && model >= 0 && model < count) {
            CBaseModelInfo* info = models[model];
            if (info && (info->m_nType == MODEL_INFO_SIMPLE || info->m_nType == MODEL_INFO_TIME) &&
                static_cast<CSimpleModelInfo*>(info)->m_nFlags.bIsRoad) {
                g_wetSurfaceFlags |= 0x100u;
            }
        }
    }
    oEntityRender(_this, nullptr);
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
    HMODULE hMod = nullptr;
    GetModuleHandleExA(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        (LPCSTR)&ColorFix_LoadINI,
        &hMod);
    if (hMod)
        GetModuleFileNameA(hMod, dllPath, MAX_PATH);
    char* lastSlash = strrchr(dllPath, '\\');
    if (lastSlash)
        *(lastSlash + 1) = '\0';
    else
        dllPath[0] = '\0';

    char iniPath[MAX_PATH];
    _snprintf_s(iniPath, sizeof(iniPath), _TRUNCATE, "%sVCRTXRemix\\RTXLights.ini", dllPath);

    char buf[64];
    GetPrivateProfileStringA("ColorFix", "ScorchScale", "0.1", buf, sizeof(buf), iniPath);
    float v = (float)atof(buf);
    if (v < 0.01f) v = 0.01f;
    if (v > 1.0f)  v = 1.0f;
    g_scorchScale = v;

    CF_Log("[colorfix] ScorchScale=%.3f (from %s)\n", g_scorchScale, iniPath);
}

// ============================================================
// 安装钩子（由主插件在 initGameEvent 时调用，可重复调用安全）
// ============================================================
void ColorFix_Install()
{
    if (g_colorFixInstalled) return;
    g_colorFixInstalled = true;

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
    r = fnEnable(nullptr);
    CF_Log("[colorfix] MH_EnableHook(all)=%d\n", r);
}
