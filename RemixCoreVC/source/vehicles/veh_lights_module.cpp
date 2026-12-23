#include "CoreBisection.h"
#include <string>
#include "GameLogPath.h"
#include "ModuleLogSwitch.h"
/**
 * @file Main.cpp
 * @brief This file implements the advanced vehicle lights system for GTA VC using Plugin-SDK.
 */

#include "plugin.h"
#include "extensions/KeyCheck.h"
#include "extender/VehicleExtender.h"
#include "game_vc/CAutomobile.h"
#include "game_vc/CClumpModelInfo.h"
#include "game_vc/CVehicleModelInfo.h"
#include "game_vc/CWorld.h"
#include "game_vc/CTimer.h"
#include "game_vc/CCamera.h"
#include "game_vc/CDraw.h"
#include "game_vc/CCoronas.h"
#include "native_corona_view.h"
#include "game_vc/CPools.h"
#include "game_vc/CScene.h"
#include "game_vc/cHandlingDataMgr.h"
#include "CTxdStore.h"
#include "CModelInfo.h"
#include "vehicle_light_nodes.h"
#include "vehicle_taxi_mission.h"
#include "mvl_lighting_client.h"
#include "vehicle_detached_parts.h"
#include "vehicle_flags_view.h"
#include "vehicle_light_space.h"
#include "vehicle_light_mirror.h"
#include "vehicle_light_source.h"
#include "vehicle_exhaust_space.h"
// MVL hooks are owned exclusively by MVLFixes.asi.
#include "vehicle_remix_bridge.h"
#include "remix_queued_frame_state.h"
#include "CFont.h"
#include "game_vc/CWeather.h"
#include "game_vc/CGame.h"
#include "game_vc/enums/eWeather.h"
#include "game_vc/enums/eVehicleFlags.h"
#include "game_vc/rw/rwcore.h"
#include "game_vc/rw/rtworld.h"
#include "game_vc/rw/rphanim.h"
#include "game_vc/rw/rpskin.h"

#include <string>
#include <vector>
#include <array>
#include <windows.h>
#include <CClock.h>
#include <unordered_map>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstddef>

// WIC (WindowsCodecs.dll) 用于加载 RTXTextures\rtx_flame1.png
// （游戏 RW 无 PNG 支持；GDI+ 在此环境崩溃，改用 WIC）
#include <wincodec.h>
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

// XXH3-64：计算上传纹理的 Remix 哈希（与 fork d3d9_common_texture.cpp 一致）
#include "xxhash.h"
#include "screen_lens_drops.h"
#include "engine_particles.h"

void CoreReloadScreenDrops() { screenlens::Reload(); }
#include "wall_blood.h"
#include "particle_contacts.h"
#include "migrated_effects.h"
#include "authored_fire_ring.h"
#include "authored_explosion_cards.h"
#include "tire_sparks.h"
#include "bullet_tracers.h"
#include "fire_hydrant.h"
#include "molotov_puddle.h"
#include "gtav_explosions.h"

using namespace plugin;
using namespace vehlight;

/// 挂载到每辆车的扩展数据系统
plugin::VehicleExtendedData<VehicleLightData> gData;

// ★ 车辆爆炸特效替换 —— 前向声明（定义见下方 "Explosion Replacer" 段）
static bool Explosion_NearActive(const CVector& p, float r);

// ============================================================
// ★ 贴图切换载具检测
//   有些模组载具靠切换 "lights" / "lightson" 贴图来表现车灯(含尾灯),
//   其尾灯发光已烘焙在 lightson 贴图(自发光)里。
//   这类载具在夜晚不再额外设置 RTX 尾灯球灯, 避免双亮/尺寸不符。
//   TXD 同时含 "lights" 与 "lightson" 贴图即判定为贴图切换载具(每模型缓存)。
// ============================================================
static bool VehicleUsesTextureSwitchLights(int modelIndex, int externalSlot)
{
    // Use exactly the texture-switch path: MVL archive, explicit external TXD,
    // then ordinary model TXD. Never permanently cache an unloaded dictionary.
    auto off = vehlight::AcquireVehicleLightTexture(modelIndex, "lights", externalSlot);
    auto on = vehlight::AcquireVehicleLightTexture(modelIndex, "lightson", externalSlot);
    const bool available = off && on;
    if (off) RwTextureDestroy(off);
    if (on) RwTextureDestroy(on);
    return available;
}

// ============================================================
// ★ Corona 过滤 — 全局作用域（解决 lambda/struct 捕获问题）
// ============================================================
static const uintptr_t REGISTER_CORONA_TYPE_ADDR = 0x5427A0;

typedef void(__cdecl* RegisterCoronaType_t)(
    unsigned int coronaId,
    unsigned char red, unsigned char green, unsigned char blue, unsigned char alpha,
    const CVector* pPos, float radius, float farClip, unsigned char coronaType,
    unsigned char flare, unsigned char reflection,
    unsigned char arg11, unsigned char arg12,
    float normalAngle, bool arg14, float arg15);

static uint8_t s_origCoronaBytes[5];
static bool    s_coronaHooked = false;

// ★ 车辆指针地址范围缓存：HookedRegisterCoronaType 对每个 corona 注册调用都会
//   执行, 全池扫描(几十辆车×全城几百次/帧)纯属浪费。车辆对象来自固定池内存区,
//   地址集中 —— 每 500ms 刷新一次 [lo,hi](外扩 4KB 容错), 区间外直接快速拒绝。
struct VehAddrRange { uintptr_t lo, hi; unsigned int lastRefreshMs; bool valid; };
static VehAddrRange s_vehRange = { 0, 0, 0, false };

static void UpdateVehAddrRange() {
    unsigned int nowMs = (unsigned int)CTimer::m_snTimeInMilliseconds;
    if (s_vehRange.valid && nowMs - s_vehRange.lastRefreshMs < 500)
        return;
    uintptr_t lo = ~(uintptr_t)0, hi = 0;
    for (auto veh : CPools::ms_pVehiclePool) {
        if (!veh) continue;
        uintptr_t a = (uintptr_t)veh;
        if (a < lo) lo = a;
        if (a > hi) hi = a;
    }
    if (hi == 0) { s_vehRange.valid = false; return; }
    s_vehRange.lo = (lo > 4096) ? lo - 4096 : lo;
    s_vehRange.hi = hi + 4096;   // 外扩覆盖 vehAddr+15 及池内空洞
    s_vehRange.lastRefreshMs = nowMs;
    s_vehRange.valid = true;
}

extern "C" int __cdecl VehLights_FilterCoronaType(
    unsigned int coronaId,
    unsigned char red, unsigned char green, unsigned char blue, unsigned char alpha,
    const CVector* pPos, float radius, float farClip, unsigned char coronaType,
    unsigned char flare, unsigned char reflection, unsigned char arg11,
    unsigned char arg12, float normalAngle, bool arg14, float arg15)
{
    if (pPos && (coronaType == 0 || coronaType == 7) && Explosion_NearActive(*pPos, 16.0f))
        return 0;

    UpdateVehAddrRange();
    if (s_vehRange.valid &&
        coronaId >= s_vehRange.lo && coronaId <= s_vehRange.hi) {
        for (auto veh : CPools::ms_pVehiclePool) {
            if (!veh) continue;
            uintptr_t vehAddr = (uintptr_t)veh;
            if (vehtaxi::StockRoofCorona(veh, coronaId, red, green, blue))
                return 0;
            if (coronaId >= vehAddr && coronaId <= vehAddr + 15)
                return 0;
            if (coronaId >= vehAddr + 21 && coronaId <= vehAddr + 26 &&
                veh->m_nSirenOrAlarm)
                return 0;
            if (coronaId > vehAddr + 15 && coronaId <= vehAddr + 64) {
                static unsigned int s_coronaDbgLastMs = 0;
                unsigned int nowMs2 = (unsigned int)CTimer::m_snTimeInMilliseconds;
                if (nowMs2 - s_coronaDbgLastMs >= 3000) {
                    s_coronaDbgLastMs = nowMs2;
                    FILE* f = nullptr;
                    PluginLogFopenS(&f, GameLogPath("VehLightsDebug.txt"), "a");
                    if (f) {
                        fprintf(f, "[CoronaDbg] id=0x%08X veh=0x%08X offset=%u model=%d siren=%d\n",
                            coronaId, (unsigned int)vehAddr, (unsigned int)(coronaId - vehAddr),
                            veh->m_nModelIndex, veh->m_nSirenOrAlarm);
                        fclose(f);
                    }
                }
            }
        }
    }
    return 1;
}

extern "C" int __cdecl VehLights_FilterCoronaTex(
    unsigned int coronaId,
    unsigned char red, unsigned char green, unsigned char blue, unsigned char alpha,
    const CVector* pPos, float radius, float farClip, void* texture,
    unsigned char flare, unsigned char reflection, unsigned char arg11,
    unsigned char arg12, float normalAngle, bool arg14, float arg15)
{
    if (pPos && (texture == gpCoronaTexture[0] || texture == gpCoronaTexture[7]) &&
        Explosion_NearActive(*pPos, 16.0f))
        return 0;
    return 1;
}
static void __cdecl HookedRegisterCoronaType(
    unsigned int coronaId,
    unsigned char red, unsigned char green, unsigned char blue, unsigned char alpha,
    const CVector* pPos, float radius, float farClip, unsigned char coronaType,
    unsigned char flare, unsigned char reflection,
    unsigned char arg11, unsigned char arg12,
    float normalAngle, bool arg14, float arg15)
{
    // ★ 爆炸 corona（coronastar=0 / coronaringa=7）靠近活跃爆炸 → 屏蔽
    if (pPos && (coronaType == 0 || coronaType == 7) && Explosion_NearActive(*pPos, 16.0f))
        return;

    // 快速拒绝：coronaId 不在任何车辆地址区间内时跳过全池扫描
    UpdateVehAddrRange();
    if (s_vehRange.valid
        && coronaId >= s_vehRange.lo && coronaId <= s_vehRange.hi) {
        for (auto veh : CPools::ms_pVehiclePool) {
            if (!veh) continue;
            uintptr_t vehAddr = (uintptr_t)veh;
            if(vehtaxi::StockRoofCorona(veh,coronaId,red,green,blue))return;

            if (coronaId >= vehAddr && coronaId <= vehAddr + 15)
                return; // suppress game corona for all vehicles using our RTX light system

            // ★ 警笛 corona（原版 4 灯追逐, 实测偏移 23/24；FBI陆虎/警用摩托单灯）:
            //   由 VehLightsRemixPlus 的 siren 系统替代渲染, 直接删掉避免重复。
            //   ⚠ 不按车型集合判断: modloader/自定义模型会重映射模型 ID
            //   （实测警车=156）, 游戏只在 m_nSirenOrAlarm 开启时才会注册这些
            //   corona, 所以仅凭"开关 + 偏移区间"即可精确命中。
            if (coronaId >= vehAddr + 21 && coronaId <= vehAddr + 26) {
                if (veh->m_nSirenOrAlarm)
                    return;
            }

            // ★ [临时诊断] 记录未命中的车辆范围 corona 偏移(定位警笛 corona 实际 id)
            if (coronaId > vehAddr + 15 && coronaId <= vehAddr + 64) {
                static unsigned int s_coronaDbgLastMs = 0;
                unsigned int nowMs2 = (unsigned int)CTimer::m_snTimeInMilliseconds;
                if (nowMs2 - s_coronaDbgLastMs >= 3000) {
                    s_coronaDbgLastMs = nowMs2;
                    FILE* f = nullptr;
                    PluginLogFopenS(&f, GameLogPath("VehLightsDebug.txt"), "a");
                    if (f) {
                        fprintf(f, "[CoronaDbg] id=0x%08X veh=0x%08X offset=%u model=%d siren=%d\n",
                            coronaId, (unsigned int)vehAddr, (unsigned int)(coronaId - vehAddr),
                            veh->m_nModelIndex, veh->m_nSirenOrAlarm);
                        fclose(f);
                    }
                }
            }
        }
    }

    // trampoline：先恢复原始字节，再调用原函数，最后重新安装 hook
    {
        DWORD oldProt;
        if (!VirtualProtect((void*)REGISTER_CORONA_TYPE_ADDR, 5, PAGE_EXECUTE_READWRITE, &oldProt))
            return; // 无法修改内存保护，直接跳过以防止崩溃
        memcpy((void*)REGISTER_CORONA_TYPE_ADDR, s_origCoronaBytes, 5);
        VirtualProtect((void*)REGISTER_CORONA_TYPE_ADDR, 5, oldProt, &oldProt);
    }

    ((RegisterCoronaType_t)REGISTER_CORONA_TYPE_ADDR)(
        coronaId, red, green, blue, alpha, pPos,
        radius, farClip, coronaType, flare, reflection,
        arg11, arg12, normalAngle, arg14, arg15);

    // 重新安装 hook
    {
        DWORD oldProt;
        if (!VirtualProtect((void*)REGISTER_CORONA_TYPE_ADDR, 5, PAGE_EXECUTE_READWRITE, &oldProt))
            return; // 无法重新安装，保持原始状态运行
        *(uint8_t*)REGISTER_CORONA_TYPE_ADDR = 0xE9;
        *(int32_t*)(REGISTER_CORONA_TYPE_ADDR + 1) =
            (int32_t)((uintptr_t)&HookedRegisterCoronaType - REGISTER_CORONA_TYPE_ADDR - 5);
        VirtualProtect((void*)REGISTER_CORONA_TYPE_ADDR, 5, oldProt, &oldProt);
    }
}

// ★ 修复：InstallCoronaFilter 改为带返回值检查，
//   安装失败时重置 s_coronaHooked 以允许下次重试。
static void InstallCoronaFilter() {
    if (s_coronaHooked) return;

    DWORD oldProt;
    // ★ 检查 VirtualProtect 返回值，失败时不写入内存
    if (!VirtualProtect((void*)REGISTER_CORONA_TYPE_ADDR, 5, PAGE_EXECUTE_READWRITE, &oldProt))
        return; // 内存尚未可写，本次跳过，下次帧再重试

    s_coronaHooked = true; // 标记成功，防止重复安装
    memcpy(s_origCoronaBytes, (void*)REGISTER_CORONA_TYPE_ADDR, 5);
    *(uint8_t*)REGISTER_CORONA_TYPE_ADDR = 0xE9;
    *(int32_t*)(REGISTER_CORONA_TYPE_ADDR + 1) =
        (int32_t)((uintptr_t)&HookedRegisterCoronaType - REGISTER_CORONA_TYPE_ADDR - 5);
    VirtualProtect((void*)REGISTER_CORONA_TYPE_ADDR, 5, oldProt, &oldProt);
}

// ★ 前向声明（定义见 Flamethrower 段）：WIC 加载 PNG → RwTexture；取 clump 第一个 atomic
static RwTexture* Flame_LoadPngTexture(const char* path);
static RpAtomic* Flame_FirstAtomicCB(RpAtomic* atomic, void* data);

namespace {
    static constexpr unsigned int kVehicleModelFlagsOffset = 0x8C;
    static_assert(offsetof(CVehicleModelInfo, m_nCompRules) == kVehicleModelFlagsOffset,
        "CVehicleModelInfo layout changed: update kVehicleModelFlagsOffset");

