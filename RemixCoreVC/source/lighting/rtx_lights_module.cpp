#include "CoreIni.h"
#include "CoreBisection.h"
#include "GameLogPath.h"
#include "ModuleLogSwitch.h"
#include "plugin.h"
#include "CPointLights.h"
#include "CBuilding.h"
#include "CClock.h"
#include "CGame.h"
#include "CScene.h"
#include "CWorld.h"
#include "CSector.h"
#include "CPtrNode.h"
#include "CBaseModelInfo.h"
#include "CClumpModelInfo.h"
#include "CModelInfo.h"
#include "CPed.h"
#include "CVehicleModelInfo.h"
#include "CEntity.h"
#include "CPools.h"
#include "PedFireBones.h"
#include "Config.h"
#include "Utils.h"
#include "RemixLights.h"
#include "CityLights.h"
#include "CoronaBoard.h"
#include "RoughnessControl.h"
#include "WeatherBridge.h"
#include "WindowLightBridge.h"
#include "PreloadLOD.h"
#include "WetTagProbe.h"
#include "LightCulling.h"
#include "LightSourceLog.h"
#include "colorfix.h"
#include "CTimer.h"
#include "StadiumLed.h"
#include "sun_clock_snap.h"

#include "rw/rwcore.h"
#include "rw/rpworld.h"
#include "rw/rphanim.h"

#include <d3d9.h>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <string_view>
#include <vector>
#include <intrin.h>

// WIC (WindowsCodecs.dll) 用于加载 RTXTextures\rtx_flame1.png（RW 无 PNG 支持）
#include <wincodec.h>
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

// Shared in-process dispatcher supplied by VehLightsRemixPlus. The merged
// host must run this filter before RTXLights collects or forwards coronas.
extern "C" int __cdecl VehLights_FilterCoronaType(
    unsigned int id, unsigned char r, unsigned char g, unsigned char b, unsigned char a,
    const CVector* pos, float radius, float farClip, unsigned char coronaType,
    unsigned char flare, unsigned char reflection, unsigned char arg11,
    unsigned char arg12, float normalAngle, bool arg14, float arg15);
extern "C" int __cdecl VehLights_FilterCoronaTex(
    unsigned int id, unsigned char r, unsigned char g, unsigned char b, unsigned char a,
    const CVector* pos, float radius, float farClip, void* texture,
    unsigned char flare, unsigned char reflection, unsigned char arg11,
    unsigned char arg12, float normalAngle, bool arg14, float arg15);
extern "C" int __cdecl VCRTX_DrawAuthoredFireV1(float x, float y, float z, float size, uint32_t rgb);
extern "C" int __cdecl VCRTX_DrawAuthoredFireV2(float x, float y, float z, float size, uint32_t rgb, float alpha);
extern "C" int __cdecl VCRTX_IsNearMolotovPuddleV1(float x, float y, float z);

// ============================================================
// Hook function pointers
// ============================================================
// colorfix 已合并到 RTXSphere.asi：动态调用其导出的
// ColorFix_SetForcedColor（corona 绘制时强制材质颜色）。
static void ColorFix_SetForcedColorDyn(unsigned char r, unsigned char g,
    unsigned char b, unsigned char a)
{
    // ColorFix is linked into this host; the old RTXSphere.asi lookup is invalid after fusion.
    ColorFix_SetForcedColor(r, g, b, a);
}

typedef void(__cdecl* AddLight_t)(uint8_t, float, float, float, float, float, float,
    float, float, float, float, uint8_t, bool);
static AddLight_t fpAddLight = nullptr;

typedef bool(__cdecl* CalcScreenCoors_t)(const float*, float*, float*, float*, int);
static CalcScreenCoors_t fpCalcScreenCoors = nullptr;

typedef void(__cdecl* RenderSprite_t)(float, float, float, float, float,
    unsigned char, unsigned char, unsigned char, short, float, float, unsigned char);
static RenderSprite_t fpRenderSprite = nullptr;

typedef void(__cdecl* RegCoronaTex_t)(unsigned int, unsigned char, unsigned char,
    unsigned char, unsigned char, const CVector*, float, float, void*,
    unsigned char, unsigned char, unsigned char, unsigned char, float, bool, float);
typedef void(__cdecl* RegCoronaType_t)(unsigned int, unsigned char, unsigned char,
    unsigned char, unsigned char, const CVector*, float, float, unsigned char,
    unsigned char, unsigned char, unsigned char, unsigned char, float, bool, float);

static RegCoronaTex_t  fpRegCoronaTex = nullptr;
static RegCoronaType_t fpRegCoronaType = nullptr;

// Only native pickup effects may opt STAR coronas into the supplementary
// billboard path. Sun, street lights and every other type-0 caller stay out.
// Plugin-SDK CPickups::DoPickUpEffects: cdecl void(CEntity*), VC 1.0 0x43F050.
static void (__cdecl* fpDoPickUpEffects)(CEntity*) = nullptr;
static thread_local unsigned int g_cpPickupEffectDepth = 0;
struct CPPickupEffectScope {
    const unsigned int prior = g_cpPickupEffectDepth;
    CPPickupEffectScope() { ++g_cpPickupEffectDepth; }
    ~CPPickupEffectScope() { g_cpPickupEffectDepth = prior; }
};
static void __cdecl HookedDoPickUpEffects(CEntity* entity) {
    CPPickupEffectScope scope;
    fpDoPickUpEffects(entity); // Preserve the entire native update and registration.
}

// Keep CRenderer::ms_lodDistScale (0x690220) at or above g_lodDistScale without
// touching CStreaming::ms_memoryAvailable (replaces CLEO ULTRA DRAW DISTANCE.cs).
static inline void EnforceLodDistScale() {
    if (g_lodDistScale > 0.f && plugin::GetGameVersion() == GAME_10EN) {
        auto* const lodDistScale = reinterpret_cast<float*>(0x690220);
        if (*lodDistScale < g_lodDistScale)
            *lodDistScale = g_lodDistScale;
    }
}

// CTimeCycle::Update — 游戏每帧按天气重算 far clip，hook 它以便立即覆盖为固定值
typedef void(__cdecl* CTimeCycleUpdate_t)();
static CTimeCycleUpdate_t fpTimeCycleUpdate = nullptr;
static void __cdecl HookedTimeCycleUpdate() {
    fpTimeCycleUpdate();
    if (g_fixedFarClip > 0.f)
        *(float*)0x9B6A6C = g_fixedFarClip;
    EnforceLodDistScale();
    static int s_fc = 0;
    if (s_fc++ < 3) {
        char dbg[128];
        sprintf(dbg, "farclip: fixed=%.0f current=%.0f lodDistScale=%.1f",
            g_fixedFarClip, *(float*)0x9B6A6C, *(float*)0x690220);
        OutputDebugStringA(dbg);
    }
}

// ============================================================
// Checkpoint corona -> RTX billboard quad
//   类型: coronahex=5, coronacircle=6, coronaringa=7
//   收集在 RegisterCorona hook 里完成; 每帧 drawingEvent 绘制。
// ============================================================
struct CPCorona {
    float x, y, z, radius;
    unsigned char r, g, b, a, type;
    unsigned int id;
    RwTexture* texture; // Borrowed only until this frame is rendered.
};
static std::vector<CPCorona> g_cpList;

// Im3D does not perform RenderWare frustum clipping for manually submitted
// billboards. Keep the test in one place so checkpoint, fire and explosion
// cards all get the same sphere test and the cost is visible in diagnostics.
static unsigned int g_im3dTested = 0;
static unsigned int g_im3dRejected = 0;

static bool Im3DVisible(float x, float y, float z, float radius)
{
    if (!Scene.m_pCamera || !std::isfinite(x) || !std::isfinite(y)
        || !std::isfinite(z) || !std::isfinite(radius))
        return false;

    if (radius < 0.05f) radius = 0.05f;
    ++g_im3dTested;
    RwSphere sphere;
    sphere.center.x = x;
    sphere.center.y = y;
    sphere.center.z = z;
    sphere.radius = radius;
    if (RwCameraFrustumTestSphere(Scene.m_pCamera, &sphere) == rwSPHEREOUTSIDE) {
        ++g_im3dRejected;
        return false;
    }
    return true;
}

static void Im3DCullingDiagnostics()
{
    const unsigned int frame = CTimer::m_FrameCounter;
    static unsigned int lastFrame = ~0u;
    if ((frame % 300u) != 0u || lastFrame == frame) return;
    lastFrame = frame;
    char buf[160];
    sprintf_s(buf, "[RTXLights] Im3D culling tested=%u rejected=%u\n",
        g_im3dTested, g_im3dRejected);
    OutputDebugStringA(buf);
    if (FILE* f = modulelog::open<modulelog::RtxLights>("RTXLights_Im3D.log", "a")) {
        fprintf(f, "frame=%u tested=%u rejected=%u\n",
            frame, g_im3dTested, g_im3dRejected);
        fclose(f);
    }
    g_im3dTested = 0;
    g_im3dRejected = 0;
}

static inline bool CP_IsCheckpointType(unsigned char ct) {
    return ct == 5 || ct == 6 || ct == 7;
}
static inline bool CP_IsCollectedType(unsigned char ct) {
    return CP_IsCheckpointType(ct) || (ct == 0 && g_cpPickupEffectDepth != 0);
}

// gpCoronaTexture[9] @ 0x695538 (Plugin-SDK) —— 用于 _Tex hook 时反查类型
static int CP_TexTypeIndex(void* tex) {
    if (!tex) return -1;
    RwTexture** gp = reinterpret_cast<RwTexture**>(0x695538);
    for (int t = 0; t < 9; t++) if (tex == gp[t]) return t;
    return -1;
}

static void CP_TryCollect(unsigned int id, unsigned char type, RwTexture* texture,
    unsigned char r, unsigned char g, unsigned char b,
    unsigned char a, const CVector* p, float rd)
{
    if (!p || rd <= 0.001f || !CP_IsCollectedType(type)) return;
    if (a == 0) {
        // A second registration can hide an already collected source.
        for (auto it = g_cpList.begin(); it != g_cpList.end(); ++it) {
            if (it->id == id && it->type == type) { g_cpList.erase(it); break; }
        }
        return;
    }
    CPCorona c{};
    c.x = p->x; c.y = p->y; c.z = p->z;
    c.radius = rd; c.r = r; c.g = g; c.b = b; c.a = a;
    c.id = id; c.type = type; c.texture = texture;
    // The native type overload forwards to the texture overload. Both are
    // hooked, so update the same source rather than drawing it twice.
    for (CPCorona& prior : g_cpList) {
        if (prior.id == id && prior.type == type) { prior = c; return; }
    }
    if (g_cpList.size() < 256) g_cpList.push_back(c);
}

static unsigned char CP_FadedChannel(unsigned char color, unsigned char alpha)
{
    // ONE/ONE additive blending ignores vertex alpha. Premultiply once,
    // keep alpha=255, and pass the same color through the forced-color path.
    return static_cast<unsigned char>((unsigned(color) * alpha + 127u) / 255u);
}

// ---- checkpoint 贴图 ----
static const char* CP_TEX_NAME = "corona_rtx";   // ★ 改成 txd 里贴图真实名 ★
static const float CP_SIZE_SCALE = 2.0f;
static RwTexture* gCPTex = nullptr;
static bool gCPTexLoaded = false, gCPTexFailed = false;

static bool CP_LoadTex()
{
    if (gCPTexLoaded) return gCPTex != nullptr;
    if (gCPTexFailed) return false;
    const char* paths[] = { "VCRTXRemix\\Textures\\corona_rtx.txd", "models\\corona_rtx.txd", "MODELS\\corona_rtx.txd", "corona_rtx.txd" };
    RwStream* s = nullptr;
    for (const char* pth : paths) { const auto full = gameroot::resolveA(pth); s = RwStreamOpen(rwSTREAMFILENAME, rwSTREAMREAD, full.c_str()); if (s) break; }
    if (!s) { gCPTexFailed = true; OutputDebugStringA("[CP] txd open FAILED"); return false; }
    RwTexDictionary* txd = nullptr;
    if (RwStreamFindChunk(s, rwID_TEXDICTIONARY, nullptr, nullptr))
        txd = RwTexDictionaryStreamRead(s);
    RwStreamClose(s, nullptr);
    if (!txd) { gCPTexFailed = true; OutputDebugStringA("[CP] txd read FAILED"); return false; }
    RwTexDictionary* prev = RwTexDictionaryGetCurrent();
    RwTexDictionarySetCurrent(txd);
    gCPTex = RwTextureRead(CP_TEX_NAME, nullptr);
    RwTexDictionarySetCurrent(prev);
    if (!gCPTex) gCPTex = RwTexDictionaryFindNamedTexture(txd, CP_TEX_NAME);
    gCPTexLoaded = true;
    OutputDebugStringA(gCPTex ? "[CP] texture OK" : "[CP] texture NOT FOUND");
    return gCPTex != nullptr;
}

// A dedicated content identity avoids a global material override of coronastar.
// The accompanying TXD preserves native STAR RGB; the replacement samples the
// original native DDS. Neither gpCoronaTexture nor any native texture is changed.
static RwTexDictionary* gCPPickupStarDictionary = nullptr;
static RwTexture* gCPPickupStarTexture = nullptr;
static bool gCPPickupStarAttempted = false;
static RwRaster* CP_PickupStarRaster() {
    if (!gCPPickupStarAttempted) {
        gCPPickupStarAttempted = true;
        const auto starPath = gameroot::resolveA("VCRTXRemix\\Textures\\rtx_pickup_star.txd");
        RwStream* stream = RwStreamOpen(rwSTREAMFILENAME, rwSTREAMREAD,
            starPath.c_str());
        if (stream) {
            if (RwStreamFindChunk(stream, rwID_TEXDICTIONARY, nullptr, nullptr))
                gCPPickupStarDictionary = RwTexDictionaryStreamRead(stream);
            RwStreamClose(stream, nullptr);
        }
        if (gCPPickupStarDictionary)
            gCPPickupStarTexture = RwTexDictionaryFindNamedTexture(
                gCPPickupStarDictionary, "rtx_pickup_star");
        OutputDebugStringA(gCPPickupStarTexture ?
            "[CP] scoped pickup STAR texture ready" :
            "[CP] scoped pickup STAR texture unavailable; native corona retained");
    }
    return gCPPickupStarTexture ? RwTextureGetRaster(gCPPickupStarTexture) : nullptr;
}
static void CP_ReleasePickupStar() {
    g_cpList.clear();
    gCPPickupStarTexture = nullptr;
    if (gCPPickupStarDictionary) RwTexDictionaryDestroy(gCPPickupStarDictionary);
    gCPPickupStarDictionary = nullptr;
    gCPPickupStarAttempted = false;
}

static RwIm3DVertex    gCPVerts[4];
static RwImVertexIndex gCPIndices[6] = { 0, 1, 2, 2, 1, 3 };