    inline unsigned int GetVehicleModelFlags(const CVehicleModelInfo* vmi) {
        if (!vmi) return 0u;
        // plugin-sdk VC does not expose a dedicated named "vehicle flags" field
        // on CVehicleModelInfo; on VC 1.0 this value lives at offset 0x8C and is
        // used here as the NO_EXHAUST / DBL_EXHAUST bitfield source.
        return *reinterpret_cast<const unsigned int*>(
            reinterpret_cast<const unsigned char*>(vmi) + kVehicleModelFlagsOffset);
    }

// ★ SEH 保护的 handling flags 读取：modded 游戏的 handling 数据可能被运行时
//   重载/释放，某些车辆的 m_pHandlingData 悬垂。直接解引用会访问违例崩溃
//   （fastman 日志 vehlights.asi+0xAC1E @ [eax+0xCC]），用 __try 捕获返回 0。
//   权威源按 m_pHandlingData 的落点判定：
//     1) 指针 == 表内该模型自己的条目（原版正常）         → 读指针
//     2) 指针落在表内但 ≠ 自己的条目（表被重排/错位，
//        实测 Cheetah：车辆指针=0x1 而表=0x1008181 含 DBL）→ 按 m_nHandlingId 读表
//     3) 指针指向表外（MVL 加车插件 / fastman92 添加的载具
//        自定义 handling）                               → 读指针（mod 数据即权威）
static unsigned int VehicleHandlingFlagsSafe(CVehicle* v) {
    if (!v) return 0u;
    unsigned int uf = 0;
    __try {
        tHandlingData* hd = v->m_pHandlingData;
        if (!hd) return 0u;
        const int kNumHandlings = 200;
        tHandlingData* hdBase = &gHandlingDataMgr.m_aVehicleHandling[0];
        bool ptrInTable = (hd >= hdBase && hd < hdBase + kNumHandlings);

        int hid = -1;
        CBaseModelInfo* mi = CModelInfo::GetModelInfo(v->m_nModelIndex);
        if (mi)
            hid = reinterpret_cast<CVehicleModelInfo*>(mi)->m_nHandlingId;

        if (!ptrInTable) {
            // 表外：MVL / fastman92 添加的载具，指针指向 mod 提供的 handling
            uf = *(volatile unsigned int*)&hd->uFlags;
        }
        else if (hid >= 0 && hid < kNumHandlings
            && hd == &gHandlingDataMgr.m_aVehicleHandling[hid]) {
            // 指针恰为该模型自己的条目
            uf = *(volatile unsigned int*)&hd->uFlags;
        }
        else if (hid >= 0 && hid < kNumHandlings) {
            // 指针在表内但错位 → 模型 handlingId 的表条目才是权威
            uf = *(volatile unsigned int*)&gHandlingDataMgr.m_aVehicleHandling[hid].uFlags;
        }
        else {
            // 表内错位且 handlingId 不可用：读指针（可能错，但别无他源）
            uf = *(volatile unsigned int*)&hd->uFlags;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0u;
    }
    return uf;
}
static bool VehicleHasExhaustFlag(CVehicle* v, unsigned int bit) {
    // ★ 权威 flags 来源见 VehicleHandlingFlagsSafe：原版按表/指针一致性判定；
    //   MVL/fastman92 添加的载具（自定义 handling）直接读它们的 m_pHandlingData。
    return (VehicleHandlingFlagsSafe(v) & bit) != 0;
}

    // ============================================================
    // ★ 尾气 emitter 板（方案B）
    //   共享 exhaust_quad.dff 克隆挂到车辆 clump：
    //   几何固定 → 网格哈希稳定 → Remix Toolkit per-mesh 粒子配置可命中，
    //   粒子继承板材质贴图(rtx_smoke.png)。位置 = 可见尾气 quad 的本地位置。
    // ============================================================
    static RpClump* g_exhaustPlateClump = nullptr;
    static bool g_exhaustPlateClumpTried = false;
    static RwTexture* g_exhaustPlateTex = nullptr;
    static unsigned int s_exhDiagLastMs = 0;   // 尾气板运行时诊断节流

    static RpClump* Exhaust_GetPlateClump() {
        if (g_exhaustPlateClumpTried) return g_exhaustPlateClump;
        g_exhaustPlateClumpTried = true;
        const auto exhaustDff = gameroot::resolveA("VCRTXRemix\\Models\\exhaust_quad.dff");
        RwStream* s = RwStreamOpen(rwSTREAMFILENAME, rwSTREAMREAD, exhaustDff.c_str());
        if (!s) return nullptr;
        RpClump* clump = nullptr;
        if (RwStreamFindChunk(s, rwID_CLUMP, nullptr, nullptr))
            clump = RpClumpStreamRead(s);
        RwStreamClose(s, nullptr);
        g_exhaustPlateClump = clump;
        if (clump) {
            // 材质贴图统一换成 rtx_smoke.png（共享材质，克隆全部生效）
            RpAtomic* a = nullptr;
            RpClumpForAllAtomics(clump, Flame_FirstAtomicCB, &a);
            if (a && !g_exhaustPlateTex)
                g_exhaustPlateTex = Flame_LoadPngTexture("VCRTXRemix\\Textures\\rtx_smoke.png");
            if (a && g_exhaustPlateTex) {
                RpGeometry* geo = RpAtomicGetGeometry(a);
                if (geo)
                    RpGeometryForAllMaterials(geo, [](RpMaterial* m, void*) -> RpMaterial* {
                        RpMaterialSetTexture(m, g_exhaustPlateTex);
                        return m;
                        }, nullptr);
            }
        }
        return clump;
    }

    static RpAtomic* Exhaust_CreatePlateAtomic() {
        RpClump* src = Exhaust_GetPlateClump();
        if (!src) return nullptr;
        RpAtomic* first = nullptr;
        RpClumpForAllAtomics(src, Flame_FirstAtomicCB, &first);
        if (!first) return nullptr;
        RpAtomic* clone = RpAtomicClone(first);
        if (clone) RpAtomicSetFlags(clone, RpAtomicGetFlags(clone) | rpATOMICRENDER);
        return clone;
    }

// 清理板子。currentClump = 车辆当前 clump：
//   仅当板子确实还挂在它上面时才手动移除（半初始化/换模型/销毁时
//   clump 已被游戏释放，板子随 clump 一起没了，只清指针避免悬垂）。
static void DestroyExhaustPlate(VehicleLightData& d, void* currentClump = nullptr) {
    const bool safe = d.exhaustPlateClump != nullptr
        && d.exhaustPlateClump == currentClump;
    if (safe) {
        auto cleanup = [](RwFrame*& f, RpAtomic*& a) {
            if (a) {
                RpClump* c = RpAtomicGetClump(a);
                if (c) RpClumpRemoveAtomic(c, a);
                RpAtomicDestroy(a);
            }
            if (f) {
                RwFrameRemoveChild(f);
                RwFrameDestroy(f);
            }
            f = nullptr;
            a = nullptr;
        };
        cleanup(d.exhaustPlateFrame, d.exhaustPlateAtomic);
        cleanup(d.exhaustPlateFrame2, d.exhaustPlateAtomic2);
    }
    d.exhaustPlateFrame = nullptr;
    d.exhaustPlateAtomic = nullptr;
    d.exhaustPlateFrame2 = nullptr;
    d.exhaustPlateAtomic2 = nullptr;
    d.exhaustPlateClump = nullptr;

    // exhaust2 板（独立的安全判定）
    const bool safe2 = d.exhaust2PlateClump != nullptr
        && d.exhaust2PlateClump == currentClump;
    if (safe2) {
        auto cleanup = [](RwFrame*& f, RpAtomic*& a) {
            if (a) {
                RpClump* c = RpAtomicGetClump(a);
                if (c) RpClumpRemoveAtomic(c, a);
                RpAtomicDestroy(a);
            }
            if (f) {
                RwFrameRemoveChild(f);
                RwFrameDestroy(f);
            }
            f = nullptr;
            a = nullptr;
        };
        cleanup(d.exhaust2PlateFrame, d.exhaust2PlateAtomic);
        cleanup(d.exhaust2PlateFrame2, d.exhaust2PlateAtomic2);
    }
    d.exhaust2PlateFrame = nullptr;
    d.exhaust2PlateAtomic = nullptr;
    d.exhaust2PlateFrame2 = nullptr;
    d.exhaust2PlateAtomic2 = nullptr;
    d.exhaust2PlateClump = nullptr;
    const bool safe1 = d.exhaust1PlateClump != nullptr
        && d.exhaust1PlateClump == currentClump;
    if (safe1) {
        auto cleanup = [](RwFrame*& f, RpAtomic*& a) {
            if (a) {
                RpClump* c = RpAtomicGetClump(a);
                if (c) RpClumpRemoveAtomic(c, a);
                RpAtomicDestroy(a);
            }
            if (f) {
                RwFrameRemoveChild(f);
                RwFrameDestroy(f);
            }
            f = nullptr;
            a = nullptr;
        };
        cleanup(d.exhaust1PlateFrame, d.exhaust1PlateAtomic);
        cleanup(d.exhaust1PlateFrame2, d.exhaust1PlateAtomic2);
    }
    d.exhaust1PlateFrame = nullptr;
    d.exhaust1PlateAtomic = nullptr;
    d.exhaust1PlateFrame2 = nullptr;
    d.exhaust1PlateAtomic2 = nullptr;
    d.exhaust1PlateClump = nullptr;
}

// 板子显隐：跟随原 quad 逻辑（引擎开 && 未爆炸 && 类型 && !NO_EXHAUST）
// 隐藏时 rpATOMICRENDER 关闭 → 游戏不绘制 → remix 不捕获 → 不生成粒子
static void SetExhaustPlateVisible(VehicleLightData& d, bool visible) {
    auto set = [visible](RpAtomic* a) {
        if (!a) return;
        RwUInt32 f = RpAtomicGetFlags(a);
        if (visible) f |= rpATOMICRENDER;
        else f &= ~rpATOMICRENDER;
        RpAtomicSetFlags(a, f);
    };
    set(d.exhaustPlateAtomic);
    set(d.exhaustPlateAtomic2);
    set(d.exhaust1PlateAtomic);
    set(d.exhaust1PlateAtomic2);
    set(d.exhaust2PlateAtomic);
    set(d.exhaust2PlateAtomic2);
}

// Root-owned emitter geometry; UpdateExhaustPlates refreshes the full parent-relative pose every render.
static void Exhaust_AttachPlate(CVehicle* v, VehicleLightData& d,
        const CVector& localPos, bool mirrored) {
        if (migrationfx::ExhaustOwns()) return;
        RpClump* vc = reinterpret_cast<RpClump*>(v->m_pRwClump);
        if (!vc) return;
        RpAtomic* plate = Exhaust_CreatePlateAtomic();
        if (!plate) return;
        RwFrame* root = RpClumpGetFrame(vc);
        if (!root) { RpAtomicDestroy(plate); return; }   // ★ 半初始化守卫

        RwFrame* child = RwFrameCreate();
        if (!child) { RpAtomicDestroy(plate); return; }

        RwMatrix* cm = RwFrameGetMatrix(child);
        memset(cm, 0, sizeof(*cm));
        cm->right.x = 1.0f;
        cm->up.z = 1.0f;
        cm->at.y = -1.0f;
        cm->pos.x = mirrored ? -localPos.x : localPos.x;
        cm->pos.y = localPos.y;
        cm->pos.z = localPos.z;
        RwMatrixUpdate(cm);
        RwFrameUpdateObjects(child);

        RwFrameAddChild(root, child);
        RpAtomicSetFrame(plate, child);
        RpClumpAddAtomic(vc, plate);

        if (mirrored) {
            d.exhaustPlateFrame2 = child;
            d.exhaustPlateAtomic2 = plate;
        }
        else {
            d.exhaustPlateFrame = child;
            d.exhaustPlateAtomic = plate;
        }
        d.exhaustPlateClump = v->m_pRwClump;
    }

// ★ exhaust2 板：同 exhaust（exhaust_quad.dff 克隆），位置 = exhaust2 帧缓存坐标；
//   DBL_EXHAUST 时同样镜像一块到对称侧（mirrored=true 先挂、主板后挂）
static void Exhaust2_AttachPlate(CVehicle* v, VehicleLightData& d,
        const CVector& localPos, bool mirrored) {
        if (migrationfx::ExhaustOwns()) return;
        RpClump* vc = reinterpret_cast<RpClump*>(v->m_pRwClump);
        if (!vc) return;
        RpAtomic* plate = Exhaust_CreatePlateAtomic();
        if (!plate) return;
        RwFrame* root = RpClumpGetFrame(vc);
        if (!root) { RpAtomicDestroy(plate); return; }   // ★ 半初始化守卫

        RwFrame* child = RwFrameCreate();
        if (!child) { RpAtomicDestroy(plate); return; }

        RwMatrix* cm = RwFrameGetMatrix(child);
        memset(cm, 0, sizeof(*cm));
        cm->right.x = 1.0f;
        cm->up.z = 1.0f;
        cm->at.y = -1.0f;
        cm->pos.x = mirrored ? -localPos.x : localPos.x;
        cm->pos.y = localPos.y;
        cm->pos.z = localPos.z;
        RwMatrixUpdate(cm);
        RwFrameUpdateObjects(child);

        RwFrameAddChild(root, child);
        RpAtomicSetFrame(plate, child);
        RpClumpAddAtomic(vc, plate);

        if (mirrored) {
            d.exhaust2PlateFrame2 = child;
            d.exhaust2PlateAtomic2 = plate;
        }
        else {
            d.exhaust2PlateFrame = child;
            d.exhaust2PlateAtomic = plate;
        }
        d.exhaust2PlateClump = v->m_pRwClump;
    }

static void Exhaust1_AttachPlate(CVehicle* v, VehicleLightData& d,
        const CVector& localPos, bool mirrored) {
        if (migrationfx::ExhaustOwns()) return;
        RpClump* vc = reinterpret_cast<RpClump*>(v->m_pRwClump);
        if (!vc) return;
        RpAtomic* plate = Exhaust_CreatePlateAtomic();
        if (!plate) return;
        RwFrame* root = RpClumpGetFrame(vc);
        if (!root) { RpAtomicDestroy(plate); return; }   // ★ 半初始化守卫

        RwFrame* child = RwFrameCreate();
        if (!child) { RpAtomicDestroy(plate); return; }

        RwMatrix* cm = RwFrameGetMatrix(child);
        memset(cm, 0, sizeof(*cm));
        cm->right.x = 1.0f;
        cm->up.z = 1.0f;
        cm->at.y = -1.0f;
        cm->pos.x = mirrored ? -localPos.x : localPos.x;
        cm->pos.y = localPos.y;
        cm->pos.z = localPos.z;
        RwMatrixUpdate(cm);
        RwFrameUpdateObjects(child);

        RwFrameAddChild(root, child);
        RpAtomicSetFrame(plate, child);
        RpClumpAddAtomic(vc, plate);

        if (mirrored) {
            d.exhaust1PlateFrame2 = child;
            d.exhaust1PlateAtomic2 = plate;
        }
        else {
            d.exhaust1PlateFrame = child;
            d.exhaust1PlateAtomic = plate;
        }
        d.exhaust1PlateClump = v->m_pRwClump;
    }

    // The model loader flattens the native damage parts. Lamp anchors are
    // authored under the chassis and restored once the vehicle clump exists.
    static void AttachAuthoredLampParts(RpClump* clump) {
        if (!clump) return;
        struct Part { const char* anchor; const char* name; RwFrame* parked; RwFrame* live; };
        Part parts[] = {
            { "lamp_wlf", "wing_lf_dummy" }, { "lamp_wrf", "wing_rf_dummy" },
            { "lamp_bfront", "bump_front_dummy" }, { "lamp_brear", "bump_rear_dummy" },
            { "lamp_boot", "boot_dummy" },
        };
        auto scan = [&](auto&& self, RwFrame* frame) -> void {
            const char* name = GetFrameNodeName(frame);
            if (name) {
                for (auto& part : parts) {
                    if (std::strcmp(name, part.anchor) == 0) part.parked = frame;
                    if (std::strcmp(name, part.name) == 0) part.live = frame;
                }
            }
            for (auto child = frame->child; child; child = child->next) self(self, child);
        };
        if (auto root = RpClumpGetFrame(clump)) scan(scan, root);
        for (const auto& part : parts) {
            if (!part.parked || !part.live || !RwFrameGetParent(part.parked) ||
                RwFrameGetParent(part.parked) == part.live) continue;
            RwFrameRemoveChild(part.parked);
            RwMatrixSetIdentity(RwFrameGetMatrix(part.parked));
            RwFrameAddChild(part.live, part.parked);
            RwFrameUpdateObjects(part.parked);
        }
    }

    static void CollectVehicleLightData(CVehicle* v, VehicleLightData& d) {
        const bool preserveControls=d.lightsInitialized && d.initializedRwClump==v->m_pRwClump &&
            d.initializedModelIndex==v->m_nModelIndex;
        // Tuning can recollect an existing clump: release emitters before
        // clearing their saved pointers, including the second exhaust.
        DestroyExhaustPlate(d,v->m_pRwClump);
        d.privateLightGeometry.clear();
        vehmaterial::Scope materialScope(d.privateLightGeometry);
        mvlclient::Prepare(v);
        AttachAuthoredLampParts(v->m_pRwClump);
        d.lightsInitialized = false;
        d.initializedRwClump = nullptr;
        d.initializedModelIndex = -1;

        bool texSwitch = false;
        int txdSlot = ResolveVehicleLightsTxdSlot(v, texSwitch);
        d.texSwitchEnabled = texSwitch;
        d.mvlTxdSlot = txdSlot;

        d.headlightsL.clear(); d.headlightsR.clear();
        d.taillightsL.clear(); d.taillightsR.clear();
        d.taillights2L.clear(); d.taillights2M.clear(); d.taillights2R.clear();
        d.brakesL.clear(); d.brakesM.clear(); d.brakesR.clear();
        d.reversingL.clear(); d.reversingR.clear();
        d.indicatorsLF.clear(); d.indicatorsRF.clear(); d.indicatorsLR.clear(); d.indicatorsRR.clear();
        d.carplates.clear();
        d.boundAnchors.clear();
        d.boundBySuffix.clear();
        d.foglightsL.clear();
        d.foglightsR.clear();
        d.foglights.clear();
        d.partStateGroups.clear();
        d.okDamControlled.clear();
        d.sirenGroups.clear();
        d.hasSiren = false;
        d.engineOnFrames.clear();
        d.taxiLightFrames.clear();

        d.dHeadlights = nullptr;
        d.dHeadlights1 = nullptr;
        d.dBrakelights = nullptr;
        d.dBrakelightsM = nullptr;
        d.dReversing = nullptr;
        d.dTaillights = nullptr;
        d.dTaillights1 = nullptr;
        d.dHeadlights2 = nullptr;
        d.dTaillights2 = nullptr;
        d.dIndicatorsF = nullptr;
        d.dIndicatorsR = nullptr;
        d.indicatorsFList.clear();
        d.indicatorsRList.clear();
        d.dFoglights = nullptr;
        d.dExhaust = nullptr;

        d.cachedHeadlightsLocalPos = CVector(0.0f, 0.0f, 0.0f);
        d.cachedTaillightsLocalPos = CVector(0.0f, 0.0f, 0.0f);
        d.cachedHeadlightsLocalFwd = CVector(0.0f, 1.0f, 0.0f);
        d.hasHeadlightsCache = false;
        d.hasTaillightsCache = false;
        d.vanillaHeadlightLocalPos = CVector(0.0f, 0.0f, 0.0f);
        d.vanillaTaillightLocalPos = CVector(0.0f, 0.0f, 0.0f);
        d.hasVanillaHeadlightPos = false;
        d.hasVanillaTaillightPos = false;
        d.vanillaExhaustLocalPos = CVector(0.0f, 0.0f, 0.0f);
        d.hasVanillaExhaustPos = false;
        d.dExhaust1 = nullptr;
        d.cachedExhaust1LocalPos = CVector(0.0f, 0.0f, 0.0f);
        d.hasExhaust1Pos = false;
        d.exhaust1PlateFrame = nullptr;
        d.exhaust1PlateAtomic = nullptr;
        d.exhaust1PlateFrame2 = nullptr;
        d.exhaust1PlateAtomic2 = nullptr;
        d.exhaust1PlateClump = nullptr;
        d.dExhaust2 = nullptr;
        d.cachedExhaust2LocalPos = CVector(0.0f, 0.0f, 0.0f);
        d.hasExhaust2Pos = false;
        d.exhaust2PlateFrame = nullptr;
        d.exhaust2PlateAtomic = nullptr;
        d.exhaust2PlateFrame2 = nullptr;
        d.exhaust2PlateAtomic2 = nullptr;
        d.exhaust2PlateClump = nullptr;

        CollectAllFramesWithAnyBase(v, kMeshHeadlightLNames, d.headlightsL, d);
        CollectAllFramesWithAnyBase(v, kMeshHeadlightRNames, d.headlightsR, d);
        CollectAllFramesWithAnyBase(v, kMeshTaillightLNames, d.taillightsL, d);
        CollectAllFramesWithAnyBase(v, kMeshTaillightRNames, d.taillightsR, d);
        CollectAllFramesWithAnyBase(v, kMeshTaillight2LNames, d.taillights2L, d);
        CollectAllFramesWithAnyBase(v, kMeshTaillight2MNames, d.taillights2M, d);
        CollectAllFramesWithAnyBase(v, kMeshTaillight2RNames, d.taillights2R, d);
        CollectAllFramesWithAnyBase(v, kMeshBrakeLNames, d.brakesL, d);
        CollectAllFramesWithAnyBase(v, kMeshBrakeMNames, d.brakesM, d);
        CollectAllFramesWithAnyBase(v, kMeshBrakeRNames, d.brakesR, d);
        CollectAllFramesWithAnyBase(v, kMeshReversingLNames, d.reversingL, d);
        CollectAllFramesWithAnyBase(v, kMeshReversingRNames, d.reversingR, d);
        CollectAllFramesWithAnyBase(v, kMeshIndicatorLFNames, d.indicatorsLF, d);
        CollectAllFramesWithAnyBase(v, kMeshIndicatorRFNames, d.indicatorsRF, d);
        CollectAllFramesWithAnyBase(v, kMeshIndicatorLRNames, d.indicatorsLR, d);
        CollectAllFramesWithAnyBase(v, kMeshIndicatorRRNames, d.indicatorsRR, d);
        CollectAllFramesWithAnyBase(v, kMeshCarplateNames, d.carplates, d);
        CollectAllFramesWithAnyBase(v, kMeshFoglightLNames, d.foglightsL, d);
        CollectAllFramesWithAnyBase(v, kMeshFoglightRNames, d.foglightsR, d);
        CollectAllFramesWithAnyBase(v, kMeshFoglightNames, d.foglights, d);

        d.indicatorPositionsLF.clear();
        CollectAllFramesWithAnyBase(v, kDummyIndicatorsLFNames, d.indicatorPositionsLF, d);
        d.indicatorPositionsRF.clear();
        CollectAllFramesWithAnyBase(v, kDummyIndicatorsRFNames, d.indicatorPositionsRF, d);
        d.indicatorPositionsLR.clear();
        CollectAllFramesWithAnyBase(v, kDummyIndicatorsLRNames, d.indicatorPositionsLR, d);
        d.indicatorPositionsRR.clear();
        CollectAllFramesWithAnyBase(v, kDummyIndicatorsRRNames, d.indicatorPositionsRR, d);
        d.headlightPositions.clear(); d.headlight1Positions.clear(); d.headlight2Positions.clear();
        CollectAllFramesWithAnyBase(v, kDummyHeadlightsNames, d.headlightPositions, d);
        CollectAllFramesWithAnyBase(v, kDummyHeadlights1Names, d.headlight1Positions, d);
        CollectAllFramesWithAnyBase(v, kDummyHeadlights2Names, d.headlight2Positions, d);
        d.dHeadlights = FindDummyWithBindingAny(v, kDummyHeadlightsNames);
        d.dHeadlights1 = FindDummyWithBindingAny(v, kDummyHeadlights1Names);
        d.dBrakelights = FindDummyWithBindingAny(v, kDummyBrakelightsNames);
        d.dBrakelightsM = FindDummyWithBindingAny(v, kDummyBrakelightsMNames);
        d.dReversing = FindDummyWithBindingAny(v, kDummyReversingNames);
        d.dTaillights = FindDummyWithBindingAny(v, kDummyTaillightsNames);
        d.dTaillights1 = FindDummyWithBindingAny(v, kDummyTaillights1Names);
        d.dHeadlights2 = FindDummyWithBindingAny(v, kDummyHeadlights2Names);
        d.dTaillights2 = FindDummyWithBindingAny(v, kDummyTaillights2Names);
        d.dIndicatorsF = FindDummyWithBindingAny(v, kDummyIndicatorsFNames);
        d.dIndicatorsR = FindDummyWithBindingAny(v, kDummyIndicatorsRNames);
        // ★ 收集所有 indicators_f / indicators_r 位置 dummy(支持多个)
        d.indicatorsFList.clear();
        d.indicatorsRList.clear();
        CollectAllFramesWithAnyBase(v, kDummyIndicatorsFNames, d.indicatorsFList, d);
        CollectAllFramesWithAnyBase(v, kDummyIndicatorsRNames, d.indicatorsRList, d);
        if (!d.indicatorsFList.empty()) d.dIndicatorsF = d.indicatorsFList.front();
        if (!d.indicatorsRList.empty()) d.dIndicatorsR = d.indicatorsRList.front();
        d.dFoglights = FindDummyWithBindingAny(v, kDummyFoglightsNames);
        d.dExhaust = FindDummyWithBindingAny(v, kDummyExhaustNames);
        d.dExhaust1 = FindDummyWithBindingAny(v, kDummyExhaust1Names);
        if (d.dExhaust1) {
            // ★ 与游戏 m_avDummyPos 同语义: 沿父链变换到 clump root 空间
            //   (不用 ComputeLocalOffsetFromVehicle —— 收集时 root 矩阵可能未同步)
            d.cachedExhaust1LocalPos = ComputeLocalOffsetFromRoot(d.dExhaust1);
            d.hasExhaust1Pos = true;
        }
        d.dExhaust2 = FindDummyWithBindingAny(v, kDummyExhaust2Names);
        if (d.dExhaust2) {
            // ★ 与游戏 m_avDummyPos 同语义: 沿父链变换到 clump root 空间
            //   (不用 ComputeLocalOffsetFromVehicle —— 收集时 root 矩阵可能未同步)
            d.cachedExhaust2LocalPos = ComputeLocalOffsetFromRoot(d.dExhaust2);
            d.hasExhaust2Pos = true;
        }

        if (d.dHeadlights) {
            d.cachedHeadlightsLocalPos = ComputeLocalOffsetFromVehicle(v, d.dHeadlights);
            d.cachedHeadlightsLocalFwd = ComputeLocalForwardFromVehicle(v, d.dHeadlights);
            d.hasHeadlightsCache = true;
        }

        {
            int modelId = v->m_nModelIndex;
            CBaseModelInfo* mi = CModelInfo::GetModelInfo(modelId);
            if (mi) {
                auto* vmi = reinterpret_cast<CVehicleModelInfo*>(mi);
                CVector hlPos = vmi->m_avDummyPos[0];
                CVector tlPos = vmi->m_avDummyPos[1];

                constexpr float kEps = 1e-4f;
                if (std::abs(hlPos.x) > kEps || std::abs(hlPos.y) > kEps || std::abs(hlPos.z) > kEps) {
                    d.vanillaHeadlightLocalPos = hlPos;
                    d.hasVanillaHeadlightPos = true;
                }
                if (std::abs(tlPos.x) > kEps || std::abs(tlPos.y) > kEps || std::abs(tlPos.z) > kEps) {
                    d.vanillaTaillightLocalPos = tlPos;
                    d.hasVanillaTaillightPos = true;
                }

                // Exhaust: m_avDummyPos[4] = CAR_POS_EXHAUST (reVC eVehicleModelPosition).
                // Same caching trick as headlights: the game destroys the exhaust
                // frame at init, so the model-info position is the reliable source.
                CVector exPos = vmi->m_avDummyPos[4];
                // ★ 无 exhaust 位置 = 无尾气 quad（与原版一致：
                //   reVC Automobile.cpp/Bike.cpp 均要求 m_positions[CAR_POS_EXHAUST] 非零）。
                //   已删除旧的"用尾灯位置兜底"逻辑。
                if (std::abs(exPos.x) > kEps || std::abs(exPos.y) > kEps || std::abs(exPos.z) > kEps) {
                    d.vanillaExhaustLocalPos = exPos;
                    d.hasVanillaExhaustPos = true;
                }
            }
        }

        // ★ 尾气 emitter 板（方案B）：共享 DFF 挂载，位置 = 可见 quad 本地位置。
        //   按尾气类型决定：NO_EXHAUST → 不挂；单排气 → 只挂主板（exhaust 坐标）；
        //   DBL_EXHAUST → 主板 + 镜像板（x 取反）。★ 镜像板先挂、主板后挂：
        //   VC 的 RpClumpAddAtomic 把新 atomic 插到列表头，这样主板最终排在
        //   列表最前 —— Remix per-mesh 粒子只绑定首个实例时也保证 exhaust
        //   坐标位置的板子优先拿到粒子。
        if (d.dExhaust) {
            d.vanillaExhaustLocalPos=ComputeLocalOffsetFromRoot(d.dExhaust);
            d.hasVanillaExhaustPos=true;
        }
        DestroyExhaustPlate(d, v->m_pRwClump);
        // ★ 排气 flag 在初始化时缓存一次（此后逐帧只读缓存，
        //   避免每帧解引用 m_pHandlingData——modded 游戏 handling 可被
        //   运行时重载，旧指针悬垂会崩溃，如 fastman 日志 +0xAC1B @ uFlags）
        d.exhaustDblFlag = VehicleHasExhaustFlag(v, 0x100u);
        d.exhaustNoFlag = VehicleHasExhaustFlag(v, 0x100000u);
        if (d.hasVanillaExhaustPos) {
            // ★ 按尾气类型决定：NO_EXHAUST → 不挂；单排气 → 只挂主板（exhaust 坐标）；
            //   DBL_EXHAUST → 主板 + 镜像板（x 取反）。BikeAlwaysDouble=1 时摩托无视
            //   DBL 位（modded 运行时该位时有时无）强制双板。
            const bool dblExh = d.exhaustDblFlag
                || (vehremix::s_exhaustBikeAlwaysDouble && v->m_nVehicleClass == VEHICLE_BIKE);
            const CVector mainPos = d.vanillaExhaustLocalPos;   // 不写 offset，严格用 dummy 坐标
            // ★ 镜像板先挂、主板后挂：VC 的 RpClumpAddAtomic 把新 atomic 插到列表头，
            //   这样主板最终排在列表最前 —— Remix per-mesh 粒子只绑定首个实例时
            //   也保证 exhaust 坐标位置的板子优先拿到粒子。
            if (dblExh)
                Exhaust_AttachPlate(v, d, mainPos, true);
            Exhaust_AttachPlate(v, d, mainPos, false);
        }

        // ★ exhaust2 板：帧名 exhaust2 / exhaust2_dummy，逻辑同 exhaust
        //   （同样按 DBL_EXHAUST 挂镜像板；镜像先挂、主板后挂）
        if (d.hasExhaust1Pos) {
            const bool dblExh = d.exhaustDblFlag
                || (vehremix::s_exhaustBikeAlwaysDouble && v->m_nVehicleClass == VEHICLE_BIKE);
            const CVector pos2 = d.cachedExhaust1LocalPos;
            if (dblExh)
                Exhaust1_AttachPlate(v, d, pos2, true);
            Exhaust1_AttachPlate(v, d, pos2, false);
        }
        if (d.hasExhaust2Pos) {
            const bool dblExh = d.exhaustDblFlag
                || (vehremix::s_exhaustBikeAlwaysDouble && v->m_nVehicleClass == VEHICLE_BIKE);
            const CVector pos2 = d.cachedExhaust2LocalPos;
            if (dblExh)
                Exhaust2_AttachPlate(v, d, pos2, true);
            Exhaust2_AttachPlate(v, d, pos2, false);
        }

        if (d.hasVanillaExhaustPos || d.hasExhaust2Pos) {
            // ★ 诊断日志：一次运行即可定位 flag/位置/挂载问题
            FILE* flog = nullptr;
            PluginLogFopenS(&flog, GameLogPath("VehLightsDebug.txt"), "a");
            if (flog) {
                unsigned int hFlags = VehicleHandlingFlagsSafe(v);   // 车辆指针的实时值(游戏用这个)
                unsigned int globalFlags = 0;                        // 游戏全局数组的实时值
                int hid = -1;
                CBaseModelInfo* mi = CModelInfo::GetModelInfo(v->m_nModelIndex);
                if (mi) {
                    auto* vmi = reinterpret_cast<CVehicleModelInfo*>(mi);
                    hid = vmi->m_nHandlingId;
                    if (hid >= 0 && hid < 200)
                        globalFlags = gHandlingDataMgr.m_aVehicleHandling[hid].uFlags;
                }
                fprintf(flog,
                    "[Plate] model=%d class=%d vehFlags=0x%X globalFlags=0x%X hid=%d "
                    "dbl=%d exhPos=(%.2f,%.2f,%.2f) main=%d mirror=%d "
                    "exh2Pos=(%.2f,%.2f,%.2f) main2=%d mirror2=%d\n",
                    v->m_nModelIndex, (int)v->m_nVehicleClass,
                    hFlags, globalFlags, hid, d.exhaustDblFlag ? 1 : 0,
                    d.vanillaExhaustLocalPos.x, d.vanillaExhaustLocalPos.y, d.vanillaExhaustLocalPos.z,
                    d.exhaustPlateAtomic ? 1 : 0, d.exhaustPlateAtomic2 ? 1 : 0,
                    d.cachedExhaust2LocalPos.x, d.cachedExhaust2LocalPos.y, d.cachedExhaust2LocalPos.z,
                    d.exhaust2PlateAtomic ? 1 : 0, d.exhaust2PlateAtomic2 ? 1 : 0);
                fclose(flog);
            }
        }

        // ★ 主尾灯(5110/5111)位置源优先级:
        //   1) taillights 活帧(d.dTaillights, 含后缀变体如 taillights_brear_ok)
        //   2) 原版标记位置 m_avDummyPos[1] ("taillights" 帧被游戏销毁时保存)
        //   3) 仅当以上都缺失时, 才用 taillights1/taillights2 帧兜底
        //   修复: 有 taillights1 的载具, 主尾灯被错误画到 taillights1 位置,
        //         原版位置的 taillights 灯光反而消失。
        RwFrame* tlForCache = d.dTaillights;
        if (!tlForCache && !d.hasVanillaTaillightPos) {
            tlForCache = d.dTaillights2 ? d.dTaillights2 : d.dTaillights1;
        }
        d.taillightCacheFrame = tlForCache;
        if (tlForCache) {
            d.cachedTaillightsLocalPos = ComputeLocalOffsetFromVehicle(v, tlForCache);
            d.hasTaillightsCache = true;
        }

        if (!preserveControls) {
        d.userFrontOn = false;
        d.userFrontOff = false;
        d.userFogOn = false;
        d.userFogOff = false;
        d.blinkMode = VehicleLightData::BlinkMode::Off;
        }

        // Keep every mesh under its authored parent; do not bind by suffix.

        CollectPuplights(v, d);
        vehlight::CollectSirenLights(v, d);
        vehlight::CollectEngineOnNodes(v, d);
        vehmirror::Collect(v,d);
        d.lightsInitialized = true;
        d.initializedRwClump = v->m_pRwClump;
        d.initializedModelIndex = v->m_nModelIndex;
        d.initializedRootFrame = v->m_pRwClump
            ? reinterpret_cast<void*>(RpClumpGetFrame(reinterpret_cast<RpClump*>(v->m_pRwClump)))
            : nullptr;
    }

    static bool EnsureVehicleLightsInitialized(CVehicle* v) {
        if (!v) return false;
        if (!v->m_pHandlingData) return false;
        if (!v->m_pRwClump) return false;
        if (!vehflags::VehicleUsesLightSystemSafe(v))
            return false;

        auto& d = gData.Get(v);
        RwFrame* curRoot = reinterpret_cast<RwFrame*>(
            RpClumpGetFrame(reinterpret_cast<RpClump*>(v->m_pRwClump)));
        if (d.lightsInitialized &&
            d.initializedRwClump == v->m_pRwClump &&
            d.initializedModelIndex == v->m_nModelIndex &&
            d.initializedRootFrame == reinterpret_cast<void*>(curRoot)) {
            return true;
        }

#ifdef _DEBUG
        char buf[160];
        std::snprintf(buf, sizeof(buf),
            "[VehLightsRTX] Collect vehicle lights model=%d veh=%p\n",
            v->m_nModelIndex, static_cast<void*>(v));
        OutputDebugStringA(buf);
#endif

        CollectVehicleLightData(v, d);
        return d.lightsInitialized &&
            d.initializedRwClump == v->m_pRwClump &&
            d.initializedModelIndex == v->m_nModelIndex;
    }

    // ============================================================
    // ★ Per-frame part state application (ok/dam/missing)
    // The game only toggles the rpATOMICRENDER flag of the part's OWN
    // atomics (bump_front_ok / bump_front_dam collapsed onto the part
    // dummy at model load). Suffix-bound nodes (foglight_l_bfront_ok,
    // ...) are separate frames the game never touches, so the plugin
    // must mirror the game's damage state every frame itself.
    //
    //   part OK      -> show *_ok nodes, hide *_dam nodes
    //   part Damaged -> show *_dam nodes, hide *_ok nodes
    //   part Detached -> hide EVERYTHING bound to the part (the game
    //                    spawns the falling piece as a cloned CObject;
    //                    the original part frame never moves, so the
    //                    correct behaviour is to disappear).
    // ============================================================
    static bool NodeDamageAllows(CVehicle* v, RwFrame* node, bool mirrored=false) {
        if (!v || !v->m_pRwClump || !node) return false;
        auto root=RpClumpGetFrame(v->m_pRwClump);
        bool attached=false;
        for (auto f=node; f; f=RwFrameGetParent(f)) { if(f==root){attached=true;break;} }
        if(!attached)return false;
        for(auto f=node;f && f!=root;f=RwFrameGetParent(f)) {
            const char* raw=GetFrameNodeName(f);
            auto part=(raw && vehlight::IsComponentFrameName(raw)) ? f : vehlight::FindAncestorPart(f);
            if(!part)continue;
            auto target=part;
            if(mirrored && vehmirror::IsPairedPart(part)) {
                target=vehmirror::Opposite(v->m_pRwClump,part);
                if(!target)return false;
            }
            auto state=GetComponentDamageState(*v,target);
            if(state==VehicleComponentState::Detached)return false;
            if(raw && vehlight::HasSuffix(raw,vehlight::kState_ok) && state!=VehicleComponentState::Ok)return false;
            if(raw && vehlight::HasSuffix(raw,vehlight::kState_dam) && state!=VehicleComponentState::Damaged)return false;
        }
        return true;
    }

    // Visible bulb geometry may be offset from the frame's hinge/pivot.
    static bool MeshLightPosition(CVehicle* v,RwFrame* frame,CVector& position) {
        struct Centers { CVector sum{0.f,0.f,0.f}; unsigned count=0; } centers;
        auto visit=[&](auto&& self,RwFrame* f,int depth)->void {
            if(!f || depth>=64 || !NodeDamageAllows(v,f))return;
            RwFrameForAllObjects(f,[](RwObject* object,void* context)->RwObject* {
                if(RwObjectGetType(object)!=rpATOMIC)return object;
                auto atomic=reinterpret_cast<RpAtomic*>(object);
                if(!(RpAtomicGetFlags(atomic)&rpATOMICRENDER))return object;
                auto geometry=RpAtomicGetGeometry(atomic);
                if(!geometry || RpGeometryGetNumVertices(geometry)<=0 || RpGeometryGetNumMorphTargets(geometry)<=0)return object;
                // VC stores morphTarget at +0x5C; the SDK macro reads +0x68.
                auto morph=vehmaterial::MorphTargetsVC(geometry);
                if(!morph)return object;
                auto sphere=RpMorphTargetGetBoundingSphere(morph);
                RwV3d point;RwV3dTransformPoints(&point,&sphere->center,1,RwFrameGetLTM(RpAtomicGetFrame(atomic)));
                auto& c=*static_cast<Centers*>(context);
                c.sum.x+=point.x;c.sum.y+=point.y;c.sum.z+=point.z;++c.count;
                return object;
            },&centers);
            for(auto child=f->child;child;child=child->next)self(self,child,depth+1);
        };
        visit(visit,frame,0);
        if(!centers.count)return false;
        position={centers.sum.x/centers.count,centers.sum.y/centers.count,centers.sum.z/centers.count};
        return true;
    }

    static bool SideBoundNode(RwFrame* node) {
        return vehmirror::IsPairedPart(vehlight::FindAncestorPart(node));
    }

    static void ApplyPartStateVisibility(CVehicle* v, VehicleLightData& d) {
        if(!v)return;
        // Resolve each descendant independently, so a parent cannot revive its wrong-state child.
        auto apply=[&](auto&& self,RwFrame* f)->void {
            if(!f)return;
            bool show=NodeDamageAllows(v,f);
            RwFrameForAllObjects(f,[](RwObject* obj,void* value)->RwObject* {
                if(RwObjectGetType(obj)==rpATOMIC) {
                    auto a=reinterpret_cast<RpAtomic*>(obj);auto flags=RpAtomicGetFlags(a);
                    RpAtomicSetFlags(a,*static_cast<bool*>(value)?flags|rpATOMICRENDER:flags&~rpATOMICRENDER);
                }
                return obj;
            },&show);
            for(auto child=f->child;child;child=child->next)self(self,child);
        };
        for(auto& anchor:d.boundAnchors)if(anchor.light)apply(apply,anchor.light);
    }

    // ★ 车灯部件绑定在载具部件上时, 判断该侧灯光是否应绘制(左右独立)。
    //   按该侧灯网格的 _ok/_dam 变体数量决定:
    //     - 只有 _ok(或只有部件后缀, 当 _ok 处理): 部件损坏(dam)或掉落 → 灭灯
    //     - _ok/_dam 都有: 仅当部件掉落(Detached) → 灭灯
    //   未绑定任何部件 → 不约束(照常绘制)。
    // Plate lights follow the renderable branch, not just its frame position.
    static bool CarplateFrameAllowsLight(CVehicle* v, RwFrame* plate) {
        if (!v || !v->m_pRwClump || !plate) return false;
        RwFrame* root=RpClumpGetFrame(v->m_pRwClump);
        RwFrame* chain[64]; unsigned count=0;
        for (RwFrame* f=plate; f && count<64; f=RwFrameGetParent(f)) {
            chain[count++]=f;
            if (f==root) break;
        }
        if (!count || chain[count-1]!=root) return false;
        for (unsigned i=0; i<count; ++i) {
            RwFrame* f=chain[i];
            RwFrame* part=vehlight::FindBoundPartForDummy(v,f);
            if (part) {
                const auto state=GetComponentDamageState(*v,part);
                if (state==VehicleComponentState::Detached) return false;
                const char* name=GetFrameNodeName(f);
                const auto suffix=name ? vehlight::ExtractStateSuffix(name) : std::string_view{};
                if (suffix==vehlight::kState_ok && state!=VehicleComponentState::Ok) return false;
                if (suffix==vehlight::kState_dam && state!=VehicleComponentState::Damaged) return false;
            }
            struct Visibility { bool hasAtomic=false, renderable=false; } visibility;
            RwFrameForAllObjects(f, [](RwObject* object,void* data)->RwObject* {
                if (RwObjectGetType(object)==rpATOMIC) {
                    auto& status=*static_cast<Visibility*>(data);
                    status.hasAtomic=true;
                    status.renderable |= (RpAtomicGetFlags(reinterpret_cast<RpAtomic*>(object)) & rpATOMICRENDER)!=0;
                }
                return object;
            }, &visibility);
            if (visibility.hasAtomic && !visibility.renderable) return false;
        }
        return true;
    }

    static bool IsLightAllowedByPartState(CVehicle* v, const std::vector<RwFrame*>& nodes) {
        if(nodes.empty())return true;
        for(auto f:nodes)if(NodeDamageAllows(v,f))return true;
        return false;
    }

    // ★ siren 灯光随部件状态: 节点子树绑定到的部件(收集时缓存),
    //   部件掉落必灭; 损坏时仅当子树存在 _dam 变体才保留灯光
    static bool SirenPartStateAllows(CVehicle* v, const SirenLightNode& node) {
        if (!v) return true;
        for (const auto& b : node.bindings) {
            if (!b.part) continue;
            switch (GetComponentDamageState(*v, b.part)) {
            case VehicleComponentState::Detached:
                return false;
            case VehicleComponentState::Damaged:
                if (!b.hasDam) return false;
                break;
            default:
                break;
            }
        }
        return true;
    }

    // ============================================================
    // ★ 禁用游戏原生 CPointLights —— 载具夜晚会在"车辆位置"(原点)
    //   自动生成 point light, Remix 会把它提取成多余的 RTX 灯。
    //   地址与 plugin-sdk(game_vc/CPointLights.cpp)一致:
    //     GenerateLightsAffectingObject = 0x567440
    //     RenderFogEffect = 0x566640
    // ⚠ 切勿 PatchJump 0x567700 (AddLight): RTXLights_RemixPlus 用 MinHook
    //   在此挂钩收集 pointlight, 直接覆盖函数头会抹掉对方的 hook。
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

    static bool s_pointLightPatched = false;
    static void InstallPointLightPatch() {
        if (s_pointLightPatched) return;
        // 首帧检查内存可写, 失败则下一帧重试(与 corona hook 相同策略)
        DWORD oldProt;
        if (!VirtualProtect((void*)0x567440, 5, PAGE_EXECUTE_READWRITE, &oldProt))
            return;
        s_pointLightPatched = true;
        PatchJump(0x567440, (void*)&StubGen);
        PatchJump(0x566640, (void*)&StubFog);
        VirtualProtect((void*)0x567440, 5, oldProt, &oldProt);
    }
}

// 车辆销毁：游戏释放车辆时已连带销毁 clump（含板 atomic/frame），
// 这里只清指针避免访问已释放内存。
VehicleLightData::~VehicleLightData() {
    exhaustPlateFrame = nullptr;
    exhaustPlateAtomic = nullptr;
    exhaustPlateFrame2 = nullptr;
    exhaustPlateAtomic2 = nullptr;
    exhaustPlateClump = nullptr;
    exhaust1PlateFrame = nullptr;
    exhaust1PlateAtomic = nullptr;
    exhaust1PlateFrame2 = nullptr;
    exhaust1PlateAtomic2 = nullptr;
    exhaust1PlateClump = nullptr;
    exhaust2PlateFrame = nullptr;
    exhaust2PlateAtomic = nullptr;
    exhaust2PlateFrame2 = nullptr;
    exhaust2PlateAtomic2 = nullptr;
    exhaust2PlateClump = nullptr;
}

// ============================================================
// Flamethrower emitter
//
// 仿照原版喷火器逻辑 (reVC)：
//   起点(muzzle) = 玩家右手骨骼 PED_HANDR(BONE tag 24) 的世界矩阵
//                  × weapon.dat 的 m_vecFireOffset (1.30, 0.0, 0.56)
//   方向         = 瞄准方向（第三人称鼠标瞄准 = 相机 Front）
// 开火时：flamethrower_quad.dff 板画在枪口（材质 emitter 由用户在
// RTX Remix 编辑器里手动设置）。手动 Im3D quad 已移除——它生成的
// 网格哈希不稳定，无法命中 Toolkit per-mesh 粒子配置。
// ============================================================
static RwTexture* g_flameTex = nullptr;
static bool g_flameTexLoaded = false, g_flameTexFailed = false;

// 用 WIC 解码 PNG → RwRaster → RwTexture
static RwTexture* Flame_LoadPngTexture(const char* path) {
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
                // ★ 计算 rtx_smoke.png 的 Remix 纹理哈希（XXH3-64，与 fork
                //   d3d9_common_texture.cpp 的上传缓冲哈希一致）。
                //   两种字节序都算：RGBA=写入 raster 的顺序, BGRA=WIC 原始顺序。
                //   把正确的那一个加进 rtx.conf 的 rtx.particleEmitterTextures。
                if (strstr(path, "rtx_smoke.png")) {
                    std::vector<uint8_t> rgba((size_t)w * h * 4);
                    for (size_t i = 0; i < (size_t)w * h; i++) {
                        rgba[i * 4 + 0] = buf[i * 4 + 2];
                        rgba[i * 4 + 1] = buf[i * 4 + 1];
                        rgba[i * 4 + 2] = buf[i * 4 + 0];
                        rgba[i * 4 + 3] = buf[i * 4 + 3];
                    }
                    XXH64_hash_t hRGBA = XXH3_64bits(rgba.data(), rgba.size());
                    XXH64_hash_t hBGRA = XXH3_64bits(buf.data(), buf.size());
                    FILE* flog = nullptr;
                    PluginLogFopenS(&flog, GameLogPath("VehLightsDebug.txt"), "a");
                    if (flog) {
                        fprintf(flog, "[VehLightsRTX] %s w=%u h=%u hashRGBA=0x%016llX hashBGRA=0x%016llX\n",
                            path, w, h, (unsigned long long)hRGBA, (unsigned long long)hBGRA);
                        fclose(flog);
                    }
                    OutputDebugStringA("[VehLightsRTX] exhaust texture hash logged");
                }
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

// 优先 RTXTextures\rtx_flame5.png，失败回退 particle.txd 的 flame5
static bool Flame_LoadTex() {
    if (g_flameTexLoaded) return g_flameTex != nullptr;
    if (g_flameTexFailed) return false;

    g_flameTex = Flame_LoadPngTexture("VCRTXRemix\\Textures\\rtx_flame5.png");
    if (!g_flameTex) {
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
                g_flameTex = RwTextureRead("flame5", nullptr);   // 原版火球贴图
                RwTexDictionarySetCurrent(prev);
            }
        }
    }