static void CP_Render()
{
    if (g_cpList.empty()) return;
    if (!Scene.m_pCamera) { g_cpList.clear(); return; }

    CP_LoadTex();

    RwFrame* f = RwCameraGetFrame(Scene.m_pCamera);
    if (!f) { g_cpList.clear(); return; }
    RwMatrix* m = RwFrameGetMatrix(f);
    if (!m) { g_cpList.clear(); return; }
    RwV3d camR = m->right, camU = m->up;

    int n = (int)g_cpList.size();
    if (n > 256) n = 256;

    void* oTex, * oZW, * oZT, * oVA, * oSrc, * oDst, * oAddr, * oCull, * oFog;
    RwRenderStateGet(rwRENDERSTATETEXTURERASTER, &oTex);
    RwRenderStateGet(rwRENDERSTATEZWRITEENABLE, &oZW);
    RwRenderStateGet(rwRENDERSTATEZTESTENABLE, &oZT);
    RwRenderStateGet(rwRENDERSTATEVERTEXALPHAENABLE, &oVA);
    RwRenderStateGet(rwRENDERSTATESRCBLEND, &oSrc);
    RwRenderStateGet(rwRENDERSTATEDESTBLEND, &oDst);
    RwRenderStateGet(rwRENDERSTATETEXTUREADDRESS, &oAddr);
    RwRenderStateGet(rwRENDERSTATECULLMODE, &oCull);
    RwRenderStateGet(rwRENDERSTATEFOGENABLE, &oFog);

    RwRenderStateSet(rwRENDERSTATETEXTUREADDRESS, (void*)rwTEXTUREADDRESSCLAMP);
    RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)FALSE);
    RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)TRUE);
    RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
    RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDONE);
    RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDONE);
    RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)rwCULLMODECULLNONE);
    RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)FALSE);

    for (int i = 0; i < n; i++) {
        CPCorona& c = g_cpList[i];
        // Keep the native hex/circle/ring texture. The authored shared image
        // is only a fallback when the game has no usable native raster.
        RwRaster* raster = c.type == 0 ? CP_PickupStarRaster() :
            (c.texture ? RwTextureGetRaster(c.texture) : nullptr);
        // A missing dedicated STAR asset must never fall back to a ring/glow.
        if (c.type != 0 && !raster && gCPTex) raster = RwTextureGetRaster(gCPTex);
        if (!raster) continue; // Never replace a missing sprite by a solid card.
        RwRenderStateSet(rwRENDERSTATETEXTURERASTER, raster);
        const unsigned char r = CP_FadedChannel(c.r, c.a);
        const unsigned char g = CP_FadedChannel(c.g, c.a);
        const unsigned char b = CP_FadedChannel(c.b, c.a);
        float h = c.radius * 0.5f * CP_SIZE_SCALE;
        if (!Im3DVisible(c.x, c.y, c.z, h * 1.4143f))
            continue;
        struct { float sr, su, u, v; } vtx[4] = {
            { -h, -h, 0.0f, 1.0f },
            {  h, -h, 1.0f, 1.0f },
            { -h,  h, 0.0f, 0.0f },
            {  h,  h, 1.0f, 0.0f },
        };
        for (int k = 0; k < 4; k++) {
            float px = c.x + camR.x * vtx[k].sr + camU.x * vtx[k].su;
            float py = c.y + camR.y * vtx[k].sr + camU.y * vtx[k].su;
            float pz = c.z + camR.z * vtx[k].sr + camU.z * vtx[k].su;
            RwIm3DVertex* v = &gCPVerts[k];
            RwIm3DVertexSetPos(v, px, py, pz);
            // 顶点色 = 2DFX corona 颜色（原版: color*fade>>8, alpha=255；RTX 下 DIFFUSE 直接生效）
            RwIm3DVertexSetRGBA(v, r, g, b, 255);
            RwIm3DVertexSetU(v, vtx[k].u);
            RwIm3DVertexSetV(v, vtx[k].v);
        }

        // 2DFX corona 颜色桥接：colorfix 已合并到 RTXSphere.asi，
        // 这里动态调用其导出的 ColorFix_SetForcedColor。
        ColorFix_SetForcedColorDyn(r, g, b, 255);
        if (RwIm3DTransform(gCPVerts, 4, nullptr,
            rwIM3D_VERTEXRGBA | rwIM3D_VERTEXXYZ | rwIM3D_VERTEXUV))
        {
            RwIm3DRenderIndexedPrimitive(rwPRIMTYPETRILIST, gCPIndices, 6);
            RwIm3DEnd();
        }
    }

    RwRenderStateSet(rwRENDERSTATETEXTURERASTER, oTex);
    RwRenderStateSet(rwRENDERSTATETEXTUREADDRESS, oAddr);
    RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, oZW);
    RwRenderStateSet(rwRENDERSTATEZTESTENABLE, oZT);
    RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, oVA);
    RwRenderStateSet(rwRENDERSTATESRCBLEND, oSrc);
    RwRenderStateSet(rwRENDERSTATEDESTBLEND, oDst);
    RwRenderStateSet(rwRENDERSTATECULLMODE, oCull);
    RwRenderStateSet(rwRENDERSTATEFOGENABLE, oFog);

    g_cpList.clear();   // 画完清空, 下帧 hook 重新收集 -> corona 消失即消失
}

// ============================================================
// 2DFX 火焰 quad（RTXTextures\rtx_flame1.png 优先，回退 particle.txd flame1 + UV 滚动动画）
//   遍历相机附近 sector 实体的 2d effects（EFFECT_PARTICLE →
//   POBJECT_SMALL_FIRE/BIG_FIRE），在火焰世界位置画 billboard quad。
//   火焰由游戏 2d effect 驱动：effect 存在即画（lifetime 由游戏管理）。
// ============================================================
struct FireQuad {
    float x, y, z;
    float size;
    unsigned char r, g, b;
    bool pedBone = false;
    float alpha = 1.0f;
    bool useAuthored = false;
};
static unsigned g_pedBoneCollected = 0, g_pedBoneExpected = 0, g_pedBoneApi = 0, g_pedBoneRw = 0, g_pedBoneCulled = 0;
static std::vector<FireQuad> g_fireQuads;
static RwTexture* gFlameTex = nullptr;
static bool gFlameTexLoaded = false, gFlameTexFailed = false;

// 运行时定位真实 gFireManager：hook CFire::ProcessFire(0x48E690) 拿槽地址，
// 向下扫描找槽 0 → manager = 槽0 - 4（m_aFires@+4）
static uintptr_t g_fireSlotBase = 0;
static uintptr_t g_fireManagerAddr = 0;
static void(__thiscall* fpProcessFire)(void* fire) = nullptr;

static void Fire_Log(const char* s);