    g_flameTexLoaded = true;
    if (!g_flameTex) g_flameTexFailed = true;
    return g_flameTex != nullptr;
}

// 玩家右手骨骼(PED_HANDR → BONE_r_hand=24) 世界矩阵 × 枪口偏移(1.30, 0, 0.56)
// 同时取出该骨骼世界矩阵的 right/up —— 它们组成垂直于枪口(骨骼 forward)的平面，
// quad 钉在这个平面上，随手持动作旋转，不随相机旋转。
// 骨骼拿不到时回退：玩家位置上方 1.2 米（right/up 用玩家的）
static RpAtomic* Flame_FirstAtomicCB(RpAtomic* atomic, void* data) {
    *(RpAtomic**)data = atomic;
    return nullptr;   // 取第一个即停止
}
static bool Flame_GetMuzzle(CVector& out, CVector& outR, CVector& outU, CVector& outA) {
    CPed* player = FindPlayerPed();
    if (!player) return false;
    RwObject* obj = player->m_pRwObject;
    if (!obj || obj->type != rpCLUMP) return false;
    RpAtomic* atomic = nullptr;
    RpClumpForAllAtomics((RpClump*)obj, Flame_FirstAtomicCB, &atomic);
    if (!atomic) return false;
    RpHAnimHierarchy* hier = RpSkinAtomicGetHAnimHierarchy(atomic);
    if (!hier) return false;
    int idx = RpHAnimIDGetIndex(hier, 24);   // BONE_r_hand
    if (idx < 0) return false;
    RwMatrix* mats = RpHAnimHierarchyGetMatrixArray(hier);
    // 垂直于枪口的平面 = 手骨矩阵的 right × up
    outR = CVector(mats[idx].right.x, mats[idx].right.y, mats[idx].right.z);
    outU = CVector(mats[idx].up.x,    mats[idx].up.y,    mats[idx].up.z);
    outA = CVector(mats[idx].at.x,    mats[idx].at.y,    mats[idx].at.z);
    RwV3d off = { 1.30f, 0.0f, 0.56f }, p;
    RwV3dTransformPoints(&p, &off, 1, &mats[idx]);
    out = CVector(p.x, p.y, p.z);
    return true;
}

// Classic Axis owns the third-person camera while the player holds the aim
// button.  Rebuild the crosshair ray from that camera directly instead of
// calling the game's helper: Classic Axis patches that helper and also
// temporarily changes the camera mode during FireAreaEffect, so its result
// is not stable at the point where this emitter is rendered.
static bool Flame_GetAimDirection(CVector& out) {
    const CCam& cam = TheCamera.m_asCams[TheCamera.m_nActiveCam];
    const float frontLen = sqrtf(cam.m_vecFront.x * cam.m_vecFront.x
                                + cam.m_vecFront.y * cam.m_vecFront.y
                                + cam.m_vecFront.z * cam.m_vecFront.z);
    if (frontLen < 1.0e-4f)
        return false;

    const float fov = CDraw::ms_fFOV;
    const float aspect = CDraw::ms_fAspectRatio;
    if (!(fov > 1.0f && fov < 179.0f))
        return false;

    // This is the same projection used by ClassicAxis' replacement for
    // Find3rdPersonCamTargetVector (Main.cpp, VC path).  The camera front
    // contains the actual mouse pitch; the hair multipliers only describe the
    // fixed crosshair offset from the screen centre.
    const float halfFov = tanf(DEGTORAD(fov * 0.5f));
    const float dx = halfFov * 2.0f * (CCamera::m_f3rdPersonCHairMultX - 0.5f);
    const float dy = halfFov * 2.0f * (0.5f - CCamera::m_f3rdPersonCHairMultY)
                   / ((aspect > 0.1f) ? aspect : 1.0f);
    const CVector front(cam.m_vecFront.x / frontLen,
                        cam.m_vecFront.y / frontLen,
                        cam.m_vecFront.z / frontLen);
    const CVector up(cam.m_vecUp.x, cam.m_vecUp.y, cam.m_vecUp.z);
    const CVector right(front.y * up.z - front.z * up.y,
                        front.z * up.x - front.x * up.z,
                        front.x * up.y - front.y * up.x);
    CVector dir(front.x + up.x * dy + right.x * dx,
                front.y + up.y * dy + right.y * dx,
                front.z + up.z * dy + right.z * dx);
    const float len = sqrtf(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
    if (len < 1.0e-4f)
        return false;
    out = CVector(dir.x / len, dir.y / len, dir.z / len);
    return true;
}
// 由"喷射方向"重建 emitter 基。粒子沿实例法线（mesh +Z）喷出，所以法线必须直接来自
// 瞄准方向，而不是手骨叉乘（抬头时右手骨叉乘会退化成水平方向）。up 取手骨 up 轴在
// 法平面上的投影（保持平视时的贴图滚转），right = up x at。平视时该基与旧的
// (right=手骨 up, up=手骨 right) 完全等价，所以平视外观/行为不变。
static void Flame_BuildJetBasis(const CVector& aim, int emitSign, const CVector& upRef,
                                CVector& outRight, CVector& outUp) {
    const float s = (emitSign < 0) ? -1.0f : 1.0f;
    const CVector at(aim.x * s, aim.y * s, aim.z * s);
    CVector up = upRef;
    float d = up.x * at.x + up.y * at.y + up.z * at.z;
    up.x -= at.x * d; up.y -= at.y * d; up.z -= at.z * d;
    float ul = sqrtf(up.x * up.x + up.y * up.y + up.z * up.z);
    if (ul < 1.0e-3f) {
        // 手骨轴与喷射方向平行（垂直朝天时常见）：退到世界 Z，再退到世界 Y。
        const CVector fallback[2] = { CVector(0.0f, 0.0f, 1.0f), CVector(0.0f, 1.0f, 0.0f) };
        for (int i = 0; i < 2 && ul < 1.0e-3f; ++i) {
            up = fallback[i];
            d = up.x * at.x + up.y * at.y + up.z * at.z;
            up.x -= at.x * d; up.y -= at.y * d; up.z -= at.z * d;
            ul = sqrtf(up.x * up.x + up.y * up.y + up.z * up.z);
        }
    }
    if (ul > 1.0e-6f) { up.x /= ul; up.y /= ul; up.z /= ul; }
    outUp = up;
    outRight = CVector(up.y * at.z - up.z * at.y,
                       up.z * at.x - up.x * at.z,
                       up.x * at.y - up.y * at.x);
}

// ============================================================
// ★ 喷火器 emitter 板（方案B，与 exhaust_quad.dff 相同思路）
//   共享 flamethrower_quad.dff 克隆为独立 atomic（不挂进玩家 clump！
//   —— VC 的 RpClumpAddAtomic 会把新 atomic 插到列表头，而游戏开火时
//   的武器定位代码只取"第一个 atomic 的 skin hierarchy"来算
//   RpHAnimIDGetIndex(hier, BONE_r_hand=24)，板子没有 skin → hier=NULL
//   → 游戏崩溃。所以板子用独立 frame + 我们在 drawingEvent 里自己
//   RpAtomicRender 渲染，和手动 quad 同一渲染时机）。
//   摆放逐帧用与手动 quad 完全相同的逻辑（Flame_GetMuzzle 的枪口位置
//   + 手骨 right/up 平面，轴序与手动 quad 逻辑一致：宽度轴=手骨 up、
//   高度轴=手骨 right）：几何固定 → 网格哈希稳定 → Remix Toolkit
//   per-mesh 粒子配置可命中，粒子继承板材质贴图（与手动 quad 相同的
//   rtx_flame5.png）。尺寸 = dff 固定 0.3m×0.3m，逐帧按
//   MuzzleQuadSize/0.3 缩放，保持 INI 可调。
//   dff 缺失/加载失败时回退手动 quad（原逻辑）。
// ============================================================
static RpClump*  g_flamePlateSrcClump = nullptr;  // 共享 dff clump（材质换贴图）
static RwFrame*  g_flamePlateFrame = nullptr;     // 独立 frame（无父帧，矩阵=世界）
static RpAtomic* g_flamePlateAtomic = nullptr;    // 克隆板
static bool      g_flamePlateTried = false;

static RpClump* Flame_GetPlateClump() {
    if (g_flamePlateTried) return g_flamePlateSrcClump;
    g_flamePlateTried = true;
    const auto flameDff = gameroot::resolveA("VCRTXRemix\\Models\\flamethrower_quad.dff");
    RwStream* s = RwStreamOpen(rwSTREAMFILENAME, rwSTREAMREAD, flameDff.c_str());
    if (!s) return nullptr;
    RpClump* clump = nullptr;
    if (RwStreamFindChunk(s, rwID_CLUMP, nullptr, nullptr))
        clump = RpClumpStreamRead(s);
    RwStreamClose(s, nullptr);
    g_flamePlateSrcClump = clump;
    if (clump) {
        // 材质贴图统一换成火焰贴图（Flame_LoadTex 已处理
        // rtx_flame5.png 优先、particle.txd flame5 回退，与手动 quad 相同）
        Flame_LoadTex();
        RpAtomic* a = nullptr;
        RpClumpForAllAtomics(clump, Flame_FirstAtomicCB, &a);
        if (a && g_flameTex) {
            RpGeometry* geo = RpAtomicGetGeometry(a);
            if (geo)
                RpGeometryForAllMaterials(geo, [](RpMaterial* m, void*) -> RpMaterial* {
                    RpMaterialSetTexture(m, g_flameTex);
                    return m;
                }, nullptr);
        }
    }
    return clump;
}

// 首次开火时创建板：克隆 atomic + 独立 frame（不挂任何 clump/父帧）。
// 之后永久复用，只逐帧改矩阵 + 显隐。
static bool Flame_EnsurePlate() {
    if (g_flamePlateAtomic) return true;
    RpClump* src = Flame_GetPlateClump();
    if (!src) return false;
    RpAtomic* first = nullptr;
    RpClumpForAllAtomics(src, Flame_FirstAtomicCB, &first);
    if (!first) return false;
    RpAtomic* plate = RpAtomicClone(first);
    if (!plate) return false;
    RwFrame* child = RwFrameCreate();
    if (!child) { RpAtomicDestroy(plate); return false; }

    RwMatrix* cm = RwFrameGetMatrix(child);
    memset(cm, 0, sizeof(*cm));
    cm->right.x = 1.0f;
    cm->up.y = 1.0f;
    cm->at.z = 1.0f;
    RwMatrixUpdate(cm);
    RwFrameUpdateObjects(child);

    RpAtomicSetFrame(plate, child);
    RpAtomicSetFlags(plate, RpAtomicGetFlags(plate) | rpATOMICRENDER);
    g_flamePlateFrame = child;
    g_flamePlateAtomic = plate;
    return true;
}

// 板子显隐：开火才显示。隐藏时 rpATOMICRENDER 关闭 →
// Flame_RenderPlate 不画 → remix 不捕获 → Toolkit 粒子不生成
static void Flame_SetPlateVisible(bool visible) {
    if (!g_flamePlateAtomic) return;
    RwUInt32 f = RpAtomicGetFlags(g_flamePlateAtomic);
    if (visible) f |= rpATOMICRENDER;
    else f &= ~rpATOMICRENDER;
    RpAtomicSetFlags(g_flamePlateAtomic, f);
}

// 逐帧摆放板子（与手动 quad 完全一致的逻辑）：
//   pos/width/height = Flame_GetMuzzle 输出的枪口位置与手骨 up/right
//   （轴序同手动 quad：宽度轴=up、高度轴=right，法线=宽度×高度）。
//   尺寸按 MuzzleQuadSize/0.3 缩放。独立 frame 无父帧 → 矩阵即世界矩阵。
static void Flame_UpdatePlateMatrix(const CVector& pos, const CVector& w, const CVector& h) {
    if (!g_flamePlateFrame) return;
    float scl = vehremix::s_flameMuzzleQuadSize / 0.3f;
    RwMatrix* cm = RwFrameGetMatrix(g_flamePlateFrame);
    // 法线 = right x up。抬手瞄准时手骨滚转会把叉乘翻成朝下，粒子继承板法线就会往
    // 地面喷；这里按瞄准方向纠正符号（镜像宽度轴，法线随之翻转）。

    cm->right.x = w.x * scl;  cm->right.y = w.y * scl;  cm->right.z = w.z * scl;
    cm->up.x = h.x * scl;     cm->up.y = h.y * scl;     cm->up.z = h.z * scl;
    cm->at.x = cm->right.y * cm->up.z - cm->right.z * cm->up.y;
    cm->at.y = cm->right.z * cm->up.x - cm->right.x * cm->up.z;
    cm->at.z = cm->right.x * cm->up.y - cm->right.y * cm->up.x;
    cm->pos.x = pos.x;  cm->pos.y = pos.y;  cm->pos.z = pos.z;
    RwMatrixUpdate(cm);
    RwFrameUpdateObjects(g_flamePlateFrame);
}


// 渲染板（在 drawingEvent 里调用，与手动 quad 同一时机）。
// 需要世界光照渲染：板材质表面属性=1，与车辆 clump 里板子光照一致。
// 渲染时临时关闭背面剔除：双面可见，任意角度都能被 RTX Remix 捕捉。
static void Flame_RenderPlate() {
    if (!g_flamePlateAtomic) return;
    if (!(RpAtomicGetFlags(g_flamePlateAtomic) & rpATOMICRENDER)) return;
    void* oCull;
    RwRenderStateGet(rwRENDERSTATECULLMODE, &oCull);
    RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)rwCULLMODECULLNONE);
    RpAtomicRender(g_flamePlateAtomic);
    RwRenderStateSet(rwRENDERSTATECULLMODE, oCull);
}

// Load supplemental user/modder no-rain AABBs from VCRTXRemix\ExtraNoRainZones.txt
// Supports two formats (comments: #, ;, //; optional cull/end keywords ignored):
//   6 values : minX maxX minY maxY minZ maxZ   (commas or spaces; auto-ordered)
//   10-11 vals (GTA VC cull.ipl): cx cy cz x1 y1 z1 x2 y2 z2 flags [wanted]  (included when flags & 8)
struct ExtraNoRainBox {
    float minX, maxX, minY, maxY, minZ, maxZ;
};

static bool ReadExtraNoRainZones(std::vector<ExtraNoRainBox>& out, ULONGLONG& outStamp) {
    out.clear();
    outStamp = 0;
    const char* path = "VCRTXRemix\\ExtraNoRainZones.txt";
    WIN32_FILE_ATTRIBUTE_DATA attr{};
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &attr) ||
        (attr.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        return false;
    }
    const ULONGLONG mtime = (ULONGLONG(attr.ftLastWriteTime.dwHighDateTime) << 32) | attr.ftLastWriteTime.dwLowDateTime;
    const ULONGLONG fsize = (ULONGLONG(attr.nFileSizeHigh) << 32) | attr.nFileSizeLow;
    outStamp = mtime ^ (fsize * 1315423911ULL);

    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return false;
    char buf[512];
    while (fgets(buf, sizeof(buf), f)) {
        char* p = buf;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '\0' || *p == '\r' || *p == '\n' || *p == '#' || *p == ';') continue;
        if (p[0] == '/' && p[1] == '/') continue;
        // Strip inline comments and replace commas with spaces.
        for (char* q = p; *q; ++q) {
            if (*q == '#' || *q == ';' || (*q == '/' && q[1] == '/')) { *q = '\0'; break; }
            if (*q == ',') *q = ' ';
        }
        double v[12]{};
        int n = 0;
        char* cur = p;
        while (n < 12) {
            while (*cur == ' ' || *cur == '\t') ++cur;
            if (*cur == '\0' || *cur == '\r' || *cur == '\n') break;
            char* endp = nullptr;
            const double val = strtod(cur, &endp);
            if (endp == cur || !std::isfinite(val)) { n = 0; break; }
            v[n++] = val;
            cur = endp;
        }
        float x0 = 0.0f, x1 = 0.0f, y0 = 0.0f, y1 = 0.0f, z0 = 0.0f, z1 = 0.0f;
        if (n == 6) {
            x0 = float(std::min(v[0], v[1])); x1 = float(std::max(v[0], v[1]));
            y0 = float(std::min(v[2], v[3])); y1 = float(std::max(v[2], v[3]));
            z0 = float(std::min(v[4], v[5])); z1 = float(std::max(v[4], v[5]));
        } else if (n == 10 || n == 11) {
            const int flags = int(v[9]);
            if (!(flags & 8)) continue;
            x0 = float(std::min(v[3], v[6])); x1 = float(std::max(v[3], v[6]));
            y0 = float(std::min(v[4], v[7])); y1 = float(std::max(v[4], v[7]));
            z0 = float(std::min(v[5], v[8])); z1 = float(std::max(v[5], v[8]));
        } else {
            continue;
        }
        if (x0 < x1 && y0 < y1 && z0 < z1) {
            out.push_back({x0, x1, y0, y1, z0, z1});
        }
    }
    fclose(f);
    return true;
}

// VC 1.0 FindAttributesForCoors reads 16-byte attribute zones.
// Read relocated operand addresses so compatible limit-adjuster table moves survive.
static void PublishWetnessNoRainZones() {
    if (!vehremix::IsReady()) return;
    static DWORD lastCheck = 0;
    const DWORD now = GetTickCount();
    if (lastCheck && DWORD(now - lastCheck) < 1000) return;
    lastCheck = now;
    struct Zone { short minX, maxX, minY, maxY, minZ, maxZ, flags, wanted; };
    static_assert(sizeof(Zone) == 16);
    static std::string lastSent;
    const auto* countCode = reinterpret_cast<const unsigned char*>(0x57E5B4);
    const auto* zoneCode = reinterpret_cast<const unsigned char*>(0x57E5C3);
    if (countCode[0] != 0x83 || countCode[1] != 0x3D ||
        zoneCode[0] != 0x0F || zoneCode[1] != 0xBF || zoneCode[2] != 0x85) {
        return;
    }
    const int count = **reinterpret_cast<const int* const*>(countCode + 2);
    const Zone* zones = *reinterpret_cast<const Zone* const*>(zoneCode + 3);
    if (count < 0 || count > 4096 || !zones) return;

    // Check supplemental file mtime cheaply so edits hot-reload without periodic CPU spikes.
    ULONGLONG curExtraStamp = 0;
    {
        WIN32_FILE_ATTRIBUTE_DATA attr{};
        if (GetFileAttributesExA("VCRTXRemix\\ExtraNoRainZones.txt", GetFileExInfoStandard, &attr) &&
            !(attr.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            const ULONGLONG mtime = (ULONGLONG(attr.ftLastWriteTime.dwHighDateTime) << 32) | attr.ftLastWriteTime.dwLowDateTime;
            const ULONGLONG fsize = (ULONGLONG(attr.nFileSizeHigh) << 32) | attr.nFileSizeLow;
            curExtraStamp = mtime ^ (fsize * 1315423911ULL);
        }
    }

    // The zone table is static for a map and its address only changes when the
    // game reloads the table. Rebuilding a 565-row wire string every second was
    // a periodic CPU and allocator spike, especially visible while rain was
    // active. Recheck occasionally for streaming/map changes, otherwise keep the
    // already published value.
    static const Zone* lastZones = nullptr;
    static int lastCount = -1;
    static ULONGLONG lastExtraStamp = ~0ULL;
    static DWORD lastScan = 0;
    if (zones == lastZones && count == lastCount && curExtraStamp == lastExtraStamp && DWORD(now - lastScan) < 15000)
        return;
    lastZones = zones;
    lastCount = count;
    lastExtraStamp = curExtraStamp;
    lastScan = now;

    unsigned int gameIncluded = 0;
    unsigned int extraIncluded = 0;
    std::string records;
    for (int i = 0; i < count && (gameIncluded + extraIncluded) < 4096; ++i) {
        const auto& z = zones[i];
        if (!(z.flags & 8) || z.minX >= z.maxX || z.minY >= z.maxY || z.minZ >= z.maxZ) continue;
        char line[128];
        sprintf_s(line, " %d %d %d %d %d %d", z.minX, z.maxX, z.minY, z.maxY, z.minZ, z.maxZ);
        records += line;
        ++gameIncluded;
    }

    std::vector<ExtraNoRainBox> extraBoxes;
    ULONGLONG parsedStamp = 0;
    if (ReadExtraNoRainZones(extraBoxes, parsedStamp)) {
        for (const auto& b : extraBoxes) {
            if ((gameIncluded + extraIncluded) >= 4096) break;
            char line[160];
            sprintf_s(line, " %.3f %.3f %.3f %.3f %.3f %.3f", b.minX, b.maxX, b.minY, b.maxY, b.minZ, b.maxZ);
            records += line;
            ++extraIncluded;
        }
    }

    const unsigned int included = gameIncluded + extraIncluded;
    const std::string wire = "1 " + std::to_string(included) + records;
    static RemixQueuedFrameState s_norainChannel;
    if (wire != lastSent && vehremix::s_iface.SetGameValue &&
        vehremix::ApiSucceeded(s_norainChannel.Send(vehremix::s_iface, "__wetness.norain_zones_v1", wire.c_str(), "__vc.queuedGameValues.version"))) {
        lastSent = wire;
        char message[160];
        sprintf_s(message, "[VehLightsRTX] Published %u wetness no-rain zones (%u game + %u extra)\n", included, gameIncluded, extraIncluded);
        OutputDebugStringA(message);
        if (FILE* log = modulelog::open<modulelog::Environment>("WetnessZones.log", "a")) {
            fputs(message, log);
            fclose(log);
        }
    }
}

// Physics integrates move speed with a timestep scaled by 50, not seconds.
static void PublishLensRainMotion() {
    static unsigned long long motionSequence = 0;
    static DWORD lastSentTick = 0;
    static bool hasPublished = false;
    static CVector lastVelocity(0.0f, 0.0f, 0.0f);
    CVector velocity(0.0f, 0.0f, 0.0f);
    auto* player = FindPlayerPed();
    if (player && !CTimer::m_UserPause && !CTimer::m_CodePause) {
        const CPhysical* physical = player;
        if (player->m_bInVehicle && player->m_pVehicle) {
            physical = player->m_pVehicle;
        }
        velocity = physical->m_vecMoveSpeed * 50.0f;
        const float speedSquared = velocity.x * velocity.x + velocity.y * velocity.y + velocity.z * velocity.z;
        if (!std::isfinite(speedSquared) || speedSquared > 120.0f * 120.0f) {
            velocity = CVector(0.0f, 0.0f, 0.0f);
        }
    }
    const DWORD now = GetTickCount();
    const bool unchanged = velocity.x == lastVelocity.x && velocity.y == lastVelocity.y && velocity.z == lastVelocity.z;
    const bool stationary = velocity.x == 0.0f && velocity.y == 0.0f && velocity.z == 0.0f;
    // Runtime treats a repeated token as fresh for 500 ms. After that it uses zero
    // velocity, so unchanged nonzero motion needs a heartbeat.
    constexpr DWORD heartbeatMs = 250;
    if (hasPublished && unchanged && (stationary || now - lastSentTick < heartbeatMs)) return;

    char packet[160];
    sprintf_s(packet, "1 %llu %.6f %.6f %.6f", ++motionSequence, velocity.x, velocity.y, velocity.z);
    static RemixQueuedFrameState channel;
    hasPublished = vehremix::s_iface.SetGameValue
        && vehremix::ApiSucceeded(channel.Send(vehremix::s_iface, "__lensRain.motion_v1", packet));
    if (hasPublished) {
        lastSentTick = now;
        lastVelocity = velocity;
    }
}

// Runtime owns rain particles; publish game conditions and physical motion.
static void RuntimePrecipitation_Update() {
    if (!corebench::enabled(corebench::PrecipitationBridge)) return;
    PublishWetnessNoRainZones();
    if (!vehremix::IsReady()) return;
    PublishLensRainMotion();
    const int oldWeather = CWeather::OldWeatherType;
    const int newWeather = CWeather::NewWeatherType;
    const bool oldRain = oldWeather == 2 || oldWeather == 5;
    const bool newRain = newWeather == 2 || newWeather == 5;
    const int rainEnding = oldRain && !newRain && newWeather >= 0 ? 1 : 0;
    static int lastRainEnding = -1;
    static RemixQueuedFrameState s_rainEndingChannel;
    if (lastRainEnding != rainEnding && vehremix::s_iface.SetGameValue &&
        vehremix::ApiSucceeded(s_rainEndingChannel.Send(vehremix::s_iface, "__wetness.rain_ending", rainEnding ? "1" : "0", "__vc.queuedGameValues.version"))) {
        lastRainEnding = rainEnding;
    }
}
// ============================================================
// 载具爆炸特效替换（Explosion Replacer）
//
//  思路：屏蔽原版爆炸相关的一切绘制（喷射粒子 / 爆炸粒子 / 爆炸
//  corona），然后用我们自己的 billboard quad 重做火球 + 烟雾，
//  运动逻辑模仿原版 particle（随机初速、尺寸随时间变化、alpha 渐隐），
//  贴图由 RTX Remix 后期做 UV 动画：
//      RTXTextures\rtx_explo01.png  爆炸火球（加色混合）
//      RTXTextures\rtx_smoke5.png   爆炸烟雾（普通 alpha 混合）
//
//  Hook 点（VC 1.0）：
//      CParticle::AddJetExplosion      0x5604F0  触发检测 + 屏蔽原版喷射粒子
//      CParticle::AddParticle(带色版)  0x563CC0  屏蔽原版爆炸/烟雾粒子
//      CCoronas::RegisterCorona(贴图)  0x542490  屏蔽 coronastar/coronaringa
//      CCoronas::RegisterCorona(type)  0x5427A0  同上（防御性，已有 hook）
//  贴图：
//      RTXTextures\rtx_explo01.png  爆炸火球（唯一 1 个，爆炸坐标，小→大，加色）
//      RTXTextures\rtx_explo02.png  蘑菇云（唯一 1 个，爆炸坐标，小→大，加色）
//      RTXTextures\rtx_smoke5.png   爆炸烟雾（爆炸后 0.7~1.2s 才出现，多块，alpha）
//  所有 quad 生命周期 <= 2000ms（sheet fps 18/16 → ~2s 播完整动画，不循环）
// ============================================================
class CParticle;

static const uintptr_t ADDR_ADDJETEXPLOSION = 0x5604F0;
static const uintptr_t ADDR_ADDPARTICLE     = 0x563CC0;
static const uintptr_t REGISTER_CORONA_TEX_ADDR = 0x542490;

static bool g_explosionEnabled = true;

enum ExplosionQuadKind { EXQ_FIRE, EXQ_SMOKE };

struct ExplosionQuad {
    CVector pos, vel;
    int kind;                     // EXQ_FIRE / EXQ_SMOKE（决定物理：烟雾有上升加速度）
    int texSlot;                  // 0=rtx_explo01 火球 1=rtx_explo02 蘑菇云 2=rtx_smoke5 烟雾
    unsigned int birthMs;         // 出生时间（含未来延迟：烟雾爆炸后才出现）
    unsigned int lifeMs;
    float sizeStart, sizeEnd;
    float sizePow;                // 尺寸曲线：1.0=线性，<1=先快后慢（生长先猛后缓）
    float alphaHold;              // alpha 保持全值的时间比例（0=从出生就线性渐隐）
    unsigned char r0, g0, b0, a0; // 起始颜色
    unsigned char r1, g1, b1, a1; // 结束颜色
    float rot, rotSpeed;
};

struct ActiveExplosion {
    CVector pos;
    unsigned int startMs;
    unsigned int lastJetMs;       // 去重用
};

static std::vector<ActiveExplosion> g_activeExplosions;
static std::vector<ExplosionQuad>   g_explosionQuads;
static unsigned int g_exploLastDrawMs = 0;

// ---------- 贴图（复用现有 WIC PNG 加载器 Flame_LoadPngTexture） ----------
static RwTexture* g_exploTex = nullptr;    // rtx_explo01.png 火球（闪光/碎片）
static RwTexture* g_explo2Tex = nullptr;   // rtx_explo02.png 主火球
static RwTexture* g_smokeTex = nullptr;    // rtx_smoke5.png 烟雾
static bool g_exploTexTried = false;
static bool g_explo2TexTried = false;
static bool g_smokeTexTried = false;

static RwTexture* Explosion_GetTex(const char* path, RwTexture*& slot, bool& tried) {
    if (!tried) { tried = true; slot = Flame_LoadPngTexture(path); }
    return slot;
}

// ---------- 工具 ----------
static float Explosion_RandRange(float lo, float hi) {
    return lo + (hi - lo) * ((float)rand() / (float)RAND_MAX);
}
static float Explosion_DistSqr(const CVector& a, const CVector& b) {
    float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return dx * dx + dy * dy + dz * dz;
}
static bool Explosion_IsVehParticleType(int type) {
    // PARTICLE_EXPLOSION_MEDIUM(42) LARGE(43) MFAST(44) LFAST(45) ENGINE_SMOKE2(58)
    return type == 42 || type == 43 || type == 44 || type == 45 || type == 58;
}
static bool Explosion_NearActive(const CVector& p, float r) {
    if (!g_explosionEnabled) return false;
    if (gtavexplosions::IsNearActiveBlast(p, r)) return true;
    float rsq = r * r;
    int now = CTimer::m_snTimeInMilliseconds;
    for (size_t i = 0; i < g_activeExplosions.size(); i++) {
        ActiveExplosion& e = g_activeExplosions[i];
        if (now - (int)e.startMs > 4250) continue; // 已过期，安全跳过
        if (Explosion_DistSqr(p, e.pos) < rsq)
            return true;
    }
    return false;
}

// 供 RTXLights.asi 协同去重：查询某坐标附近是否有本插件的载具爆炸在进行中。
// 车/船/直升机爆炸由本插件的 rtx_explo 系列负责（AddJetExplosion 触发）；
// 手雷/火箭/地雷/油桶由 RTXLights 的 rtx_grenade 负责 —— 它生成前先问这里，
// 避免同一次爆炸两套 quad 叠着画。
extern "C" __declspec(dllexport) int __cdecl VehLights_IsExplosionActive(float x, float y, float z, float radius)
{
    float rsq = radius * radius;
    int now = CTimer::m_snTimeInMilliseconds;
    for (size_t i = 0; i < g_activeExplosions.size(); i++) {
        ActiveExplosion& e = g_activeExplosions[i];
        if (now - (int)e.startMs > 4250) continue;
        float dx = e.pos.x - x, dy = e.pos.y - y, dz = e.pos.z - z;
        if (dx * dx + dy * dy + dz * dz < rsq) return 1;
    }
    return 0;
}
static inline unsigned char Explosion_LerpColor(int a, int b, float k) {
    int v = (int)(a + (float)(b - a) * k);
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    return (unsigned char)v;
}

// ---------- 生成我们自己的爆炸 quad ----------
// 贴图角色（按用户设定）：
//   rtx_explo01.png = 爆炸火球：只在爆炸坐标生成，刷新时很小，然后线性放大
//   rtx_explo02.png = 蘑菇云：  只在爆炸坐标生成，刷新时很小，然后线性放大
//   rtx_smoke5.png  = 烟雾：    爆炸之后（延迟 0.7~1.2s）才出现
// 火球/蘑菇云各用 3 张轻微错位+旋转叠加的 quad 填满体积（不显得是单张纸片）；
// 烟雾 12 块（alpha 叠加约 8 层即饱和, 与 20 块视觉无差, 省 40% 透明合成开销）。
// 放大机制模仿原版 coronaringa（Explosion.cpp:376,451）：
//   在爆炸坐标（固定，不移动）注册，尺寸从 1.0 起每帧线性 += 0.5*timeStep 放大。
//   这里等效为：size 从 sizeStart 起随 k 线性增长到 sizeEnd。
// 所有 quad 生命周期 <= 2000ms（对应 sheet 动画 ~2s 播完，避免动画循环/定格）
static void SpawnExplosionQuads(const CVector& pos) {
    if(engineparticles::QueueExplosion(pos))return;
    // 容量保护：超预算时一次性丢弃最老的 quad（比逐条 erase 更省）
    if (g_explosionQuads.size() > 1400) {
        size_t excess = g_explosionQuads.size() - 1400;
        g_explosionQuads.erase(g_explosionQuads.begin(), g_explosionQuads.begin() + excess);
    }
    unsigned int now = (unsigned int)CTimer::m_snTimeInMilliseconds;

    // 1) 爆炸火球（rtx_explo01.png）：3 张叠加，紧贴爆炸坐标，线性放大
    for (int i = 0; i < 3; i++) {
        ExplosionQuad q;
        q.pos = CVector(pos.x + Explosion_RandRange(-0.2f, 0.2f),
                        pos.y + Explosion_RandRange(-0.2f, 0.2f),
                        pos.z + Explosion_RandRange(-0.12f, 0.12f));
        q.vel = CVector(0.0f, 0.0f, 0.0f);            // 固定在爆炸坐标
        q.kind = EXQ_FIRE;
        q.texSlot = 0;                                // rtx_explo01.png
        q.birthMs = now; q.lifeMs = vehremix::s_exploFireQuadLifeMs > 1.0f
            ? (unsigned int)vehremix::s_exploFireQuadLifeMs : 1u;   // 生命周期(INI)
        q.sizeStart = Explosion_RandRange(0.9f, 1.2f);    // ×2：整体放大 1 倍
        q.sizeEnd = Explosion_RandRange(11.0f, 13.6f);
        q.sizePow = 1.0f;                             // 线性放大（同 coronaringa）
        q.alphaHold = 0.6f;                           // 前 60% 保持不透明，看得清从小变大
        q.r0=255; q.g0=200; q.b0=100; q.a0=255;
        q.r1=120; q.g1=45;  q.b1=10;  q.a1=0;
        q.rot = Explosion_RandRange(0.0f, 6.2832f); q.rotSpeed = 0.0f;
        g_explosionQuads.push_back(q);
    }
    // 2) 蘑菇云（rtx_explo02.png）：3 张叠加，紧贴爆炸坐标，线性放大
    for (int i = 0; i < 3; i++) {
        ExplosionQuad q;
        q.pos = CVector(pos.x + Explosion_RandRange(-0.25f, 0.25f),
                        pos.y + Explosion_RandRange(-0.25f, 0.25f),
                        pos.z + Explosion_RandRange(-0.15f, 0.15f));
        q.vel = CVector(0.0f, 0.0f, 0.0f);            // 固定在爆炸坐标
        q.kind = EXQ_FIRE;
        q.texSlot = 1;                                // rtx_explo02.png（蘑菇云）
        q.birthMs = now; q.lifeMs = vehremix::s_exploFireQuadLifeMs > 1.0f
            ? (unsigned int)vehremix::s_exploFireQuadLifeMs : 1u;   // 生命周期(INI)
        q.sizeStart = Explosion_RandRange(0.9f, 1.2f);    // ×2：整体放大 1 倍
        q.sizeEnd = Explosion_RandRange(17.0f, 20.0f);
        q.sizePow = 1.0f;                             // 线性放大（同 coronaringa）
        q.alphaHold = 0.6f;
        q.r0=255; q.g0=225; q.b0=170; q.a0=255;
        q.r1=110; q.g1=40;  q.b1=10;  q.a1=0;
        q.rot = Explosion_RandRange(0.0f, 6.2832f); q.rotSpeed = 0.0f;
        g_explosionQuads.push_back(q);
    }
    // 3) 烟雾（rtx_smoke5.png）：爆炸之后才出现，12 块，紧贴中心轻微上升 + 长大 + 渐隐
    //   （alpha 叠加 ~8 层饱和 → 12 块与旧版 20 块视觉一致）
    for (int i = 0; i < 12; i++) {
        ExplosionQuad s;
        s.pos = CVector(pos.x + Explosion_RandRange(-0.35f, 0.35f),
                        pos.y + Explosion_RandRange(-0.35f, 0.35f),
                        pos.z + Explosion_RandRange(-0.2f, 0.3f));
        float ang = Explosion_RandRange(0.0f, 6.2832f);
        float spd = Explosion_RandRange(0.05f, 0.25f);   // 几乎不往外散
        s.vel = CVector(cosf(ang) * spd, sinf(ang) * spd, Explosion_RandRange(0.4f, 0.9f));
        s.kind = EXQ_SMOKE;
        s.texSlot = 2;                                // rtx_smoke5.png
        s.birthMs = now + (unsigned int)Explosion_RandRange(700.0f, 1200.0f);
        s.lifeMs = 2000;
        s.sizeStart = Explosion_RandRange(1.6f, 3.2f);    // ×2：整体放大 1 倍
        s.sizeEnd = Explosion_RandRange(7.0f, 12.0f);
        s.sizePow = 1.0f;
        s.alphaHold = 0.0f;
        s.r0=70; s.g0=70; s.b0=70;  s.a0=110;
        s.r1=35; s.g1=35; s.b1=35;  s.a1=0;
        s.rot = Explosion_RandRange(0.0f, 6.2832f);
        s.rotSpeed = Explosion_RandRange(-2.0f, 2.0f);
        g_explosionQuads.push_back(s);
    }
}

// ---------- 逐帧更新 ----------
static void Explosion_UpdateQuads() {
    if (g_explosionQuads.empty() && g_activeExplosions.empty()) return;
    int now = CTimer::m_snTimeInMilliseconds;

    // 清理过期爆炸
    for (size_t i = 0; i < g_activeExplosions.size(); ) {
        if (now - (int)g_activeExplosions[i].startMs > 4250)
            g_activeExplosions.erase(g_activeExplosions.begin() + i);
        else
            i++;
    }

    // 帧步长
    float dt = 0.016f;
    if (g_exploLastDrawMs != 0) {
        dt = (float)(now - (int)g_exploLastDrawMs) / 1000.0f;
        if (dt < 0.0f) dt = 0.016f;
        if (dt > 0.1f) dt = 0.1f;
    }
    g_exploLastDrawMs = now;

    size_t w = 0;
    for (size_t i = 0; i < g_explosionQuads.size(); i++) {
        ExplosionQuad& q = g_explosionQuads[i];
        int age = now - (int)q.birthMs;
        if (age >= (int)q.lifeMs) continue;   // 过期，丢弃
        if (age > 0) {
            q.pos.x += q.vel.x * dt;
            q.pos.y += q.vel.y * dt;
            q.pos.z += q.vel.z * dt;
            q.rot += q.rotSpeed * dt;
            if (q.kind == EXQ_SMOKE)
                q.vel.z += 0.3f * dt;   // 烟雾轻微上升（不散得太开）
        }
        if (w != i) g_explosionQuads[w] = q;
        w++;
    }
    g_explosionQuads.resize(w);
}

// ---------- 渲染（批量提交：每贴图一个 pass，所有 quad 合成一次 draw call） ----------
// 每次爆炸 ~26 个 quad，若每个都单独 RwIm3DTransform 会爆掉 draw call 数量，
// 这里每 pass 攒够一批(512 quad)再一次性提交，大幅降低 API 开销。
static const int EXPLO_BATCH_QUADS = 512;
static RwIm3DVertex    gExploVerts[4 * EXPLO_BATCH_QUADS];
static RwImVertexIndex gExploIndices[6 * EXPLO_BATCH_QUADS];

static void Explosion_FlushBatch(int quadCount) {
    if (quadCount <= 0) return;
    if (RwIm3DTransform(gExploVerts, quadCount * 4, nullptr,
        rwIM3D_VERTEXRGBA | rwIM3D_VERTEXXYZ | rwIM3D_VERTEXUV))
    {
        RwIm3DRenderIndexedPrimitive(rwPRIMTYPETRILIST, gExploIndices, quadCount * 6);
        RwIm3DEnd();
    }
}

static void Explosion_Render() {
    Explosion_UpdateQuads();
    if (g_explosionQuads.empty()) return;
    if (!Scene.m_pCamera) return;
    RwFrame* f = RwCameraGetFrame(Scene.m_pCamera);
    if (!f) return;
    RwMatrix* cm = RwFrameGetMatrix(f);
    if (!cm) return;
    RwV3d camR = cm->right, camU = cm->up;
    const float camX = cm->pos.x, camY = cm->pos.y, camZ = cm->pos.z;
    // ★ 距离 LOD：远处的巨型透明 quad 占屏极小却仍吃满合成/重建成本。
    //   烟雾 >80m、火球 >160m 直接跳过（近处视觉不受影响）。
    constexpr float kSmokeCullDistSq = 80.0f * 80.0f;
    constexpr float kFireCullDistSq = 160.0f * 160.0f;

    RwTexture* exploTex = Explosion_GetTex("VCRTXRemix\\Textures\\rtx_explo01.png", g_exploTex, g_exploTexTried);
    RwTexture* explo2Tex = Explosion_GetTex("VCRTXRemix\\Textures\\rtx_explo02.png", g_explo2Tex, g_explo2TexTried);
    RwTexture* smokeTex = Explosion_GetTex("VCRTXRemix\\Textures\\rtx_smoke5.png", g_smokeTex, g_smokeTexTried);

    void* oTex, *oZW, *oZT, *oVA, *oSrc, *oDst, *oAddr;
    RwRenderStateGet(rwRENDERSTATETEXTURERASTER, &oTex);
    RwRenderStateGet(rwRENDERSTATEZWRITEENABLE, &oZW);
    RwRenderStateGet(rwRENDERSTATEZTESTENABLE, &oZT);
    RwRenderStateGet(rwRENDERSTATEVERTEXALPHAENABLE, &oVA);
    RwRenderStateGet(rwRENDERSTATESRCBLEND, &oSrc);
    RwRenderStateGet(rwRENDERSTATEDESTBLEND, &oDst);
    RwRenderStateGet(rwRENDERSTATETEXTUREADDRESS, &oAddr);

    RwRenderStateSet(rwRENDERSTATETEXTUREADDRESS, (void*)rwTEXTUREADDRESSCLAMP);
    RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)FALSE);
    RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)TRUE);
    RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);

    // 三个 pass：0=explo01(火/加色) 1=explo02(蘑菇云/加色) 2=smoke5(烟雾/alpha)
    RwTexture* passTex[3] = { exploTex, explo2Tex, smokeTex };
    int now = CTimer::m_snTimeInMilliseconds;
    for (int pass = 0; pass < 3; pass++) {
        RwTexture* tex = passTex[pass];
        if (!tex || !RwTextureGetRaster(tex)) continue;

        RwRenderStateSet(rwRENDERSTATETEXTURERASTER, RwTextureGetRaster(tex));
        if (pass != 2) {
            RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDONE);
            RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDONE);
        } else {
            RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDSRCALPHA);
            RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDINVSRCALPHA);
        }

        int nBatch = 0;
        for (size_t i = 0; i < g_explosionQuads.size(); i++) {
            ExplosionQuad& q = g_explosionQuads[i];
            if (q.texSlot != pass) continue;

            float ddx = q.pos.x - camX, ddy = q.pos.y - camY, ddz = q.pos.z - camZ;
            float distSq = ddx * ddx + ddy * ddy + ddz * ddz;
            if (q.texSlot == 2) { if (distSq > kSmokeCullDistSq) continue; }
            else { if (distSq > kFireCullDistSq) continue; }

            int age = now - (int)q.birthMs;
            if (age <= 0) continue;   // 延迟出生的还没到时间
            float k = (float)age / (float)q.lifeMs;
            if (k > 1.0f) k = 1.0f;

            float size = q.sizeStart + (q.sizeEnd - q.sizeStart) * powf(k, q.sizePow);
            unsigned char r = Explosion_LerpColor(q.r0, q.r1, k);
            unsigned char g = Explosion_LerpColor(q.g0, q.g1, k);
            unsigned char b = Explosion_LerpColor(q.b0, q.b1, k);
            unsigned char a;
            if (q.alphaHold <= 0.0f)
                a = Explosion_LerpColor(q.a0, q.a1, k);
            else if (k < q.alphaHold)
                a = (unsigned char)q.a0;   // 保持全值，先看清从小到大
            else
                a = Explosion_LerpColor(q.a0, q.a1, (k - q.alphaHold) / (1.0f - q.alphaHold));

            float c = cosf(q.rot), s = sinf(q.rot);
            float hw = size * 0.5f;
            int vbase = nBatch * 4;
            for (int kk = 0; kk < 4; kk++) {
                // 在相机平面内的角点偏移（先旋转）
                float ox = (kk & 1) ? hw : -hw;
                float oy = (kk & 2) ? hw : -hw;
                float sr = ox * c - oy * s;
                float su = ox * s + oy * c;
                RwIm3DVertex* v = &gExploVerts[vbase + kk];
                RwIm3DVertexSetPos(v,
                    q.pos.x + camR.x * sr + camU.x * su,
                    q.pos.y + camR.y * sr + camU.y * su,
                    q.pos.z + camR.z * sr + camU.z * su);
                RwIm3DVertexSetRGBA(v, r, g, b, a);
                RwIm3DVertexSetU(v, (kk & 1) ? 1.0f : 0.0f);
                RwIm3DVertexSetV(v, (kk & 2) ? 0.0f : 1.0f);
            }
            int ibase = nBatch * 6;
            gExploIndices[ibase + 0] = (RwImVertexIndex)(vbase + 0);
            gExploIndices[ibase + 1] = (RwImVertexIndex)(vbase + 1);
            gExploIndices[ibase + 2] = (RwImVertexIndex)(vbase + 2);
            gExploIndices[ibase + 3] = (RwImVertexIndex)(vbase + 2);
            gExploIndices[ibase + 4] = (RwImVertexIndex)(vbase + 1);
            gExploIndices[ibase + 5] = (RwImVertexIndex)(vbase + 3);
            nBatch++;

            if (nBatch >= EXPLO_BATCH_QUADS) {
                Explosion_FlushBatch(nBatch);
                nBatch = 0;
            }
        }
        Explosion_FlushBatch(nBatch);
    }

    RwRenderStateSet(rwRENDERSTATETEXTURERASTER, oTex);
    RwRenderStateSet(rwRENDERSTATETEXTUREADDRESS, oAddr);
    RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, oZW);
    RwRenderStateSet(rwRENDERSTATEZTESTENABLE, oZT);
    RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, oVA);
    RwRenderStateSet(rwRENDERSTATESRCBLEND, oSrc);
    RwRenderStateSet(rwRENDERSTATEDESTBLEND, oDst);
}