// 全局崩溃处理器——记录任何崩溃的 EIP/寄存器
static LONG WINAPI FireCrashHandler(EXCEPTION_POINTERS* ep)
{
    if (ep && ep->ContextRecord) {
        char dbg[256];
        sprintf(dbg, "CRASH: EIP=0x%X EAX=0x%X EBX=0x%X ECX=0x%X EDX=0x%X ESI=0x%X EDI=0x%X",
            ep->ContextRecord->Eip, ep->ContextRecord->Eax, ep->ContextRecord->Ebx,
            ep->ContextRecord->Ecx, ep->ContextRecord->Edx, ep->ContextRecord->Esi,
            ep->ContextRecord->Edi);
        Fire_Log(dbg);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static void Fire_Log(const char* s);

static void __fastcall HookedProcessFire(void* fire, void* edx)
{
    __try {
        uintptr_t a = (uintptr_t)fire;
        if (g_fireSlotBase == 0 || a < g_fireSlotBase) g_fireSlotBase = a;
        fpProcessFire(fire);
        // 强制贴脚：ped 火的 m_vecPos.z = 实体位置.z - 1（ProcessFire 只在非 RUN 时
        // 减 1，跑动时会浮空——这里统一减，走动不浮空且跳跃实时跟随）
        unsigned char* f = (unsigned char*)fire;
        if (f[0]) {  // m_bActive
            CEntity* target = *(CEntity**)(f + 0x10);
            if (target && !IsBadReadPtr(target, 0x60)) {
                CBaseModelInfo* mi = CModelInfo::GetModelInfo(target->m_nModelIndex);
                if (mi && !IsBadReadPtr(mi, 0x30) && mi->GetModelType() == 7) {   // MODEL_INFO_PED
                    float* pos = (float*)(f + 0x04);
                    pos[2] = target->GetPosition().z - 1.0f;
                }
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        Fire_Log("ProcessFire EXCEPTION");
    }
}

static void Fire_ResolveManager()
{
    if (g_fireManagerAddr || !g_fireSlotBase) return;
    uintptr_t a = g_fireSlotBase;
    while (a >= 0x30) {
        uintptr_t prev = a - 0x30;
        float s = *(float*)(prev + 0x28);
        if (s >= 0.5f && s <= 2.0f) { a = prev; continue; }
        break;
    }
    g_fireManagerAddr = a - 4;
    {
        char dbg[128];
        sprintf(dbg, "fire manager resolved: slot0=%p manager=%p", (void*)a, (void*)g_fireManagerAddr);
        Fire_Log(dbg);
    }
}

// 燃烧瓶爆炸火焰圈：18 个小 quad 以爆开点为圆心排成圆环，向外散开+alpha 衰减后删除
struct FireRing { float x, y, z; unsigned int start; };
static std::vector<FireRing> g_fireRings;

// （frame 遍历（骨骼/headlights dummy）已全部移除——rwd3d9/原版 RW 的
//   RwObject 类型与 plugin-sdk 头不一致，遍历会导致崩溃。位置数据改用
//   m_avDummyPos[0]（模型数据，纯内存读取）。）

// ============================================================
// Hook CreateFileA——记录游戏实际加载的 .ide/.ipl 文件
// （无论 gta-vc.dat 或 ModLoader 指向哪里，都能捕获真实文件）
// ============================================================
static std::vector<std::string> g_loadedIdeIpl;
static bool g_hookedCreateFile = false;

typedef HANDLE(WINAPI* CreateFileA_t)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
static CreateFileA_t fpCreateFileA = nullptr;

static HANDLE WINAPI HookedCreateFileA(LPCSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes, DWORD dwCreationDisposition, DWORD dwFlagsAndAttributes,
    HANDLE hTemplateFile)
{
    if (lpFileName) {
        const char* n = lpFileName;
        if (strstr(n, ".ide") || strstr(n, ".ipl")) {
            bool dup = false;
            for (auto& s : g_loadedIdeIpl) if (_stricmp(s.c_str(), n) == 0) { dup = true; break; }
            if (!dup && g_loadedIdeIpl.size() < 256) {
                g_loadedIdeIpl.push_back(n);
                char dbg[320];
                sprintf(dbg, "fileopened: %s", n);
                Fire_Log(dbg);
            }
        }
    }
    return fpCreateFileA(lpFileName, dwDesiredAccess, dwShareMode, lpSecurityAttributes,
        dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
}

static void InstallCreateFileHook()
{
    if (g_hookedCreateFile) return;
    g_hookedCreateFile = true;
    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    if (!k32) return;
    void* addr = (void*)GetProcAddress(k32, "CreateFileA");
    if (!addr) return;
    CreateAndEnableHook(addr, (void*)&HookedCreateFileA, (void**)&fpCreateFileA, "CreateFileA");
    Fire_Log("createfile hook installed");
}

// ============================================================
// 从 IDE/IPL 文件解析火焰 2d effects（游戏加载的数据源——可靠）
// IDE 2deff 行：ID,x,y,z,r,g,b,a,type,particleType,dirx,diry,dirz,scale
// IPL 行：ID,ModelName,Interior,X,Y,Z,Scale,Rot...
// 世界位置 = 实体位置 + 局部偏移（2deff pos 是世界轴向，无旋转影响）
// ============================================================
static std::vector<FireQuad> g_fileFireQuads;
static bool g_fileFireLoaded = false;

static void Fire_LoadFromFiles()
{
    if (g_fileFireLoaded) return;
    g_fileFireLoaded = true;
    Fire_Log("fire file load start");

    struct FxDef { int mid; float x, y, z; float scale; };
    std::vector<FxDef> fxs;
    struct IplEnt { int id; float x, y, z; };
    std::vector<IplEnt> ents;

    // 解析游戏实际打开的文件（CreateFileA hook 记录）
    for (auto& pth : g_loadedIdeIpl) {
        const char* ext = strrchr(pth.c_str(), '.');
        if (!ext) continue;
        FILE* f = fopen(pth.c_str(), "r");
        if (!f) continue;
        char line[512];
        bool inSection = false;
        if (_stricmp(ext, ".ide") == 0) {
            while (fgets(line, sizeof(line), f)) {
                char* t = line;
                while (*t == ' ' || *t == '\t' || *t == ',') t++;
                if (t[0] == ';' || t[0] == '#' || t[0] == '\n' || t[0] == '\r') continue;
                if (!inSection) {
                    if (strnicmp(t, "2deff", 5) == 0) inSection = true;
                    continue;
                }
                if (strnicmp(t, "end", 3) == 0) break;
                int id, r, g, b, a, type, pt;
                float x, y, z, dx, dy, dz, scale;
                if (sscanf(t, "%d, %f, %f, %f, %d, %d, %d, %d, %d, %d, %f, %f, %f, %f",
                    &id, &x, &y, &z, &r, &g, &b, &a, &type, &pt, &dx, &dy, &dz, &scale) == 14) {
                    if (type == 1 && (pt == 3 || pt == 4)) {
                        fxs.push_back({ id, x, y, z, scale });
                    }
                }
            }
        }
        else if (_stricmp(ext, ".ipl") == 0) {
            while (fgets(line, sizeof(line), f)) {
                char* t = line;
                while (*t == ' ' || *t == '\t' || *t == ',') t++;
                if (t[0] == ';' || t[0] == '#' || t[0] == '\n' || t[0] == '\r') continue;
                if (!inSection) {
                    if (strnicmp(t, "inst", 4) == 0) inSection = true;
                    continue;
                }
                if (strnicmp(t, "end", 3) == 0) break;
                int id, interior;
                char name[64];
                float x, y, z;
                if (sscanf(t, "%d, %63[^,], %d, %f, %f, %f", &id, name, &interior, &x, &y, &z) >= 6) {
                    if (interior != 0) continue;   // 跳过室内实体：室外的火焰不在室内渲染
                    ents.push_back({ id, x, y, z });
                }
            }
        }
        fclose(f);
    }

    if (fxs.empty()) { Fire_Log("file: no fire 2deff"); return; }
    {
        char dbg[128];
        sprintf(dbg, "file: %d fire 2deff from %d files", (int)fxs.size(), (int)g_loadedIdeIpl.size());
        Fire_Log(dbg);
    }

    for (auto& e : ents) {
        for (auto& fx : fxs) {
            if (fx.mid == e.id) {
                FireQuad fq = { e.x + fx.x, e.y + fx.y, e.z + fx.z, fx.scale, 255, 140, 0 };
                g_fileFireQuads.push_back(fq);
            }
        }
    }
    {
        char dbg[128];
        sprintf(dbg, "file: %d fire quads", (int)g_fileFireQuads.size());
        Fire_Log(dbg);
    }
}

// ============================================================
// 车辆 headlights 局部位置缓存（VehLights 同款）：
// 游戏初始化时 PreprocessHierarchy 会销毁 headlights dummy——
// 在 vehicleSetModelEvent（dummy 尚存在）时缓存局部位置
// ============================================================
static int    g_hlCacheMid[256];
static float  g_hlCachePos[256][3];
static int    g_hlCacheN = 0;

static void Fire_CacheHeadlights(CVehicle* v)
{
    if (!v) return;
    int mid = v->m_nModelIndex;
    for (int i = 0; i < g_hlCacheN; i++) if (g_hlCacheMid[i] == mid) return;
    // 只用 m_avDummyPos[0]（模型数据，纯内存读取——无 frame 遍历崩溃风险）
    CVehicleModelInfo* vmi = (CVehicleModelInfo*)CModelInfo::GetModelInfo(mid);
    float lx = 0, ly = 0, lz = 0;
    // m_nVehicleType@0x3C：AUTOMOBILE=0 BOAT=1 TRAIN=2 HELI=3 PLANE=4 BIKE=5。
    // 旧检查 >=1 把轿车(0)整个排除 → have=false → 火焰 quad 落回 CFire.m_vecPos
    // （= 载具原点）。原版 CFire::ProcessFire 也只对 IsCar()（= 类型 0）用
    // headlights 位置发 CARFLAME，所以这里限定 AUTOMOBILE。
    if (vmi && vmi->m_nVehicleType == VEHICLE_AUTOMOBILE) {
        CVector hl = vmi->m_avDummyPos[0];
        if (hl.x != 0.0f || hl.y != 0.0f || hl.z != 0.0f) {
            lx = hl.x; ly = hl.y; lz = hl.z;
        }
    }
    if (g_hlCacheN < 256 && !(lx == 0.0f && ly == 0.0f && lz == 0.0f)) {
        g_hlCacheMid[g_hlCacheN] = mid;
        g_hlCachePos[g_hlCacheN][0] = lx;
        g_hlCachePos[g_hlCacheN][1] = ly;
        g_hlCachePos[g_hlCacheN][2] = lz;
        g_hlCacheN++;
        char dbg[160];
        sprintf(dbg, "hlcache: mid=%d local=(%.2f,%.2f,%.2f)",
            mid, lx, ly, lz);
        Fire_Log(dbg);
    }
}

static void Fire_Log(const char* s)
{
    FILE* f = modulelog::open<modulelog::RtxLights>("fire_step.txt", "a");
    if (!f) return;
    fprintf(f, "%lu: %s\n", GetTickCount(), s);
    fclose(f);
}

static void Fire_PedDiagnostics()
{
    static unsigned lastExpected = 0, lastCollected = 0;
    static DWORD lastLog = 0;
    const DWORD now = GetTickCount();
    if (g_pedBoneExpected == lastExpected && g_pedBoneCollected == lastCollected
        && (!g_pedBoneExpected || now - lastLog < 1000)) return;
    char buf[192];
    sprintf_s(buf, "pedfire bones: expected=%u collected=%u apiOwned=%u rwDrawn=%u culled=%u",
        g_pedBoneExpected, g_pedBoneCollected, g_pedBoneApi, g_pedBoneRw, g_pedBoneCulled);
    Fire_Log(buf);
    lastLog = now;
    lastExpected = g_pedBoneExpected;
    lastCollected = g_pedBoneCollected;
}

// C2dEffect（VC 逆向布局 0x34）：pos@0x00 col@0x0C type@0x10
//   particle{ particleType@0x14, dir@0x18, scale@0x24 }
struct FireC2dEffect {
    RwV3d pos;
    unsigned char col[4];
    unsigned char type;
    int   particleType;
    RwV3d dir;
    float scale;
};
enum { FIRE_EFFECT_PARTICLE = 1, FIRE_POBJECT_SMALL = 3, FIRE_POBJECT_BIG = 4 };
// VC 原版 eParticleObjectType：PAVEMENT_STEAM=0 WALL_STEAM=1 DARK_SMOKE=2
//   SMALL_FIRE=3 BIG_FIRE=4（reVC 重排过，值不同）——兼匹配 9/10 保险

// 用 WIC 解码 PNG → RwRaster → RwTexture（与 VehLightsRemixPlus 的 Flame_LoadPngTexture 相同）
static RwTexture* Rtx_LoadPngTexture(const char* path) {
    const std::string resolved = gameroot::resolveA(path);
    WCHAR wpath[MAX_PATH];
    if (MultiByteToWideChar(CP_ACP, 0, resolved.c_str(), -1, wpath, MAX_PATH) == 0)
        return nullptr;

    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool needUninit = (hrCo == S_OK || hrCo == S_FALSE);

    IWICImagingFactory* factory = nullptr;
    if (CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&factory)) != S_OK) {
        if (needUninit) CoUninitialize();
        return nullptr;
    }

    IWICBitmapDecoder* decoder = nullptr;
    if (factory->CreateDecoderFromFilename(wpath, nullptr, GENERIC_READ,
        WICDecodeMetadataCacheOnLoad, &decoder) != S_OK) {
        factory->Release();
        if (needUninit) CoUninitialize();
        return nullptr;
    }

    IWICBitmapFrameDecode* frame = nullptr;
    if (decoder->GetFrame(0, &frame) != S_OK) {
        decoder->Release();
        factory->Release();
        if (needUninit) CoUninitialize();
        return nullptr;
    }

    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    if (w == 0 || h == 0 || w > 4096 || h > 4096) {
        frame->Release(); decoder->Release(); factory->Release();
        if (needUninit) CoUninitialize();
        return nullptr;
    }

    RwTexture* result = nullptr;
    IWICFormatConverter* conv = nullptr;
    if (factory->CreateFormatConverter(&conv) == S_OK) {
        if (conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA,
            WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom) == S_OK) {
            std::vector<uint8_t> buf((size_t)w * h * 4);
            if (conv->CopyPixels(nullptr, w * 4, (UINT)buf.size(), buf.data()) == S_OK) {
                RwRaster* raster = RwRasterCreate(w, h, 32, rwRASTERTYPETEXTURE | rwRASTERFORMAT8888);
                if (raster) {
                    void* mem = RwRasterLock(raster, 0, rwRASTERLOCKWRITE);
                    if (mem) {
                        // WIC 32bppBGRA 内存 = BGRA(小端)，RW rwRASTERFORMAT8888 = RGBA
                        const uint8_t* src = buf.data();
                        uint8_t* dst = (uint8_t*)mem;
                        for (size_t i = 0; i < (size_t)w * h; i++) {
                            dst[0] = src[2]; dst[1] = src[1]; dst[2] = src[0]; dst[3] = src[3];
                            src += 4; dst += 4;
                        }
                        RwRasterUnlock(raster);
                        result = RwTextureCreate(raster);
                        if (!result) RwRasterDestroy(raster);
                    }
                    else {
                        RwRasterDestroy(raster);
                    }
                }
            }
        }
        conv->Release();
    }

    frame->Release();
    decoder->Release();
    factory->Release();
    if (needUninit) CoUninitialize();
    return result;
}

static bool Fire_LoadTex()
{
    if (gFlameTexLoaded) return gFlameTex != nullptr;
    if (gFlameTexFailed) return false;
    // 优先 RTXTextures\rtx_flame1.png（WIC PNG），失败回退 particle.txd 的 flame1
    gFlameTex = Rtx_LoadPngTexture("VCRTXRemix\\Textures\\rtx_flame1.png");
    if (!gFlameTex) {
        const char* paths[] = { "models\\particle.txd", "MODELS\\particle.txd", "particle.txd" };
        RwStream* s = nullptr;
        for (const char* p : paths) { const auto full = gameroot::resolveA(p); s = RwStreamOpen(rwSTREAMFILENAME, rwSTREAMREAD, full.c_str()); if (s) break; }
        if (s) {
            RwTexDictionary* txd = nullptr;
            if (RwStreamFindChunk(s, rwID_TEXDICTIONARY, nullptr, nullptr))
                txd = RwTexDictionaryStreamRead(s);
            RwStreamClose(s, nullptr);
            if (txd) {
                RwTexDictionary* prev = RwTexDictionaryGetCurrent();
                RwTexDictionarySetCurrent(txd);
                gFlameTex = RwTextureRead("flame1", nullptr);
                RwTexDictionarySetCurrent(prev);
            }
        }
    }
    gFlameTexLoaded = true;
    if (!gFlameTex) gFlameTexFailed = true;
    return gFlameTex != nullptr;
}

static void Fire_Collect()
{
    g_fireQuads.clear();
    g_pedBoneCollected = g_pedBoneExpected = g_pedBoneApi = g_pedBoneRw = g_pedBoneCulled = 0;
    if (!Scene.m_pCamera) return;

    // 0) 场景火焰：从 IDE/IPL 文件解析（游戏数据源，可靠）
    Fire_LoadFromFiles();
    for (size_t i = 0; i < g_fileFireQuads.size() && g_fireQuads.size() < 256; i++)
        g_fireQuads.push_back(g_fileFireQuads[i]);

    // 1) CFire 系统（人物/载具着火、地面火、脚本火）
    Fire_ResolveManager();
    if (g_fireManagerAddr) {
        __try {
        unsigned char* base = (unsigned char*)g_fireManagerAddr + 4;  // m_aFires@+4
        struct FireFadeSlot {
            bool active = false;
            bool isPed = false;
            bool isScript = false;
            bool ghosting = false;
            uint32_t startMs = 0;
            uint32_t totalLifeMs = 10000;
            uint32_t ghostStartMs = 0;
            float ghostStartAlpha = 0.0f;
            float lastAlpha = 0.0f;
            float lastX = 0.0f, lastY = 0.0f, lastZ = 0.0f, lastSize = 1.0f;
            CEntity* lastTarget = nullptr;
            pedfire::Selection bones{};
            unsigned boneCount = 0;
            float bonePos[12][3]{};
            float boneSize[12]{};
        };
        static FireFadeSlot s_fade[40]{};
        static uint32_t s_lastFireNowMs = 0;
        const uint32_t nowMs = uint32_t(CTimer::m_snTimeInMilliseconds);
        if (nowMs < s_lastFireNowMs) {
            for (auto& sl : s_fade) sl = {};
        }
        s_lastFireNowMs = nowMs;
        auto smoothstep = [](float e0, float e1, float x) -> float {
            float t = (x - e0) / (e1 > e0 ? (e1 - e0) : 1.0f);
            if (t < 0.0f) t = 0.0f; else if (t > 1.0f) t = 1.0f;
            return t * t * (3.0f - 2.0f * t);
        };
        for (int i = 0; i < 40; i++) {                                 // Update 循环 0x28=40 槽
            unsigned char* f = base + i * 0x30;
            bool active = *f != 0;
            bool isScript = *(f + 0x01) != 0;
            float* pos = (float*)(f + 0x04);
            CEntity* target = *(CEntity**)(f + 0x10);  // m_pEntityTarget
            uint32_t timeToBurn = *(uint32_t*)(f + 0x18); // m_nTimeToBurn
            FireFadeSlot& sl = s_fade[i];

            if (active && (!sl.active || target != sl.lastTarget)) {
                sl.active = true;
                sl.ghosting = false;
                sl.isPed = (target && target->m_nType == 3);
                sl.isScript = isScript;
                sl.startMs = nowMs;
                sl.totalLifeMs = (!isScript && timeToBurn > nowMs) ? (timeToBurn - nowMs) : 10000u;
                sl.lastTarget = target;
                sl.lastAlpha = 0.0f;
                sl.boneCount = 0;
                sl.bones = pedfire::select(GetTickCount() ^ uint32_t(reinterpret_cast<uintptr_t>(target)) ^ unsigned(i * 7919));
            }
            if (!active) {
                // Transition active -> inactive: if unexpectedly extinguished (water, death, script)
                // while still visible, start a short smooth reactive fade-out instead of popping!
                if (sl.active) {
                    sl.active = false;
                    sl.lastTarget = nullptr;
                    if (sl.lastAlpha > 0.04f) {
                        sl.ghosting = true;
                        sl.ghostStartMs = nowMs;
                        sl.ghostStartAlpha = sl.lastAlpha;
                    }
                }
                if (sl.ghosting && g_fireQuads.size() < 256) {
                    const float ghostDur = sl.isPed ? 720.0f : 900.0f;
                    const float elapsed = float(nowMs - sl.ghostStartMs);
                    if (elapsed >= ghostDur) {
                        sl.ghosting = false;
                    } else {
                        const float k = 1.0f - elapsed / ghostDur;
                        const float a = sl.ghostStartAlpha * (k * k * (3.0f - 2.0f * k));
                        const float szMult = 0.30f + 0.70f * sqrtf(a);
                        const float driftZ = (elapsed * 0.001f) * 0.16f;
                        if (sl.isPed && sl.boneCount > 0) {
                            for (unsigned b = 0; b < sl.boneCount && g_fireQuads.size() < 256; ++b) {
                                g_fireQuads.push_back({ sl.bonePos[b][0], sl.bonePos[b][1], sl.bonePos[b][2] + driftZ,
                                    sl.boneSize[b] * szMult, 255, 140, 0, true, a, true });
                            }
                        } else if (!sl.isPed) {
                            g_fireQuads.push_back({ sl.lastX, sl.lastY, sl.lastZ + driftZ,
                                sl.lastSize * szMult, 255, 140, 0, false, a, true });
                        }
                    }
                }
                continue;
            }
            sl.isScript = isScript;
            float strength = *(float*)(f + 0x28);
            if (strength <= 0.0f) strength = 1.0f;
            if (g_fireQuads.size() >= 256) break;

            // GTA V-style smooth fade-in at ignition & proactive fade-out before m_nTimeToBurn
            const float ageMs = float(nowMs - sl.startMs);
            const bool hasEnd = (!isScript && timeToBurn > sl.startMs);
            const float remainMs = (hasEnd && timeToBurn > nowMs) ? float(timeToBurn - nowMs) : 0.0f;
            const float lifeF = float(sl.totalLifeMs > 500u ? sl.totalLifeMs : 500u);

            // 人物着火：从 VC 的实际 HAnim 层级中随机选择 4~6 个四肢骨骼，
            // 每个骨骼各提交一张火焰卡片，并按肢体顺序错峰渐变点燃与熄灭（参考 GTA V m_limbBurnRatios）。
            if (target && target->m_nType == 3) { // ENTITY_TYPE_PED
                g_pedBoneExpected += sl.bones.count;
                CPed* ped = static_cast<CPed*>(target);
                static const unsigned char signature[] = {
                    0x83, 0xec, 0x08, 0xc7, 0x44, 0x24, 0x04, 0, 0, 0, 0
                };
                static const bool supported =
                    memcmp((void*)0x57f250, signature, sizeof(signature)) == 0;
                const float baseInDur  = 520.0f;
                const float baseOutDur = (lifeF * 0.36f < 1050.0f) ? (lifeF * 0.36f) : 1050.0f;
                float maxLimbAlpha = 0.0f;
                if (supported && ped->m_pRwClump) {
                    auto* hierarchy = reinterpret_cast<RpHAnimHierarchy*(__cdecl*)(RpClump*)>(0x57f250)(ped->m_pRwClump);
                    auto* matrices = hierarchy ? RpHAnimHierarchyGetMatrixArray(hierarchy) : nullptr;
                    if (matrices) {
                        unsigned int submitted = 0;
                        sl.boneCount = 0;
                        const unsigned nBones = sl.bones.count;
                        for (unsigned b = 0; b < nBones && g_fireQuads.size() < 256; ++b) {
                            const unsigned node = sl.bones.nodes[b];
                            if (!ped->m_apFrames[node]) continue;
                            const int index = RpHAnimIDGetIndex(hierarchy, ped->m_apFrames[node]->m_nNodeId);
                            if (index < 0 || index >= hierarchy->numNodes) continue;
                            const auto& p = matrices[index].pos;
                            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) continue;
                            const float baseSize = pedfire::size(sl.bones, b);
                            // Stagger limb ignition & extinguish slightly so limbs don't pop in unison
                            const float inDelay = float(b) * 80.0f;
                            const float outLead = float((nBones > 1u ? nBones - 1u : 0u) - b) * 95.0f;
                            const float fIn = smoothstep(inDelay, inDelay + baseInDur, ageMs);
                            const float fOut = hasEnd ? smoothstep(outLead, outLead + baseOutDur, remainMs) : 1.0f;
                            const float a = fIn * fOut;
                            if (a > maxLimbAlpha) maxLimbAlpha = a;
                            if (sl.boneCount < 12u) {
                                sl.bonePos[sl.boneCount][0] = p.x;
                                sl.bonePos[sl.boneCount][1] = p.y;
                                sl.bonePos[sl.boneCount][2] = p.z - 0.06f;
                                sl.boneSize[sl.boneCount] = baseSize;
                                ++sl.boneCount;
                            }
                            if (a > 0.015f) {
                                const float szMult = 0.32f + 0.68f * sqrtf(a);
                                g_fireQuads.push_back({ p.x, p.y, p.z - 0.06f, baseSize * szMult, 255, 140, 0, true, a, true });
                                ++submitted;
                            }
                        }
                        g_pedBoneCollected += submitted;
                    }
                }
                sl.lastAlpha = maxLimbAlpha;
                continue; // 人物不应继续走 CVehicleModelInfo 的载具定位路径
            }
            // z：实时跟随 CFire 位置（ProcessFire hook 已强制 ped 贴脚；跳起跟随）；
            // 车辆：m_avDummyPos[0]（安全，无 frame 遍历）
            float qx = pos[0], qy = pos[1], quadZ = pos[2];
            if (target) {
                int mid = target->m_nModelIndex;
                float lx = 0, ly = 0, lz = 0;
                bool have = false;
                for (int ci = 0; ci < g_hlCacheN; ci++) {
                    if (g_hlCacheMid[ci] == mid) {
                        lx = g_hlCachePos[ci][0]; ly = g_hlCachePos[ci][1]; lz = g_hlCachePos[ci][2];
                        have = true; break;
                    }
                }
                if (!have) {
                    CVehicleModelInfo* vmi = (CVehicleModelInfo*)CModelInfo::GetModelInfo(mid);
                    // 修复：轿车 m_nVehicleType=0，旧检查 >=1&&<=10 把它排除（火焰落到载具原点）
                    if (vmi && vmi->m_nVehicleType == VEHICLE_AUTOMOBILE) {
                        CVector hl = vmi->m_avDummyPos[0];
                        if (hl.x != 0.0f || hl.y != 0.0f || hl.z != 0.0f) {
                            lx = hl.x; ly = hl.y; lz = hl.z; have = true;
                        }
                    }
                }
                if (have) {
                    lx += -0.1f; ly += -0.1f;   // 引擎偏移
                    // 轴向修复：局部 (x,y,z)=(右,前,上)。GetForward()=up 基向量(车辆前向)、
                    // GetUp()=at 基向量(车辆上向)。旧代码 ly*GetUp() 把前向偏移竖直抬起
                    // （headlight y≈2.5 → 火浮在车顶正上方）
                    CMatrix& vm = target->GetMatrix();
                    qx = vm.GetPosition().x + vm.GetRight().x * lx + vm.GetForward().x * ly + vm.GetUp().x * lz;
                    qy = vm.GetPosition().y + vm.GetRight().y * lx + vm.GetForward().y * ly + vm.GetUp().y * lz;
                    quadZ = vm.GetPosition().z + vm.GetRight().z * lx + vm.GetForward().z * ly + vm.GetUp().z * lz + 0.15f;
                }
            }
            // Gently tone down the lone Molotov center pillar so it blends seamlessly with the
            // new conformal burning petrol pool flames instead of towering above them.
            float baseSize = strength;
            if (!target && VCRTX_IsNearMolotovPuddleV1(qx, qy, quadZ)) {
                baseSize *= 0.78f;
            }
            const float inDur  = 600.0f;
            const float outDur = (lifeF * 0.36f < 1650.0f) ? (lifeF * 0.36f) : 1650.0f;
            const float fIn  = smoothstep(0.0f, inDur, ageMs);
            const float fOut = hasEnd ? smoothstep(0.0f, outDur, remainMs) : 1.0f;
            const float a = fIn * fOut;
            sl.lastX = qx; sl.lastY = qy; sl.lastZ = quadZ; sl.lastSize = baseSize; sl.lastAlpha = a;
            if (a > 0.015f) {
                const float szMult = 0.35f + 0.65f * sqrtf(a);
                FireQuad fq = { qx, qy, quadZ, baseSize * szMult, 255, 140, 0, false, a, true };
                g_fireQuads.push_back(fq);
            }
        }
        {
            static int s_cf = 0;
            if ((s_cf++ % 300) == 0) {
                char dbg[128];
                sprintf(dbg, "fire CFire quads=%d rings=%d slotbase=%p",
                    (int)g_fireQuads.size(), (int)g_fireRings.size(), (void*)g_fireSlotBase);
                Fire_Log(dbg);
            }
        }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            Fire_Log("CFire collect EXCEPTION");
        }
    }
    else {
        static int s_cf = 0;
        if ((s_cf++ % 300) == 0) Fire_Log("fire manager NOT resolved (no fire yet)");
    }

    // 1.5) 引擎火（临爆炸 5 秒）：不经 CFire 系统！CAutomobile::ProcessControl 在
    //      m_fHealth<250 且非 WRECKED 时每帧直接发 CARFLAME/CARFLAME_SMOKE/ENGINE_SMOKE2
    //      粒子，m_fFireBlowUpTimer 积累 5000ms 后 BlowUpCar；爆炸后才 StartFire 生成
    //      残骸 CFire（那部分走上面的槽位扫描）。摩托车(CBike)/船(CBoat) 同阈值但位置不同。
    //      位置复刻原版：车 = headlights + 引擎偏移（引擎盖 SWINGING/MISSING 用大偏移），
    //      矩阵变换后 +0.15z；摩托 = BACKSEAT(dumyPos[3]) - 0.3z；船 = 每型号固定烟囱偏移。
    {
        CPool<CVehicle, CAutomobile>* vp = CPools::ms_pVehiclePool;
        if (vp) {
            __try {
            RwV3d cam = GetCameraPos();
            for (int i = 0; i < vp->m_nSize; i++) {
                CVehicle* v = vp->GetAt(i);
                if (!v || v->m_fHealth >= 250.0f) continue;   // 引擎火阈值（车/摩托/船一致）
                if (v->m_nState == 5) continue;               // STATUS_WRECKED：已爆，残骸火走 CFire 路径
                if (g_fireQuads.size() >= 256) break;
                CVehicleModelInfo* vmi = (CVehicleModelInfo*)CModelInfo::GetModelInfo(v->m_nModelIndex);
                if (!vmi) continue;
                float lx = 0.0f, ly = 0.0f, lz = 0.0f, size = 0.8f;
                unsigned int bonnet = 0;
                bool ok = false;
                switch ((int)vmi->m_nVehicleType) {
                case VEHICLE_AUTOMOBILE:
                case VEHICLE_HELI:
                case VEHICLE_PLANE:   // CAutomobile 家族共用 ProcessControl 的引擎火
                    lx = vmi->m_avDummyPos[0].x;              // CAR_POS_HEADLIGHTS
                    ly = vmi->m_avDummyPos[0].y;
                    lz = vmi->m_avDummyPos[0].z;
                    bonnet = ((CAutomobile*)v)->m_carDamage.GetDoorStatus(BONNET);
                    if (bonnet >= 2) {                        // DOOR_STATUS_SWINGING/MISSING：引擎盖飞脱
                        lx += -0.5f; ly += -0.3f;             // vecDAMAGE_ENGINE_POS_BIG
                    } else {
                        lx += -0.1f; ly += -0.1f;             // vecDAMAGE_ENGINE_POS_SMALL
                    }
                    ok = true;
                    break;
                case VEHICLE_BIKE:                            // CBike::ProcessControl：BACKSEAT-0.3z
                    lx = vmi->m_avDummyPos[3].x;
                    ly = vmi->m_avDummyPos[3].y;
                    lz = vmi->m_avDummyPos[3].z - 0.3f;
                    size = 0.9f;
                    ok = true;
                    break;
                case VEHICLE_BOAT:                            // CBoat::ProcessControl：固定烟囱偏移
                    switch (v->m_nModelIndex) {
                    case MODEL_SPEEDER: lx = 0.4f;  ly = -2.4f; lz = 0.8f; break;
                    case MODEL_REEFER:  lx = 2.0f;  ly = -1.0f; lz = 0.5f; break;
                    default:            lx = -1.5f; ly = -0.5f; lz = 1.2f; break;  // PREDATOR 等
                    }
                    size = 0.9f;
                    ok = true;
                    break;
                default:
                    continue;
                }
                if (!ok) continue;
                CMatrix& vm = v->GetMatrix();
                // 轴向：局部 (x,y,z)=(右,前,上) → right*lx + forward*ly + up*lz
                float wx = vm.GetPosition().x + vm.GetRight().x * lx + vm.GetForward().x * ly + vm.GetUp().x * lz;
                float wy = vm.GetPosition().y + vm.GetRight().y * lx + vm.GetForward().y * ly + vm.GetUp().y * lz;
                float wz = vm.GetPosition().z + vm.GetRight().z * lx + vm.GetForward().z * ly + vm.GetUp().z * lz;
                if (vmi->m_nVehicleType != VEHICLE_BOAT) wz += 0.15f;   // 车/摩托 +0.15z（船不加）
                float ddx = wx - cam.x, ddy = wy - cam.y, ddz = wz - cam.z;
                if (ddx * ddx + ddy * ddy + ddz * ddz > 200.0f * 200.0f) continue;  // 原版只在相机 200m 内发粒子
                FireQuad fq = { wx, wy, wz, size, 255, 140, 0 };
                g_fireQuads.push_back(fq);
                static int s_eng = 0;
                if (s_eng < 10) {
                    s_eng++;
                    char dbg[160];
                    sprintf(dbg, "enginefire: mid=%d type=%d hp=%.0f pos=(%.1f,%.1f,%.1f) bonnet=%u",
                        v->m_nModelIndex, (int)vmi->m_nVehicleType, v->m_fHealth, wx, wy, wz, bonnet);
                    Fire_Log(dbg);
                }
            }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                Fire_Log("enginefire EXCEPTION");
            }
        }
    }

    // 3) 喷火器火焰弹（CBulletInfo aBulletInfos@0x77FB58，100 槽×0x2C）
    //    m_nWeaponType@0x00 m_bExists@0x0C m_vecPosition@0x10
    for (int i = 0; i < 100; i++) {
        unsigned char* b = (unsigned char*)0x77FB58 + i * 0x2C;
        if (!b[0x0C]) continue;                          // m_bExists
        if (*(int*)(b + 0x00) != 31) continue;           // WEAPONTYPE_FLAMETHROWER
        float* p = (float*)(b + 0x10);
        if (g_fireQuads.size() >= 256) break;
        FireQuad fq = { p[0], p[1], p[2], 1.0f, 255, 160, 40 };
        g_fireQuads.push_back(fq);
    }

    // 2) 2d effect 场景火（火盆等）——遍历相机附近 sector 实体
    RwFrame* f = RwCameraGetFrame(Scene.m_pCamera);
    if (!f) return;
    RwMatrix* cm = RwFrameGetMatrix(f);
    int sx = (int)((cm->pos.x - WORLD_MIN_X) / SECTOR_SIZE_X);
    int sy = (int)((cm->pos.y - WORLD_MIN_Y) / SECTOR_SIZE_Y);
    // Fire cards are only visible near the camera. The old implementation
    // walked every sector in the whole map each render frame, which made the
    // RTXLights fire fallback a dominant CPU cost. Keep a generous local
    // neighborhood so distant scene fire remains covered without a world scan.
    const int kFireSectorRadius = 3;
    const int axBegin = (sx > kFireSectorRadius) ? sx - kFireSectorRadius : 0;
    const int ayBegin = (sy > kFireSectorRadius) ? sy - kFireSectorRadius : 0;
    const int axEnd = (sx + kFireSectorRadius < NUMSECTORS_X) ? sx + kFireSectorRadius : NUMSECTORS_X - 1;
    const int ayEnd = (sy + kFireSectorRadius < NUMSECTORS_Y) ? sy + kFireSectorRadius : NUMSECTORS_Y - 1;
    {
        static int s_fl = 0;
        if ((s_fl++ % 300) == 0) {
            char dbg[128];
            sprintf(dbg, "fire collect: cam=(%.0f,%.0f) sector=(%d,%d)", cm->pos.x, cm->pos.y, sx, sy);
            Fire_Log(dbg);
        }
    }
    int entityCount = 0;
    int effectCount = 0;
    // 大建筑列表（ms_bigBuildingsList）也可能有火焰实体
    {
        static int s_bb = 0;
        if ((s_bb++ % 300) == 0) {
            for (int li = 0; li < 3; li++) {
                for (CPtrNode* n = CWorld::ms_bigBuildingsList[li].GetNode(); n; n = n->m_pNext) {
                    CEntity* e = (CEntity*)n->m_pVoid;
                    if (!e) continue;
                    if (e->m_nModelIndex == 4502 || e->m_nModelIndex == 4503 || e->m_nModelIndex == 4027) {
                        char dbg[160];
                        sprintf(dbg, "bigbuild: mid=%d li=%d ent=(%.0f,%.0f,%.0f)",
                            e->m_nModelIndex, li, e->GetPosition().x, e->GetPosition().y, e->GetPosition().z);
                        Fire_Log(dbg);
                    }
                }
            }
        }
    }
    // 移动实体列表（ms_listMovingEntityPtrs）——动态物体不按 sector 划分
    {
        static int s_mv = 0;
        if ((s_mv++ % 300) == 0) {
            for (int mid : {4502, 4503, 4027, 4504}) {
                CBaseModelInfo* mii = CModelInfo::GetModelInfo(mid);
                char dbg[140];
                sprintf(dbg, "mi: id=%d mi=%p numFx=%d type=%d",
                    mid, (void*)mii, mii ? mii->m_nNum2dEffects : -1,
                    mii ? mii->GetModelType() : -1);
                Fire_Log(dbg);
            }
        }
    }
    // 实体去重：同一实体可能在多个列表（building/overlap 等）→ 只处理一次
    static CEntity* s_processed[512];
    static int s_np = 0;
    s_np = 0;
    for (int ay = ayBegin; ay <= ayEnd; ay++) {
        for (int ax = axBegin; ax <= axEnd; ax++) {
            CSector* sec = &CWorld::ms_aSectors[ay * NUMSECTORS_X + ax];
            // 全部实体列表（含 overlap——大物体/火盆常在 overlap 列表）
            CPtrList* lists[6] = {
                &sec->m_buildingList, &sec->m_buildingOverlapList,
                &sec->m_objectList, &sec->m_objectOverlapList,
                &sec->m_dummyList, &sec->m_dummyOverlapList
            };
            for (int li = 0; li < 6; li++) {
                for (CPtrNode* n = lists[li]->GetNode(); n; n = n->m_pNext) {
                    CEntity* e = (CEntity*)n->m_pVoid;
                    if (!e) continue;
                    // 只收集玩家所在区域的火焰：室外(area 0)时不画室内的 2dfx 火焰
                    if (e->m_nAreaCode != (unsigned char)CGame::currArea) continue;
                    entityCount++;
                    {
                        static int s_al = 0;
                        if (s_al < 60 && ax == sx && ay == sy) {
                            s_al++;
                            char dbg[120];
                            sprintf(dbg, "allent: mid=%d pos=(%.0f,%.0f,%.0f)",
                                e->m_nModelIndex, e->GetPosition().x, e->GetPosition().y, e->GetPosition().z);
                            Fire_Log(dbg);
                        }
                    }
                    {
                        // 位置搜索：4502(-1333,1475) / 4503(-1389,1481) 附近的实体
                        static int s_near = 0;
                        if (s_near < 30) {
                            CVector& pe = e->GetPosition();
                            if ((pe.x + 1389.0f) * (pe.x + 1389.0f) + (pe.y - 1481.0f) * (pe.y - 1481.0f) < 400.0f
                                || (pe.x + 1333.0f) * (pe.x + 1333.0f) + (pe.y - 1475.0f) * (pe.y - 1475.0f) < 400.0f) {
                                s_near++;
                                char dbg[140];
                                sprintf(dbg, "near: mid=%d pos=(%.0f,%.0f,%.0f)",
                                    e->m_nModelIndex, pe.x, pe.y, pe.z);
                                Fire_Log(dbg);
                            }
                        }
                    }
                    if (s_np < 512) {
                        bool dup = false;
                        for (int p = 0; p < s_np; p++) if (s_processed[p] == e) { dup = true; break; }
                        if (dup) continue;
                        s_processed[s_np++] = e;
                    }
                    if (e->m_nModelIndex == 4502 || e->m_nModelIndex == 4503) {
                        static int s_k = 0;
                        if (s_k < 80) {
                            s_k++;
                            CBaseModelInfo* mii = CModelInfo::GetModelInfo(e->m_nModelIndex);
                            char dbg[160];
                            sprintf(dbg, "kick: mid=%d ent=(%.0f,%.0f,%.0f) mi=%p numFx=%d type=%d",
                                e->m_nModelIndex, e->GetPosition().x, e->GetPosition().y, e->GetPosition().z,
                                (void*)mii, mii ? mii->m_nNum2dEffects : -1,
                                mii ? mii->GetModelType() : -1);
                            Fire_Log(dbg);
                        }
                    }
                    if (e->m_nModelIndex == 4027) {
                        static int s_nb = 0;
                        if (s_nb < 6) {
                            s_nb++;
                            char dbg[160];
                            CBaseModelInfo* mii = CModelInfo::GetModelInfo(4027);
                            sprintf(dbg, "nb4027: ent=(%.1f,%.1f,%.1f) mi=%p numFx=%d",
                                e->GetPosition().x, e->GetPosition().y, e->GetPosition().z,
                                (void*)mii, mii ? mii->m_nNum2dEffects : -1);
                            Fire_Log(dbg);
                        }
                    }
                    if (entityCount <= 12 && ax == sx && ay == sy) {
                        static int s_e = 0;
                        if (s_e < 12) {
                            s_e++;
                            char dbg[120];
                            sprintf(dbg, "ent: mid=%d pos=(%.0f,%.0f,%.0f)",
                                e->m_nModelIndex, e->GetPosition().x, e->GetPosition().y, e->GetPosition().z);
                            Fire_Log(dbg);
                        }
                    }
                    CBaseModelInfo* mi = CModelInfo::GetModelInfo(e->m_nModelIndex);
                    if (!mi || mi->m_nNum2dEffects == 0) continue;
                    CMatrix& em = e->GetMatrix();
                    RwV3d er = { em.GetRight().x, em.GetRight().y, em.GetRight().z };
                    RwV3d eu = { em.GetUp().x, em.GetUp().y, em.GetUp().z };
                    RwV3d ea = { em.GetForward().x, em.GetForward().y, em.GetForward().z };
                    RwV3d ep = { em.GetPosition().x, em.GetPosition().y, em.GetPosition().z };
                    for (int ei = 0; ei < mi->m_nNum2dEffects; ei++) {
                        FireC2dEffect* fx = (FireC2dEffect*)mi->Get2dEffect(ei);
                        if (!fx) continue;
                        effectCount++;
                        {
                            static int s_ef = 0;
                            if (s_ef < 6) {
                                s_ef++;
                                char dbg[256];
                                const unsigned char* b = (const unsigned char*)fx;
                                sprintf(dbg, "effect[%d] hex: %02X %02X %02X %02X | %02X %02X %02X %02X | %02X %02X %02X %02X | %02X %02X %02X %02X | %02X %02X %02X %02X | %02X %02X %02X %02X | %02X %02X %02X %02X | %02X %02X %02X %02X | %02X %02X %02X %02X | %02X %02X %02X %02X | %02X %02X %02X %02X | %02X %02X %02X %02X | %02X %02X %02X %02X",
                                    ei,
                                    b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
                                    b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15],
                                    b[16], b[17], b[18], b[19], b[20], b[21], b[22], b[23],
                                    b[24], b[25], b[26], b[27], b[28], b[29], b[30], b[31],
                                    b[32], b[33], b[34], b[35], b[36], b[37], b[38], b[39],
                                    b[40], b[41], b[42], b[43], b[44], b[45], b[46], b[47],
                                    b[48], b[49], b[50], b[51]);
                                Fire_Log(dbg);
                            }
                        }
                        if (fx->type != FIRE_EFFECT_PARTICLE) continue;
                        if (fx->particleType != FIRE_POBJECT_SMALL && fx->particleType != FIRE_POBJECT_BIG
                            && fx->particleType != 9 && fx->particleType != 10) continue;
                        if (g_fireQuads.size() >= 256) break;
                        // 2deff 的 pos 是"相对对象中心的世界轴向偏移"——直接加法（矩阵变换对旋转实体是错的）
                        RwV3d wp;
                        wp.x = ep.x + fx->pos.x;
                        wp.y = ep.y + fx->pos.y;
                        wp.z = ep.z + fx->pos.z;
                        // 2deff 的 col 对 PARTICLE 是 useless（文档）——用火焰橙红色
                        FireQuad fq = { wp.x, wp.y, wp.z, fx->scale, 255, 140, 0 };
                        g_fireQuads.push_back(fq);
                        {
                            static int s_mids[64];
                            static int s_cnts[64];
                            static int s_nmid = 0;
                            int mi2 = e->m_nModelIndex;
                            bool fnd = false;
                            for (int m = 0; m < s_nmid; m++) if (s_mids[m] == mi2) { s_cnts[m]++; fnd = true; break; }
                            if (!fnd && s_nmid < 64) { s_mids[s_nmid] = mi2; s_cnts[s_nmid] = 1; s_nmid++; }
                            static int s_t = 0;
                            if ((s_t++ % 300) == 0) {
                                char dbg[512];
                                int p = sprintf(dbg, "fire mids:");
                                for (int m = 0; m < s_nmid; m++) p += sprintf(dbg + p, " %d=%d", s_mids[m], s_cnts[m]);
                                Fire_Log(dbg);
                            }
                        }
                    }
                }
            }
        }
    }
    // 4503 实体在游戏数据中不存在（fireyfire01.dff 加载失败？）——
    // 用模型信息(numFx=12) + IPL 位置(-1388.789,1481.057,309.257，无旋转) 补偿定位
    {
        CBaseModelInfo* mii = CModelInfo::GetModelInfo(4503);
        if (mii && mii->m_nNum2dEffects > 0) {
            static int s_f3 = 0;
            if (s_f3++ < 3) {
                char dbg[120];
                sprintf(dbg, "fallback4503: numFx=%d", mii->m_nNum2dEffects);
                Fire_Log(dbg);
            }
            for (int i = 0; i < mii->m_nNum2dEffects && g_fireQuads.size() < 256; i++) {
                FireC2dEffect* fx = (FireC2dEffect*)mii->Get2dEffect(i);
                if (!fx || fx->type != 1) continue;
                if (fx->particleType != 3 && fx->particleType != 4) continue;
                FireQuad fq = { -1388.789f + fx->pos.x, 1481.057f + fx->pos.y, 309.257f + fx->pos.z,
                                fx->scale, 255, 140, 0 };
                g_fireQuads.push_back(fq);
            }
        }
    }
    // 4027（nbeachbt tiki 火把）实体同样不在游戏数据中——模型+IPL 补偿
    {
        CBaseModelInfo* mii = CModelInfo::GetModelInfo(4027);
        if (mii && mii->m_nNum2dEffects > 0) {
            static int s_f4 = 0;
            if (s_f4++ < 3) {
                char dbg[120];
                sprintf(dbg, "fallback4027: numFx=%d", mii->m_nNum2dEffects);
                Fire_Log(dbg);
            }
            for (int i = 0; i < mii->m_nNum2dEffects && g_fireQuads.size() < 256; i++) {
                FireC2dEffect* fx = (FireC2dEffect*)mii->Get2dEffect(i);
                if (!fx || fx->type != 1) continue;
                if (fx->particleType != 3 && fx->particleType != 4) continue;
                FireQuad fq = { 416.326f + fx->pos.x, 517.126f + fx->pos.y, 11.443f + fx->pos.z,
                                fx->scale, 255, 140, 0 };
                g_fireQuads.push_back(fq);
            }
        }
    }
    {
        static int s_fl = 0;
        if ((s_fl++ % 300) == 0) {
            char dbg[128];
            sprintf(dbg, "fire collect: entities=%d effects=%d fireQuads=%d tex=%d",
                entityCount, effectCount, (int)g_fireQuads.size(), gFlameTex ? 1 : 0);
            Fire_Log(dbg);
        }
    }
}

static RwIm3DVertex    gFireVerts[4];
static RwImVertexIndex gFireIndices[6] = { 0, 1, 2, 2, 1, 3 };

static void Fire_Render()
{
    if (g_fireQuads.empty()) return;
    Fire_LoadTex();
    if (!Scene.m_pCamera) return;
    RwFrame* f = RwCameraGetFrame(Scene.m_pCamera);
    if (!f) return;
    RwMatrix* cm = RwFrameGetMatrix(f);
    RwV3d camR = cm->right, camU = cm->up;

    {
        static int s_rl = 0;
        if ((s_rl++ % 300) == 0) {
            char dbg[128];
            sprintf(dbg, "fire render: quads=%d tex=%d cam=(%.0f,%.0f,%.0f) q0=(%.0f,%.0f,%.0f) size=%.2f",
                (int)g_fireQuads.size(), gFlameTex ? 1 : 0,
                cm->pos.x, cm->pos.y, cm->pos.z,
                g_fireQuads[0].x, g_fireQuads[0].y, g_fireQuads[0].z,
                g_fireQuads[0].size);
            Fire_Log(dbg);
        }
    }

    // UV：全幅 0-1（动画由外部处理）
    void* oTex, * oZW, * oZT, * oVA, * oSrc, * oDst, * oAddr, * oCull, * oFog;
    RwRenderStateGet(rwRENDERSTATETEXTURERASTER, &oTex);
    RwRenderStateGet(rwRENDERSTATEZWRITEENABLE, &oZW);
    RwRenderStateGet(rwRENDERSTATEZTESTENABLE, &oZT);
    RwRenderStateGet(rwRENDERSTATEVERTEXALPHAENABLE, &oVA);
    RwRenderStateGet(rwRENDERSTATESRCBLEND, &oSrc);
    RwRenderStateGet(rwRENDERSTATEDESTBLEND, &oDst);
    RwRenderStateGet(rwRENDERSTATETEXTUREADDRESS, &oAddr);
    RwRenderStateGet(rwRENDERSTATECULLMODE, &oCull);
    RwRenderStateGet(rwRENDERSTATEFOGENABLE, &oFog);

    if (gFlameTex && RwTextureGetRaster(gFlameTex))
        RwRenderStateSet(rwRENDERSTATETEXTURERASTER, RwTextureGetRaster(gFlameTex));
    else
        RwRenderStateSet(rwRENDERSTATETEXTURERASTER, nullptr);
    RwRenderStateSet(rwRENDERSTATETEXTUREADDRESS, (void*)rwTEXTUREADDRESSCLAMP);
    RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)FALSE);
    RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)TRUE);
    RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
    RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDONE);
    RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDONE);
    RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)rwCULLMODECULLNONE);
    RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)FALSE);

    for (size_t i = 0; i < g_fireQuads.size(); i++) {
        FireQuad& fq = g_fireQuads[i];
        // Ped-bone and CFire (ground/vehicle) quads use the authored Remix fire material
        // with smooth 24-level fade-in/fade-out (opacity + emissive + size envelope).
        const uint32_t fqRgb = uint32_t(fq.r) | (uint32_t(fq.g) << 8) | (uint32_t(fq.b) << 16);
        if ((fq.pedBone || fq.useAuthored) && VCRTX_DrawAuthoredFireV2(fq.x, fq.y, fq.z, fq.size, fqRgb, fq.alpha)) {
            if (fq.pedBone) ++g_pedBoneApi;
            continue;
        }
        if (fq.alpha <= 0.015f) continue;
        float hw = fq.size * 0.75f;   // 恢复：1.5 倍尺寸（底边贴地版）
        float hh = fq.size * 0.75f;
        if (!Im3DVisible(fq.x, fq.y, fq.z + hh, sqrtf(hw * hw + hh * hh))) {
            if (fq.pedBone) ++g_pedBoneCulled;
            continue;
        }
        // 底边中心 = spawn 位置（quad 整体向上偏移 hh，不陷入地面）
        float baseZ = fq.z + hh;
        struct { float sr, su, u, v; } vtx[4] = {
            { -hw, -hh, 0.0f, 1.0f },
            {  hw, -hh, 1.0f, 1.0f },
            { -hw,  hh, 0.0f, 0.0f },
            {  hw,  hh, 1.0f, 0.0f },
        };
        const float fa = fq.alpha < 0.0f ? 0.0f : (fq.alpha > 1.0f ? 1.0f : fq.alpha);
        unsigned char fr = (unsigned char)((fq.r ? fq.r : 255) * fa);
        unsigned char fg = (unsigned char)((fq.g ? fq.g : 140) * fa);
        unsigned char fb = (unsigned char)(fq.b * fa);
        unsigned char falp = (unsigned char)(255.0f * fa);
        for (int k = 0; k < 4; k++) {
            RwIm3DVertex* v = &gFireVerts[k];
            RwIm3DVertexSetPos(v,
                fq.x + camR.x * vtx[k].sr + camU.x * vtx[k].su,
                fq.y + camR.y * vtx[k].sr + camU.y * vtx[k].su,
                baseZ + camR.z * vtx[k].sr + camU.z * vtx[k].su);
            RwIm3DVertexSetRGBA(v, fr, fg, fb, falp);
            RwIm3DVertexSetU(v, vtx[k].u);
            RwIm3DVertexSetV(v, vtx[k].v);
        }
        if (RwIm3DTransform(gFireVerts, 4, nullptr,
            rwIM3D_VERTEXRGBA | rwIM3D_VERTEXXYZ | rwIM3D_VERTEXUV))
        {
            if (RwIm3DRenderIndexedPrimitive(rwPRIMTYPETRILIST, gFireIndices, 6) && fq.pedBone)
                ++g_pedBoneRw;
            RwIm3DEnd();
        }
    }

    // Legacy 18-card circular Molotov FireRing removed (replaced by organic ground-locked GPU ignition).
    g_fireRings.clear();

    // 两阶段细节（已删除）
    {
    }

    RwRenderStateSet(rwRENDERSTATETEXTURERASTER, oTex);
    RwRenderStateSet(rwRENDERSTATETEXTUREADDRESS, oAddr);
    RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, oZW);
    RwRenderStateSet(rwRENDERSTATEZTESTENABLE, oZT);
    RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, oVA);
    RwRenderStateSet(rwRENDERSTATESRCBLEND, oSrc);
    RwRenderStateSet(rwRENDERSTATEDESTBLEND, oDst);
    RwRenderStateSet(rwRENDERSTATECULLMODE, oCull);
    RwRenderStateSet(rwRENDERSTATEFOGENABLE, oFog);
}