// ---------- 兜底清理：直接清掉 aCoronas 里靠近爆炸的 coronaringa/coronastar ----------
// CCoronas::aCoronas 数组基址 0x815128，条目 56 个（NUMCORONAS）。结构与 reVC 一致：
//   +0x00 coors(CVector,12B) +0x0C id +0x10 lastLOScheck +0x14 texture(RwTexture*)
//   +0x30 fadeAlpha。CCoronas::Render 会跳过 id==0 的条目。
// 优点：不 patch 任何函数头，与 RTXLights.asi 对 0x542490/0x5427A0 的 MinHook 不冲突。
static void Explosion_PurgeVanillaCoronas() {
    if (!g_explosionEnabled || (g_activeExplosions.empty() && !gtavexplosions::IsActive())) return;
    // The native entries are 0x68 bytes, not the 0x18-byte prefix.
    auto* arr = reinterpret_cast<VCRegisteredCoronaView*>(0x815128);
    for (int i = 0; i < 56; i++) {
        VCRegisteredCoronaView& c = arr[i];
        if (c.id == 0) continue;
        if (c.texture != gpCoronaTexture[0] && c.texture != gpCoronaTexture[7]) continue;
        if (!Explosion_NearActive(c.coors, 16.0f)) continue;
        c.id = 0;                                    // Render 跳过该条目
        c.fadeAlpha = 0;                             // Native offset 0x30
    }
}

// ---------- Hook：CParticle::AddJetExplosion (0x5604F0) ----------
// 触发检测 + 屏蔽原版喷射粒子（此函数只有爆炸代码会调用）
typedef void(__cdecl* AddJetExplosion_t)(const CVector* posn, float power, float size);

static void __cdecl HookedAddJetExplosion(const CVector* posn, float power, float size) {
    if (g_explosionEnabled && posn && power >= 1.4f) {
        // power>=1.4 是初始爆炸（车 1.5~2.5 / 直升机 1.4）；翼子板火花 power 0.5 不算
        unsigned int now = (unsigned int)CTimer::m_snTimeInMilliseconds;
        bool dup = false;
        for (size_t i = 0; i < g_activeExplosions.size(); i++) {
            ActiveExplosion& e = g_activeExplosions[i];
            if (now - e.lastJetMs < 150 && Explosion_DistSqr(*posn, e.pos) < 9.0f) {
                dup = true;
                e.lastJetMs = now;
                break;
            }
        }
        if (!dup) {
            // 槽位满时丢弃最老的实例（防止新爆炸不被记录 → 原版效果复活）
            if (g_activeExplosions.size() >= 64)
                g_activeExplosions.erase(g_activeExplosions.begin());
            ActiveExplosion ae;
            ae.pos = *posn;
            ae.startMs = now;
            ae.lastJetMs = now;
            g_activeExplosions.push_back(ae);
            SpawnExplosionQuads(*posn);
        }
    }
    // 不调用原函数 → 原版喷射粒子(MFAST)不再生成
}

static uint8_t s_origJetBytes[5];
static bool s_jetHooked = false;
static void InstallJetHook() {
    if (s_jetHooked) return;
    DWORD oldProt;
    if (!VirtualProtect((void*)ADDR_ADDJETEXPLOSION, 5, PAGE_EXECUTE_READWRITE, &oldProt))
        return;
    s_jetHooked = true;
    memcpy(s_origJetBytes, (void*)ADDR_ADDJETEXPLOSION, 5);
    *(uint8_t*)ADDR_ADDJETEXPLOSION = 0xE9;
    *(int32_t*)(ADDR_ADDJETEXPLOSION + 1) =
        (int32_t)((uintptr_t)&HookedAddJetExplosion - ADDR_ADDJETEXPLOSION - 5);
    VirtualProtect((void*)ADDR_ADDJETEXPLOSION, 5, oldProt, &oldProt);
}

// ---------- Hook：CParticle::AddParticle 带色版 (0x563CC0) ----------
// 屏蔽爆炸/烟雾粒子（非爆炸粒子要放行）
//
// ★ 性能：旧实现用"恢复字节→调原函数→重装字节"的伪 trampoline,
//   全游戏每次粒子创建都要付 2 次 VirtualProtect(内核态切换),
//   爆炸混乱时每帧几百次调用开销显著。现改用 MinHook 真跳板
//   （0x563CC0 已确认无其他插件挂钩；RTXLights 只挂 0x542490/0x5427A0），
//   DLL 不可用时回退旧的字节补丁路径。
typedef CParticle*(__cdecl* AddParticle_t)(
    int type, const CVector* posn, const CVector* dir, CEntity* entity, float size,
    const RwRGBA* color, int rs, int rot, int sf, int life);

static AddParticle_t fpAddParticleOrig = nullptr;   // MinHook 跳板上的原函数
static uint8_t s_origParticleBytes[5];
static bool s_particleHooked = false;

static CParticle* __cdecl HookedAddParticle(
    int type, const CVector* posn, const CVector* dir, CEntity* entity, float size,
    const RwRGBA* color, int rs, int rot, int sf, int life)
{
    const uintptr_t particleCaller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const bool isMolotovRing = (type == 42 && particleCaller == 0x005C545Bu);
    if (posn && !isMolotovRing && Explosion_IsVehParticleType(type) && Explosion_NearActive(*posn, 10.0f))
        return nullptr;   // 屏蔽原版爆炸火球/烟雾粒子（保留燃烧瓶环状火焰）
    if (firehydrant::ShouldSuppressNative(type, particleCaller))
        return nullptr;   // 屏蔽原版消防栓微粒及 2D CMBlur 假水花

    // Observe the source event before VC's native allocation/rate-limit gate.
    // GPU emission has its own distance and capacity limits; a full native pool
    // must not suppress the replacement effect. Preserve the original return.
    contactfx::ObserveNative(type, posn);
    engineparticles::Observe(type, posn, dir, reinterpret_cast<uintptr_t>(_ReturnAddress()));
    if (posn && type == 69 && engineparticles::wheelContext) engineparticles::RememberBurnout(*posn);
    if(engineparticles::fountainSitesVerified) {
        const int fountain=engineparticles::fountainType(type,reinterpret_cast<uintptr_t>(_ReturnAddress()));
        if(fountain>=0) engineparticles::Observe(fountain,posn,dir);
    }
    if(engineparticles::seawaysSitesVerified && engineparticles::isSeawaysSource(type,reinterpret_cast<uintptr_t>(_ReturnAddress())))
        engineparticles::Observe(105,posn,dir);

    // MinHook 路径：直接调跳板原函数，零额外开销
    if (fpAddParticleOrig) {
        CParticle* result = fpAddParticleOrig(type, posn, dir, entity, size, color, rs, rot, sf, life);
        boatdrops::Observe(type, particleCaller, posn, size, result);
        return result;
    }

    // 回退路径：恢复原始字节 → 调用原函数 → 重新安装 hook
    {
        DWORD oldProt;
        if (!VirtualProtect((void*)ADDR_ADDPARTICLE, 5, PAGE_EXECUTE_READWRITE, &oldProt))
            return nullptr;
        memcpy((void*)ADDR_ADDPARTICLE, s_origParticleBytes, 5);
        VirtualProtect((void*)ADDR_ADDPARTICLE, 5, oldProt, &oldProt);
    }
    CParticle* ret = ((AddParticle_t)ADDR_ADDPARTICLE)(type, posn, dir, entity, size, color, rs, rot, sf, life);
    boatdrops::Observe(type, particleCaller, posn, size, ret);
    {
        DWORD oldProt;
        if (!VirtualProtect((void*)ADDR_ADDPARTICLE, 5, PAGE_EXECUTE_READWRITE, &oldProt))
            return ret;
        *(uint8_t*)ADDR_ADDPARTICLE = 0xE9;
        *(int32_t*)(ADDR_ADDPARTICLE + 1) =
            (int32_t)((uintptr_t)&HookedAddParticle - ADDR_ADDPARTICLE - 5);
        VirtualProtect((void*)ADDR_ADDPARTICLE, 5, oldProt, &oldProt);
    }
    return ret;
}

// 与 RTXLights_RemixPlus/Utils.cpp 相同的动态加载模式。
// RTXLights 可能已初始化过 MinHook → 接受 MH_ERROR_ALREADY_INITIALIZED(1)。
static bool TryInstallParticleHookViaMinHook() {
    HMODULE hMH = GetModuleHandleA("MinHook.x86.dll");
    if (!hMH) hMH = LoadLibraryA("MinHook.x86.dll");
    if (!hMH) return false;
    typedef int (WINAPI* MH_Initialize_t)();
    typedef int (WINAPI* MH_CreateHook_t)(void* target, void* detour, void** original);
    typedef int (WINAPI* MH_EnableHook_t)(void* target);
    MH_Initialize_t mhInit = (MH_Initialize_t)GetProcAddress(hMH, "MH_Initialize");
    MH_CreateHook_t mhCreate = (MH_CreateHook_t)GetProcAddress(hMH, "MH_CreateHook");
    MH_EnableHook_t mhEnable = (MH_EnableHook_t)GetProcAddress(hMH, "MH_EnableHook");
    if (!mhInit || !mhCreate || !mhEnable) return false;
    int r = mhInit();
    if (r != 0 && r != 1) return false;
    void* orig = nullptr;
    if (mhCreate((void*)ADDR_ADDPARTICLE, (void*)&HookedAddParticle, &orig) != 0)
        return false;
    if (mhEnable((void*)ADDR_ADDPARTICLE) != 0)
        return false;
    fpAddParticleOrig = (AddParticle_t)orig;
    return true;
}

static void InstallParticleHook() {
    if (s_particleHooked) return;

    // 优先 MinHook：一次安装，之后每次调用零 VirtualProtect 开销
    if (TryInstallParticleHookViaMinHook()) {
        s_particleHooked = true;
        OutputDebugStringA("[VehLightsRTX] AddParticle hook via MinHook");
        return;
    }

    // 回退 1：一次性静态跳板（零售 VC 1.0 EN 入口 10 字节纯位置无关，或已有 0xE9 链式跳板），
    // 彻底避免每次 CParticle::AddParticle 触发 4 次 VirtualProtect + memcpy。
    const auto* entry = reinterpret_cast<const uint8_t*>(ADDR_ADDPARTICLE);
    static constexpr uint8_t kRetailPrologue[10] = { 0x53, 0x56, 0x57, 0x55, 0x81, 0xEC, 0x98, 0x00, 0x00, 0x00 };
    if (entry[0] == 0xE9) {
        const uintptr_t prevTarget = ADDR_ADDPARTICLE + 5 + *reinterpret_cast<const int32_t*>(entry + 1);
        DWORD oldProt;
        if (VirtualProtect((void*)ADDR_ADDPARTICLE, 5, PAGE_EXECUTE_READWRITE, &oldProt)) {
            fpAddParticleOrig = reinterpret_cast<AddParticle_t>(prevTarget);
            memcpy(s_origParticleBytes, (void*)ADDR_ADDPARTICLE, 5);
            *(int32_t*)(ADDR_ADDPARTICLE + 1) =
                (int32_t)((uintptr_t)&HookedAddParticle - ADDR_ADDPARTICLE - 5);
            VirtualProtect((void*)ADDR_ADDPARTICLE, 5, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), (void*)ADDR_ADDPARTICLE, 5);
            s_particleHooked = true;
            OutputDebugStringA("[VehLightsRTX] AddParticle hook via chained JMP trampoline (MinHook unavailable)");
            return;
        }
    } else if (memcmp(entry, kRetailPrologue, sizeof(kRetailPrologue)) == 0) {
        uint8_t* tramp = reinterpret_cast<uint8_t*>(VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (tramp) {
            memcpy(tramp, kRetailPrologue, sizeof(kRetailPrologue));
            tramp[10] = 0xE9;
            *reinterpret_cast<int32_t*>(tramp + 11) =
                (int32_t)((ADDR_ADDPARTICLE + sizeof(kRetailPrologue)) - (uintptr_t)(tramp + 15));
            FlushInstructionCache(GetCurrentProcess(), tramp, 15);
            DWORD oldProt;
            if (VirtualProtect((void*)ADDR_ADDPARTICLE, 5, PAGE_EXECUTE_READWRITE, &oldProt)) {
                fpAddParticleOrig = reinterpret_cast<AddParticle_t>(tramp);
                memcpy(s_origParticleBytes, (void*)ADDR_ADDPARTICLE, 5);
                *(uint8_t*)ADDR_ADDPARTICLE = 0xE9;
                *(int32_t*)(ADDR_ADDPARTICLE + 1) =
                    (int32_t)((uintptr_t)&HookedAddParticle - ADDR_ADDPARTICLE - 5);
                VirtualProtect((void*)ADDR_ADDPARTICLE, 5, oldProt, &oldProt);
                FlushInstructionCache(GetCurrentProcess(), (void*)ADDR_ADDPARTICLE, 5);
                s_particleHooked = true;
                OutputDebugStringA("[VehLightsRTX] AddParticle hook via static retail trampoline (MinHook unavailable)");
                return;
            }
            VirtualFree(tramp, 0, MEM_RELEASE);
        }
    }

    // 回退 2：未知入口字节，仅保底使用旧字节补丁并记录警告
    DWORD oldProt;
    if (!VirtualProtect((void*)ADDR_ADDPARTICLE, 5, PAGE_EXECUTE_READWRITE, &oldProt))
        return;
    s_particleHooked = true;
    memcpy(s_origParticleBytes, (void*)ADDR_ADDPARTICLE, 5);
    *(uint8_t*)ADDR_ADDPARTICLE = 0xE9;
    *(int32_t*)(ADDR_ADDPARTICLE + 1) =
        (int32_t)((uintptr_t)&HookedAddParticle - ADDR_ADDPARTICLE - 5);
    VirtualProtect((void*)ADDR_ADDPARTICLE, 5, oldProt, &oldProt);
    OutputDebugStringA("[VehLightsRTX] WARNING: AddParticle hook fell back to per-call VirtualProtect (MinHook unavailable and prologue unrecognized)");
}

// ---------- Hook：CCoronas::RegisterCorona 贴图版 (0x542490) ----------
// 爆炸 corona 走的是这个版本（传 RwTexture*）。coronastar=gpCoronaTexture[0]，
// coronaringa=gpCoronaTexture[7]，靠近活跃爆炸 → 屏蔽
typedef void(__cdecl* RegisterCoronaTex_t)(
    unsigned int id, unsigned char r, unsigned char g, unsigned char b, unsigned char a,
    const CVector* pos, float radius, float farClip, RwTexture* texture,
    unsigned char flare, unsigned char reflection, unsigned char arg11, unsigned char arg12,
    float normalAngle, bool arg14, float arg15);

static uint8_t s_origCoronaTexBytes[5];
static bool s_coronaTexHooked = false;

static void __cdecl HookedRegisterCoronaTex(
    unsigned int id, unsigned char r, unsigned char g, unsigned char b, unsigned char a,
    const CVector* pos, float radius, float farClip, RwTexture* texture,
    unsigned char flare, unsigned char reflection, unsigned char arg11, unsigned char arg12,
    float normalAngle, bool arg14, float arg15)
{
    if (pos && (texture == gpCoronaTexture[0] || texture == gpCoronaTexture[7])
        && Explosion_NearActive(*pos, 16.0f))
        return;   // 屏蔽爆炸 corona

    // trampoline
    {
        DWORD oldProt;
        if (!VirtualProtect((void*)REGISTER_CORONA_TEX_ADDR, 5, PAGE_EXECUTE_READWRITE, &oldProt))
            return;
        memcpy((void*)REGISTER_CORONA_TEX_ADDR, s_origCoronaTexBytes, 5);
        VirtualProtect((void*)REGISTER_CORONA_TEX_ADDR, 5, oldProt, &oldProt);
    }
    ((RegisterCoronaTex_t)REGISTER_CORONA_TEX_ADDR)(
        id, r, g, b, a, pos, radius, farClip, texture,
        flare, reflection, arg11, arg12, normalAngle, arg14, arg15);
    {
        DWORD oldProt;
        if (!VirtualProtect((void*)REGISTER_CORONA_TEX_ADDR, 5, PAGE_EXECUTE_READWRITE, &oldProt))
            return;
        *(uint8_t*)REGISTER_CORONA_TEX_ADDR = 0xE9;
        *(int32_t*)(REGISTER_CORONA_TEX_ADDR + 1) =
            (int32_t)((uintptr_t)&HookedRegisterCoronaTex - REGISTER_CORONA_TEX_ADDR - 5);
        VirtualProtect((void*)REGISTER_CORONA_TEX_ADDR, 5, oldProt, &oldProt);
    }
}

static void InstallCoronaTexHook() {
    if (s_coronaTexHooked) return;
    DWORD oldProt;
    if (!VirtualProtect((void*)REGISTER_CORONA_TEX_ADDR, 5, PAGE_EXECUTE_READWRITE, &oldProt))
        return;
    s_coronaTexHooked = true;
    memcpy(s_origCoronaTexBytes, (void*)REGISTER_CORONA_TEX_ADDR, 5);
    *(uint8_t*)REGISTER_CORONA_TEX_ADDR = 0xE9;
    *(int32_t*)(REGISTER_CORONA_TEX_ADDR + 1) =
        (int32_t)((uintptr_t)&HookedRegisterCoronaTex - REGISTER_CORONA_TEX_ADDR - 5);
    VirtualProtect((void*)REGISTER_CORONA_TEX_ADDR, 5, oldProt, &oldProt);
}

static void InstallExplosionHooks() {
    if (!g_explosionEnabled) return;
    InstallJetHook();
    InstallParticleHook();
    // Corona texture filtering is dispatched by RTXLights;
}