// ============================================================
// 爆炸模拟（手雷/火箭/地雷/油桶/直升机弹 + 车辆爆炸）
//   原版机制（reVC Explosion.cpp）：起爆时 1 个 EXPLOSION_LFAST 动画火球
//   （explo01-06，尺寸 4.5，灰调），之后 750ms 内隔帧闪 AddLight(POINT,
//   pos, rad=20, 1,1,0.5)（车辆/船为 rad=15, 1,0,0）+ 星型 coronaringa
//   corona（已按签名在 RegisterCorona hook 拦截）。
//   RTX 下粒子层丢失，只剩灯光闪烁 → 从 HookedAddLight 按灯签名捕获爆炸
//   事件，分两阶段绘制：火球（3-4 个 rtx_grenade quad 环形分布、学原版
//   ring 线性放大）→ 烟雾（rtx_smoke5 quad，上升/膨胀/淡出）。
// ============================================================
struct ExplosionSim { float x, y, z; unsigned int start; int kind; unsigned int seed; };
static std::vector<ExplosionSim> g_explosions;
static RwTexture* gExploTex[6] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
static RwTexture* gSmokeTex[3] = { nullptr, nullptr, nullptr };
static RwTexture* gGrenadeTex = nullptr;    // VCRTXRemix\Textures\rtx_grenade.png（火球）
static RwTexture* gRtxSmokeTex = nullptr;   // VCRTXRemix\Textures\rtx_smoke5.png（烟雾）
static bool gExploTexTried = false;

static unsigned int Exp_Rand(unsigned int& s) { s = s * 1664525u + 1013904223u; return s >> 9; }
static float Exp_FRand(unsigned int& s, float lo, float hi)
{ return lo + (hi - lo) * (Exp_Rand(s) / 8388608.0f); }

static void Explosion_LoadTex()
{
    if (gExploTexTried) return;
    gExploTexTried = true;
    // 优先 RTX 高清贴图（可直接替换 PNG 调整爆炸外观）
    gGrenadeTex = Rtx_LoadPngTexture("VCRTXRemix\\Textures\\rtx_grenade.png");
    gRtxSmokeTex = Rtx_LoadPngTexture("VCRTXRemix\\Textures\\rtx_smoke5.png");
    const char* paths[] = { "models\\particle.txd", "MODELS\\particle.txd", "particle.txd" };
    RwStream* s = nullptr;
    for (const char* p : paths) { const auto full = gameroot::resolveA(p); s = RwStreamOpen(rwSTREAMFILENAME, rwSTREAMREAD, full.c_str()); if (s) break; }
    if (!s) { Fire_Log("explos: particle.txd open failed"); return; }
    RwTexDictionary* txd = nullptr;
    if (RwStreamFindChunk(s, rwID_TEXDICTIONARY, nullptr, nullptr))
        txd = RwTexDictionaryStreamRead(s);
    RwStreamClose(s, nullptr);
    if (!txd) { Fire_Log("explos: txd read failed"); return; }
    RwTexDictionary* prev = RwTexDictionaryGetCurrent();
    RwTexDictionarySetCurrent(txd);   // txd 常驻不销毁（贴图指向其 raster）
    char name[16];
    for (int i = 0; i < 6; i++) {
        sprintf(name, "explo%02d", i + 1);
        gExploTex[i] = RwTextureRead(name, nullptr);
    }
    for (int i = 0; i < 3; i++) {
        sprintf(name, "smoke%d", i + 1);
        gSmokeTex[i] = RwTextureRead(name, nullptr);
    }
    RwTexDictionarySetCurrent(prev);
    int n = 0, m = 0;
    for (int i = 0; i < 6; i++) n += gExploTex[i] ? 1 : 0;
    for (int i = 0; i < 3; i++) m += gSmokeTex[i] ? 1 : 0;
    char dbg[96];
    sprintf(dbg, "explos: tex loaded explo=%d smoke=%d", n, m);
    Fire_Log(dbg);
}

static RwTexture* Exp_Tex(int frame)
{
    if (frame < 0) frame = 0;
    if (frame > 5) frame = 5;
    if (gExploTex[frame]) return gExploTex[frame];
    for (int i = 0; i < 6; i++) if (gExploTex[i]) return gExploTex[i];   // 帧缺失回退
    return gFlameTex;
}

// billboard quad（可带屏幕平面内旋转）；复用 Fire 的顶点/索引缓冲
static void Exp_DrawQuad(const RwV3d& camR, const RwV3d& camU, float x, float y, float z,
                         float hw, float hh, float rot, RwTexture* tex,
                         unsigned char r, unsigned char g, unsigned char b, unsigned char a)
{
    if (!tex) return;
    RwRenderStateSet(rwRENDERSTATETEXTURERASTER, RwTextureGetRaster(tex));
    float cs = cosf(rot), sn = sinf(rot);
    struct { float sr, su, u, v; } vtx[4] = {
        { -hw, -hh, 0.0f, 1.0f }, {  hw, -hh, 1.0f, 1.0f },
        { -hw,  hh, 0.0f, 0.0f }, {  hw,  hh, 1.0f, 0.0f },
    };
    for (int k = 0; k < 4; k++) {
        float rs = vtx[k].sr * cs - vtx[k].su * sn;
        float us = vtx[k].sr * sn + vtx[k].su * cs;
        RwIm3DVertex* v = &gFireVerts[k];
        RwIm3DVertexSetPos(v,
            x + camR.x * rs + camU.x * us,
            y + camR.y * rs + camU.y * us,
            z + camR.z * rs + camU.z * us);
        RwIm3DVertexSetRGBA(v, r, g, b, a);
        RwIm3DVertexSetU(v, vtx[k].u);
        RwIm3DVertexSetV(v, vtx[k].v);
    }
    if (RwIm3DTransform(gFireVerts, 4, nullptr,
        rwIM3D_VERTEXRGBA | rwIM3D_VERTEXXYZ | rwIM3D_VERTEXUV))
    {
        RwIm3DRenderIndexedPrimitive(rwPRIMTYPETRILIST, gFireIndices, 6);
        RwIm3DEnd();
    }
}

extern "C" int __cdecl VehLights_IsExplosionActive(float x, float y, float z, float radius);
extern "C" int __cdecl VCRTX_GtaVExplosionsActiveV1();

static void Explosion_Spawn(float x, float y, float z, int kind)
{
    if (VCRTX_GtaVExplosionsActiveV1()) return;
    unsigned int now = GetTickCount();
    // 去重：同一爆炸的闪灯在 ~750ms 内每 2 帧重复触发，3m/900ms 内只生成一次
    for (auto& e : g_explosions) {
        if (now - e.start > 900) continue;
        float dx = e.x - x, dy = e.y - y, dz = e.z - z;
        if (dx * dx + dy * dy + dz * dz < 9.0f) return;
    }
    // 协同去重：合并宿主内的 VehLightsRemixPlus 负责载具爆炸火焰和烟雾。
    // 直接调用共享导出，避免合并后仍查找已禁用的 vehlights.asi。
    if (VehLights_IsExplosionActive(x, y, z, 12.0f)) {
        static int s_skipLog = 0;
        if (s_skipLog < 5) {
            s_skipLog++;
            Fire_Log("expsim: skipped (merged VehLightsRemixPlus owns vehicle explosions)");
        }
        return;
    }
    if (g_explosions.size() >= 16) g_explosions.erase(g_explosions.begin());
    ExplosionSim e;
    e.x = x; e.y = y; e.z = z; e.start = now; e.kind = kind;
    e.seed = (now * 2654435761u) ^ (unsigned int)(x * 97.0f) ^ (unsigned int)(y * 131.0f);
    g_explosions.push_back(e);
    char dbg[128];
    sprintf(dbg, "expsim: kind=%d pos=(%.1f,%.1f,%.1f)", kind, x, y, z);
    Fire_Log(dbg);
}

#define EXP_DEBUG_QUADS 0   // 调试：玩家面前常驻两个测试 quad（已验证渲染通路，改 1 重开）

static void Explosion_Render()
{
    if (!Scene.m_pCamera) return;
    RwFrame* f = RwCameraGetFrame(Scene.m_pCamera);
    if (!f) return;
    RwMatrix* cm = RwFrameGetMatrix(f);
    RwV3d camR = cm->right, camU = cm->up;

    Explosion_LoadTex();
    unsigned int now = GetTickCount();

#if EXP_DEBUG_QUADS
    // ---- 调试：两个测试 quad 固定刷新在玩家面前 5m（左 grenade / 右 smoke5）----
    // 缓慢旋转 + 尺寸脉动，确认贴图加载与渲染通路正常
    {
        static bool s_dbgLogged = false;
        if (!s_dbgLogged) {
            s_dbgLogged = true;
            Fire_Log("explos: debug quads active (grenade + smoke5, 5m ahead)");
        }
        void* dTex, * dZW, * dZT, * dVA, * dSrc, * dDst, * dAddr;
        RwRenderStateGet(rwRENDERSTATETEXTURERASTER, &dTex);
        RwRenderStateGet(rwRENDERSTATEZWRITEENABLE, &dZW);
        RwRenderStateGet(rwRENDERSTATEZTESTENABLE, &dZT);
        RwRenderStateGet(rwRENDERSTATEVERTEXALPHAENABLE, &dVA);
        RwRenderStateGet(rwRENDERSTATESRCBLEND, &dSrc);
        RwRenderStateGet(rwRENDERSTATEDESTBLEND, &dDst);
        RwRenderStateGet(rwRENDERSTATETEXTUREADDRESS, &dAddr);
        RwRenderStateSet(rwRENDERSTATETEXTUREADDRESS, (void*)rwTEXTUREADDRESSCLAMP);
        RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)FALSE);
        RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)TRUE);
        RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
        RwV3d camF = cm->at, camP = cm->pos;   // 相机朝向(at)/位置
        float dt = (now % 4000) / 1000.0f;
        float rot = dt * 1.2f;                          // 缓慢自旋
        float sz = 1.4f * (1.0f + 0.15f * sinf(dt * 3.0f));   // 尺寸脉动
        float fwd = 5.0f, side = 1.4f;
        // 左：rtx_grenade（additive）
        RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDONE);
        RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDONE);
    RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)rwCULLMODECULLNONE);
    RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)FALSE);
        Exp_DrawQuad(camR, camU,
            camP.x + camF.x * fwd - camR.x * side,
            camP.y + camF.y * fwd - camR.y * side,
            camP.z + camF.z * fwd - camR.z * side,
            sz, sz, rot, gGrenadeTex ? gGrenadeTex : Exp_Tex(0), 255, 200, 150, 255);
        // 右：rtx_smoke5（alpha 混合）
        RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDSRCALPHA);
        RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDINVSRCALPHA);
        Exp_DrawQuad(camR, camU,
            camP.x + camF.x * fwd + camR.x * side,
            camP.y + camF.y * fwd + camR.y * side,
            camP.z + camF.z * fwd + camR.z * side,
            sz, sz, -rot,
            gRtxSmokeTex ? gRtxSmokeTex : (gSmokeTex[0] ? gSmokeTex[0] : gFlameTex),
            255, 255, 255, 220);
        RwRenderStateSet(rwRENDERSTATETEXTURERASTER, dTex);
        RwRenderStateSet(rwRENDERSTATETEXTUREADDRESS, dAddr);
        RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, dZW);
        RwRenderStateSet(rwRENDERSTATEZTESTENABLE, dZT);
        RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, dVA);
        RwRenderStateSet(rwRENDERSTATESRCBLEND, dSrc);
        RwRenderStateSet(rwRENDERSTATEDESTBLEND, dDst);
    }
#endif

    if (g_explosions.empty()) return;

    // 清理过期爆炸（烟雾阶段最长到 3.2s）
    for (size_t i = 0; i < g_explosions.size(); ) {
        if (now - g_explosions[i].start > 3200) g_explosions.erase(g_explosions.begin() + i);
        else i++;
    }
    if (g_explosions.empty()) return;

    void* oTex, * oZW, * oZT, * oVA, * oSrc, * oDst, * oAddr, * oCull, * oFog;
    RwRenderStateGet(rwRENDERSTATETEXTURERASTER, &oTex);
    RwRenderStateGet(rwRENDERSTATEZWRITEENABLE, &oZW);
    RwRenderStateGet(rwRENDERSTATEZTESTENABLE, &oZT);
    RwRenderStateGet(rwRENDERSTATEVERTEXALPHAENABLE, &oVA);
    RwRenderStateGet(rwRENDERSTATESRCBLEND, &oSrc);
    RwRenderStateGet(rwRENDERSTATEDESTBLEND, &oDst);
    RwRenderStateGet(rwRENDERSTATETEXTUREADDRESS, &oAddr);
    RwRenderStateGet(rwRENDERSTATECULLMODE, &oCull);
    RwRenderStateGet(rwRENDERSTATEFOGENABLE, &oFog);

    // ---- 阶段 1：火球（0-2s）—— 3-4 个 rtx_grenade quad ----
    // 放大学原版星型 corona（coronaringa）：AddExplosion 设 m_fRadius=1.0，
    // Update 每帧 += 0.5*TimeStep —— 即"初始尺寸 + 固定速率×时间"的持续线性放大，
    // 一直长到熄灭。这里从 ~0.8 起按 ~1.0/s 线性增长（2s 时 ~2.4-3.1m）
    RwRenderStateSet(rwRENDERSTATETEXTUREADDRESS, (void*)rwTEXTUREADDRESSCLAMP);
    RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)FALSE);
    RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)TRUE);
    RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
    RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDONE);
    RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDONE);
    RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)rwCULLMODECULLNONE);
    RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)FALSE);

    for (auto& e : g_explosions) {
        unsigned int age = now - e.start;
        if (age > 2000) continue;
        if (!Im3DVisible(e.x, e.y, e.z + 1.0f, 8.0f)) continue;
        unsigned int s = e.seed;
        int n = 3 + (int)(Exp_Rand(s) & 1);          // 3 或 4 个
        float ts = age / 1000.0f;
        float fade = 1.0f;                            // 前 100ms 闪入，1.5s 后淡出
        if (age < 100) fade = age / 100.0f;
        else if (age > 1500) fade = 1.0f - (age - 1500) / 500.0f;
        if (fade < 0.0f) fade = 0.0f;
        for (int j = 0; j < n; j++) {
            float ang = (float)j / n * 6.2831853f + Exp_FRand(s, -0.35f, 0.35f);
            float dist = 1.8f + Exp_FRand(s, 0.0f, 1.0f);   // 环形分布间距（随尺寸同比缩放）
            float r0 = Exp_FRand(s, 1.0f, 1.3f);      // 初始尺寸（整体缩小 1 倍）
            float rate = Exp_FRand(s, 3.2f, 4.0f);    // 线性增长率（原版 0.5/s）
            float size = r0 + rate * ts;              // 持续线性放大 → 2s 时 ~7.5-9.5m
            float rot = Exp_FRand(s, 0.0f, 6.283f) + 0.35f * ts;
            float rise = 0.4f * ts;
            RwTexture* tex = gGrenadeTex ? gGrenadeTex : Exp_Tex(j);   // PNG 缺失回退 txd 帧
            unsigned char cg = (unsigned char)((e.kind == 1 ? 165 : 200) - 30 * (ts / 2.0f));
            unsigned char cb = (unsigned char)((e.kind == 1 ? 105 : 150) - 50 * (ts / 2.0f));
            Exp_DrawQuad(camR, camU,
                e.x + cosf(ang) * dist, e.y + sinf(ang) * dist, e.z + 0.5f + rise,
                size * 0.5f, size * 0.5f, rot, tex, 255, cg, cb,
                (unsigned char)(235 * fade));
        }
    }

    // ---- 阶段 2：烟雾（1.5-3.2s，火球尾声接续）—— rtx_smoke5 quad，alpha 混合 ----
    RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDSRCALPHA);
    RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDINVSRCALPHA);
    for (auto& e : g_explosions) {
        unsigned int age = now - e.start;
        if (age < 1500 || age > 3200) continue;
        if (!Im3DVisible(e.x, e.y, e.z + 2.0f, 5.0f)) continue;
        float sk = (age - 1500) / 1700.0f;
        float rise = 1.5f * (age / 1000.0f - 1.5f);   // 1.5s 后 ~1.5m/s 上升
        unsigned int s = e.seed ^ 0x9e3779b9u;
        int n = 3 + (int)(Exp_Rand(s) & 1);
        unsigned char sa = (unsigned char)(160 * (1.0f - sk));
        for (int j = 0; j < n; j++) {
            float ang = (float)j / n * 6.2831853f + Exp_FRand(s, -0.4f, 0.4f);
            float dist = (0.4f + Exp_FRand(s, 0.0f, 0.3f)) * (0.6f + 0.6f * sk);
            float size = 0.8f + 1.6f * sk;            // 0.8→2.4m 膨胀（整体缩小 1 倍）
            float rot = Exp_FRand(s, 0.0f, 6.283f) + 0.35f * sk;
            RwTexture* tex = gRtxSmokeTex ? gRtxSmokeTex : gSmokeTex[j % 3];
            if (!tex) tex = gFlameTex;
            Exp_DrawQuad(camR, camU,
                e.x + cosf(ang) * dist, e.y + sinf(ang) * dist,
                e.z + 1.0f + rise + Exp_FRand(s, 0.0f, 0.6f),
                size * 0.5f, size * 0.5f, rot, tex, 80, 78, 75, sa);
        }
    }

    RwRenderStateSet(rwRENDERSTATETEXTURERASTER, oTex);
    RwRenderStateSet(rwRENDERSTATETEXTUREADDRESS, oAddr);
    RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, oZW);
    RwRenderStateSet(rwRENDERSTATEZTESTENABLE, oZT);
    RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, oVA);
    RwRenderStateSet(rwRENDERSTATESRCBLEND, oSrc);
    RwRenderStateSet(rwRENDERSTATEDESTBLEND, oDst);
    RwRenderStateSet(rwRENDERSTATECULLMODE, oCull);
    RwRenderStateSet(rwRENDERSTATEFOGENABLE, oFog);
}

// 供 hash.asi 读取爆炸贴图 raster：rtx_grenade/rtx_smoke5 是 RwTextureCreate 的
// 独立纹理、不在 TXD 池里，hash 插件扫不到 —— 通过本导出函数拿 RwRaster*，
// 再走它现成的 Lock + XXH3（dxvk-remix 规则）流程算 hash。
// idx: 0 = rtx_grenade.png（火球，手雷/车共用）, 1 = rtx_smoke5.png（烟雾）
extern "C" __declspec(dllexport) void* __cdecl RTXLights_GetExplosionRaster(int idx)
{
    RwTexture* t = nullptr;
    if (idx == 0) t = gGrenadeTex;
    else if (idx == 1) t = gRtxSmokeTex;
    if (!t) return nullptr;
    return RwTextureGetRaster(t);
}

// ============================================================
// numos 物理天空 · 月亮位置同步（Moon Link）
//   位置管线移植自 ColorFixRemixPlus/SunMoon.cpp（GetSmoothedSunDir）：
//     m_VectorToSun[16] @ 0x792C70，VC 把 24 小时分成 16 槽、每槽 90 游戏分钟；
//     先按游戏时钟在相邻两槽向量间做球面插值(Slerp)，再做每帧指数平滑
//     （k = 1 - exp(-dt/SmoothingSeconds)），得到连续平滑的太阳方向。
//   月亮取对日点（与 rtxmoon.dff / 月光方向一致）：
//     elevation = -sunElev，rotation = sunAzi + 180°，随游戏时间连续移动。
//   方位角约定与 numos 太阳一致（atan2(x,y)：东=90° 北=180° 西=270°）。
//   INI（VCRTXRemix\RTXLights.ini [Moon]）：
//     Enable=1  AzimuthOffsetDeg=0  ElevationOffsetDeg=0
//     Phase=0.5 SmoothingSeconds=0.4 FixedPosition=0
//     （FixedPosition=1 时退回旧行为：固定正北 180°、仰角 8.53°）
// ============================================================
static float g_moonLinkAziOffDeg = 0.0f;
static float g_moonLinkElevOffDeg = 0.0f;
static float g_moonLinkPhase = 0.5f;
static bool  g_moonLinkEnable = true;
static bool  g_moonLinkIniLoaded = false;
static float g_moonLinkSmoothingSec = 0.4f;
static bool  g_moonLinkFixedPos = false;

// VC 一天 16 个时间周期槽位，每槽 90 游戏分钟
static constexpr int   kMoonSlotsPerDay = 16;
static constexpr float kMoonMinutesPerSlot = 90.0f;

static RwV3d s_moonLinkSmoothedDir = { 0.0f, -1.0f, 0.0f };
static bool  s_moonLinkSmoothedInit = false;
static sunclock::SnapTracker s_moonLinkClockSnap;