// ============================================================
// 车辆灯光系统插件主类
// ============================================================
class VehicleLightsPlugin {
public:
    VehicleLightsPlugin() {
        Events::d3dLostEvent.before += screenlens::ResetCaptureDevice;
        Events::d3dResetEvent.after += screenlens::ResetCaptureDevice;
        Events::shutdownRwEvent.before += screenlens::ResetCaptureDevice;
        vehtaxi::InstallStockCoronaPatch();
        Events::gameProcessEvent += []{vehtaxi::InstallStockCoronaPatch();};
        vehmaterial::canEdit=mvlclient::AllowMaterialChange;
        mvlclient::changed=+[](CVehicle* v) {
            auto& d=gData.Get(v);
            if(d.lightsInitialized && d.initializedRwClump==v->m_pRwClump &&
                d.initializedModelIndex==v->m_nModelIndex) CollectVehicleLightData(v,d);
        };
        Events::attachRwPluginsEvent+=[] {
            mvlclient::Connect();
            vehdetached::Install();
        };

        // ★ 修复：不再在 initGameEvent 安装 corona hook。
        //   改为在 gameProcessEvent 首帧安装，此时游戏代码已完全初始化，
        //   0x5427A0 处内存页权限正常，VirtualProtect 可以成功执行。
        //   若首帧仍失败（极少数情况），会在下一帧继续重试直到成功。

        // ------------------------
        // RTX Remix frame management — init and begin frame before drawing; clean up after
        // ------------------------
        Events::drawingEvent.before += [] {
            vehremix::LoadConfig();
            vehremix::Init();
            vehremix::BeginFrame();
            };

        Events::drawingEvent.after += [] {
            vehremix::EndFrame();
            };

        Events::drawingEvent += [] {
            if (!corebench::enabled(corebench::Vehicles)) return;
            if (migrationfx::JetOwns()) migrationfx::RenderJet();
            else Flame_RenderPlate();
            Explosion_Render();
            gtavexplosions::SubmitLights();
            molotovpuddle::SubmitLights();
            };

        // ------------------------
        // 游戏处理帧事件
        // ------------------------
        Events::gameProcessEvent += [] {
            mvlclient::Connect();
            static FILE* mvlLog=nullptr;
            if(!mvlLog)PluginLogFopenS(&mvlLog,GameLogPath("VehLights_MVLUpdated.log"),"w");
            mvlclient::LogStatus(mvlLog);
            // ★ 在此处延迟安装 corona 过滤 hook（首帧或重试）
            // Corona type filtering is dispatched by RTXLights
            // ★ 安装爆炸特效替换 hook（首帧或重试）
            InstallExplosionHooks();
            screenlens::Poll();
            if (engineparticles::LoadEnabled()) {
                // Require the existing real trampoline before suppressing native
                // particle rendering. Do not add a second AddParticle detour.
                InstallParticleHook();
                if (fpAddParticleOrig) { engineparticles::Install(); tiresparks::Install(); }
                engineparticles::ProbeNativeEvents();
            } else if (screenlens::Requested()) {
                // Screen snapshots only need the verified Render hook, not a second spawn hook.
                engineparticles::Install();
            }
            // ★ 兜底清理爆炸 corona（不冲突、不依赖 hook 顺序）
            Explosion_PurgeVanillaCoronas();
            // ★ 禁用游戏原生 CPointLights(载具夜晚在车辆位置的 point light)
            InstallPointLightPatch();

            // ★ 雨滴 emitter：雨天在玩家头顶提交粒子发射器实例
            RuntimePrecipitation_Update();
            if (!corebench::enabled(corebench::Vehicles)) return;

            // ★ 喷火器 emitter 板（仅开火时画在枪口）
            migrationfx::ObserveJet(false);
            if (vehremix::s_flameEnable)
            {
                CPed* player = FindPlayerPed();
                CWeapon* wp = player ? player->GetWeapon() : nullptr;
                if (wp && wp->m_eWeaponType == WEAPONTYPE_FLAMETHROWER
                    && wp->m_eWeaponState == WEAPONSTATE_FIRING
                    && player->m_ePedState != PEDSTATE_DRIVING)
                {
                    // ★ flamethrower_quad.dff 板（哈希稳定，可用 Toolkit 粒子）。
                    //   独立渲染，不挂玩家 clump（避免 RpClumpAddAtomic 插到列表头
                    //   导致游戏武器定位代码拿到 NULL skin hierarchy 崩溃）。
                    //   摆放逻辑与手动 quad 完全一致（同 Flame_GetMuzzle + 同轴序）
                    CVector muzzle, mzR, mzU, mzA;
                    if (!Flame_GetMuzzle(muzzle, mzR, mzU, mzA) && player) {
                        // 骨骼失败回退：玩家位置上方 1.2 米，平面用玩家实体矩阵的 right/up
                        CVector pos = player->GetPosition();
                        muzzle = CVector(pos.x, pos.y, pos.z + 1.2f);
                        mzR = CVector(1.0f, 0.0f, 0.0f);
                        mzU = CVector(0.0f, 1.0f, 0.0f);
                        mzA = CVector(0.0f, 0.0f, 1.0f);
                        if (player->m_pRwObject && player->m_pRwObject->type == rpCLUMP) {
                            RwFrame* pf = RpClumpGetFrame((RpClump*)player->m_pRwObject);
                            if (pf) {
                                RwMatrix* pm = RwFrameGetMatrix(pf);
                                mzR = CVector(pm->right.x, pm->right.y, pm->right.z);
                                mzU = CVector(pm->up.x, pm->up.y, pm->up.z);
                                mzA = CVector(pm->at.x, pm->at.y, pm->at.z);
                            }
                        }
                    }

                    // 喷射方向：Classic Axis 活动相机的准星射线；相机不可用时才回退
                    // 到 RenderWare 相机或手骨。不要使用 AddParticle 的 FIREBALL dir：
                    // 原版/Classic Axis 会在发射链路中临时切换相机模式，且附近火球会污染它。
                    CVector camAtDir;
                    bool camAtOk = false;
                    if (Scene.m_pCamera) {
                        RwFrame* cf = RwCameraGetFrame(Scene.m_pCamera);
                        if (cf) {
                            const RwMatrix* cm = RwFrameGetLTM(cf);
                            const float cl = sqrtf(cm->at.x * cm->at.x + cm->at.y * cm->at.y + cm->at.z * cm->at.z);
                            if (cl > 1.0e-4f) {
                                camAtDir = CVector(cm->at.x / cl, cm->at.y / cl, cm->at.z / cl);
                                camAtOk = true;
                            }
                        }
                    }

                    // 方向优先级：Classic Axis 准星射线 -> RenderWare 相机 at -> 手骨 at。
                    CVector aim;
                    bool haveAim = false;
                    if (Flame_GetAimDirection(aim)) {
                        haveAim = true;
                    } else if (camAtOk) {
                        aim = camAtDir; haveAim = true;
                    } else {
                        const float alen = sqrtf(mzA.x * mzA.x + mzA.y * mzA.y + mzA.z * mzA.z);
                        if (alen > 1.0e-4f) {
                            aim = CVector(mzA.x / alen, mzA.y / alen, mzA.z / alen);
                            haveAim = true;
                        }
                    }

                    // The authored profile currently uses -2500 cm/s, so the
                    // emitter normal must be -aim.  Derive the sign after the
                    // INI profile is loaded, while avoiding the old one-frame
                    // horizontal calibration and its stale state.
                    CVector jetR = mzU, jetU = mzR;
                    const bool jetOwns = migrationfx::JetOwns();
                    const int emitSign = migrationfx::authoredJet.desc.initialVelocityFromNormal < 0.0f ? -1 : 1;
                    if (haveAim) Flame_BuildJetBasis(aim, emitSign, mzR, jetR, jetU);
                    if (jetOwns) {
                        RwMatrix world; RwMatrixSetIdentity(&world);
                        const float scale=vehremix::s_flameMuzzleQuadSize/.3f;
                        world.right={jetR.x*scale,jetR.y*scale,jetR.z*scale}; world.up={jetU.x*scale,jetU.y*scale,jetU.z*scale};
                        world.at={world.right.y*world.up.z-world.right.z*world.up.y,world.right.z*world.up.x-world.right.x*world.up.z,world.right.x*world.up.y-world.right.y*world.up.x};

                        world.pos={muzzle.x,muzzle.y,muzzle.z};
                        migrationfx::ObserveJet(true,&world);
                        Flame_SetPlateVisible(false);
                    }
                    else if (Flame_EnsurePlate()) {
                        // 与手动 quad 相同：宽度轴=手骨 up、高度轴=right（修正 90° 朝向）
                        Flame_UpdatePlateMatrix(muzzle, jetR, jetU);
                        Flame_SetPlateVisible(true);
                    }
                    else {
                        // dff 缺失/加载失败：不画任何 emitter quad
                        Flame_SetPlateVisible(false);
                    }
                }
                else {
                    // 未开火：板子隐藏（Flame_RenderPlate 不画 → remix 不捕获）
                    Flame_SetPlateVisible(false);
                }
            }

            unsigned int now = static_cast<unsigned int>(CTimer::m_snTimeInMilliseconds);
            static std::unordered_map<CVehicle*, bool> lastTabStateMap;

            bool tabNow = (GetAsyncKeyState(VK_TAB) & 0x8000) != 0;
            CPed* player = FindPlayerPed();
            // ★ 只有玩家完全在车内(PED_DRIVING)才认作驾驶车辆;
            //   上/下车动画途中 m_pVehicle 已关联但状态不是 DRIVING, 不允许操控
            CVehicle* playerVeh = (player && player->m_ePedState == PEDSTATE_DRIVING)
                ? player->m_pVehicle : nullptr;

            for (auto veh : CPools::ms_pVehiclePool) {
                if (!veh) continue;
                if (!EnsureVehicleLightsInitialized(veh)) continue;
                auto& d = gData.Get(veh);
                if (!d.puplightsHas) continue;

                bool& lastTabState = lastTabStateMap[veh];

                // 玩家TAB弹灯逻辑与干预
                if (veh == playerVeh) {
                    if (tabNow && !lastTabState && !d.puplightsBusy) {
                        if (d.puplightsCurOn) {
                            if (d.lastBaseFrontOn) {
                                d.userFrontOn = false;
                                d.puplightsClosingPending = true;
                                d.puplightsClosingStartMs = now;
                                d.puplightsTargetOn = false;
                            }
                            else {
                                d.puplightsClosingPending = false;
                                d.puplightsBusy = true;
                                d.puplightsTargetOn = false;
                                d.puplightsAnimStartTime = now;
                            }
                            // ★ 标记用户主动关闭了弹灯
                            d.puplightsUserClosed = true;
                        }
                        else {
                            d.puplightsClosingPending = false;
                            d.puplightsBusy = true;
                            d.puplightsTargetOn = true;
                            d.puplightsAnimStartTime = now;
                            // ★ 用户主动打开，清除关闭标记
                            d.puplightsUserClosed = false;
                        }
                    }
                }
                lastTabState = tabNow;

                // 等待弹灯关闭计时
                if (d.puplightsClosingPending && !d.puplightsBusy) {
                    if (now - d.puplightsClosingStartMs >= 200u) {
                        d.puplightsClosingPending = false;
                        d.puplightsBusy = true;
                        d.puplightsTargetOn = false;
                        d.puplightsAnimStartTime = now;
                    }
                }

                // 弹灯动画推进
                if (d.puplightsBusy) {
                    float t = (now - d.puplightsAnimStartTime) / 500.0f;
                    if (t >= 1.0f) {
                        t = 1.0f;
                        d.puplightsBusy = false;
                        d.puplightsCurOn = d.puplightsTargetOn;
                    }
                    float animVal = d.puplightsTargetOn ? t : (1.f - t);
                    d.puplightsAnim = animVal;
                }
                else {
                    d.puplightsAnim = d.puplightsCurOn ? 1.0f : 0.0f;
                }

                // 状态实时应用到puplights节点矩阵，旋转插值
                const float anim = d.puplightsAnim;
                const size_t count = d.puplightsNodes.size();
                for (size_t i = 0; i < count; ++i) {
                    RwFrame* f = d.puplightsNodes[i];
                    if (!f) continue;

                    RwMatrix* mat = RwFrameGetMatrix(f);
                    if (!mat) continue;

                    *mat = d.puplightsOrigMatrices[i];

                    const float deg = d.puplightsAngles[i];
                    const float rad = deg * (3.14159265358979323846f / 180.0f);

                    const float c = std::cos(-rad * anim);
                    const float s = std::sin(-rad * anim);

                    const RwV3d oldUp = mat->up;
                    const RwV3d oldAt = mat->at;

                    RwV3d newUp, newAt;
                    newUp.x = oldUp.x * c - oldAt.x * s;
                    newUp.y = oldUp.y * c - oldAt.y * s;
                    newUp.z = oldUp.z * c - oldAt.z * s;

                    newAt.x = oldUp.x * s + oldAt.x * c;
                    newAt.y = oldUp.y * s + oldAt.y * c;
                    newAt.z = oldUp.z * s + oldAt.z * c;

                    mat->up = newUp;
                    mat->at = newAt;
                    RwFrameUpdateObjects(f);
                }
            }
            };

        // ---------------------
        // 车型设置事件
        // ---------------------
        Events::vehicleSetModelEvent += [](CVehicle* v, int) {
            if (!corebench::enabled(corebench::Vehicles)) return;
            (void)EnsureVehicleLightsInitialized(v);
            };

        // --------------------
        // 车辆渲染事件
        // --------------------
        Events::vehicleRenderEvent.before += [](CVehicle* v) {
            if (!corebench::enabled(corebench::Vehicles)) return;
            // ★ 临时严格守卫: 车必须完全就绪
            if (!v) return;
            if (!v->m_pRwClump) return;
            if (!v->m_pHandlingData) return;
            // clump 的 root frame 必须存在 (半初始化时可能为空)
            RpClump* cl = reinterpret_cast<RpClump*>(v->m_pRwClump);
            if (!cl) return;
            if (!RpClumpGetFrame(cl)) return;   // ★ frame 树没构建好就跳过
            if (!EnsureVehicleLightsInitialized(v)) return;

            auto& d = gData.Get(v);
            d.texSwitchEnabled = VehicleUsesTextureSwitchLights(v->m_nModelIndex, d.mvlTxdSlot);
            vehremixcoords::LightSpace lightSpace(v);
            // ★ 每帧按游戏部件损坏状态(ok/dam/missing)更新后缀绑定节点的显隐
            vehmaterial::Scope materialScope(d.privateLightGeometry);
            ApplyPartStateVisibility(v, d);
            mvlclient::Visibility(v);
            const bool isBike = vehflags::IsBikeLightVehicleSafe(v);   // ★ lambda 顶层, 前后都可用
            // Flyable helicopters may share CAutomobile. They keep the manual
            // headlight control but have no road-vehicle rear lights or indicators.
            const bool roadLamps = !(VehicleHandlingFlagsSafe(v) & VEHICLE_FLAGS_IS_HELI);
            bool isBlownUp = vehflags::IsVehicleBlownUp(v);
            bool autoFrontOnRaw = ShouldFrontLightsBeOn(*v);
            const bool isFoggy = vehflags::IsFoggyWeather();

            CPed* playerPed = FindPlayerPed();
            if (v->m_pDriver && v->m_pDriver == playerPed
                && playerPed->m_ePedState == PEDSTATE_DRIVING) {
                bool allowToggleH = true;
                if (d.puplightsHas)
                    allowToggleH = d.puplightsCurOn;

                if (allowToggleH && KeyPressedOnce('H')) {
                    if (autoFrontOnRaw) {
                        // 夜晚（游戏自动开灯）：H用来强制关灯
                        d.userFrontOff = !d.userFrontOff;
                        d.userFrontOn = false;
                    }
                    else {
                        // 白天（游戏没开灯）：H用来手动开灯
                        d.userFrontOn = !d.userFrontOn;
                        d.userFrontOff = false;
                    }
                }

                if (KeyPressedOnce('Z') && roadLamps) {
                    d.blinkMode = (d.blinkMode == VehicleLightData::BlinkMode::Left)
                        ? VehicleLightData::BlinkMode::Off
                        : VehicleLightData::BlinkMode::Left;
                }
                if (KeyPressedOnce('C') && roadLamps) {
                    d.blinkMode = (d.blinkMode == VehicleLightData::BlinkMode::Right)
                        ? VehicleLightData::BlinkMode::Off
                        : VehicleLightData::BlinkMode::Right;
                }
                if (KeyPressedOnce('X') && roadLamps) {
                    d.blinkMode = (d.blinkMode == VehicleLightData::BlinkMode::Hazard)
                        ? VehicleLightData::BlinkMode::Off
                        : VehicleLightData::BlinkMode::Hazard;
                }
                // Consume the key edge even while the engine is off; keep the last manual choice.
                if (KeyPressedOnce('G') && v->bEngineOn && !isBlownUp) {
                    const bool fogOn = (isFoggy && !d.userFogOff) || d.userFogOn;
                    d.userFogOn = !fogOn;
                    d.userFogOff = fogOn;
                }

                // ★ 逗号键(,): 一键开关警笛 —— 双击喇叭在部分帧率下很难触发
                if (KeyPressedOnce(VK_OEM_COMMA)) {
                    v->m_nSirenOrAlarm = v->m_nSirenOrAlarm ? 0 : 1;
                }
            }


            bool autoFrontOn = autoFrontOnRaw;
            bool baseFrontOn = ((autoFrontOn && !d.userFrontOff) || d.userFrontOn) && !isBlownUp;

            bool baseFogOn = v->bEngineOn && !isBlownUp
                && ((isFoggy && !d.userFogOff) || d.userFogOn);

            bool isNight = vehflags::IsCarplateLitTime();
            if (d.puplightsHas && isNight && !d.lastAutoFrontOnRaw && autoFrontOnRaw)
                d.puplightsWasOffBeforeNightAutoOn = !d.puplightsCurOn;

            if (d.puplightsHas && !isNight && d.lastAutoFrontOnRaw && !autoFrontOnRaw) {
                if (d.puplightsWasOffBeforeNightAutoOn && d.puplightsCurOn) {
                    if (!d.puplightsBusy) {
                        d.puplightsBusy = true;
                        d.puplightsTargetOn = false;
                        d.puplightsAnimStartTime = static_cast<unsigned int>(CTimer::m_snTimeInMilliseconds);
                    }
                }
            }

            // ★ 修复：只有用户没有主动关闭时才自动打开弹灯
            if (d.puplightsHas && !d.puplightsCurOn && autoFrontOnRaw && v->bEngineOn
                && !d.puplightsUserClosed) {
                if (!d.puplightsBusy) {
                    d.puplightsBusy = true;
                    d.puplightsTargetOn = true;
                    d.puplightsAnimStartTime = static_cast<unsigned int>(CTimer::m_snTimeInMilliseconds);
                }
            }

            // ★ 当游戏自动关灯（比如白天了），清除用户关闭标记，允许下次夜间自动开
            if (d.puplightsHas && !autoFrontOnRaw) {
                d.puplightsUserClosed = false;
            }

            if (!autoFrontOnRaw) {
                d.userFrontOff = false;
            }

            if (d.puplightsHas) {
                if (!d.puplightsTargetOn || !d.puplightsCurOn) {
                    baseFrontOn = false;
                }
            }

            d.lastAutoFrontOnRaw = autoFrontOnRaw;
            d.lastBaseFrontOn = baseFrontOn;
            bool baseTailOn = roadLamps && autoFrontOn && !isBlownUp;

            float spd = std::abs(v->m_vecMoveSpeed.x) + std::abs(v->m_vecMoveSpeed.y);
            bool  moving = (spd > 0.1f);
            bool  brakeByPhysics = roadLamps && ShouldBrakeLightsBeOn(*v) && moving;
            bool  brakeOn = brakeByPhysics;
            if (roadLamps && v->m_pDriver && v->m_pDriver == FindPlayerPed()
                && FindPlayerPed()->m_ePedState == PEDSTATE_DRIVING) {
                if (IsPlayerSWPressed()) brakeOn = true;
            }
            bool  revOn = roadLamps && ShouldReversingLightsBeOn(*v);
            float cameraLOD = TheCamera.m_fLODDistMultiplier;

            const CRGBA white{ 255,255,255,128 };
            const CRGBA warmWhite{ 255,255,210,128 };
            const CRGBA red{ 255,40,40,128 };
            const CRGBA amber{ 255,200,20,128 };


            const bool alarmActive = roadLamps && vehflags::IsVehicleAlarmActive(*v); // ���������� m_nAlarmState @ 0x1A4
            const bool alarmBlinkOn = alarmActive && vehflags::AlarmBlinkGateOn();
            // Unlike an additive OR, the alarm dark phase must override normal
            // head/tail lights exactly as headTexOn/tailTexOn do below.
            vehremix::SetFlareSourceState(v, lightSpace.forward,
                !isBlownUp && (alarmActive ? alarmBlinkOn : baseFrontOn),
                !isBlownUp && (alarmActive ? alarmBlinkOn : baseTailOn),
                !isBlownUp && brakeOn, !isBlownUp && revOn);

            if (!isBlownUp && (baseFrontOn || alarmBlinkOn) && d.dHeadlights2) {
                DrawHeadlights2Mirrored(v, d.dHeadlights2, cameraLOD);
            }

            if (!isBlownUp && (baseFrontOn || alarmBlinkOn) && d.dHeadlights1) {
                DrawHeadlights1Mirrored(v, d.dHeadlights1, cameraLOD);
            }

            bool indicL = false, indicR = false, indicLR = false, indicRR = false;
            const bool blinkGate = roadLamps && (CTimer::m_snTimeInMilliseconds % 1000) < 500;

            if (!isBlownUp && blinkGate) {
                if (d.blinkMode == VehicleLightData::BlinkMode::Left) {
                    indicL = true;  indicLR = true;
                }
                else if (d.blinkMode == VehicleLightData::BlinkMode::Right) {
                    indicR = true;  indicRR = true;
                }
                else if (d.blinkMode == VehicleLightData::BlinkMode::Hazard) {
                    indicL = indicR = indicLR = indicRR = true;
                }

                if (d.dIndicatorsF && (indicL || indicR)) {
                    DrawIndicatorsFromDummy(v, d.dIndicatorsF, 3800, 3802, indicL, indicR, cameraLOD, LightDummyType::FrontIndicator);
                }
                if (d.dIndicatorsR && (indicLR || indicRR)) {
                    DrawIndicatorsFromDummy(v, d.dIndicatorsR, 3810, 3812, indicLR, indicRR, cameraLOD, LightDummyType::RearIndicator);
                }
            }

            if (!roadLamps) {
                // Record the first manual beam activation for diagnostics.
                static bool loggedHeliHeadlamp = false;
                if (baseFrontOn && d.userFrontOn && !loggedHeliHeadlamp) {
                    if (FILE* log = PluginLogFopen(GameLogPath("VehLightsDebug.txt"), "a")) {
                        fprintf(log, "[VehLights] Helicopter %d manual front lamp on (headlight position=%d, rear roles disabled)\n",
                            v->m_nModelIndex, int(d.hasVanillaHeadlightPos || !d.headlightPositions.empty()));
                        fclose(log);
                    }
                    loggedHeliHeadlamp = true;
                }
            }

            if (baseTailOn || alarmBlinkOn) {
                if (d.dTaillights2)
                    DrawMirroredFromDummy(v, d.dTaillights2, 3762, 3764, red, 0.40f, 60.0f * cameraLOD, 1, LightDummyType::RearTaillights2);
                else if (d.dTaillights1)
                    DrawMirroredFromDummy(v, d.dTaillights1, 3766, 3768, red, 0.40f, 60.0f * cameraLOD, 1, LightDummyType::RearTaillights2);
                else if (d.dTaillights)
                    DrawMirroredFromDummy(v, d.dTaillights, 3760, 3761, red, 0.40f, 60.0f * cameraLOD, 1, LightDummyType::RearTaillights2);
            }

            if (brakeOn && d.dBrakelights)
                DrawMirroredFromDummy(v, d.dBrakelights, 3720, 3722, red, 0.40f, 50.0f * cameraLOD, 8, LightDummyType::RearBrake);
            if (brakeOn && d.dBrakelightsM)
                DrawMirroredFromDummy(v, d.dBrakelightsM, 3720, 3722, red, 0.40f, 50.0f * cameraLOD, 8, LightDummyType::RearBrake);

            if (revOn && d.dReversing)
                DrawMirroredFromDummy(v, d.dReversing, 3740, 3742, white, 0.35f, 50.0f * cameraLOD, 8, LightDummyType::RearReverse);

            if (baseFogOn && d.dFoglights)
                DrawMirroredFromDummy(v, d.dFoglights, 3900, 3902, amber, 0.35f, 40.0f * cameraLOD, 1, LightDummyType::FrontHeadlights2);

            auto ApplyTexVec = [&](const std::vector<RwFrame*>& arr, bool on) {
                for (RwFrame* f : arr) {
                    if (!f) continue;
                    // A light may be an empty anchor with mesh descendants.
                    // ApplyTex handles the entire subtree, including ok/dam variants.
                    ApplyTex(v, f, on && NodeDamageAllows(v,f));
                }
                };

            if (d.texSwitchEnabled) {
                const bool brakeTexOn = brakeOn || (roadLamps && ShouldBrakeLightsBeOn(*v));
                // ★ 白天刹车灯兜底: 无刹车灯 dummy 且无刹车灯网格, 但有尾灯网格时,
                //   用尾灯网格代替刹车灯做贴图切换(夜晚尾灯已亮, 不启用)
                const bool brakeTexFallback = !isNight
                    && (v->m_nModelIndex == 219 || (!d.dBrakelights && !d.dBrakelightsM))
                    && d.brakesL.empty() && d.brakesM.empty() && d.brakesR.empty()
                    && (!d.taillightsL.empty() || !d.taillightsR.empty()
                        || !d.taillights2L.empty() || !d.taillights2M.empty()
                        || !d.taillights2R.empty());
                {
                    bool headTexOn = alarmActive ? alarmBlinkOn : baseFrontOn;
                    ApplyTexVec(d.headlightsL, headTexOn);
                    ApplyTexVec(d.headlightsR, headTexOn);
                ApplyTexVec(d.headlightPositions, headTexOn);
                ApplyTexVec(d.headlight1Positions, headTexOn);
                ApplyTexVec(d.headlight2Positions, headTexOn);

                }
                {
                    bool tailTexOn = alarmActive ? alarmBlinkOn : baseTailOn;
                    if (brakeTexFallback && brakeTexOn)
                        tailTexOn = true;
                    ApplyTexVec(d.taillightsL, tailTexOn);
                    ApplyTexVec(d.taillightsR, tailTexOn);
                    ApplyTexVec(d.taillights2L, tailTexOn);
                    ApplyTexVec(d.taillights2M, tailTexOn);
                    ApplyTexVec(d.taillights2R, tailTexOn);
                }

                for(auto f:d.indicatorsFList) ApplyTex(v,f,NodeDamageAllows(v,f) && (vehmirror::SourceRight(d,lightSpace,f)?indicR:indicL));
                for(auto f:d.indicatorsRList) ApplyTex(v,f,NodeDamageAllows(v,f) && (vehmirror::SourceRight(d,lightSpace,f)?indicRR:indicLR));
                ApplyTexVec(d.indicatorPositionsLF, indicL);
                ApplyTexVec(d.indicatorPositionsRF, indicR);
                ApplyTexVec(d.indicatorPositionsLR, indicLR);
                ApplyTexVec(d.indicatorPositionsRR, indicRR);
                auto applyIndicatorMeshes=[&](const std::vector<RwFrame*>& frames,bool rear){
                    for(auto f:frames)if(f){bool right=vehmirror::SourceRight(d,lightSpace,f);bool on=rear?(right?indicRR:indicLR):(right?indicR:indicL);ApplyTex(v,f,on && NodeDamageAllows(v,f));}
                };
                applyIndicatorMeshes(d.indicatorsLF,false);
                applyIndicatorMeshes(d.indicatorsRF,false);
                applyIndicatorMeshes(d.indicatorsLR,true);
                applyIndicatorMeshes(d.indicatorsRR,true);

                ApplyTexVec(d.brakesL, brakeTexOn);
                ApplyTexVec(d.brakesM, brakeTexOn);
                ApplyTexVec(d.brakesR, brakeTexOn);
                bool revTexOn = revOn && !isBike;
                ApplyTexVec(d.reversingL, revTexOn);
                ApplyTexVec(d.reversingR, revTexOn);

                ApplyTexVec(d.foglightsL, baseFogOn);
                ApplyTexVec(d.foglightsR, baseFogOn);
                ApplyTexVec(d.foglights, baseFogOn); // foglights_* ����

                for (RwFrame* cp : d.carplates) {
                    if (!cp) continue;
                    bool plateLit = vehflags::IsCarplateLitTime()
                        && (baseTailOn || alarmBlinkOn)
                        && !isBlownUp;
                    ApplyTexToPlateChain(v, cp, plateLit && CarplateFrameAllowsLight(v, cp));
                }
            }

            // -------------------------------------------------------
            // 警笛灯 (siren_<组>_<[序号]_><颜色序列>)
            //   亮 = 换 lightson 贴图 + 材质色设为该步颜色
            //   灭 = 换回 lights 贴图（网格始终在场, Remix 材质稳定）
            //   组内步骤时钟: step = (ms / StepMs) % 组循环长度
            // -------------------------------------------------------
            if (d.hasSiren && d.texSwitchEnabled && vehremix::s_sirenEnable) {
                // ★ 爆炸/损毁时强制走灭灯分支(恢复 lights 贴图 + 白色材质色)
                const bool sirenOn = v->m_nSirenOrAlarm != 0 && !isBlownUp;
                if (sirenOn) {
                    const unsigned int nowMs =
                        static_cast<unsigned int>(CTimer::m_snTimeInMilliseconds);
                    const unsigned int globalStepMs = vehremix::s_sirenStepMs > 0
                        ? (unsigned int)vehremix::s_sirenStepMs : 256u;
                    // ★ 闪烁加速: 玩家驾驶时按住喇叭(m_bHornEnabled=原版 horn
                    //   timer, 与原版 SFX_SIREN_FAST 同触发条件)或按住 Shift →
                    //   该组步长直接减半(不论步长来自 time_siren_ dummy 还是全局)
                    const bool hornHeld = v->m_bHornEnabled != 0;
                    const bool shiftHeld = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
                    const bool speedupActive = (hornHeld || shiftHeld)
                        && v->m_pDriver && v->m_pDriver == FindPlayerPed();
                    // 单个节点的亮/灭应用(含镜像侧)
                    const CRGBA kSirenOffColor{ 255, 255, 255, 255 };   // 灭灯恢复白色
                    auto sirenApplyNode = [&](const SirenLightNode& node, bool on, const CRGBA& col) {
                        vehlight::ApplyTex(v, node.frame, on);
                        if (node.mirrorFrame)
                            vehlight::ApplyTex(v, node.mirrorFrame, on);
                        if (!on) {
                            // ★ 灭灯: 材质色恢复为原版白色, 避免残留红/蓝
                            if (node.isDash) vehlight::SetFrameMaterialColor(node.frame, kSirenOffColor);
                            if (node.mirrorFrame)
                                if (node.isDash) vehlight::SetFrameMaterialColor(node.mirrorFrame, kSirenOffColor);
                        }
                        if (on && node.isDash) vehlight::SetFrameMaterialColor(node.frame, col);
                        if (node.mirrorFrame)
                            if (on && node.isDash) vehlight::SetFrameMaterialColor(node.mirrorFrame, col);
                        if (!vehremix::s_sirenLightEnable) return;
                        CVector sp = lightSpace.FramePosition(node.frame);
                        if(NodeDamageAllows(v,node.frame)) vehremix::DrawSphereLight(v, (unsigned int)node.lightId,
                            sp.x, sp.y, sp.z,
                            on ? (float)col.r : 0.f, on ? (float)col.g : 0.f, on ? (float)col.b : 0.f, 255.0f,
                            vehremix::s_sirenRadianceScale,
                            vehremix::s_sirenSphereRadius,
                            vehremix::s_sirenVolumetricScale);
                        if (node.mirrorFrame) {
                            // ★ siren2_ 镜像: 只镜像灯光(球灯画到对称位置, id+1000),
                            //   网格不克隆(建模侧自己放)
                            CVector mp = lightSpace.FramePosition(node.mirrorFrame);
                            if(NodeDamageAllows(v,node.mirrorFrame)) vehremix::DrawSphereLight(v, (unsigned int)(node.lightId + 1000),
                                mp.x, mp.y, mp.z,
                                on ? (float)col.r : 0.f, on ? (float)col.g : 0.f, on ? (float)col.b : 0.f, 255.0f,
                                vehremix::s_sirenRadianceScale,
                                vehremix::s_sirenSphereRadius,
                                vehremix::s_sirenVolumetricScale);
                        }
                        };
                    for (auto& kv : d.sirenGroups) {
                        const SirenLightGroup& grp = kv.second;
                        // ★ 组步长: time_siren_<组>_<ms> 覆盖全局 StepMs;
                        //   加速时直接减半
                        unsigned int stepMs = grp.stepMs > 0
                            ? (unsigned int)grp.stepMs : globalStepMs;
                        if (speedupActive)
                            stepMs = (stepMs + 1) / 2;
                        if (stepMs < 25) stepMs = 25;
                        // ★ 纯 static 组 cycleLength=0: 没有步骤时钟, static 灯仍要渲染
                        int p = 0;
                        if (grp.cycleLength > 0)
                            p = (int)((nowMs / stepMs) % (unsigned int)grp.cycleLength);
                        for (const auto& node : grp.nodes) {
                            if (!node.frame) continue;
                            // ★ siren 网格绑定了载具部件: 部件掉落/损坏(无_dam) → 灭灯
                            if (!SirenPartStateAllows(v, node)) {
                                sirenApplyNode(node, false, CRGBA(0, 0, 0, 255));
                                continue;
                            }
                            // ★ static 常亮灯: 不参与步骤时钟, 恒亮(取序列第一个颜色)
                            if (node.isStatic) {
                                if (!node.steps.empty()) {
                                    const SirenStepColor& sc = node.steps.front();
                                    sirenApplyNode(node, sc.on, sc.color);
                                }
                                else {
                                    sirenApplyNode(node, false, CRGBA(0, 0, 0, 255));
                                }
                                continue;
                            }
                            // 普通节点但组没有时钟(只有 static 节点撑不起 cycle) → 灭
                            if (grp.cycleLength <= 0) {
                                sirenApplyNode(node, false, CRGBA(0, 0, 0, 255));
                                continue;
                            }
                            const int first = node.startStep - 1;
                            if (p >= first && p < first + (int)node.steps.size()) {
                                const SirenStepColor& sc = node.steps[p - first];
                                sirenApplyNode(node, sc.on, sc.color);
                            }
                            else {
                                sirenApplyNode(node, false, CRGBA(0, 0, 0, 255));
                            }
                        }
                    }
                }
                else {
                    // 警笛关闭: 全部换回 lights + 材质色恢复白色
                    const CRGBA kSirenOffColor{ 255, 255, 255, 255 };
                    for (auto& kv : d.sirenGroups) {
                        for (const auto& node : kv.second.nodes) {
                            if (node.frame) {
                                vehlight::ApplyTex(v, node.frame, false);
                                if (node.isDash) vehlight::SetFrameMaterialColor(node.frame, kSirenOffColor);
                            }
                            if (node.mirrorFrame) {
                                vehlight::ApplyTex(v, node.mirrorFrame, false);
                                if (node.isDash) vehlight::SetFrameMaterialColor(node.mirrorFrame, kSirenOffColor);
                            }
                        }
                    }
                }
            }

            // ★ engineon 节点(engineon / engineon<数字>):
            //   引擎开 && 未爆炸 && (未绑定部件 或 部件未掉落) → 常亮 lightson
            //   否则 → lights(引擎关闭/损毁/部件掉落)
            // Resolve the selected extra on first render, after native vehicle construction.
            if (!d.taxiExtrasResolved && (v->m_nModelIndex == 168 || v->m_nModelIndex == 188)) {
                RpClumpForAllAtomics(cl, vehlight::CollectNativeTaxiExtra, &d);
                d.taxiExtrasResolved = true;
            }
            // The lights follow the native taxi mission script.
            if(!d.taxiLightFrames.empty()){
                const bool lit=!isBlownUp && vehtaxi::ActiveFor(v);
                unsigned taxiIndex=0;
                for(const auto& node:d.taxiLightFrames){
                    auto* f = node.frame;
                    const bool rendered=node.sign ? (RpAtomicGetFlags(node.sign)&rpATOMICRENDER)!=0
                                                   : CarplateFrameAllowsLight(v,f);
                    const bool active=rendered && NodeDamageAllows(v,f);
                    vehlight::ApplyTaxiTex(v,node,lit && active);
                    if(f && lit && active){
                        CVector p=lightSpace.FramePosition(f);
                        if (node.sign) {
                            const auto* sphere = RpAtomicGetWorldBoundingSphere(node.sign);
                            if (sphere) p = CVector(sphere->center.x, sphere->center.y, sphere->center.z);
                        }
                        vehremix::DrawSphereLight(v,57000u+taxiIndex,p.x,p.y,p.z,
                            255.f,255.f,128.f,255.f,vehremix::s_taxiRadiance,
                            vehremix::s_taxiRadius,vehremix::s_taxiVolumetric);
                    }
                    ++taxiIndex;
                }
            }
            if (!d.engineOnFrames.empty() && d.texSwitchEnabled) {
                const CRGBA kWhiteCol{ 255, 255, 255, 255 };
                for (RwFrame* f : d.engineOnFrames) {
                    if (!f) continue;
                    bool lit = v->bEngineOn != 0 && !isBlownUp;
                    if (lit) {
                        RwFrame* part = vehlight::FindBoundPartForDummy(v, f);
                        if (part && GetComponentDamageState(*v, part) == VehicleComponentState::Detached)
                            lit = false;
                    }
                    vehlight::ApplyTex(v, f, lit);
                    vehlight::SetFrameMaterialColor(f, kWhiteCol);
                }
            }

            // -------------------------------------------------------
            // RTX lights — special (marked) vehicles
            // Headlight dummies → disc light; all others → sphere light
            // -------------------------------------------------------
            CVector vehRight = lightSpace.right;
            constexpr float amberR = 255.0f;
            constexpr float amberG = 200.0f;
            constexpr float amberB = 20.0f;
            auto IsSingleCenterDummy = [&](RwFrame* dummy) {
                return dummy && lightSpace.IsCenter(lightSpace.FramePosition(dummy));
                };

            auto MirrorAvailable=[&](RwFrame* f) {return !SideBoundNode(f) || vehmirror::Find(d,f)!=nullptr;};
            auto MirrorPosition=[&](RwFrame* f) {return vehmirror::Position(d,lightSpace,f);};
            auto MirrorForward=[&](RwFrame* f) {return vehmirror::Forward(d,lightSpace,f);};
            // Helper: draw a disc light at a dummy and its mirror
            // allowL/allowR: 该侧灯光是否被部件状态允许(左右独立)
            // Authored dummy ownership, not current light validity, suppresses
            // mesh fallback. A broken dummy must never revive its bulb as another light.
            enum MeshKind { MeshHead, MeshTail, MeshBrake, MeshReverse, MeshIndicatorF, MeshIndicatorR, MeshFog };
            struct DummyOwner { RwFrame* part; MeshKind kind; };
            std::vector<DummyOwner> dummyOwners;
            auto owner=[&](RwFrame* f){ auto part=vehlight::FindAncestorPart(f);return part?part:RpClumpGetFrame(v->m_pRwClump); };
            auto gather=[&](auto&& self,RwFrame* f)->void {
                const char* raw=GetFrameNodeName(f);
                auto name=raw?vehlight::StripState(raw):std::string_view{};
                auto matches=[&](const auto& names){return std::find(names.begin(),names.end(),name)!=names.end();};
                int kind=-1;
                if(matches(kDummyHeadlightsNames)||matches(kDummyHeadlights1Names)||matches(kDummyHeadlights2Names))kind=MeshHead;
                else if(matches(kDummyTaillightsNames)||matches(kDummyTaillights1Names)||matches(kDummyTaillights2Names))kind=MeshTail;
                else if(matches(kDummyBrakelightsNames)||matches(kDummyBrakelightsMNames))kind=MeshBrake;
                else if(matches(kDummyReversingNames))kind=MeshReverse;
                else if(matches(kDummyIndicatorsLFNames)||matches(kDummyIndicatorsRFNames)||matches(kDummyIndicatorsFNames))kind=MeshIndicatorF;
                else if(matches(kDummyIndicatorsLRNames)||matches(kDummyIndicatorsRRNames)||matches(kDummyIndicatorsRNames))kind=MeshIndicatorR;
                else if(matches(kDummyFoglightsNames))kind=MeshFog;
                if(kind>=0){
                    dummyOwners.push_back({owner(f),MeshKind(kind)});
                    if(auto binding=vehmirror::Find(d,f))dummyOwners.push_back({binding->target,MeshKind(kind)});
                }
                for(auto child=f->child;child;child=child->next)self(self,child);
            };
            gather(gather,RpClumpGetFrame(v->m_pRwClump));
            auto prefersMesh=[&](RwFrame* f){
                auto part=owner(f);const char* name=GetFrameNodeName(part);
                return vehmirror::IsPairedPart(part) || (name &&
                    (!std::strncmp(name,"bump_front",10)||!std::strncmp(name,"bump_rear",9)));
            };
            auto meshOnly=[&](RwFrame* f,MeshKind kind){
                if(!f)return false;
                auto part=owner(f);
                if(prefersMesh(f))return true;
                for(auto& dummy:dummyOwners)if(dummy.part==part && dummy.kind==kind)return false;
                return true;
            };
            std::vector<RwFrame*> emittedMeshes;
            auto meshAvailable=[&](std::initializer_list<const std::vector<RwFrame*>*> lists,MeshKind kind){
                for(auto list:lists)for(auto f:*list){CVector pos;if(meshOnly(f,kind)&&NodeDamageAllows(v,f)&&MeshLightPosition(v,f,pos))return true;}
                return false;
            };
            std::vector<std::pair<RwFrame*,MeshKind>> priorityMeshes;
            auto remember=[&](const std::vector<RwFrame*>& frames,MeshKind kind){
                // Ownership survives hidden/damaged variants: do not resurrect
                // a dummy just because the mesh no longer emits this frame.
                for(auto f:frames)if(f && prefersMesh(f))priorityMeshes.push_back({f,kind});
            };
            remember(d.headlightsL,MeshHead);remember(d.headlightsR,MeshHead);
            remember(d.taillightsL,MeshTail);remember(d.taillightsR,MeshTail);
            remember(d.taillights2L,MeshTail);remember(d.taillights2M,MeshTail);remember(d.taillights2R,MeshTail);
            remember(d.brakesL,MeshBrake);remember(d.brakesM,MeshBrake);remember(d.brakesR,MeshBrake);
            remember(d.reversingL,MeshReverse);remember(d.reversingR,MeshReverse);
            remember(d.indicatorsLF,MeshIndicatorF);remember(d.indicatorsRF,MeshIndicatorF);
            remember(d.indicatorsLR,MeshIndicatorR);remember(d.indicatorsRR,MeshIndicatorR);
            remember(d.foglightsL,MeshFog);remember(d.foglightsR,MeshFog);remember(d.foglights,MeshFog);
            auto dummyAllowed=[&](RwFrame* dummy,MeshKind kind,bool right,bool mirrored=false){
                auto part=dummy?owner(dummy):RpClumpGetFrame(v->m_pRwClump);
                if(mirrored && dummy)if(auto binding=vehmirror::Find(d,dummy))part=binding->target;
                for(auto& mesh:priorityMeshes){
                    if(mesh.second!=kind)continue;
                    if(vehmirror::SourceRight(d,lightSpace,mesh.first)!=right)continue;
                    if(part==RpClumpGetFrame(v->m_pRwClump)||part==owner(mesh.first))return false;
                }
                return true;
            };
            auto DrawHeadDiscMirrored = [&](RwFrame* dummy, unsigned int idBase,
                bool allowL, bool allowR) {
                if (!dummy) return;
                if(vehmirror::SourceRight(d,lightSpace,dummy))std::swap(allowL,allowR);
                allowL=allowL && NodeDamageAllows(v,dummy);
                allowR=allowR && MirrorAvailable(dummy) && NodeDamageAllows(v,dummy,true);
                CVector fwd = lightSpace.FrameForward(dummy);
                CVector posL = lightSpace.FramePosition(dummy);
                if (allowL)
                    vehremix::DrawDiscLight(v, idBase,
                        posL.x, posL.y, posL.z,
                        fwd.x, fwd.y, fwd.z,
                        vehRight.x, vehRight.y, vehRight.z,
                        255.0f, 255.0f, 210.0f, 255.0f,
                        vehremix::s_hlRadianceScale,
                        vehremix::s_hlDiscXRadius,
                        vehremix::s_hlDiscYRadius,
                        vehremix::s_hlConeAngle,
                        vehremix::s_hlConeSoftness,
                        vehremix::s_hlFocusExponent,
                        vehremix::s_vol_Headlight);
                if (!isBike && allowR) { // ��������������
                    CVector posR = MirrorPosition(dummy);
                    fwd = MirrorForward(dummy);
                    vehremix::DrawDiscLight(v, idBase + 1u,
                        posR.x, posR.y, posR.z,
                        fwd.x, fwd.y, fwd.z,
                        vehRight.x, vehRight.y, vehRight.z,
                        255.0f, 255.0f, 210.0f, 255.0f,
                        vehremix::s_hlRadianceScale,
                        vehremix::s_hlDiscXRadius,
                        vehremix::s_hlDiscYRadius,
                        vehremix::s_hlConeAngle,
                        vehremix::s_hlConeSoftness,
                        vehremix::s_hlFocusExponent,
                        vehremix::s_vol_Headlight);
                }
                };

            // Helper: draw a sphere light at a dummy and its mirror
            // allowL/allowR: 该侧灯光是否被部件状态允许(左右独立)
            auto DrawSphereMirrored = [&](RwFrame* dummy, unsigned int idBase,
                float r, float g, float b,
                float radianceScale, float sphereRadius, float volumetricScale,
                bool allowL = true, bool allowR = true)
                {
                    if (!dummy) return;
                const MeshKind kind=idBase==5210u?MeshFog:idBase==5130u?MeshReverse:
                    (idBase==5120u||idBase==5122u)?MeshBrake:MeshTail;
                allowL=allowL && dummyAllowed(dummy,kind,false,vehmirror::SourceRight(d,lightSpace,dummy));
                allowR=allowR && dummyAllowed(dummy,kind,true,!vehmirror::SourceRight(d,lightSpace,dummy));
                if(vehmirror::SourceRight(d,lightSpace,dummy))std::swap(allowL,allowR);
                allowL=allowL && NodeDamageAllows(v,dummy);
                allowR=allowR && MirrorAvailable(dummy) && NodeDamageAllows(v,dummy,true);
                    CVector posL = lightSpace.FramePosition(dummy);
                    if (lightSpace.IsCenter(posL)) {
                        if (allowL && allowR)
                            vehremix::DrawSphereLight(v, idBase,
                                posL.x, posL.y, posL.z,
                                r, g, b, 255.0f,
                                radianceScale, sphereRadius, volumetricScale);
                        return;
                    }
                    if (allowL)
                        vehremix::DrawSphereLight(v, idBase,
                            posL.x, posL.y, posL.z,
                            r, g, b, 255.0f,
                            radianceScale, sphereRadius, volumetricScale);
                    if (!isBike && allowR) { // ��������
                        CVector posR = MirrorPosition(dummy);
                        vehremix::DrawSphereLight(v, idBase + 1u,
                            posR.x, posR.y, posR.z,
                            r, g, b, 255.0f,
                            radianceScale, sphereRadius, volumetricScale);
                    }
                };

            auto DrawSphereSingleFromDummySide = [&](RwFrame* dummy, unsigned int id,
                bool drawLeftSide, float r, float g, float b,
                float radianceScale, float sphereRadius, float volumetricScale)
                {
                    if (!dummy) return;
                    CVector base = lightSpace.FramePosition(dummy);
                    bool mirrored=!lightSpace.IsCenter(base) && (drawLeftSide==vehmirror::SourceRight(d,lightSpace,dummy));
                    if((mirrored && !MirrorAvailable(dummy)) || !NodeDamageAllows(v,dummy,mirrored))return;
                    if(mirrored) {
                        // A real counterpart takes priority over a virtual duplicate.
                        auto same=[&](const std::vector<RwFrame*>& frames) {
                            for(auto f:frames)if(f!=dummy &&
                                vehlight::StripState(GetFrameNodeName(f))==vehlight::StripState(GetFrameNodeName(dummy)) &&
                                vehmirror::SourceRight(d,lightSpace,f)!=vehmirror::SourceRight(d,lightSpace,dummy) &&
                                NodeDamageAllows(v,f))return true;
                            return false;
                        };
                        if(same(d.indicatorsFList) || same(d.indicatorsRList))return;
                    }

                    if (lightSpace.IsCenter(base)) {
                        vehremix::DrawSphereLight(v, id,
                            base.x, base.y, base.z,
                            r, g, b, 255.0f,
                            radianceScale, sphereRadius, volumetricScale);
                        return;
                    }
                    CVector mirror = MirrorPosition(dummy);
                    bool baseIsRight = vehmirror::SourceRight(d,lightSpace,dummy);
                    CVector posLeft = baseIsRight ? mirror : base;
                    CVector posRight = baseIsRight ? base : mirror;
                    const CVector& p = drawLeftSide ? posLeft : posRight;
                    vehremix::DrawSphereLight(v, id,
                        p.x, p.y, p.z,
                        r, g, b, 255.0f,
                        radianceScale, sphereRadius, volumetricScale);
                };

            // ★ 车灯部件绑定在载具部件上时, 按部件状态与 _ok/_dam 变体决定该侧灯光是否绘制
            //   (左右独立: wing_rf 坏只灭右侧灯, wing_lf 完好左侧灯保留)
            const bool hlL   = IsLightAllowedByPartState(v, d.headlightsL);
            const bool hlR   = IsLightAllowedByPartState(v, d.headlightsR);
            const bool tlL   = IsLightAllowedByPartState(v, d.taillightsL);
            const bool tlR   = IsLightAllowedByPartState(v, d.taillightsR);
            const bool tl2L  = IsLightAllowedByPartState(v, d.taillights2L);
            const bool tl2R  = IsLightAllowedByPartState(v, d.taillights2R);
            const bool bkL   = IsLightAllowedByPartState(v, d.brakesL);
            const bool bkR   = IsLightAllowedByPartState(v, d.brakesR);
            const bool bkM   = IsLightAllowedByPartState(v, d.brakesM);
            const bool rvL   = IsLightAllowedByPartState(v, d.reversingL);
            const bool rvR   = IsLightAllowedByPartState(v, d.reversingR);
            const bool indFL = IsLightAllowedByPartState(v, d.indicatorsLF);
            const bool indFR = IsLightAllowedByPartState(v, d.indicatorsRF);
            const bool indRL = IsLightAllowedByPartState(v, d.indicatorsLR);
            const bool indRR = IsLightAllowedByPartState(v, d.indicatorsRR);
            const bool fogL  = IsLightAllowedByPartState(v, d.foglightsL)
                            && IsLightAllowedByPartState(v, d.foglights);
            const bool fogR  = IsLightAllowedByPartState(v, d.foglightsR)
                            && IsLightAllowedByPartState(v, d.foglights);

            // Headlight disc lights (dHeadlights, dHeadlights1, dHeadlights2)
            if (!isBlownUp && (baseFrontOn || alarmBlinkOn)) {
                const bool roadHeadlight = roadLamps && CGame::currArea == 0;
                // dHeadlights (custom "headlights" dummy) — ����������������
                // ������������ (Problem 6)
                auto drawGroup=[&](const std::vector<RwFrame*>& positions,unsigned idBase,bool meshFallback) {
                    for(int side=0;side<(isBike?1:2);++side) {
                        RwFrame* selected=nullptr; bool mirror=false; bool useMesh=false;
                        auto choose=[&](const std::vector<RwFrame*>& candidates,bool allowMirror) {
                            for(auto f:candidates) {
                                const bool right=vehmirror::SourceRight(d,lightSpace,f);
                                const bool reflected=!isBike && right!=bool(side);
                                if(reflected && (!allowMirror || !MirrorAvailable(f)))continue;
                                if(allowMirror && !dummyAllowed(f,MeshHead,bool(side),reflected))continue;
                                if(!NodeDamageAllows(v,f,reflected))continue;
                                CVector meshPosition;if(!allowMirror && (!meshOnly(f,MeshHead) || !MeshLightPosition(v,f,meshPosition)))continue;
                                if(!reflected) {selected=f;mirror=false;return;}
                                if(!selected) {selected=f;mirror=true;}
                            }
                        };
                        choose(positions,true);
                        if(!selected && meshFallback) {
                            useMesh=true;
                            choose(d.headlightsL,false);
                            if(!selected)choose(d.headlightsR,false);
                        }
                        if(!selected)continue;
                        CVector pos=lightSpace.FramePosition(selected);
                        if(useMesh && !MeshLightPosition(v,selected,pos))continue;
                        if(useMesh)emittedMeshes.push_back(selected);
                        if(mirror)pos=MirrorPosition(selected);
                        CVector fwd=mirror?MirrorForward(selected):lightSpace.FrameForward(selected);
                        CVector axis=vehRight;
                        if(mirror)if(auto binding=vehmirror::Find(d,selected)) {auto m=vehmirror::World(*binding);axis={m.right.x,m.right.y,m.right.z};}
                        vehremix::DrawDiscLight(v,idBase+side,pos.x,pos.y,pos.z,
                            fwd.x,fwd.y,fwd.z,axis.x,axis.y,axis.z,
                            255.f,255.f,210.f,255.f,vehremix::s_hlRadianceScale,
                            vehremix::s_hlDiscXRadius,vehremix::s_hlDiscYRadius,
                            vehremix::s_hlConeAngle,vehremix::s_hlConeSoftness,vehremix::s_hlFocusExponent,
                            vehremix::s_vol_Headlight, roadHeadlight && idBase == 5100u);
                    }
                };
                if (!d.headlightPositions.empty() || !d.headlightsL.empty() || !d.headlightsR.empty()) {
                    drawGroup(d.headlightPositions,5100u,true);
                }
                else if (d.hasVanillaHeadlightPos) {
                    // Vanilla vehicle: m_avDummyPos[0] stores the headlights local position.
                    // Mirror to get the left position (same calculation as original game).
                    CVector posR = lightSpace.Point(d.vanillaHeadlightLocalPos);
                    CVector posL = isBike ? posR : lightSpace.Mirror(posR);
                    CVector fwd = lightSpace.forward;
                    if (hlL && dummyAllowed(nullptr,MeshHead,false))
                        vehremix::DrawDiscLight(v, 5100u,
                            posL.x, posL.y, posL.z,
                            fwd.x, fwd.y, fwd.z,
                            vehRight.x, vehRight.y, vehRight.z,
                            255.0f, 255.0f, 210.0f, 255.0f,
                            vehremix::s_hlRadianceScale,
                            vehremix::s_hlDiscXRadius, vehremix::s_hlDiscYRadius,
                            vehremix::s_hlConeAngle, vehremix::s_hlConeSoftness, vehremix::s_hlFocusExponent,
                            vehremix::s_vol_Headlight, roadHeadlight);
                    if (!isBike && hlR && dummyAllowed(nullptr,MeshHead,true)) {
                        vehremix::DrawDiscLight(v, 5101u,
                            posR.x, posR.y, posR.z,
                            fwd.x, fwd.y, fwd.z,
                            vehRight.x, vehRight.y, vehRight.z,
                            255.0f, 255.0f, 210.0f, 255.0f,
                            vehremix::s_hlRadianceScale,
                            vehremix::s_hlDiscXRadius, vehremix::s_hlDiscYRadius,
                            vehremix::s_hlConeAngle, vehremix::s_hlConeSoftness, vehremix::s_hlFocusExponent,
                            vehremix::s_vol_Headlight, roadHeadlight);
                    }
                }
                // dHeadlights1/dHeadlights2 — custom dummies, use FrameWorldPos directly
                drawGroup(d.headlight1Positions,5102u,false);
                drawGroup(d.headlight2Positions,5104u,false);
            }

            // Taillight sphere lights
            // ★ 贴图切换载具(TXD 含 lights/lightson): 夜晚尾灯由 lightson 贴图自发光表现,
            //   不再设置 RTX 尾灯球灯, 避免双亮(刹车灯/倒车灯不受影响)
            const bool skipTailRTX = isNight && d.texSwitchEnabled;
            vehremix::SetTailFlareOnly(v, skipTailRTX);
            // Even when the housing material owns illumination, retain these
            // same positions/damage checks for flare. The bridge skips its sphere.
            if (!isBlownUp && (baseTailOn || alarmBlinkOn)) {
                // custom taillights dummy — use cached local position for reliable world coords
                if (d.hasTaillightsCache) {
                    if(d.taillightCacheFrame) DrawSphereMirrored(d.taillightCacheFrame,5110u,
                        255.f,40.f,40.f,vehremix::s_tlRadianceScale,vehremix::s_tlSphereRadius,
                        vehremix::s_vol_Taillight,tlL,tlR);
                }
                else if (d.hasVanillaTaillightPos && !meshAvailable({&d.taillightsL,&d.taillightsR},MeshTail)) {
                    // Vanilla vehicle: m_avDummyPos[1] stores the taillights local position.
                    CVector posR = lightSpace.Point(d.vanillaTaillightLocalPos);
                    CVector posL = isBike ? posR : lightSpace.Mirror(posR);
                    if (tlL && dummyAllowed(nullptr,MeshTail,false))
                        vehremix::DrawSphereLight(v, 5110u,
                            posL.x, posL.y, posL.z,
                            255.0f, 40.0f, 40.0f, 255.0f,
                            vehremix::s_tlRadianceScale, vehremix::s_tlSphereRadius, vehremix::s_vol_Taillight);
                    if (!isBike && tlR && dummyAllowed(nullptr,MeshTail,true)) {
                        vehremix::DrawSphereLight(v, 5111u,
                            posR.x, posR.y, posR.z,
                            255.0f, 40.0f, 40.0f, 255.0f,
                            vehremix::s_tlRadianceScale, vehremix::s_tlSphereRadius, vehremix::s_vol_Taillight);
                    }
                }
                // ★ taillights1/taillights2 独立额外尾灯(类似 headlights1/2 的做法)
                //   若某帧已被用作主尾灯(5110/5111)的位置源则跳过, 避免重复
                if (d.dTaillights1 && d.dTaillights1 != d.taillightCacheFrame)
                    DrawSphereMirrored(d.dTaillights1, 5124u,
                        255.0f, 40.0f, 40.0f,
                        vehremix::s_tlRadianceScale, vehremix::s_tlSphereRadius, vehremix::s_vol_Taillight,
                        tlL, tlR);
                if (d.dTaillights2 && d.dTaillights2 != d.taillightCacheFrame)
                    DrawSphereMirrored(d.dTaillights2, 5126u,
                        255.0f, 40.0f, 40.0f,
                        vehremix::s_tlRadianceScale, vehremix::s_tlSphereRadius, vehremix::s_vol_Taillight,
                        tl2L, tl2R);
            }

            // Brakelight sphere lights
            if (roadLamps && !isBlownUp) {
                if (d.dBrakelights)
                    DrawSphereMirrored(d.dBrakelights, 5120u,
                        (brakeOn?255.f:0.f), (brakeOn?40.f:0.f), (brakeOn?40.f:0.f),
                        vehremix::s_blRadianceScale, vehremix::s_blSphereRadius, vehremix::s_vol_Brakelight,
                        bkL, bkR);
                if (d.dBrakelightsM)
                    DrawSphereMirrored(d.dBrakelightsM, 5122u,
                        (brakeOn?255.f:0.f), (brakeOn?40.f:0.f), (brakeOn?40.f:0.f),
                        vehremix::s_blRadianceScale, vehremix::s_blSphereRadius, vehremix::s_vol_Brakelight,
                        bkM, bkM);
                // Fallback: no dedicated brake dummy → use taillight position
                if (!d.dBrakelights && !d.dBrakelightsM && !meshAvailable({&d.brakesL,&d.brakesM,&d.brakesR},MeshBrake)) {
                    if (d.hasTaillightsCache) {
                        if(d.taillightCacheFrame) DrawSphereMirrored(d.taillightCacheFrame,5120u,
                            (brakeOn?255.f:0.f),(brakeOn?40.f:0.f),(brakeOn?40.f:0.f),vehremix::s_blRadianceScale,vehremix::s_blSphereRadius,
                            vehremix::s_vol_Brakelight,bkL,bkR);
                    }
                    else if (d.hasVanillaTaillightPos) {
                        CVector posR = lightSpace.Point(d.vanillaTaillightLocalPos);
                        CVector posL = isBike ? posR : lightSpace.Mirror(posR);
                        if (bkL && dummyAllowed(nullptr,MeshBrake,false))
                            vehremix::DrawSphereLight(v, 5120u,
                                posL.x, posL.y, posL.z,
                                (brakeOn?255.f:0.f), (brakeOn?40.f:0.f), (brakeOn?40.f:0.f), 255.0f,
                                vehremix::s_blRadianceScale, vehremix::s_blSphereRadius, vehremix::s_vol_Brakelight);
                        if (!isBike && bkR && dummyAllowed(nullptr,MeshBrake,true)) {
                            vehremix::DrawSphereLight(v, 5121u,
                                posR.x, posR.y, posR.z,
                                (brakeOn?255.f:0.f), (brakeOn?40.f:0.f), (brakeOn?40.f:0.f), 255.0f,
                                vehremix::s_blRadianceScale, vehremix::s_blSphereRadius, vehremix::s_vol_Brakelight);
                        }
                    }
                }
            }

            // Reversing light sphere lights
            if (roadLamps && !isBlownUp && !isBike) {
                if (d.dReversing) {
                    DrawSphereMirrored(d.dReversing, 5130u,
                        (revOn?255.f:0.f), (revOn?255.f:0.f), (revOn?255.f:0.f),
                        vehremix::s_rvRadianceScale, vehremix::s_rvSphereRadius, vehremix::s_vol_Reversing,
                        rvL, rvR);
                }
                else if(!meshAvailable({&d.reversingL,&d.reversingR},MeshReverse)) {
                    // Fallback: no dedicated reversing dummy → use taillight position
                    if (d.hasTaillightsCache) {
                        if(d.taillightCacheFrame) DrawSphereMirrored(d.taillightCacheFrame,5130u,
                            (revOn?255.f:0.f),(revOn?255.f:0.f),(revOn?255.f:0.f),vehremix::s_rvRadianceScale,vehremix::s_rvSphereRadius,
                            vehremix::s_vol_Reversing,rvL,rvR);
                    }
                    else if (d.hasVanillaTaillightPos) {
                        CVector posR = lightSpace.Point(d.vanillaTaillightLocalPos);
                        CVector posL = isBike ? posR : lightSpace.Mirror(posR);
                        if (rvL && dummyAllowed(nullptr,MeshReverse,false))
                            vehremix::DrawSphereLight(v, 5130u,
                                posL.x, posL.y, posL.z,
                                (revOn?255.f:0.f), (revOn?255.f:0.f), (revOn?255.f:0.f), 255.0f,
                                vehremix::s_rvRadianceScale, vehremix::s_rvSphereRadius, vehremix::s_vol_Reversing);
                        if (!isBike && rvR && dummyAllowed(nullptr,MeshReverse,true)) {
                            vehremix::DrawSphereLight(v, 5131u,
                                posR.x, posR.y, posR.z,
                                (revOn?255.f:0.f), (revOn?255.f:0.f), (revOn?255.f:0.f), 255.0f,
                                vehremix::s_rvRadianceScale, vehremix::s_rvSphereRadius, vehremix::s_vol_Reversing);
                        }
                    }
                }
            }

            // Per side: explicit dummy, paired dummy (direct/mirror), visible bulb mesh.
            if (!isBlownUp) {
                const bool left=d.blinkMode==VehicleLightData::BlinkMode::Left || d.blinkMode==VehicleLightData::BlinkMode::Hazard;
                const bool right=d.blinkMode==VehicleLightData::BlinkMode::Right || d.blinkMode==VehicleLightData::BlinkMode::Hazard;
                const float flashR=blinkGate?amberR:0.f,flashG=blinkGate?amberG:0.f,flashB=blinkGate?amberB:0.f;
                std::vector<RwFrame*> drawnCenters;
                auto drawSide=[&](const std::vector<RwFrame*>& singles,const std::vector<RwFrame*>& pairs,
                    const std::vector<RwFrame*>& meshes,bool sideRight,bool on,unsigned baseId) {
                    if(!on)return;
                    auto valid=[&](RwFrame* f,bool mirror,bool mesh) {
                        if(!NodeDamageAllows(v,f,mirror))return false;
                        if(!mesh && !dummyAllowed(f,baseId<60000u?MeshIndicatorF:MeshIndicatorR,sideRight,mirror))return false;
                        if(mirror && !MirrorAvailable(f))return false;
                        CVector p;return !mesh || (meshOnly(f,baseId<60000u?MeshIndicatorF:MeshIndicatorR) && MeshLightPosition(v,f,p));
                    };
                    vehsource::ForSide(singles,pairs,meshes,sideRight,
                        [&](RwFrame* f){return vehmirror::SourceRight(d,lightSpace,f);},valid,
                        [&](RwFrame* f,bool mirror,bool mesh,unsigned index) {
                            CVector p;
                            if(mesh) {if(!MeshLightPosition(v,f,p))return;emittedMeshes.push_back(f);}
                            else p=mirror?MirrorPosition(f):lightSpace.FramePosition(f);
                            if(!mesh && !SideBoundNode(f) && lightSpace.IsCenter(p)) {
                                if(std::find(drawnCenters.begin(),drawnCenters.end(),f)!=drawnCenters.end())return;
                                drawnCenters.push_back(f);
                            }
                            vehremix::DrawSphereLight(v,baseId+index,p.x,p.y,p.z,
                                flashR,flashG,flashB,255.f,vehremix::s_indRadianceScale,
                                vehremix::s_indSphereRadius,vehremix::s_vol_Indicator);
                        });
                };
                drawSide(d.indicatorPositionsLF,d.indicatorsFList,d.indicatorsLF,false,left,58000u);
                drawSide(d.indicatorPositionsRF,d.indicatorsFList,d.indicatorsRF,true,right,59000u);
                drawSide(d.indicatorPositionsLR,d.indicatorsRList,d.indicatorsLR,false,left,60000u);
                drawSide(d.indicatorPositionsRR,d.indicatorsRList,d.indicatorsRR,true,right,61000u);
            }

            // Exactly one source per eligible mesh frame. No automatic mirroring.
            auto emitMeshes=[&](std::initializer_list<const std::vector<RwFrame*>*> lists,MeshKind kind,
                bool on,unsigned idBase,float cr,float cg,float cb,float intensity,float radius,float volume){
                unsigned index=0;
                for(auto list:lists)for(auto f:*list){
                    unsigned id=idBase+index++;
                    bool emitOn=on;
                    if(f && (kind==MeshIndicatorF || kind==MeshIndicatorR)){
                        bool right=vehmirror::SourceRight(d,lightSpace,f);
                        emitOn=blinkGate && (d.blinkMode==VehicleLightData::BlinkMode::Hazard || d.blinkMode==(right?VehicleLightData::BlinkMode::Right:VehicleLightData::BlinkMode::Left));
                    }
                    if(!emitOn||isBlownUp||!meshOnly(f,kind)||!NodeDamageAllows(v,f))continue;
                    if(std::find(emittedMeshes.begin(),emittedMeshes.end(),f)!=emittedMeshes.end())continue;
                    CVector pos;if(!MeshLightPosition(v,f,pos))continue;
                    emittedMeshes.push_back(f);
                    if(kind==MeshHead){
                        auto forward=lightSpace.FrameForward(f);
                        vehremix::DrawDiscLight(v,id,pos.x,pos.y,pos.z,forward.x,forward.y,forward.z,
                            vehRight.x,vehRight.y,vehRight.z,cr,cg,cb,255.f,intensity,
                            vehremix::s_hlDiscXRadius,vehremix::s_hlDiscYRadius,vehremix::s_hlConeAngle,
                            vehremix::s_hlConeSoftness,vehremix::s_hlFocusExponent,volume);
                    }else vehremix::DrawSphereLight(v,id,pos.x,pos.y,pos.z,cr,cg,cb,255.f,intensity,radius,volume);
                }
            };
            emitMeshes({&d.headlightsL,&d.headlightsR},MeshHead,baseFrontOn||alarmBlinkOn,100000u,255,255,210,vehremix::s_hlRadianceScale,0,vehremix::s_vol_Headlight);
            emitMeshes({&d.taillightsL,&d.taillightsR,&d.taillights2L,&d.taillights2M,&d.taillights2R},MeshTail,(baseTailOn||alarmBlinkOn),110000u,255,40,40,vehremix::s_tlRadianceScale,vehremix::s_tlSphereRadius,vehremix::s_vol_Taillight);
            emitMeshes({&d.brakesL,&d.brakesM,&d.brakesR},MeshBrake,brakeOn,120000u,255,40,40,vehremix::s_blRadianceScale,vehremix::s_blSphereRadius,vehremix::s_vol_Brakelight);
            emitMeshes({&d.reversingL,&d.reversingR},MeshReverse,revOn&&!isBike,130000u,255,255,255,vehremix::s_rvRadianceScale,vehremix::s_rvSphereRadius,vehremix::s_vol_Reversing);
            emitMeshes({&d.indicatorsLF},MeshIndicatorF,indicL,140000u,255,200,0,vehremix::s_indRadianceScale,vehremix::s_indSphereRadius,vehremix::s_vol_Indicator);
            emitMeshes({&d.indicatorsRF},MeshIndicatorF,indicR,150000u,255,200,0,vehremix::s_indRadianceScale,vehremix::s_indSphereRadius,vehremix::s_vol_Indicator);
            emitMeshes({&d.indicatorsLR},MeshIndicatorR,indicLR,160000u,255,200,0,vehremix::s_indRadianceScale,vehremix::s_indSphereRadius,vehremix::s_vol_Indicator);
            emitMeshes({&d.indicatorsRR},MeshIndicatorR,indicRR,170000u,255,200,0,vehremix::s_indRadianceScale,vehremix::s_indSphereRadius,vehremix::s_vol_Indicator);
            emitMeshes({&d.foglightsL,&d.foglightsR,&d.foglights},MeshFog,baseFogOn,180000u,255,200,0,vehremix::s_fogRadianceScale,vehremix::s_fogSphereRadius,vehremix::s_vol_Foglight);

            // Foglight sphere lights
            if (!isBlownUp && baseFogOn && d.dFoglights && (fogL || fogR)) {
                // ★ 部件损坏/掉落时按 _ok/_dam 变体规则灭灯(IsLightAllowedByPartState)
                DrawSphereMirrored(d.dFoglights, 5210u,
                    amberR, amberG, amberB,
                    vehremix::s_fogRadianceScale, vehremix::s_fogSphereRadius, vehremix::s_vol_Foglight,
                    fogL, fogR);
            }

            // ★ 尾气 emitter 板：挂载失败重试 + 显隐跟随原 quad 逻辑
            //   （引擎开 && 未爆炸 && 类型 && !NO_EXHAUST && Enable）。
            //   隐藏时板不绘制 → remix 不捕获 → Toolkit 粒子不生成。
            //   类型逻辑：NO_EXHAUST 不挂；单排气只挂主板；DBL 挂主+镜像(x取反)。
            //   exhaust2 板（帧名 exhaust2）逻辑完全相同, 同样受 DBL_EXHAUST 镜像。
            if (d.hasVanillaExhaustPos || d.hasExhaust1Pos || d.hasExhaust2Pos) {
                const bool dblExh = d.exhaustDblFlag
                    || (vehremix::s_exhaustBikeAlwaysDouble && v->m_nVehicleClass == VEHICLE_BIKE);
                if (v->m_pRwClump) {
                    if (d.hasVanillaExhaustPos) {
                        const CVector mainPos = d.vanillaExhaustLocalPos;
                        // ★ 主口/镜像口独立重试（flag 未就绪时先挂主口，之后补镜像）。
                        //   与初始化一致：镜像先挂、主板后挂（主板排列表头）
                        if (dblExh && !d.exhaustPlateAtomic2)
                            Exhaust_AttachPlate(v, d, mainPos, true);
                        if (!d.exhaustPlateAtomic)
                            Exhaust_AttachPlate(v, d, mainPos, false);
                    }
                    if (d.hasExhaust1Pos) {
                        const CVector pos2 = d.cachedExhaust1LocalPos;
                        // ★ exhaust1 同样按 DBL_EXHAUST 镜像
                        if (dblExh && !d.exhaust1PlateAtomic2)
                            Exhaust1_AttachPlate(v, d, pos2, true);
                        if (!d.exhaust1PlateAtomic)
                            Exhaust1_AttachPlate(v, d, pos2, false);
                    }
                    if (d.hasExhaust2Pos) {
                        const CVector pos2 = d.cachedExhaust2LocalPos;
                        // ★ exhaust2 同样按 DBL_EXHAUST 镜像
                        if (dblExh && !d.exhaust2PlateAtomic2)
                            Exhaust2_AttachPlate(v, d, pos2, true);
                        if (!d.exhaust2PlateAtomic)
                            Exhaust2_AttachPlate(v, d, pos2, false);
                    }
                }
                bool plateVisible = vehremix::IsExhaustSmokeEnabled() && v->bEngineOn && !isBlownUp
                    && (v->m_nVehicleClass == VEHICLE_AUTOMOBILE
                        || v->m_nVehicleClass == VEHICLE_BIKE);
                if (plateVisible && d.exhaustNoFlag)
                    plateVisible = false;   // NO_EXHAUST（缓存）
                vehremixcoords::UpdateExhaustPlates(v,d,lightSpace);
                SetExhaustPlateVisible(d, plateVisible && !migrationfx::ExhaustOwns());

                // ★ 运行时诊断：玩家车辆每 2s 打印主/镜像板实际状态
                //   （atomic 指针 / rpATOMICRENDER flag / frame 世界位置）
                CPed* ply = FindPlayerPed();
                const bool isPlayerVeh = ply
                    && ply->m_ePedState == PEDSTATE_DRIVING && ply->m_pVehicle == v;
                if (isPlayerVeh && CTimer::m_snTimeInMilliseconds - s_exhDiagLastMs >= 2000) {
                    s_exhDiagLastMs = CTimer::m_snTimeInMilliseconds;
                    FILE* f = nullptr;
                    PluginLogFopenS(&f, GameLogPath("VehLightsDebug.txt"), "a");
                    if (f) {
                        RwMatrix* m1 = d.exhaustPlateFrame ? RwFrameGetLTM(d.exhaustPlateFrame) : nullptr;
                        RwMatrix* m2 = d.exhaustPlateFrame2 ? RwFrameGetLTM(d.exhaustPlateFrame2) : nullptr;
                        fprintf(f, "[ExhDiag] model=%d dbl=%d main=%p f=0x%X pos=(%.2f,%.2f,%.2f) mirror=%p f2=0x%X pos2=(%.2f,%.2f,%.2f)\n",
                            v->m_nModelIndex, dblExh,
                            (void*)d.exhaustPlateAtomic,
                            d.exhaustPlateAtomic ? RpAtomicGetFlags(d.exhaustPlateAtomic) : 0u,
                            m1 ? m1->pos.x : 0.0f, m1 ? m1->pos.y : 0.0f, m1 ? m1->pos.z : 0.0f,
                            (void*)d.exhaustPlateAtomic2,
                            d.exhaustPlateAtomic2 ? RpAtomicGetFlags(d.exhaustPlateAtomic2) : 0u,
                            m2 ? m2->pos.x : 0.0f, m2 ? m2->pos.y : 0.0f, m2 ? m2->pos.z : 0.0f);
                        fclose(f);
                    }
                }
            }

            // Exhaust smoke quads
            if (vehremix::IsExhaustSmokeEnabled() && v->bEngineOn && !isBlownUp) {
                // ★ 类型过滤(第一道闸)：原版只有汽车(Automobile.cpp)/摩托(Bike.cpp)
                //   有尾气代码, 船/直升机/飞机/火车直接排除,
                //   即使模型误带 exhaust 数据也不画 quad。
                if (v->m_nVehicleClass == VEHICLE_AUTOMOBILE
                    || v->m_nVehicleClass == VEHICLE_BIKE) {
                    // NO_EXHAUST / DBL_EXHAUST：handling uFlags（原版 quad 逻辑，初始化时缓存）
                    const bool noExhaust = d.exhaustNoFlag;
                    const bool doubleExhaust = d.exhaustDblFlag;

                    if (!noExhaust) {
                        const bool mirror=doubleExhaust || (vehremix::s_exhaustBikeAlwaysDouble && isBike);
                        const CVector camera=TheCamera.GetPosition();
                        const float maxDistance=migrationfx::ExhaustOwns()?migrationfx::exhaustRange:vehremix::s_exhaustEmitterMaxDist;
                        for (auto socket:vehremixcoords::ExhaustSockets(d)) {
                            if (!socket.present) continue;
                            for (int side=0;side<(mirror?2:1);++side) {
                                const RwMatrix world=vehremixcoords::EmitterMatrix(lightSpace,socket.frame,socket.fallback,side!=0);
                                const CVector pos{world.pos.x,world.pos.y,world.pos.z};
                                const CVector delta=pos-camera;
                                if (vehlight::Dot(delta,delta)>maxDistance*maxDistance) continue;
                                if (migrationfx::ExhaustOwns()) migrationfx::Exhaust(world);
                                else vehremix::DrawExhaustSmoke(v,0u,pos.x,pos.y,pos.z,world.at.x,world.at.y,world.at.z,&world);
                            }
                        }
                    }
                }
            }

            // Carplate sphere lights
            const bool plateLit = vehflags::IsCarplateLitTime()
                && (baseTailOn || alarmBlinkOn)
                && !isBlownUp;
            unsigned int cpId = 5220u;
            for (RwFrame* cp : d.carplates) {
                const unsigned int id=cpId++;
                if (!plateLit || !CarplateFrameAllowsLight(v,cp)) {
                    const uint64_t hash=vehremix::MakeHash(v,id);
                    auto it=vehremix::s_cache.find(hash);
                    if (it!=vehremix::s_cache.end()) vehremix::DimLight(it->second,hash);
                    continue;
                }
                CVector pos = lightSpace.FramePosition(cp);
                vehremix::DrawSphereLight(v, id,
                    pos.x, pos.y, pos.z,
                    153.0f, 153.0f, 127.5f, 255.0f,
                    vehremix::s_cpRadianceScale, vehremix::s_cpSphereRadius, vehremix::s_vol_Carplate);
            }
            };

        // UI
        Events::menuDrawingEvent += [] {
            float screenW = static_cast<float>(RsGlobal.maximumWidth);
            float screenH = static_cast<float>(RsGlobal.maximumHeight);
            CFont::SetScale(0.5f, 1.0f);
            CFont::SetColor(CRGBA(255, 255, 255, 255));
            CFont::SetJustifyOff();
            CFont::SetRightJustifyOn();
            CFont::SetFontStyle(1);
            CFont::SetPropOn();
            CFont::SetWrapx(screenW);
            wchar_t text[64];
            swprintf_s(text, L"Advanced VehLights by 351");
            float x = screenW - 20.0f;
            float y = screenH - 30.0f;
            CFont::PrintString(x, y, text);
            };
    }
};