// 球面插值：与 ColorFixRemixPlus/SunMoon.cpp 的 Slerp 相同实现，
// 近平行时回退到归一化 lerp 避免除以接近 0 的 sin。
static RwV3d MoonLink_Slerp(RwV3d a, RwV3d b, float t)
{
    float aLen = sqrtf(a.x * a.x + a.y * a.y + a.z * a.z);
    if (aLen > 0.0001f) { a.x /= aLen; a.y /= aLen; a.z /= aLen; }
    float bLen = sqrtf(b.x * b.x + b.y * b.y + b.z * b.z);
    if (bLen > 0.0001f) { b.x /= bLen; b.y /= bLen; b.z /= bLen; }

    float dot = a.x * b.x + a.y * b.y + a.z * b.z;
    if (dot > 1.0f)  dot = 1.0f;
    if (dot < -1.0f) dot = -1.0f;

    RwV3d result;
    if (dot > 0.9995f) {
        result.x = a.x + (b.x - a.x) * t;
        result.y = a.y + (b.y - a.y) * t;
        result.z = a.z + (b.z - a.z) * t;
    }
    else {
        float theta = acosf(dot);
        float sinTheta = sinf(theta);
        float wa = sinf((1.0f - t) * theta) / sinTheta;
        float wb = sinf(t * theta) / sinTheta;
        result.x = a.x * wa + b.x * wb;
        result.y = a.y * wa + b.y * wb;
        result.z = a.z * wa + b.z * wb;
    }

    float rLen = sqrtf(result.x * result.x + result.y * result.y + result.z * result.z);
    if (rLen > 0.0001f) { result.x /= rLen; result.y /= rLen; result.z /= rLen; }
    return result;
}

static bool s_moonLinkShownState = false;
static bool s_moonLinkShownValid = false;

struct MoonLinkFloatCache {
    const char* key;
    bool valid;
    char value[32];
};

static MoonLinkFloatCache s_moonLinkFloatCache[3] = {
    { "rtx.atmosphere.moon0.elevation", false, {} },
    { "rtx.atmosphere.moon0.rotation", false, {} },
    { "rtx.atmosphere.moon0.phase", false, {} },
};

static void MoonLink_ResetCache() {
    s_moonLinkShownValid = false;
    for (auto& entry : s_moonLinkFloatCache) {
        entry.valid = false;
        entry.value[0] = '\0';
    }
}

static bool MoonLink_PushFloat(const char* key, float v)
{
    if (!g_remixInitialized || !g_remixInterface.SetConfigVariable) {
        MoonLink_ResetCache();
        return false;
    }
    char buf[32];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%.4f", v);
    MoonLinkFloatCache* slot = nullptr;
    for (auto& entry : s_moonLinkFloatCache) {
        if (std::strcmp(entry.key, key) == 0) {
            slot = &entry;
            break;
        }
    }
    if (slot && slot->valid && std::strcmp(slot->value, buf) == 0)
        return true;
    if (g_remixInterface.SetConfigVariable(key, buf) != REMIXAPI_ERROR_CODE_SUCCESS) {
        if (slot) slot->valid = false;
        return false;
    }
    if (slot) {
        _snprintf_s(slot->value, sizeof(slot->value), _TRUNCATE, "%s", buf);
        slot->valid = true;
    }
    return true;
}

static bool MoonLink_PushBool(const char* key, bool v)
{
    if (!g_remixInitialized || !g_remixInterface.SetConfigVariable) {
        MoonLink_ResetCache();
        return false;
    }
    return g_remixInterface.SetConfigVariable(key, v ? "True" : "False") == REMIXAPI_ERROR_CODE_SUCCESS;
}

static void MoonLink_LoadINI()
{
    if (g_moonLinkIniLoaded) return;
    g_moonLinkIniLoaded = true;
    char dllPath[MAX_PATH] = { 0 };
    gameroot::copyDirA(dllPath, sizeof(dllPath));
    char iniPath[MAX_PATH];
    _snprintf_s(iniPath, sizeof(iniPath), _TRUNCATE, "%sVCRTXRemix\\RTXLights.ini", dllPath);
    char buf[64];
    auto readF = [&](const char* key, float def) {
        char defStr[32];
        _snprintf_s(defStr, sizeof(defStr), _TRUNCATE, "%g", def);
        coreini::readStringA("Moon", key, defStr, buf, sizeof(buf), iniPath);
        return (float)atof(buf);
    };
    g_moonLinkAziOffDeg = readF("AzimuthOffsetDeg", 0.0f);
    g_moonLinkElevOffDeg = readF("ElevationOffsetDeg", 0.0f);
    g_moonLinkPhase = readF("Phase", 0.5f);
    g_moonLinkEnable = readF("Enable", 1.0f) != 0.0f;
    g_moonLinkSmoothingSec = readF("SmoothingSeconds", 0.4f);
    if (g_moonLinkSmoothingSec < 0.01f) g_moonLinkSmoothingSec = 0.01f;
    g_moonLinkFixedPos = readF("FixedPosition", 0.0f) != 0.0f;
}

static void MoonLink_Update()
{
    if (!g_remixInitialized) {
        MoonLink_ResetCache();
        return;
    }
    MoonLink_LoadINI();
    if (!g_moonLinkEnable) return;

    // 游戏时钟（VC 1.0：hour@0xA10B6B、minute@0xA10B92，与 ColorFix SunMoon 同源）
    int hour = *(unsigned char*)0xA10B6B;
    int minute = *(unsigned char*)0xA10B92;
    float minuteOfDay = (float)(hour * 60 + minute);
    const bool clockJumped = s_moonLinkClockSnap.update(minuteOfDay);

    // —— 平滑太阳方向（移植 ColorFixRemixPlus GetSmoothedSunDir）——
    // 槽间 Slerp：按当前时刻在 90 分钟槽内的比例混合相邻两槽的向量。
    RwV3d* vecToSunArr = (RwV3d*)0x792C70;
    float slotF = minuteOfDay / kMoonMinutesPerSlot;
    int idxA = (int)floorf(slotF) % kMoonSlotsPerDay;
    if (idxA < 0) idxA += kMoonSlotsPerDay;
    int idxB = (idxA + 1) % kMoonSlotsPerDay;
    float frac = slotF - floorf(slotF);
    RwV3d target = MoonLink_Slerp(vecToSunArr[idxA], vecToSunArr[idxB], frac);

    // 每帧指数平滑：消除每游戏秒 1 分钟步进带来的可见跳动
    if (!s_moonLinkSmoothedInit || clockJumped) {
        s_moonLinkSmoothedDir = target;
        s_moonLinkSmoothedInit = true;
        if (clockJumped) {
            char message[160];
            _snprintf_s(message, sizeof(message), _TRUNCATE,
                "[MoonLink] clock jump minutes=%.2f: moon direction snapped", minuteOfDay);
            OutputDebugStringA(message);
            if (FILE* file = modulelog::open<modulelog::Environment>("RemixCoreVC_Time.log", "a")) {
                std::fprintf(file, "[%llu] %s\n",
                    static_cast<unsigned long long>(GetTickCount64()), message);
                std::fclose(file);
            }
        }
    }
    else {
        float dt = CTimer::ms_fTimeStep / 50.0f;   // 游戏刻(50fps基准) -> 秒
        float k = 1.0f - expf(-dt / g_moonLinkSmoothingSec);
        s_moonLinkSmoothedDir = MoonLink_Slerp(s_moonLinkSmoothedDir, target, k);
    }

    // —— 计算月亮位姿 ——
    const float kRadToDeg = 57.2957795f;
    float azi, elev;
    bool visible;
    if (!g_moonLinkFixedPos) {
        // 对日点月亮：仰角取反、方位 +180°，随时间连续移动
        float z = s_moonLinkSmoothedDir.z;
        if (z > 1.0f) z = 1.0f;
        if (z < -1.0f) z = -1.0f;
        elev = -asinf(z) * kRadToDeg;
        azi = atan2f(s_moonLinkSmoothedDir.x, s_moonLinkSmoothedDir.y) * kRadToDeg + 180.0f;

        // 可见窗口与 ColorFixRemixPlus/SunMoon.cpp PushAtmosphereFromSunPose 完全一致：
        // 18:30 出现、05:30 消失
        float t = minuteOfDay / 60.0f;
        visible = (t >= 18.5f || t < 5.5f);
    }
    else {
        // 旧行为（FixedPosition=1）：固定正北 180°、仰角 8.53°（atan(15/100)），
        // 可见性退回原版时钟窗口 |minuteOfDay-180|<180（0:00-6:00）
        azi = 180.0f;
        elev = 8.53f;
        visible = fabsf(minuteOfDay - 180.0f) < 180.0f;
    }

    azi += g_moonLinkAziOffDeg;
    elev += g_moonLinkElevOffDeg;
    azi = fmodf(azi, 360.0f);
    if (azi < 0.0f) azi += 360.0f;

    // Debug: throttled state dump (~every 5s) so a frozen moon can be
    // diagnosed from DebugView: is the game clock advancing, is the sun
    // table sane, is the computed moon pose moving?
    static int s_moonDiagFrames = 0;
    if ((++s_moonDiagFrames % 300) == 0) {
        char dbg[192];
        _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
            "[MoonLink] clock=%d:%02d slot=%.1f sun0=(%.2f,%.2f,%.2f) azi=%.1f elev=%.1f vis=%d remix=%d",
            hour, minute, slotF,
            vecToSunArr[idxA].x, vecToSunArr[idxA].y, vecToSunArr[idxA].z,
            azi, elev, (int)visible, (int)g_remixInitialized);
        OutputDebugStringA(dbg);
    }

    if (!s_moonLinkShownValid || s_moonLinkShownState != visible) {
        if (MoonLink_PushBool("rtx.atmosphere.moon0.enabled", visible)) {
            s_moonLinkShownState = visible;
            s_moonLinkShownValid = true;
        }
    }
    if (!visible) {
        for (auto& entry : s_moonLinkFloatCache) {
            entry.valid = false;
        }
        return;
    }

    MoonLink_PushFloat("rtx.atmosphere.moon0.elevation", elev);
    MoonLink_PushFloat("rtx.atmosphere.moon0.rotation", azi);
    MoonLink_PushFloat("rtx.atmosphere.moon0.phase", g_moonLinkPhase);
}

// ============================================================
// Disable native CPointLights rendering
// ============================================================
static float __cdecl StubGen(CVector*) { return 1.f; }
static void  __cdecl StubFog() {}

static void PatchJump(uintptr_t addr, void* dest) {
    DWORD p;
    VirtualProtect((void*)addr, 5, PAGE_EXECUTE_READWRITE, &p);
    *(uint8_t*)addr = 0xE9;
    *(int32_t*)(addr + 1) = (int32_t)((uintptr_t)dest - addr - 5);
    VirtualProtect((void*)addr, 5, p, &p);
}

static void PatchPointLightStubs() {
    // ★ 地址与 plugin-sdk (game_vc/CPointLights.cpp) 一致:
    //   GenerateLightsAffectingObject = 0x567440
    //   RenderFogEffect = 0x566640
    // ⚠ 切勿 PatchJump 0x567700 (CPointLights::AddLight) —— 该地址已被
    //   MinHook 挂钩 (HookedAddLight) 用于收集 pointlight, 直接覆盖函数头
    //   会把收集 hook 一并抹掉, pointlight 检测会彻底失效。
    //   AddLight 只填充 aLights 缓冲区, 原生光贡献由其消费者产生:
    //   GenerateLightsAffectingObject (→ 额外方向光) 与
    //   RenderFogEffect (→ 雾精灵) 已被下方 stub 禁用。
    PatchJump(0x567440, (void*)&StubGen);
    PatchJump(0x566640, (void*)&StubFog);
}

// ============================================================
// Corona collector helper
// ============================================================
// 远处 LOD 模型上的"假反光"贴图 corona（particle.txd 里的 coronareflect）：
// 它只是给远处车/建筑模拟高光的 sprite，不是真实光源。保持原生 sprite 渲染，
// 但不进入 corona -> RTX 光源收集（否则远处会凭空多出一堆小球灯）。
static bool IsFakeReflectionCorona(void* texture) {
    static int enabled = -1;
    if (enabled < 0)
        enabled = coreini::readIntA("Lights", "SkipFakeReflectionCorona", 1,
                                        ".\\VCRTXRemix\\RTXLights.ini") != 0 ? 1 : 0;
    if (!enabled || !texture) return false;
    const char* name = RwTextureGetName((RwTexture*)texture);
    return name && _stricmp(name, "coronareflect") == 0;
}
static void CollectCorona(unsigned int id, unsigned char r, unsigned char g,
    unsigned char b, unsigned char a, const CVector* p, float rad)
{
    if (p) LightTraceNativeInput(id,p->x,p->y,p->z,r,g,b,a);
    if (!p || a == 0 || (r == 0 && g == 0 && b == 0)) return;
    CollectedCorona cc;
    cc.x = p->x; cc.y = p->y; cc.z = p->z;
    float mx = (float)r;
    if ((float)g > mx) mx = (float)g;
    if ((float)b > mx) mx = (float)b;
    if (mx < 1.f) mx = 1.f;
    cc.r = r / mx; cc.g = g / mx; cc.b = b / mx;
    cc.intensity = mx / 255.f; cc.radius = rad; cc.id = id; cc.alpha = a;
    g_collectedCoronas.push_back(cc);
}

// ============================================================
// HOOK: AddLight (0x567700)
// ============================================================

// ★ 警笛 halo 点光源过滤：原版 CAutomobile::PreRender 开警笛时会在
//   车上方 2m 注册一个 12m 半径的环境光（颜色=红/蓝×0.02 随警笛缓变），
//   VehLightsRemixPlus 用自己的 siren 系统画警灯，这个 halo 会被收集成
//   重复的 RTX 球灯，按"位置在警笛开启的车辆附近"过滤掉。
static bool SirenHaloNearActiveVehicle(float px, float py, float pz)
{
    for (auto veh : CPools::ms_pVehiclePool) {
        if (!veh) continue;
        if (!veh->m_nSirenOrAlarm) continue;
        CVector vp = veh->GetPosition();
        float dx = px - vp.x, dy = py - vp.y, dz = pz - vp.z;
        if (dx * dx + dy * dy + dz * dz <= 3.5f * 3.5f)
            return true;
    }
    return false;
}

// Retail VC 1.0 US call sites. Match the original CALL as well as its return
// address so a different executable or a redirected site keeps its own effect.
static bool IsOriginalNativeLightCall(uintptr_t caller, uintptr_t returnAddress, uintptr_t callee) {
    if (caller != returnAddress) return false;
    const auto* instruction = reinterpret_cast<const uint8_t*>(caller - 5);
    if (instruction[0] != 0xE8) return false;
    int32_t displacement;
    std::memcpy(&displacement, instruction + 1, sizeof(displacement));
    return caller + displacement == callee;
}

#include "LighthouseBeam.inc"
#include "GSpotlight.inc"

static void __cdecl HookedAddLight(uint8_t t, float px, float py, float pz,
    float dx, float dy, float dz, float rad,
    float r, float g, float b, uint8_t fg, bool cs)
{
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    // Native automobile brake and steady rear lights, then the bike rear light.
    if (IsOriginalNativeLightCall(caller, 0x58E5A0, 0x567700) ||
        IsOriginalNativeLightCall(caller, 0x58E616, 0x567700) ||
        IsOriginalNativeLightCall(caller, 0x60BF82, 0x567700)) {
        static bool logged = false;
        if (!logged) {
            Fire_Log("VehLights suppressed fixed native rear point-light call");
            logged = true;
        }
        return;
    }

    // Native traffic light night-time CPointLights::AddLight in CTrafficLights::DisplayActualLight:
    //   0x464724 (MI_TRAFFICLIGHTS), 0x464E8A (MI_TRAFFICLIGHTS_VERTICAL),
    //   0x465806 (MI_TRAFFICLIGHTS_MIAMI / MI_TRAFFICLIGHTS_TWOVERTICAL midpoint (pos1+pos2)/2).
    // Traffic light lamp heads are already driven by coronas / CityLights; suppress the
    // redundant (and mid-air midpoint) vanilla point light.
    if (IsOriginalNativeLightCall(caller, 0x464724, 0x567700) ||
        IsOriginalNativeLightCall(caller, 0x464E8A, 0x567700) ||
        IsOriginalNativeLightCall(caller, 0x465806, 0x567700)) {
        static bool trafficLogged = false;
        if (!trafficLogged) {
            Fire_Log("RTXLights suppressed native traffic-light CPointLights::AddLight call");
            trafficLogged = true;
        }
        return;
    }

    // ★ 警笛 halo：12m LIGHT_POINT 且靠近警笛开启的车 → 直接跳过
    //   （不收集、不注册；游戏侧点光源消费者已被 VehLightsRemixPlus stub）
    if (t == 0 && rad == 12.0f && SirenHaloNearActiveVehicle(px, py, pz))
        return;
    if (t == 1 && rad == 20.f && r == 1.f && g == 1.f && b == 1.f) return;
    // 爆炸闪光信号（CExplosion::Update 隔帧触发，~750ms）：
    //   手雷/火箭/地雷/油桶/直升机弹 = rad20 (1,1,0.5)；车辆/船 = rad15 (1,0,0)
    //   → 生成一次模拟爆炸（火球/烟雾 quad 由 Explosion_Render 绘制）
    //   注意：LIGHT_POINT = 0（eLightType 首项）——之前写成 t==1 永远匹配不上
    bool isExplosionFlash = false;
    if (t == 0 && rad == 20.f && r == 1.f && g == 1.f && b == 0.5f) {
        Explosion_Spawn(px, py, pz, 0);
        isExplosionFlash = true;
    }
    else if (t == 0 && rad == 15.f && r == 1.f && g == 0.f && b == 0.f) {
        Explosion_Spawn(px, py, pz, 1);
        isExplosionFlash = true;
    }
    // ★ 爆炸闪光不再收集为 RTX 动态球灯：它每 ~2 帧闪现/消失 750ms,
    //   且 hash 含 vector 下标(顺序变化即销毁重建), 持续搅动 GI 与降噪器。
    //   爆炸照明改由 Explosion_Render 的加色火球 quad 承担。
    if ((t == 0 || t == 1) && !isExplosionFlash) {
        RwV3d c = GetCameraPos();
        float d2 = (px - c.x) * (px - c.x) + (py - c.y) * (py - c.y) + (pz - c.z) * (pz - c.z);
        if (sqrtf(d2) <= kMaxLightDist && (r > 0.01f || g > 0.01f || b > 0.01f)) {
            CollectedPointLight cl;
            cl.x = px; cl.y = py; cl.z = pz;
            float mx = r; if (g > mx)mx = g; if (b > mx)mx = b; if (mx < 0.01f)mx = 0.01f;
            cl.r = r / mx; cl.g = g / mx; cl.b = b / mx;
            cl.intensity = mx; cl.range = rad; cl.type = t;
            g_collectedLights.push_back(cl);
        }
    }
    fpAddLight(t, px, py, pz, dx, dy, dz, rad, r, g, b, fg, cs);
}