VehicleLightsPlugin gVehicleLightsPlugin;

#include "settings_panel/LightingBindings.h"

vc_lighting::List vc_lighting::vehicles() {
    static const Control items[] = {
        {"RTXLights", "HeadlightRadianceScale", "车头灯强度", "Headlamp intensity", 100, 0, 2000, &vehremix::s_hlRadianceScale},
        {"RTXLights", "HeadlightDiscXRadius", "车头灯横向半径", "Headlamp horizontal radius", .15f, .001f, 3, &vehremix::s_hlDiscXRadius},
        {"RTXLights", "HeadlightDiscYRadius", "车头灯纵向半径", "Headlamp vertical radius", .10f, .001f, 3, &vehremix::s_hlDiscYRadius},
        {"RTXLights", "HeadlightShapingConeAngle", "车头灯锥角（度）", "Headlamp cone (degrees)", 70, 1, 90, &vehremix::s_hlConeAngle},
        {"RTXLights", "HeadlightShapingConeSoftness", "车头灯边缘柔和度", "Headlamp cone softness", .2f, 0, 1, &vehremix::s_hlConeSoftness},
        {"RTXLights", "HeadlightShapingFocusExponent", "车头灯聚光指数", "Headlamp focus exponent", 2, 0, 20000, &vehremix::s_hlFocusExponent},
        {"RTXLights", "TaillightRadianceScale", "尾灯强度", "Tail lamp intensity", 50, 0, 1000, &vehremix::s_tlRadianceScale},
        {"RTXLights", "TaillightSphereRadius", "尾灯半径", "Tail lamp radius", .08f, .001f, 3, &vehremix::s_tlSphereRadius},
        {"RTXLights", "BrakelightRadianceScale", "刹车灯强度", "Brake lamp intensity", 80, 0, 1000, &vehremix::s_blRadianceScale},
        {"RTXLights", "BrakelightSphereRadius", "刹车灯半径", "Brake lamp radius", .08f, .001f, 3, &vehremix::s_blSphereRadius},
        {"RTXLights", "ReversingRadianceScale", "倒车灯强度", "Reverse lamp intensity", 60, 0, 1000, &vehremix::s_rvRadianceScale},
        {"RTXLights", "IndicatorRadianceScale", "转向灯强度", "Turn signal intensity", 40, 0, 1000, &vehremix::s_indRadianceScale},
        {"RTXLights", "FoglightRadianceScale", "雾灯强度", "Fog lamp intensity", 60, 0, 1000, &vehremix::s_fogRadianceScale},
        {"RTXLights", "CarplateRadianceScale", "牌照灯强度", "License plate lamp intensity", 20, 0, 1000, &vehremix::s_cpRadianceScale},
        {"TaxiLight", "RadianceScale", "出租车顶灯强度", "Taxi sign intensity", 20, 0, 1000, &vehremix::s_taxiRadiance},
        {"Siren", "LightRadianceScale", "警灯强度", "Emergency lamp intensity", 60, 0, 1000, &vehremix::s_sirenRadianceScale},
        {"Siren", "LightVolumetricScale", "警灯体积光", "Emergency lamp volumetric scale", 1, 0, 50, &vehremix::s_sirenVolumetricScale},
    };
    return items;
}