// ============================================================
// HOOK: CalcScreenCoors (0x5778B0)
// ============================================================
static bool __cdecl HookedCalcScreenCoors(const float* vecIn, float* vecOut,
    float* w, float* h, int checkFar)
{
    uintptr_t retAddr = (uintptr_t)_ReturnAddress();
    bool from2DFX = (g_2dfxModuleFound &&
        retAddr >= g_2dfxModuleBase && retAddr < g_2dfxModuleEnd);

    if (from2DFX && vecIn) {
        if (!g_have2DFXWorldPos) {
            g_have2DFXWorldPos = true;
            g_2dfxWorldX = vecIn[0];
            g_2dfxWorldY = vecIn[1];
            g_2dfxWorldZ = vecIn[2];
        }
        g_pending2DFX = true;
        g_pendingX = g_2dfxWorldX;
        g_pendingY = g_2dfxWorldY;
        g_pendingZ = g_2dfxWorldZ;
    }

    bool result = fpCalcScreenCoors(vecIn, vecOut, w, h, checkFar);

    if (from2DFX && !result) {
        g_pending2DFX = false;
        g_have2DFXWorldPos = false;
    }
    return result;
}

// ============================================================
// HOOK: RenderBufferedOneXLUSprite_Rotate_Aspect (0x576B30)
// ============================================================
static void __cdecl HookedRenderSprite(float x, float y, float z,
    float halfW, float halfH,
    unsigned char red, unsigned char green, unsigned char blue,
    short alpha, float rhw, float rotate, unsigned char aspect)
{
    if (g_pending2DFX) {
        uintptr_t retAddr = (uintptr_t)_ReturnAddress();
        bool from2DFX = (g_2dfxModuleFound &&
            retAddr >= g_2dfxModuleBase && retAddr < g_2dfxModuleEnd);

        if (from2DFX && (red > 0 || green > 0 || blue > 0) && alpha > 0) {
            if (CGame::currArea == 0) {
                Collected2DFXCorona c;
                c.x = g_pendingX; c.y = g_pendingY; c.z = g_pendingZ;
                int32_t qx = (int32_t)(g_pendingX * 10.0f);
                int32_t qy = (int32_t)(g_pendingY * 10.0f);
                int32_t qz = (int32_t)(g_pendingZ * 5.0f);
                c.identifier = (uint32_t)(
                    (qx & 0xFFF) | ((qy & 0xFFF) << 12) | ((qz & 0xFF) << 24));
                c.red = red; c.green = green; c.blue = blue;
                c.intensity = (uint8_t)(alpha > 255 ? 255 : (unsigned char)alpha);
                c.customSize = LookupAdditionalCoronaSize(g_pendingX, g_pendingY, g_pendingZ);
                g_collected2DFX.push_back(c);
            }
        }
        g_pending2DFX = false;
        g_have2DFXWorldPos = false;
    }
    fpRenderSprite(x, y, z, halfW, halfH, red, green, blue, alpha, rhw, rotate, aspect);
}

// ============================================================
// HOOK: RegisterCorona
// ============================================================
static void __cdecl HookedRegCoronaTex(unsigned int id, unsigned char r, unsigned char g,
    unsigned char b, unsigned char a, const CVector* p, float rd, float fc,
    void* tx, unsigned char fl, unsigned char rf, unsigned char a11,
    unsigned char a12, float na, bool a14, float a15)
{
    if (!VehLights_FilterCoronaTex(id, r, g, b, a, p, rd, fc, tx, fl, rf, a11, a12, na, a14, a15))
        return;
    if (!IsFakeReflectionCorona(tx)) CollectCorona(id, r, g, b, a, p, rd);

    // checkpoint (贴图版): 反查 tx 是不是 gpCoronaTexture[5/6/7]
    int ti = CP_TexTypeIndex(tx);
    // 爆炸星型烟 corona（CExplosion::Update 用 coronaringa 贴图注册，半径随爆炸扩张）：
    //   手雷/火箭/雷/桶 (30,30,25) farclip120；车辆/船 (30,15,0) farclip80。
    //   不拦会被 checkpoint 管线当任务点圆环画出来（原生渲染也在画）——
    //   直接 return 不注册，爆炸视觉改由 Explosion_Render 的 quad 负责
    if (ti == 7 && ((r == 30 && g == 30 && b == 25 && fc == 120.0f) ||
                    (r == 30 && g == 15 && b == 0 && fc == 80.0f)))
        return;
    if (ti >= 0 && CP_IsCollectedType(static_cast<unsigned char>(ti))) {
        CP_TryCollect(id, static_cast<unsigned char>(ti), static_cast<RwTexture*>(tx), r, g, b, a, p, rd);
        static uint32_t last = 0; uint32_t now = GetTickCount();
        if (now - last > 1000) {
            last = now;
            char dbg[64]; _snprintf_s(dbg, sizeof(dbg), _TRUNCATE, "[CP] Tex hook typeIdx=%d", ti);
            OutputDebugStringA(dbg);
        }
    }

    fpRegCoronaTex(id, r, g, b, a, p, rd, fc, tx, fl, rf, a11, a12, na, a14, a15);
}

static void __cdecl HookedRegCoronaType(unsigned int id, unsigned char r, unsigned char g,
    unsigned char b, unsigned char a, const CVector* p, float rd, float fc,
    unsigned char ct, unsigned char fl, unsigned char rf, unsigned char a11,
    unsigned char a12, float na, bool a14, float a15)
{
    // CVehicle::DoSunGlare registers fake daylight highlights from collision quads.
    if (IsOriginalNativeLightCall(reinterpret_cast<uintptr_t>(_ReturnAddress()), 0x5B4459, 0x5427A0)) {
        static bool logged = false;
        if (!logged) {
            Fire_Log("VehLights suppressed native DoSunGlare corona");
            logged = true;
        }
        return;
    }

    // CMovingThings::Update registers a huge 35m lighthouse glare corona (id=0x2B,
    // offset ~10m toward the camera at Z~61.9m) whenever od_lightbeam sweeps near
    // the camera. Under RTX Remix that becomes a 10.5m-radius sphere light that
    // blows out the lighthouse tower and beach pure white; the rotating volumetric
    // beam is already provided by LighthouseBeam.inc.
    if (IsOriginalNativeLightCall(reinterpret_cast<uintptr_t>(_ReturnAddress()), 0x54EEDC, 0x5427A0)) {
        static bool lighthouseCoronaLogged = false;
        if (!lighthouseCoronaLogged) {
            Fire_Log("RTXLights suppressed native lighthouse glare corona (id=0x2B)");
            lighthouseCoronaLogged = true;
        }
        return;
    }

    if (!VehLights_FilterCoronaType(id, r, g, b, a, p, rd, fc, ct, fl, rf, a11, a12, na, a14, a15))
        return;
    // 类型版：ct 是 gpCoronaTexture 的下标，反查贴图名后再判断。
    if (!IsFakeReflectionCorona(ct < 9 ? ((RwTexture**)0x695538)[ct] : nullptr)) CollectCorona(id, r, g, b, a, p, rd);

    // checkpoint (类型版): 直接用类型号 ct
    if (CP_IsCollectedType(ct)) {
        CP_TryCollect(id, ct, reinterpret_cast<RwTexture**>(0x695538)[ct], r, g, b, a, p, rd);
        static uint32_t last = 0; uint32_t now = GetTickCount();
        if (now - last > 1000) {
            last = now;
            char dbg[96];
            _snprintf_s(dbg, sizeof(dbg), _TRUNCATE, "[CP] ct=%d rd=%.3f rgb=(%d,%d,%d)", ct, rd, r, g, b);
            OutputDebugStringA(dbg);
        }
    }

    fpRegCoronaType(id, r, g, b, a, p, rd, fc, ct, fl, rf, a11, a12, na, a14, a15);
}

// ============================================================
// Install 2DFX hooks
// ============================================================
static bool g_2dfxHooksInstalled = false;
static void Install2DFXHooks() {
    if (g_2dfxHooksInstalled || !g_minHookLoaded) return;
    g_2dfxHooksInstalled = true;
    CreateAndEnableHook((void*)0x5778B0, (void*)&HookedCalcScreenCoors,
        (void**)&fpCalcScreenCoors, "CalcScreenCoors");
    CreateAndEnableHook((void*)0x576B30, (void*)&HookedRenderSprite,
        (void**)&fpRenderSprite, "RenderSprite");
}

// ============================================================
// Plugin Entry
// ============================================================
using namespace plugin;

class RemixLightsPlugin {
public:
    RemixLightsPlugin() {
        // RTXLights originally initialized the stadium LED renderer before
        // the game creates its D3D device. Keep that ordering in the merged
        // host so the feature remains active after fusion.
        if (corebench::enabled(corebench::Stadium)) StadiumLed_Initialize();

        Events::initGameEvent += []() {
            SetUnhandledExceptionFilter(FireCrashHandler);
            InstallCreateFileHook();   // 尽早装——游戏加载 ide/ipl 前
            LoadINIConfig();
            EnforceLodDistScale();
            // The merged host owns the occlusion/ray culling implementation;
            // load the same RTXLights.ini that supplies the other light keys.
            LightCulling_LoadConfig(".\\VCRTXRemix\\RTXLights.ini");
            RoughnessControl_LoadConfig();
            WeatherBridge_LoadConfig();
            LoadMinHook();
            LoadDatFile();
            BuildAdditionalCoronaDB();
            CityLights_LoadDat();
            lighthouse::Install();
            gspotlight::Install();
            if (corebench::enabled(corebench::Preload)) PreloadLODs_Init();

            if (g_minHookLoaded) {
                Fire_Log("hooks: installing...");
                CreateAndEnableHook((void*)0x567700, (void*)&HookedAddLight,
                    (void**)&fpAddLight, "AddLight");
                CreateAndEnableHook((void*)0x542490, (void*)&HookedRegCoronaTex,
                    (void**)&fpRegCoronaTex, "RegisterCorona_Tex");
                CreateAndEnableHook((void*)0x5427A0, (void*)&HookedRegCoronaType,
                    (void**)&fpRegCoronaType, "RegisterCorona_Type");
                if (!CreateAndEnableHook((void*)0x43F050, (void*)&HookedDoPickUpEffects,
                    (void**)&fpDoPickUpEffects, "DoPickUpEffects_scope"))
                    OutputDebugStringA("[CP] pickup scope hook unavailable; STAR remains native only");
                CreateAndEnableHook((void*)0x48E690, (void*)&HookedProcessFire,
                    (void**)&fpProcessFire, "ProcessFire");
                CreateAndEnableHook((void*)0x4CEA40, (void*)&HookedTimeCycleUpdate,
                    (void**)&fpTimeCycleUpdate, "CTimeCycle_Update");
                // 验证 hook 是否生效：检查函数头是否被修改成 jmp（MinHook: E9 或 FF 25）
                {
                    unsigned char b0 = *(unsigned char*)0x4E8A40;
                    unsigned char b1 = *(unsigned char*)0x4DB3F0;
                    unsigned char b2 = *(unsigned char*)0x48E690;
                    char dbg[160];
                    sprintf(dbg, "hook check: 4E8A40=%02X 4DB3F0=%02X 48E690=%02X",
                        b0, b1, b2);
                    Fire_Log(dbg);
                }
            }

            PatchPointLightStubs();

            char buf[256];
            sprintf(buf, "[RemixLights] Init: %d additional_coronas",
                (int)g_additionalCoronas.size());
            OutputDebugStringA(buf);
            };

        Events::shutdownRwEvent += []() {
            CP_ReleasePickupStar();
            lighthouse::Reset();
            gspotlight::Reset();
            ResetClubSpotlights();
        };

        Events::restartGameEvent += []() {
            lighthouse::Reset();
            gspotlight::Reset();
            ResetClubSpotlights();
            WeatherBridge_ResetForLoad();
            WindowLightBridge_ResetForLoad();
            s_moonLinkSmoothedInit = false;
            s_moonLinkClockSnap.reset();
            MoonLink_ResetCache();
        };

        Events::gameProcessEvent += []() {
            // Publish before renderer work so a scripted clock jump is visible on
            // the same frame instead of waiting for the next present.
            if (corebench::enabled(corebench::SunMoon)) MoonLink_Update();
            };

        Events::renderSceneEvent.before += []() {
            lighthouse::Submit();
            gspotlight::Submit();
        };

        Events::drawingEvent.before += []() {
            LightCulling_BeginFrame();
            if (!g_remixInitialized && GetModuleHandleA("d3d9.dll"))
                InitRemixApi();
            if (corebench::enabled(corebench::Extra2DFX) && g_enable2DFX && !g_2dfxHooksInstalled && g_remixInitialized && g_minHookLoaded) {
                Find2DFXModuleRange();
                Install2DFXHooks();
            }
            };

        Events::drawingEvent += []() {
            // 固定 far clip（覆盖随天气变化的原版 far clip；[FarClip] FixedFarClip 可调，0=关闭）
            if (g_fixedFarClip > 0.f)
                *(float*)0x9B6A6C = g_fixedFarClip;
            EnforceLodDistScale();
            if (corebench::enabled(corebench::City)) CityLights_Submit();
            else coronaboard::BeginLamps();
            if (corebench::enabled(corebench::Searchlight)) HeliSearchlight_Submit();
            SubmitAll();
            LightCulling_EndFrame();
            if (corebench::enabled(corebench::Roughness)) RoughnessControl_Update();
            WetTagProbe_Update();    // WetTagProbe (Milestone 0 - REMOVE AFTER VERIFICATION)
            if (corebench::enabled(corebench::WeatherBridge)) WeatherBridge_Update();
            if (corebench::enabled(corebench::WindowBridge)) WindowLightBridge_Update();
            coronaboard::Render(corebench::enabled(corebench::Corona));
            if (corebench::enabled(corebench::Corona)) coronaboard::DiagRenderPath();
            if (corebench::enabled(corebench::WorldEffects)) CP_Render();               // ★ 新增: 绘制 checkpoint corona 纸片
            if (corebench::enabled(corebench::WorldEffects)) Fire_Collect();
            if (corebench::enabled(corebench::WorldEffects)) Fire_Render();             // 2DFX 火焰 quad（rtx_flame1 + UV 动画）
            if (corebench::enabled(corebench::WorldEffects)) Fire_PedDiagnostics();
            if (corebench::enabled(corebench::WorldEffects)) Explosion_Render();        // 爆炸模拟（火球/烟雾，手雷系 rtx_grenade）
            Im3DCullingDiagnostics();
            };

        Events::vehicleSetModelEvent += [](CVehicle* v, int modelIndex) {
            Fire_CacheHeadlights(v);   // dummy 尚存在时缓存 headlights 局部位置
            };
    }
} remixLightsPlugin;





