#include "GameLogPath.h"
#include "CPools.h"
#include "CBuilding.h"
#include "CCamera.h"
#include "CClock.h"
#include "CMenuManager.h"
#include "CModelInfo.h"
#include "CRenderer.h"
#include "CScene.h"
#include "CSimpleModelInfo.h"
#include "CStreaming.h"
#include "CTimer.h"
#include "CWorld.h"
#include "common.h"
#include "plugin.h"
#ifdef REMIXCORE_EMBEDDED
#include "NoCullModule.h"
#endif
// VC 1.0 EN, x86. Experimental replacement for H:/patch2.cpp.
// Static analysis of the user's EXE/MVL 0.98e; in-game validation is still required.
// Leave CEntity function entries and all MVL/model-streaming hooks intact.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <float.h>
#include <algorithm>
#include <vector>
#include "ConfigIni.h"
#include "../../include/nocull/LogSwitch.h"
#include "NativePairedLodPolicy.h"
#include "OffscreenSectorFeed.h"
#ifdef REMIXCORE_EMBEDDED
#include "WorldMeshModule.h"
#endif

static HANDLE logFile = INVALID_HANDLE_VALUE;
static float radiusSq = 300.0f * 300.0f, scanRadius = 300.0f;
static bool extraScan = true;
static unsigned cappedFrames;
// VC advances an off-screen ped's animation clock, but skips the full
// keyframe-to-bone-matrix update. Mirror/reflection renderers can still reuse
// those stale skinned matrices, so complete the update for nearby peds only.
static bool offscreenPedAnimation = true;
static float offscreenPedAnimationRadius = 200.0f;
static float offscreenPedAnimationRadiusSq = 200.0f * 200.0f;
static unsigned offscreenAnimCallSites;
static unsigned offscreenAnimCalls;
static unsigned offscreenAnimForced;
static void (__cdecl* originalAnimUpdate)(RpClump*, float, bool) =
    (void (__cdecl*)(RpClump*, float, bool))0x404690;
static void* originalSimple = (void*)0x4885D0;
static void* originalComplex = (void*)0x488250;
static void* originalVisible = (void*)0x488720;
static void* scanResume = (void*)0x4C8F59;
static void* originalOcclusion = (void*)0x634AE0;
static bool skipOcclusion = true, diagnostics = true;
static unsigned scanFrames, scanCandidates, forcedVisibility, bypassedOcclusion;
static float rearStaticCullDistance;
static unsigned rearStaticRetained, rearStaticFallbacks;
static unsigned verdicts[4];
static float maxVisibleSq, maxRequestSq;
static float nearScanRadius = 350.0f;
static bool airborneTrimSupplemental;
static constexpr float kAirborneEnterHeight = 75.0f, kAirborneExitHeight = 60.0f;
static constexpr float kNearSurfaceHeight = 12.0f, kLowerGroundProbeDrop = 60.0f;
static constexpr float kLateralGroundProbeDistance = 72.0f, kLateralGroundTolerance = 12.0f;
struct AerialView {
    float sampleX, sampleY, sampleZ, groundZ, height;
    DWORD sampleTime;
    const char* groundSource;
    bool sampled, active;
};
static AerialView aerialView{};
static unsigned aerialProbeCount, aerialProbeMisses, aerialTrimmedScans, supplementalVisible;
static LONGLONG aerialLongestProbe;
static float effectiveSupplementalScanRadius;
static unsigned budgetDenied;
static unsigned bigVerdicts[4], seabedSeen, seabedVisible, seabedReady;
static float maxBigVisibleSq;
static const unsigned visibleBudget = 1900;
#ifdef REMIXCORE_EMBEDDED
namespace distantVegetation { static unsigned pendingOffscreenDraws(); }
#endif
static bool visibleBudgetReached() {
    unsigned count = *reinterpret_cast<const unsigned*>(0xA0D1E4);
#ifdef REMIXCORE_EMBEDDED
    count += distantVegetation::pendingOffscreenDraws();
#endif
    return count >= visibleBudget;
}
static void reportScan();
static bool streamRecovery=false;
static bool streamRecoveryCutscenes=true;
static bool streamRecoveryInstalled=false;
static float cutsceneLodRadius=1500.0f;
static bool masterEnabled=true;
static bool nocullPerfBaseline=false;
static bool outdoorVegetationNativeFrustum=false;
static constexpr float kVegetationSharedDistance=300.0f;
static unsigned long long outdoorLodVisibilityChecks, outdoorLodOcclusionChecks;
static unsigned long long outdoorLodBigChecks, outdoorLodBigRejected;
static bool rendererInstalled=false;
static bool flatWaterConfigured=false;
static bool flatWaterInstalled=false;
static bool ringConfiguredEnabled=false;
static bool ringInstallValid=false;
static bool ringEnabled=false;
static float ringRadius=300.0f,ringRadiusSq=90000.0f;
static float cutsceneHdRadius=600.0f;
static bool cutsceneHdActive() {
    return ringEnabled && streamRecovery && streamRecoveryCutscenes && cutsceneHdRadius>0 &&
        *(unsigned char*)0xA10B63 && *(int*)0x978810==0;
}
static bool cutsceneHdEntity(void* ent, float distanceSq);
static const unsigned pendingCapacity=256;
struct PendingBuilding { unsigned id,seen; DWORD since,lastBoost; bool waiting; float distanceSq; bool lod; void* entity; };
static PendingBuilding pendingBuildings[pendingCapacity];
// Renderer collection and streaming update can straddle a camera cut. Forget
// candidates from the previous view before collecting or promoting new ones.
static void refreshPendingView() {
    static bool valid=false;
    static float previous[3];
    static int previousArea;
    static bool previousCutscene;
    const float* camera=(const float*)0x7E46B8;
    const int area=*(int*)0x978810;
    const bool cutscene=*(unsigned char*)0xA10B63!=0;
    const float dx=camera[0]-previous[0],dy=camera[1]-previous[1],dz=camera[2]-previous[2];
    if(valid && (area!=previousArea || cutscene!=previousCutscene || dx*dx+dy*dy+dz*dz>50.0f*50.0f)) {
        for(unsigned i=0;i<pendingCapacity;++i)pendingBuildings[i]={};
    }
    for(unsigned i=0;i<3;++i)previous[i]=camera[i];
    previousArea=area;previousCutscene=cutscene;valid=true;
}
static void rememberPendingBuilding(void* ent,int verdict,float distanceSq,bool lod=false) {
    if(!nocullPerfBaseline && (!streamRecovery || verdict!=3))return;
    if(streamRecovery)refreshPendingView();
    const float limit=lod?cutsceneLodRadius*cutsceneLodRadius:(ringEnabled?ringRadiusSq:300.0f*300.0f);
    if(lod && (!streamRecoveryCutscenes || cutsceneLodRadius<=0 || !*(unsigned char*)0xA10B63 || *(int*)0x978810!=0))return;
    if(!streamRecovery || verdict!=3 || (distanceSq>limit && (lod || !cutsceneHdEntity(ent,distanceSq))))return;
    unsigned type=*(unsigned char*)((char*)ent+0x50)&7;
    if(type!=1 && type!=5)return; // buildings/dummies only; no vehicles/peds
    unsigned id=*(unsigned short*)((char*)ent+0x5C);
    if(!id)return;
    for(auto& pending:pendingBuildings)if(pending.id==id) {
        // Keep the entity that supplied the distance used by the priority queue.
        if(pending.seen!=scanFrames || distanceSq<=pending.distanceSq) {
            pending.distanceSq=distanceSq;
            pending.entity=ent;
        }
        pending.seen=scanFrames;
        return;
    }
    for(unsigned i=0;i<pendingCapacity;++i)if(!pendingBuildings[i].id){pendingBuildings[i]={id,scanFrames,0,0,false,distanceSq,lod,ent};return;}
    // Far scenery must not occupy the entire queue at the expense of nearby HD.
    if(!lod)for(unsigned i=0;i<pendingCapacity;++i)if(pendingBuildings[i].lod){pendingBuildings[i]={id,scanFrames,0,0,false,distanceSq,false,ent};return;}
}

static void logText(const char* s) {
    DWORD n;
    if (logFile != INVALID_HANDLE_VALUE)
        WriteFile(logFile, s, (DWORD)strlen(s), &n, NULL);
}
static bool readBytes(UINT_PTR a, void* out, SIZE_T n) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), (void*)a, out, n, &got) && got == n;
}
static bool matches(UINT_PTR a, const void* expected, SIZE_T n) {
    unsigned char b[32];
    return n <= sizeof(b) && readBytes(a, b, n) && memcmp(b, expected, n) == 0;
}
static bool writeBytes(UINT_PTR a, const void* bytes, SIZE_T n) {
    DWORD old, unused;
    if (!VirtualProtect((void*)a, n, PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy((void*)a, bytes, n);
    FlushInstructionCache(GetCurrentProcess(), (void*)a, n);
    return VirtualProtect((void*)a, n, old, &unused) != FALSE;
}
static bool makeBranch(UINT_PTR site, void* fn, unsigned char op) {
    unsigned char b[5] = { op };
    LONG rel = (LONG)((UINT_PTR)fn - site - 5);
    memcpy(b + 1, &rel, 4);
    return writeBytes(site, b, 5);
}
static bool expectedCall(UINT_PTR site, UINT_PTR target) {
    unsigned char b[5]; LONG rel;
    if (!readBytes(site, b, 5) || b[0] != 0xE8) return false;
    memcpy(&rel, b + 1, 4);
    return site + 5 + rel == target;
}
static bool nearbyPedClump(RpClump* clump) {
    if (!clump || offscreenPedAnimationRadiusSq <= 0.0f) return false;
    struct PedClumpSlot { RpClump* clump; unsigned frame; bool nearby; };
    static PedClumpSlot cache[512]{};
    static unsigned cachedFrame = ~0u;
    const unsigned curFrame = CTimer::m_FrameCounter;
    if (cachedFrame != curFrame) {
        cachedFrame = curFrame;
        CPool<CPed, CPlayerPed>* pool = CPools::ms_pPedPool;
        if (pool && pool->m_pObjects && pool->m_byteMap && pool->m_nSize > 0 && pool->m_nSize <= 1024) {
            const float cx = *(const float*)0x7E46B8;
            const float cy = *(const float*)0x7E46BC;
            const float cz = *(const float*)0x7E46C0;
            for (int i = 0; i < pool->m_nSize; ++i) {
                if (pool->m_byteMap[i].bEmpty) continue;
                CPed* ped = pool->GetAt(i);
                if (!ped || !ped->m_pRwClump) continue;
                RpClump* c = ped->m_pRwClump;
                const float* p = (const float*)((const char*)ped + 0x34);
                const float dx = p[0] - cx, dy = p[1] - cy, dz = p[2] - cz;
                const bool isNear = _finite(dx) && _finite(dy) && _finite(dz) &&
                    dx * dx + dy * dy + dz * dz <= offscreenPedAnimationRadiusSq;
                unsigned h = (unsigned(reinterpret_cast<uintptr_t>(c)) >> 4) & 511u;
                for (unsigned probe = 0; probe < 16; ++probe) {
                    auto& s = cache[(h + probe) & 511u];
                    if (s.frame != curFrame || s.clump == c) {
                        s = { c, curFrame, isNear };
                        break;
                    }
                }
            }
        }
    }
    unsigned h = (unsigned(reinterpret_cast<uintptr_t>(clump)) >> 4) & 511u;
    for (unsigned probe = 0; probe < 16; ++probe) {
        const auto& s = cache[(h + probe) & 511u];
        if (s.frame != curFrame) return false;
        if (s.clump == clump) return s.nearby;
    }
    return false;
}
static void __cdecl animUpdateWrapper(RpClump* clump, float step, bool onScreen) {
    ++offscreenAnimCalls;
    bool fullUpdate = onScreen;
    if (masterEnabled && !onScreen && offscreenPedAnimation && nearbyPedClump(clump)) {
        fullUpdate = true;
        ++offscreenAnimForced;
    }
    originalAnimUpdate(clump, step, fullUpdate);
}
static bool installOffscreenAnimationFix() {
    HMODULE exe = GetModuleHandleA(NULL);
    if (!exe || (UINT_PTR)exe != 0x400000) {
        logText("OFFSCREEN_ANIM skipped: unsupported executable base.\r\n");
        return false;
    }
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)exe;
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)((const unsigned char*)exe + dos->e_lfanew);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || nt->Signature != IMAGE_NT_SIGNATURE) {
        logText("OFFSCREEN_ANIM skipped: invalid executable headers.\r\n");
        return false;
    }
    UINT_PTR savedSites[64];
    unsigned char savedBytes[64][5];
    unsigned count = 0;
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned si = 0; si < nt->FileHeader.NumberOfSections; ++si) {
        if (!(sec[si].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        BYTE* begin = (BYTE*)exe + sec[si].VirtualAddress;
        DWORD size = sec[si].Misc.VirtualSize;
        if (size < 5) continue;
        for (DWORD off = 0; off + 5 <= size; ++off) {
            BYTE* at = begin + off;
            if (*at != 0xE8) continue;
            LONG rel; memcpy(&rel, at + 1, sizeof(rel));
            UINT_PTR target = (UINT_PTR)(at + 5 + rel);
            if (target != 0x404690) continue;
            if (count >= 64 || !readBytes((UINT_PTR)at, savedBytes[count], 5)) {
                logText("OFFSCREEN_ANIM skipped: too many or unreadable call sites.\r\n");
                for (unsigned j = 0; j < count; ++j) writeBytes(savedSites[j], savedBytes[j], 5);
                return false;
            }
            savedSites[count] = (UINT_PTR)at;
            if (!makeBranch(savedSites[count], (void*)animUpdateWrapper, 0xE8)) {
                for (unsigned j = 0; j < count; ++j) writeBytes(savedSites[j], savedBytes[j], 5);
                logText("OFFSCREEN_ANIM failed; original call sites restored.\r\n");
                return false;
            }
            ++count;
        }
    }
    offscreenAnimCallSites = count;
    char msg[180];
    sprintf_s(msg, "OFFSCREEN_ANIM wrapper installed, configured=%d radius=%.1f; patched %u calls to RpAnimBlendClumpUpdateAnimations.\r\n",
        offscreenPedAnimation, offscreenPedAnimationRadius, count);
    logText(msg);
    return count != 0;
}
static std::string configPath() {
    char exe[MAX_PATH]{};
    DWORD n=GetModuleFileNameA(nullptr,exe,MAX_PATH);
    if (!n || n>=MAX_PATH) return {};
    return vcconfig::path(std::filesystem::path(exe).parent_path(),L"NoCull.ini").string();
}
static float readRadius(const char* ini, const char* key, float fallback) {
    char b[64], *end;
    nocull_ini::readStringA("Culling", key, "", b, sizeof(b), ini);
    if (!b[0]) return fallback;
    double v = strtod(b, &end);
    while (*end == ' ' || *end == '\t') ++end;
    // Accept user distances, including whole-map radii. Reject only malformed
    // values or values that cannot be safely squared in single precision.
    if (end == b || *end || !_finite(v) || v < 0 || v > sqrt((double)FLT_MAX) * 0.5) {
        logText("Invalid radius or float overflow; using fallback.\r\n");
        return fallback;
    }
    return (float)v;
}
static float entityDistanceSq(void* ent) {
    const float* p = (const float*)((const char*)ent + 0x34);
    // Verified against this EXE's camera-position loads, not a vtable guess.
    float dx = p[0] - *(const float*)0x7E46B8;
    float dy = p[1] - *(const float*)0x7E46BC;
    return dx * dx + dy * dy;
}
static bool playerRingCenter(float& x, float& y) {
    static unsigned sampledFrame=~0u;
    static bool valid=false;
    static CVector center{};
    const unsigned frame=CTimer::m_FrameCounter;
    if (sampledFrame!=frame) {
        sampledFrame=frame;
        valid=false;
        if (*(const int*)0x978810==0 && !*(const unsigned char*)0xA10B63 &&
            TheCamera.m_bLookingAtPlayer && !TheCamera.m_bWorldViewerBeingUsed && FindPlayerPed()) {
            center=FindPlayerCoors();
            valid=_finite(center.x) && _finite(center.y) && center.x>=-2400 && center.x<1600 &&
                center.y>=-2000 && center.y<2000;
        }
    }
    x=center.x;
    y=center.y;
    return valid;
}
static float horizontalDistanceSq(void* ent, float x, float y) {
    const auto* p=reinterpret_cast<const float*>(static_cast<const char*>(ent)+0x34);
    const float dx=p[0]-x,dy=p[1]-y;
    return dx*dx+dy*dy;
}
static float ringDistanceSq(void* ent) {
    float x,y;
    return playerRingCenter(x,y)?horizontalDistanceSq(ent,x,y):entityDistanceSq(ent);
}
static bool nativeFrustumEntity(void* ent) {
    return ((bool(__thiscall*)(void*))originalSimple)(ent);
}
static bool cutsceneHdEntity(void* ent, float distanceSq) {
    if(!cutsceneHdActive())return false;
    const unsigned type=*((unsigned char*)ent+0x50)&7;
    if(type!=1 && type!=5)return false;
    // Preserve the normal HD ring. Only the added cutscene distance requires
    // intersection with the native camera frustum (including entity bounds).
    return distanceSq<=ringRadiusSq ||
        (distanceSq<=cutsceneHdRadius*cutsceneHdRadius && nativeFrustumEntity(ent));
}
static bool cutsceneHdEntity(void* ent) {
    return cutsceneHdActive() && cutsceneHdEntity(ent,entityDistanceSq(ent));
}
static bool pendingCutsceneHdStillEligible(const PendingBuilding& pending) {
    __try {
        return pending.entity &&
            *(const unsigned short*)((const char*)pending.entity+0x5C)==pending.id &&
            cutsceneHdEntity(pending.entity);
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
#include "NativeFront.h"
#include "WideFrustum.h"

static bool airborneSupplementalTrimmed() {
    return aerialView.active && *(const int*)0x978810 == 0 && !*(const unsigned char*)0xA10B63;
}

static bool queryAerialGround(float x, float y, float z, float& groundZ) {
    bool found = false;
    groundZ = CWorld::FindGroundZFor3DCoord(x, y, z, &found);
    return found && _finite(groundZ) && groundZ <= z;
}

static bool aerialWorldBounds(float x, float y) {
    return x > -2399.0f && x < 1599.0f && y > -1999.0f && y < 1999.0f;
}

static bool queryAerialWater(float x, float y, float z, float& waterZ) {
    // Same VC no-waves water query used by the stock traffic bridge.
    const auto queryWater = (bool(__cdecl*)(float,float,float,float*))0x5C2BE0;
    waterZ = FLT_MAX;
    return queryWater(x, y, z, &waterZ) && _finite(waterZ) && waterZ <= z;
}

static bool queryGroundAroundRoof(float x, float y, float z, float maxGroundZ, float& groundZ) {
    constexpr float d = kLateralGroundProbeDistance;
    constexpr float offsets[4][2] = {{d, 0}, {-d, 0}, {0, d}, {0, -d}};
    float nearby[4];
    unsigned count = 0;
    bool matched = false;
    for (const auto& offset : offsets) {
        const float probeX = x + offset[0], probeY = y + offset[1];
        if (!aerialWorldBounds(probeX, probeY)) continue;
        float probeZ;
        if ((!queryAerialGround(probeX, probeY, z, probeZ) &&
             !queryAerialWater(probeX, probeY, z, probeZ)) || probeZ > maxGroundZ) continue;
        for (unsigned i = 0; i < count; ++i) {
            if (fabsf(probeZ - nearby[i]) > kLateralGroundTolerance) continue;
            const float higherGroundZ = (std::max)(probeZ, nearby[i]);
            if (!matched || higherGroundZ > groundZ) groundZ = higherGroundZ;
            matched = true;
        }
        nearby[count++] = probeZ;
    }
    return matched;
}

// Run between native game processing and rendering. Ground collision queries
// use world scan codes, so they cannot run inside the renderer's sector scan.
static void sampleAerialView() {
    if (!masterEnabled || !nativeFrontEnabled || !airborneTrimSupplemental ||
        *(const int*)0x978810 != 0 || *(const unsigned char*)0xA10B63 ||
        FrontEndMenuManager.m_bGameNotLoaded || CTimer::m_UserPause || CTimer::m_CodePause ||
        !CWorld::Players || !CWorld::Players[0].m_pPed || CStreaming::ms_bLoadingBigModel) {
        aerialView = {};
        return;
    }
    const float* camera = (const float*)0x7E46B8;
    const float x = camera[0], y = camera[1], z = camera[2];
    if (!aerialWorldBounds(x, y) || !_finite(z)) {
        aerialView = {};
        return;
    }
    const DWORD now = GetTickCount();
    const float dx = x - aerialView.sampleX, dy = y - aerialView.sampleY;
    if (!aerialView.sampled || now - aerialView.sampleTime >= 200 ||
        dx * dx + dy * dy >= 16.0f * 16.0f || fabsf(z - aerialView.sampleZ) >= 24.0f) {
        LARGE_INTEGER start{}, end{};
        const bool measure = diagnostics && logFile != INVALID_HANDLE_VALUE;
        if (measure) QueryPerformanceCounter(&start);
        float groundZ;
        const char* source = queryAerialGround(x, y, z, groundZ) ? "surface" : nullptr;
        // The first hit may be a nearby roof. Accept a lower reference only
        // when Vice City confirms a real surface below the probe origin.
        if (z >= kLowerGroundProbeDrop && (!source || z - groundZ <= kNearSurfaceHeight)) {
            const float lowerOrigin = z - kLowerGroundProbeDrop;
            float lowerZ;
            if (source && queryAerialGround(x, y, lowerOrigin, lowerZ)) {
                groundZ = lowerZ;
                source = "lower";
            } else if (queryAerialWater(x, y, z, lowerZ) && lowerZ <= lowerOrigin) {
                groundZ = lowerZ;
                source = "water";
            } else if (source && queryGroundAroundRoof(x, y, z, lowerOrigin, lowerZ)) {
                groundZ = lowerZ;
                source = "lateral";
            }
        }
        if (measure) {
            QueryPerformanceCounter(&end);
            aerialLongestProbe = (std::max)(aerialLongestProbe, end.QuadPart - start.QuadPart);
            ++aerialProbeCount;
        }
        aerialView.sampleX = x;
        aerialView.sampleY = y;
        aerialView.sampleZ = z;
        aerialView.sampleTime = now;
        aerialView.sampled = true;
        aerialView.groundSource = source;
        aerialView.groundZ = source ? groundZ : 0.0f;
        if (measure && !source) ++aerialProbeMisses;
    }
    aerialView.height = aerialView.groundSource ? z - aerialView.groundZ : 0.0f;
    aerialView.active = aerialView.groundSource &&
        aerialView.height >= (aerialView.active ? kAirborneExitHeight : kAirborneEnterHeight);
}

static bool supplementalBuildingFrustum(void* ent) {
    return !airborneSupplementalTrimmed() && widerBuildingFrustum(ent);
}
static bool collectPlayerCircle(float& x, float& y) {
    return extraScan && nativeFrontEnabled && ringEnabled && ringRadius>0 &&
        !airborneSupplementalTrimmed() && playerRingCenter(x,y);
}
static bool inPlayerReflectionCircle(void* ent) {
    const unsigned type=*((const unsigned char*)ent+0x50)&7;
    float x,y;
    return (type==1 || type==5) && collectPlayerCircle(x,y) && horizontalDistanceSq(ent,x,y)<=ringRadiusSq;
}
// Startup LOD recovery is consulted by the visibility wrappers below, which
// are the final gate before a draw call. Defined together with its state.
static bool startupLodFailOpen(void* ent);
static void recoveryLog(const char* event,unsigned id,int txd,unsigned state,unsigned flags,DWORD elapsed);
static float reflectionRadius=1000.0f;
static constexpr float maxSkylineLodRadius=3000.0f;
static float skylineLodRadius=0.0f;

static const char* skylineLodName(unsigned id) {
    // Tall exterior meshes checked against the installed IDEs and stock DFFs.
    // Check the name as well as the ID so a reused model slot stays native.
    switch(id) {
    case 982:  return "LODtower";
    case 1328: return "LODoastsky2";
    case 1751: return "LODntoon_top07";
    case 1772: return "LODntoon23";
    case 1898: return "LODntoon39";
    case 1922: return "LODntoon55";
    case 1933: return "LODntoon22";
    case 1934: return "LODntoon56";
    case 1946: return "LODntoon_top10";
    case 1947: return "LODbuild01";
    case 2863: return "LODbuildws06";
    case 2867: return "LODbuildws17";
    case 2905: return "LODbuildws14";
    case 3386: return "LODhnewsky2";
    case 3388: return "LODhnewsky1";
    case 3430: return "LODbuildws19";
    case 3479: return "LODhnewsky3";
    case 3589: return "LODbighotel_nt";
    case 3733: return "LODchariot";
    case 3784: return "LODbighotel_dy";
    case 3880: return "LODldingsite2";
    case 4053: return "LOD_hotel02";
    case 4056: return "LOD_hotel03";
    case 4066: return "LOD_hotel05";
    case 4222: return "LODotel01";
    case 4223: return "LODotel02";
    case 4228: return "LODavehotel";
    default: return nullptr;
    }
}

static const unsigned char* exteriorBigLodModel(void* ent, unsigned id) {
    unsigned type=*((unsigned char*)ent+0x50)&7;
    if(type!=1 && type!=5)return nullptr;
    void** table=*(void***)0x40B824;int count=*(int*)0x40B818;
    if(!table || count<=0 || count>65536 || id>=(unsigned)count)return nullptr;
    const auto* mi=static_cast<const unsigned char*>(table[id]);
    if(!mi)return nullptr;
    unsigned mt=mi[0x19];
    return (mt==1 || mt==3) && (*reinterpret_cast<const unsigned short*>(mi+0x42)&0x10) ? mi : nullptr;
}

static bool skylineLodMatches(const unsigned char* mi, const char* name) {
    // CBaseModelInfo::m_szName has 21 bytes at offset 0x04 in VC 1.0 EN.
    return mi && name && _strnicmp(reinterpret_cast<const char*>(mi+0x04),name,21)==0;
}

static bool skylineShadowCanReachView(void* ent, float distanceSq) {
    if(skylineLodRadius<=0.0f || distanceSq>skylineLodRadius*skylineLodRadius)return false;
    const unsigned minute=CClock::ms_nGameClockHours*60u+CClock::ms_nGameClockMinutes;
    static unsigned lastMinute=~0u;
    static float east, horizontalSq;
    static bool lowSun;
    if(minute!=lastMinute) {
        lastMinute=minute;
        // Same native time-cycle orbit as the VC sun bridge.
        const float angle=minute*(6.28318530718f/1440.0f);
        east=sinf(angle);
        horizontalSq=1.0f+east*east;
        const float height=0.2f-cosf(angle);
        lowSun=height>0.0f && height*height<0.0935f*horizontalSq;
    }
    if(!lowSun)return false;
    const auto* p=reinterpret_cast<const float*>(static_cast<const char*>(ent)+0x34);
    const float dx=p[0]-*reinterpret_cast<const float*>(0x7E46B8);
    const float dy=p[1]-*reinterpret_cast<const float*>(0x7E46BC);
    // Keep casters toward the low sun whose shadow corridor intersects the nearby scene.
    const float lateral=dx-east*dy;
    constexpr float receiverRadius=450.0f;
    return dx*east+dy>0.0f && lateral*lateral<receiverRadius*receiverRadius*horizontalSq;
}

#ifdef REMIXCORE_EMBEDDED
namespace vegetation_ipl { bool owns_sm_model(int id); }
#endif

static bool isOutdoorVegetationLod(const CEntity* entity) {
#ifdef REMIXCORE_EMBEDDED
    return entity->m_nType == 1 && entity->bIsBigBuilding && entity->m_nAreaCode == 0 &&
        vegetation_ipl::owns_sm_model(entity->m_nModelIndex);
#else
    return false;
#endif
}

static bool useOutdoorVegetationNativeFrustum(void* ent) {
    return outdoorVegetationNativeFrustum &&
        isOutdoorVegetationLod(static_cast<const CEntity*>(ent)) &&
        entityDistanceSq(ent) > kVegetationSharedDistance * kVegetationSharedDistance;
}

static bool keepBigLod(void* ent) {
    if(!nativeFrontEnabled || nativeFrontDepth || useOutdoorVegetationNativeFrustum(ent))return false;
    const unsigned type=*((const unsigned char*)ent+0x50)&7;
    if(type!=1 && type!=5)return false;
    const float distanceSq=entityDistanceSq(ent);
    const bool reflection=distanceSq<=reflectionRadius*reflectionRadius;
    const unsigned id=*(unsigned short*)((char*)ent+0x5C);
    if(reflection)return exteriorBigLodModel(ent,id)!=nullptr;
    const char* name=skylineLodName(id);
    return name && skylineShadowCanReachView(ent,distanceSq) && skylineLodMatches(exteriorBigLodModel(ent,id),name);
}
static bool nativeFrontEntity(void* ent) {
    if(!nativeFrontEnabled)return false;
    // Use the original sphere/frustum query without modifying the camera.
    return nativeFrustumEntity(ent) || supplementalBuildingFrustum(ent);
}
static bool ringMarkedVegetationEntity(void* ent);
namespace buildingocc { static bool allow(void* ent); }
#ifdef REMIXCORE_EMBEDDED
namespace vegetation_ipl {
bool uses_fixed_render_range(unsigned id);
void visit_fixed_range_near(bool (*visit)(CBuilding*));
bool offscreen_lod_enabled();
bool offscreen_lod_camera_ready(RwCamera* camera);
CBuilding* offscreen_lod_for(CBuilding* nearEntity, RwCamera* camera, size_t& pairIndex);
bool offscreen_lod_still_matches(CBuilding* nearEntity, CBuilding* lod, RwCamera* camera, size_t pairIndex);
}
namespace distantVegetation {
static bool replaceOffscreenNear(CBuilding* entity);
static void traceSelection(const char* path, const CBuilding* nearEntity, const CBuilding* lod);
}
#endif
static bool fixedRangeVegetation(void* ent) {
#ifdef REMIXCORE_EMBEDDED
    const auto* entity = static_cast<const CEntity*>(ent);
    return entity->m_nType == 1 && vegetation_ipl::uses_fixed_render_range(
        static_cast<unsigned short>(entity->m_nModelIndex));
#else
    return false;
#endif
}

static int __cdecl forceVisible(void* ent) {
    // Use the original visibility test, with the configured supplemental
    // frustum if enabled. Global distance and reflection rings do not apply.
    if (fixedRangeVegetation(ent))
        return nativeFrontEnabled && supplementalBuildingFrustum(ent);
    if (useOutdoorVegetationNativeFrustum(ent)) {
        if (diagnostics) ++outdoorLodVisibilityChecks;
        // A false return defers to the corresponding original simple/complex frustum.
        return nativeFrontEnabled && supplementalBuildingFrustum(ent);
    }
    if(inPlayerReflectionCircle(ent))return 1;
    if(nativeFrontDepth)return supplementalBuildingFrustum(ent);
    if(nativeFrontEnabled) {
        // Preserve the native result first. The wide frustum only adds rear /
        // side candidates; it must not hide a native-visible object while the
        // custom camera matrices are still initialising after a save load.
        // The native visibility result already includes every frustum-qualified
        // cutscene HD candidate; its extra range is applied by the model policy.
        const bool visible=nativeFrontEntity(ent) || keepBigLod(ent) ||
            (ringEnabled && ringDistanceSq(ent)<=ringRadiusSq) ||
            startupLodFailOpen(ent);
        // Apply the fail-open building ray gate to every eligible static building
        // and dummy. The gate itself rejects vehicles, peds, and non-building
        // model types; limiting the call to VegetationIPL markers left ordinary
        // large buildings untested and made occluded rear LODs survive.
        // Keep the visibility/frustum decision native; occlusion is applied only after outer paired-LOD selection.
        if(visible)++forcedVisibility;
        return visible;
    }
    int visible = entityDistanceSq(ent) < radiusSq;
    if (visible) ++forcedVisibility;
    return visible;
}
static int __cdecl bypassOcclusion(void* ent) {
    if (fixedRangeVegetation(ent)) return 0;
    if (useOutdoorVegetationNativeFrustum(ent)) {
        if (diagnostics) ++outdoorLodOcclusionChecks;
        return 0;
    }
    if(inPlayerReflectionCircle(ent)){++bypassedOcclusion;return 1;}
    if(nativeFrontDepth)return 0;
    if(keepBigLod(ent)){++bypassedOcclusion;return 1;}
    int bypass = (skipOcclusion && entityDistanceSq(ent) < radiusSq) || startupLodFailOpen(ent);
    if (bypass) ++bypassedOcclusion;
    return bypass;
}
#include "ring_model_policy.h"

namespace pairedReflectionLod {
struct Selection {
    int nearRef, lodRef;
};
static unsigned selectionFrame = ~0u;
static CPool<CBuilding>* selectionPool;
static std::vector<Selection> selections;
static std::vector<CEntity*> suppressed;
static char traceModel[32];
static unsigned long long selectedCount, suppressedCount, outerSelectedCount;

static bool activeOutsideCutscenes() {
    return masterEnabled && nativeFrontEnabled && ringEnabled && !nativeFrontDepth && Scene.m_pCamera &&
        *reinterpret_cast<const int*>(0x978810) == 0 && !*reinterpret_cast<const unsigned char*>(0xA10B63);
}

static CSimpleModelInfo* model(CEntity* entity) {
    auto* info = ringEntityModel(entity);
    if (!info || info[0x19] != 1 || ringVegetationModel(info)) return nullptr;
    auto* simple = reinterpret_cast<CSimpleModelInfo*>(info);
    const auto flags = simple->m_nFlags;
    return flags.bIsRoad || flags.bDrawLast || flags.bAdditiveRender ? nullptr : simple;
}

static CSimpleModelInfo* candidateLod(CEntity* lod) {
    if (!activeOutsideCutscenes() || !lod->bIsBigBuilding || lod->m_nType != 1 || lod->m_nAreaCode != 0 ||
        !lod->bIsVisible || lod->bRemoveFromWorld || !(ringDistanceSq(lod) <= ringRadiusSq)) return nullptr;
    ringUpdateMap();
    auto* info = model(lod);
    return info && info->m_nFlags.bIsBigBuilding && info->m_pLodModelInfo && ringHasLod(info->m_pLodModelInfo)
        ? info : nullptr;
}

static nativePairedLod::Vector vec(const CVector& value) { return {value.x, value.y, value.z}; }

static bool samePlacement(const CEntity* a, const CEntity* b) {
    return nativePairedLod::samePlacement(vec(a->pos), vec(b->pos), vec(a->right), vec(b->right),
                                         vec(a->up), vec(b->up), vec(a->at), vec(b->at));
}

static CBuilding* uniqueNear(CBuilding* lod, const CSimpleModelInfo* related) {
    const auto& pos = lod->pos;
    if (!aerialWorldBounds(pos.x, pos.y)) return nullptr;
    using nativePairedLod::pivotTolerance;
    const int x0 = std::clamp(CWorld::GetSectorIndexX(pos.x - pivotTolerance), 0, NUMSECTORS_X - 1);
    const int x1 = std::clamp(CWorld::GetSectorIndexX(pos.x + pivotTolerance), 0, NUMSECTORS_X - 1);
    const int y0 = std::clamp(CWorld::GetSectorIndexY(pos.y - pivotTolerance), 0, NUMSECTORS_Y - 1);
    const int y1 = std::clamp(CWorld::GetSectorIndexY(pos.y + pivotTolerance), 0, NUMSECTORS_Y - 1);
    CBuilding* result = nullptr;
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            auto* sector = CWorld::GetSector(x, y);
            CPtrList* const lists[] = {&sector->m_buildingList, &sector->m_buildingOverlapList};
            for (auto* list : lists) {
                for (auto* node = list->GetNode(); node; node = node->m_pPrev) {
                    auto* nearEntity = static_cast<CBuilding*>(node->m_pVoid);
                    if (nearEntity == result || nearEntity->m_nType != 1 || nearEntity->bIsBigBuilding || nearEntity->m_nLevel != lod->m_nLevel ||
                        nearEntity->m_nAreaCode != lod->m_nAreaCode || model(nearEntity) != related || !samePlacement(nearEntity, lod)) continue;
                    if (result) return nullptr;
                    result = nearEntity;
                }
            }
        }
    }
    return result;
}

static CBuilding* offscreenNear(CBuilding* lod) {
    auto* info = candidateLod(lod);
    // Only stable opaque entries can reach the native visible list directly.
    // Leave model requests, far fades and draw-last entries to the stock path.
    if (!info || !info->m_apAtomics[0] || info->m_nVisibility != 255 ||
        !(ringNativeDistance(lod) < info->m_afLodDistances[0] * *reinterpret_cast<const float*>(0x7E4778)))
        return nullptr;
    auto* nearEntity = uniqueNear(lod, info->m_pLodModelInfo);
    if (!nearEntity || !nearEntity->m_pRwObject || !nearEntity->bIsVisible || nearEntity->bRemoveFromWorld ||
        !(ringDistanceSq(nearEntity) <= ringRadiusSq) || nativeFrustumEntity(nearEntity)) return nullptr;
    auto* pool = CPools::ms_pBuildingPool;
    if (!pool || !pool->IsObjectValid(nearEntity) || !pool->IsObjectValid(lod)) return nullptr;
    if (selectionFrame == CTimer::m_FrameCounter && selectionPool == pool) {
        const int ref = pool->GetRef(nearEntity);
        if (std::any_of(selections.begin(), selections.end(), [ref](const Selection& item) { return item.nearRef == ref; }))
            return nullptr;
    }
    return nearEntity;
}

static bool requiresNativeScan(CEntity* nearEntity) {
    if (!activeOutsideCutscenes() || nearEntity->m_nType != 1 || nearEntity->bIsBigBuilding || nearEntity->m_nAreaCode != 0 ||
        !(ringDistanceSq(nearEntity) <= ringRadiusSq)) return false;
    ringUpdateMap();
    auto* info = model(nearEntity);
    return info && ringHasLod(info);
}

static void record(CBuilding* nearEntity, CBuilding* lod) {
    auto* pool = CPools::ms_pBuildingPool;
    if (!pool || !pool->IsObjectValid(nearEntity) || !pool->IsObjectValid(lod)) return;
    if (selectionFrame != CTimer::m_FrameCounter || selectionPool != pool) {
        selectionFrame = CTimer::m_FrameCounter;
        selectionPool = pool;
        selections.clear();
    }
    selections.push_back({pool->GetRef(nearEntity), pool->GetRef(lod)});
    if (diagnostics) ++selectedCount;
}

static CBuilding* uniqueNearAnySimple(CBuilding* lod, const CSimpleModelInfo* related) {
    const auto& pos = lod->pos;
    if (!aerialWorldBounds(pos.x, pos.y)) return nullptr;
    using nativePairedLod::pivotTolerance;
    const int x0 = std::clamp(CWorld::GetSectorIndexX(pos.x - pivotTolerance), 0, NUMSECTORS_X - 1);
    const int x1 = std::clamp(CWorld::GetSectorIndexX(pos.x + pivotTolerance), 0, NUMSECTORS_X - 1);
    const int y0 = std::clamp(CWorld::GetSectorIndexY(pos.y - pivotTolerance), 0, NUMSECTORS_Y - 1);
    const int y1 = std::clamp(CWorld::GetSectorIndexY(pos.y + pivotTolerance), 0, NUMSECTORS_Y - 1);
    CBuilding* result = nullptr;
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            auto* sector = CWorld::GetSector(x, y);
            CPtrList* const lists[] = {&sector->m_buildingList, &sector->m_buildingOverlapList};
            for (auto* list : lists) {
                for (auto* node = list->GetNode(); node; node = node->m_pPrev) {
                    auto* nearEntity = static_cast<CBuilding*>(node->m_pVoid);
                    if (nearEntity == result || nearEntity->m_nType != 1 || nearEntity->bIsBigBuilding ||
                        nearEntity->m_nAreaCode != lod->m_nAreaCode ||
                        reinterpret_cast<const CSimpleModelInfo*>(ringEntityModel(nearEntity)) != related ||
                        !samePlacement(nearEntity, lod)) continue;
                    if (result) return nullptr;
                    result = nearEntity;
                }
            }
        }
    }
    return result;
}

static CEntity** visibleEntityPtrs() {
    // Open Limit Adjuster (VisibleEntityPtrs = unlimited) relocates CRenderer::ms_aVisibleEntityPtrs
    // away from 0x7D54F8 and patches all 6 instruction operands (e.g. 0x4C9F80: 8B 34 AD <addr>).
    if (*reinterpret_cast<const unsigned char*>(0x4C9F80) == 0x8B &&
        *reinterpret_cast<const unsigned char*>(0x4C9F81) == 0x34 &&
        *reinterpret_cast<const unsigned char*>(0x4C9F82) == 0xAD) {
        if (auto** live = *reinterpret_cast<CEntity** const*>(0x4C9F83))
            return live;
    }
    return CRenderer::ms_aVisibleEntityPtrs;
}

static bool inNativeVisibleList(const CEntity* entity) {
    if (!entity || static_cast<unsigned short>(entity->m_nScanCode) != *reinterpret_cast<const unsigned short*>(0xA1098E))
        return false;
    const int count = CRenderer::ms_nNoOfVisibleEntities;
    auto** const begin = visibleEntityPtrs();
    if (!begin || count <= 0 || count > 16384) return false;
    return std::find(begin, begin + count, entity) != begin + count;
}

static bool submittedInNativeScan(const CEntity* nearEntity, const CSimpleModelInfo* nearInfo) {
    if (!nearEntity) return false;
    if (inNativeVisibleList(nearEntity)) return true;
    // Entities sent to CVisibilityPlugins::InsertEntityIntoSortedList (alpha-fading or drawLast)
    // return VIS_INVISIBLE, leaving m_nScanCode == currentScan and bOffscreen (byte[0x55] & 4) == 0.
    // Offscreen or COcclusion-culled entities return VIS_OFFSCREEN, setting bOffscreen == 1.
    const unsigned short currentScan = *reinterpret_cast<const unsigned short*>(0xA1098E);
    const auto* raw = reinterpret_cast<const unsigned char*>(nearEntity);
    if (nearEntity->m_pRwObject && static_cast<unsigned short>(nearEntity->m_nScanCode) == currentScan &&
        (raw[0x55] & 4u) == 0 && nearInfo) {
        // raw[0x54] & 0x10 is CEntity::bDrawLast (flagsD bit 4 in VC 1.0 EN / reVC Entity.h).
        if (nearInfo->m_nVisibility != 255 || nearInfo->m_nFlags.bDrawLast || (raw[0x54] & 0x10u) != 0)
            return true;
    }
    return false;
}

static bool relatedSubmittedOrInnerNearby(const CBuilding* lod, const CSimpleModelInfo* related) {
    if (!lod || !related) return false;
    constexpr float matchRadius = 80.0f;
    constexpr float matchRadiusSq = matchRadius * matchRadius;
    const auto& pos = lod->pos;
    // Fast check: was any nearby near-entity of the related model already submitted by ScanSectorPoly?
    const int count = CRenderer::ms_nNoOfVisibleEntities;
    auto** const begin = visibleEntityPtrs();
    if (begin && count > 0 && count <= 16384) {
        for (int i = 0; i < count; ++i) {
            const CEntity* e = begin[i];
            if (!e || e->m_nType != 1 || e->bIsBigBuilding ||
                e->m_nAreaCode != lod->m_nAreaCode) continue;
            if (reinterpret_cast<const CSimpleModelInfo*>(ringEntityModel(const_cast<CEntity*>(e))) != related)
                continue;
            const float dx = e->pos.x - pos.x, dy = e->pos.y - pos.y;
            if (dx * dx + dy * dy <= matchRadiusSq) return true;
        }
    }
    // Also check sectors around offset-pivot LODs for any matching near entity that either
    // entered CVisibilityPlugins sorted list or lies inside ringRadius (so scanExtra will draw it).
    if (!aerialWorldBounds(pos.x, pos.y)) return false;
    const int x0 = std::clamp(CWorld::GetSectorIndexX(pos.x - matchRadius), 0, NUMSECTORS_X - 1);
    const int x1 = std::clamp(CWorld::GetSectorIndexX(pos.x + matchRadius), 0, NUMSECTORS_X - 1);
    const int y0 = std::clamp(CWorld::GetSectorIndexY(pos.y - matchRadius), 0, NUMSECTORS_Y - 1);
    const int y1 = std::clamp(CWorld::GetSectorIndexY(pos.y + matchRadius), 0, NUMSECTORS_Y - 1);
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            auto* sector = CWorld::GetSector(x, y);
            CPtrList* const lists[] = {&sector->m_buildingList, &sector->m_buildingOverlapList};
            for (auto* list : lists) {
                for (auto* node = list->GetNode(); node; node = node->m_pPrev) {
                    auto* e = static_cast<CBuilding*>(node->m_pVoid);
                    if (!e || e->m_nType != 1 || e->bIsBigBuilding ||
                        e->m_nAreaCode != lod->m_nAreaCode || !e->bIsVisible || e->bRemoveFromWorld) continue;
                    if (reinterpret_cast<const CSimpleModelInfo*>(ringEntityModel(e)) != related) continue;
                    const float dx = e->pos.x - pos.x, dy = e->pos.y - pos.y;
                    if (dx * dx + dy * dy > matchRadiusSq) continue;
                    if (ringDistanceSq(e) <= ringRadiusSq || submittedInNativeScan(e, related)) return true;
                }
            }
        }
    }
    return false;
}

// Fill the mid-range culling gap (InnerModelRadius < d < min(GetNearDistance(), 300m)) across all 360 deg:
// ScanSectorPoly only visits sectors overlapping the 2D frustum triangle (missing side-frustum-edge
// buildings whose 3D bounding sphere pokes into the frustum, and culling COcclusion-occluded buildings),
// while scanExtra only covers <= InnerModelRadius. Because ScanSectorPoly has already completed before
// ScanBigBuildingList runs, checking whether the near HD building was actually submitted in Step 1
// eliminates both rear dead-zones and side-frustum-edge / occlusion angle gaps with zero overlap.
static bool outerOffscreenLod(CBuilding* lod) {
    if (!activeOutsideCutscenes() || !lod || !lod->bIsBigBuilding || lod->m_nType != 1 ||
        lod->m_nAreaCode != 0 || !lod->bIsVisible || lod->bRemoveFromWorld) return false;
    const float nativeLodDist = *reinterpret_cast<const float*>(0x69022C);
    if (!(ringNativeDistance(lod) < nativeLodDist)) return false;
    const float innerMargin = ringRadius > 4.0f ? (ringRadius - 4.0f) : 0.0f;
    const float lodRingSq = ringDistanceSq(lod);
    if (lodRingSq <= innerMargin * innerMargin) return false;
    if (!keepBigLod(lod) || !ringPairedLodEntity(lod)) return false;
    auto* info = reinterpret_cast<CSimpleModelInfo*>(ringEntityModel(lod));
    if (!info || !info->m_pLodModelInfo) return false;
    if (auto* nearEntity = uniqueNearAnySimple(lod, info->m_pLodModelInfo)) {
        if (!nearEntity->bIsVisible || nearEntity->bRemoveFromWorld) return false;
        if (ringDistanceSq(nearEntity) <= ringRadiusSq) return false;
        return !submittedInNativeScan(nearEntity, info->m_pLodModelInfo);
    }
    if (!(lodRingSq > ringRadiusSq)) return false;
    return !relatedSubmittedOrInnerNearby(lod, info->m_pLodModelInfo);
}

static bool midRangeOffscreenCacheBypass(CEntity* lod) {
    if (!activeOutsideCutscenes() || !lod || !lod->bIsBigBuilding || lod->m_nType != 1 ||
        lod->m_nAreaCode != 0 || !lod->bIsVisible || lod->bRemoveFromWorld) return false;
    const float nativeLodDist = *reinterpret_cast<const float*>(0x69022C);
    const float maxDist = (std::max)(nativeLodDist + 20.0f, ringRadius + 20.0f);
    if (!(entityDistanceSq(lod) <= maxDist * maxDist)) return false;
    return ringPairedLodEntity(lod);
}

static void noteOuterSelected(const CBuilding* lod) {
    if (diagnostics) ++outerSelectedCount;
    if (traceModel[0] && lod) {
        const auto* info = CModelInfo::GetModelInfo(lod->m_nModelIndex);
        if (info && _stricmp(info->m_szName, traceModel) == 0) {
            char line[200];
            sprintf_s(line, "NATIVE_PAIRED_LOD_OUTER frame=%u lod=%d pos=(%.3f,%.3f,%.3f)\r\n",
                      CTimer::m_FrameCounter, lod->m_nModelIndex,
                      lod->pos.x, lod->pos.y, lod->pos.z);
            logText(line);
        }
    }
}

static void finalizeNativeVisibleList() {
    if (selections.empty() || selectionFrame != CTimer::m_FrameCounter || !activeOutsideCutscenes()) return;
    auto* pool = CPools::ms_pBuildingPool;
    const int count = CRenderer::ms_nNoOfVisibleEntities;
    auto** const begin = visibleEntityPtrs();
    if (!pool || pool != selectionPool || !begin || count <= 0 || static_cast<unsigned>(count) > 8192u) return;
    auto** const end = begin + count;
    suppressed.clear();
    for (const auto& selection : selections) {
        auto* lod = pool->GetAtRef(selection.lodRef);
        auto* nearEntity = pool->GetAtRef(selection.nearRef);
        if (!nearEntity || !lod || !nearEntity->m_pRwObject || !nearEntity->bIsVisible || !lod->m_pRwObject || !lod->bIsVisible ||
            !samePlacement(nearEntity, lod)) continue;
        using nativePairedLod::Remove;
        const auto remove = nativePairedLod::submissionToRemove(nativeFrustumEntity(nearEntity),
            std::find(begin, end, nearEntity) != end, std::find(begin, end, lod) != end);
        if (remove == Remove::Neither) continue;
        suppressed.push_back(remove == Remove::Near ? nearEntity : lod);
        if (remove == Remove::Near && traceModel[0]) {
            const auto* info = CModelInfo::GetModelInfo(nearEntity->m_nModelIndex);
            if (info && _stricmp(info->m_szName, traceModel) == 0) {
                char line[200];
                sprintf_s(line, "NATIVE_PAIRED_LOD frame=%u near=%d lod=%d pos=(%.3f,%.3f,%.3f)\r\n",
                          CTimer::m_FrameCounter, nearEntity->m_nModelIndex, lod->m_nModelIndex,
                          nearEntity->pos.x, nearEntity->pos.y, nearEntity->pos.z);
                logText(line);
            }
        }
    }
    selections.clear();
    if (suppressed.empty()) return;
    const auto tail = std::remove_if(begin, end, [](CEntity* entity) {
        return std::find(suppressed.begin(), suppressed.end(), entity) != suppressed.end();
    });
    CRenderer::ms_nNoOfVisibleEntities = static_cast<int>(tail - begin);
    if (diagnostics) suppressedCount += end - tail;
}
}
#include "FadingLodGuard.h"
#include "BuildingOcclusion.h"

// ---- Startup LOD visibility recovery -------------------------------------
// CStreaming finishes the boosted models asynchronously: CreateRwObject runs
// in the CStreaming::Update hook, often AFTER this frame's sector scan already
// rejected the entity. CRenderer rebuilds ms_aVisibleEntityPtrs from the
// CURRENT +0x4C state every frame and de-duplicates with the per-frame scan
// code (+0x58); the big-building list only re-evaluates on its 4-frame
// rotation (+0x55 bit2). A freshly instantiated far LOD therefore stays out
// of the render list until a later frame happens to re-evaluate it -- which is
// why one attack key (one more gameProcess frame) makes it appear.
// Remember the entities we just instantiated for a short window and let the
// two existing renderer wrappers accept them in the scan that follows. No new
// model request, load, instance or LoadScene call is made here.
struct FreshInstance { void* entity; DWORD at; unsigned short id; };
static const unsigned kFreshCapacity = 128;
static const DWORD kFreshWindowMs = 3000;
static const unsigned kFreshFrameLimit = 900;  // startup-only guard (~15-30 s)
static FreshInstance s_fresh[kFreshCapacity] = {};
static unsigned s_freshCount = 0;
static unsigned s_freshCursor = 0;
static unsigned s_freshPromotions = 0;
static unsigned s_freshDiagnostics = 0;

static void noteInstantiated(void* ent) {
    const unsigned short id = *(unsigned short*)((char*)ent + 0x5C);
    s_fresh[s_freshCursor] = { ent, GetTickCount(), id };
    s_freshCursor = (s_freshCursor + 1) % kFreshCapacity;
    if (s_freshCount < kFreshCapacity) ++s_freshCount;
}
static bool freshlyInstantiated(void* ent, unsigned short id) {
    if (!s_freshCount || scanFrames > kFreshFrameLimit) return false;
    const DWORD now = GetTickCount();
    for (unsigned i = 0; i < s_freshCount; ++i) {
        const FreshInstance& f = s_fresh[i];
        if (f.entity == ent && f.id == id && now - f.at <= kFreshWindowMs) return true;
    }
    return false;
}
// Only promote when the RwObject really exists and the visible list still has
// room: ScanSectorList appends to ms_aVisibleEntityPtrs without a bounds check.
static bool recoverFreshInstance(void* ent, int verdict) {
    if (verdict == 1 || scanFrames > kFreshFrameLimit || !s_freshCount) return false;
    if (!freshlyInstantiated(ent, *(unsigned short*)((char*)ent + 0x5C))) return false;
    if (!*(void**)((char*)ent + 0x4C)) return false;
    if (useOutdoorVegetationNativeFrustum(ent)) return false;
    if (visibleBudgetReached()) return false;
    ++s_freshPromotions;
    return true;
}

// ---- Startup far-LOD visibility (second attempt) -------------------------
// The boosted queue only ever held the 50 near-field HD models (ids 340..860,
// 6011). The LOD entities actually missing after a save load are big buildings
// at ids 3900..4400 / 6100..6200, 1200..3000m away; they never enter
// pendingBuildings because frame 0 gives them verdict 0 rather than 3. The
// first fix therefore promoted the wrong set entirely (1732 promotions, zero
// far LODs). Gate recovery on the entity's own state instead.
static const unsigned kLodStartupFrames = 180;
static unsigned s_lodGateForced = 0, s_lodGatePromoted = 0;
static unsigned s_lodGateCandidates = 0, s_lodGateRwReady = 0;
static unsigned s_lodGateInstantiated = 0;
static bool ensureStartupLodRwObject(void* ent) {
    const unsigned char* e = (const unsigned char*)ent;
    if (*(void* const*)(e + 0x4C)) return true;
    const unsigned id = *(const unsigned short*)(e + 0x5C);
    void** models = *(void***)0x40B824;
    const int modelCount = *(const int*)0x40B818;
    UINT_PTR streaming = 0;
    unsigned char state = 0;
    if (!models || modelCount <= 0 || modelCount > 65536 ||
        id >= (unsigned)modelCount || !models[id] ||
        !readBytes(0x40B6E3, &streaming, sizeof(streaming)) || !streaming ||
        !readBytes(streaming + id * 20 + 8, &state, 1) || state != 1) return false;
    void* mi = models[id];
    const unsigned modelType = *(const unsigned char*)((char*)mi + 0x19);
    if ((modelType != 1 && modelType != 3) ||
        !*(void**)((char*)mi + 0x28)) return false;
    __try {
        void** vtable = *(void***)ent;
        if (!vtable || !vtable[5]) return false;
        ((void(__thiscall*)(void*))vtable[5])(ent);
        if (!*(void**)(e + 0x4C)) return false;
        noteInstantiated(ent);
        ++s_lodGateInstantiated;
        recoveryLog("instantiated-startup-lod", id, -1, 1, 0, 0);
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        recoveryLog("instantiate-startup-lod-failed", id, -1, 0, 0, 0);
        return false;
    }
}
static bool startupLodEntity(void* ent) {
    if (!masterEnabled || scanFrames > kLodStartupFrames) return false;
    const unsigned char* e = (const unsigned char*)ent;
    if (!(e[0x52] & 0x80)) return false;                  // bIsBigBuilding
    const float d2 = entityDistanceSq(ent);
    if (d2 <= 300.0f * 300.0f) return false; // far LOD only
    const float recoveryRadius = scanRadius > reflectionRadius ? scanRadius : reflectionRadius;
    if (d2 > recoveryRadius * recoveryRadius) return false;
    if (useOutdoorVegetationNativeFrustum(ent)) return false;
    ++s_lodGateCandidates;
    if (!ensureStartupLodRwObject(ent)) return false;
    ++s_lodGateRwReady;
    return true;
}
static bool startupLodFailOpen(void* ent) {
    if (!startupLodEntity(ent)) return false;
    ++s_lodGateForced;
    return true;
}
static bool recoverStartupLod(void* ent, int verdict) {
    if (verdict == 1 || !startupLodEntity(ent)) return false;
    if (visibleBudgetReached()) return false;
    ++s_lodGatePromoted;
    ++s_freshPromotions;
    return true;
}
// Per-entity evidence for the handover checklist: id, distance, RwObject,
// entity flags, LOD model info and the wrapper's verdict.
static void diagnoseLodCandidate(void* ent, int verdict, int rawVerdict, float distanceSq, bool fresh, bool promoted) {
    if (distanceSq < 300.0f * 300.0f) return;
    // frame 0 used to consume the whole 48-line budget, so nothing was ever
    // recorded about the state after the native instance sweep. Spread it out.
    const unsigned quota = scanFrames <= 3 ? 24u
        : (scanFrames <= 123 ? 24u + ((scanFrames - 3) / 30 + 1) * 8u : 96u);
    if (s_freshDiagnostics >= quota || s_freshDiagnostics >= 96) return;
    if (verdict == 1 && !fresh && !promoted) return;
    const unsigned char* e = (const unsigned char*)ent;
    const unsigned short id = *(const unsigned short*)(e + 0x5C);
    UINT_PTR models = 0, mi = 0;
    unsigned char info[0x44] = {};
    if (!readBytes(0x40B824, &models, 4) || !models ||
        !readBytes(models + id * 4, &mi, 4) || !mi ||
        !readBytes(mi, info, sizeof(info))) return;
    ++s_freshDiagnostics;
    char b[416];
    sprintf_s(b,
        "LOD1ST frame=%u ent=%08lX id=%u d=%.1f v=%d raw=%d promoted=%d fresh=%d rw=%d "
        "f52=%02X f53=%02X f55=%02X f58=%u f5A=%u "
        "lod=%08lX lodD=%.1f lodModelDist=%.1f atomics=%u vis=%u mflags=%02X\r\n",
        scanFrames, (unsigned long)ent, (unsigned)id, sqrt(distanceSq), verdict, rawVerdict,
        promoted ? 1 : 0, fresh ? 1 : 0,
        *(void**)(e + 0x4C) ? 1 : 0,
        (unsigned)e[0x52], (unsigned)e[0x53], (unsigned)e[0x55],
        (unsigned)*(const unsigned short*)(e + 0x58),
        (unsigned)*(const unsigned short*)(e + 0x5A),
        (unsigned long)*(const unsigned*)(info + 0x30),
        *(const float*)(info + 0x34),
        *(const float*)(info + 0x3C),
        (unsigned)info[0x40], (unsigned)info[0x41], (unsigned)info[0x42]);
    logText(b);
}

namespace nativereuse {
// Armed synchronously for exactly one single-node supplemental ScanSectorList.
static thread_local sectorfeed::NativeScope scope;
static void scan(void* lists, sectorfeed::NativeContext* request) {
    const auto native = (void(__cdecl*)(void*))0x4C7740;
    if (!scope.enter(request)) {
        if (!scope.active) {
            native(lists);
        } else {
            ++scope.suspended;
            __try { native(lists); }
            __finally { --scope.suspended; }
        }
        return;
    }
    __try { native(lists); }
    __finally { scope.leave(request); }
}
}
static int setupFixedRangeNear(void* ent) {
    // Keep the native 300 m remapping out of long authored near distances.
    // The entity's exact boundary has already been checked by VegetationIPL.
    const float saved = ringNormalThreshold;
    ringNormalThreshold = (std::max)(*(const float*)0x69022C, ringNativeDistance(ent) + 1.0f);
    int result;
    __try { result = ringNativeNormal(ent); }
    __finally { ringNormalThreshold = saved; }
    return result;
}

static int __cdecl setupWrapper(void* ent) {
    if(!masterEnabled)return ringNativeNormal(ent);
    const bool fixedRange = fixedRangeVegetation(ent);
    // Respect VegetationIPL's world-distance and density visibility before recovery.
    if ((fixedRange || ringMarkedVegetationEntity(ent)) && !(static_cast<unsigned char*>(ent)[0x52] & 4)) return 0;
    // Preserve native model distances and the HD-to-LOD transition.
    auto* request = nativereuse::scope.consume(ent);
    int v;
    if (fixedRange) v = setupFixedRangeNear(ent);
    else v = request && request->reuse ? 1 : ringSetupNormal(ent);
    if (request) request->observed = v;
    // BuildingOcclusion is fail-open and filters to static buildings/dummies.
    // Normal HD entities are never distance/occlusion-gated here.
    if (v == 1 && visibleBudgetReached()) { ++budgetDenied; v=0; }
    if ((unsigned)v < 4) ++verdicts[v];
    float d = entityDistanceSq(ent);
    if (!fixedRange) rememberPendingBuilding(ent,v,d);
    if (v == 1 && d > maxVisibleSq) maxVisibleSq = d;
    if (v == 3 && d > maxRequestSq) maxRequestSq = d;
    const int raw = v;
    const bool fresh = freshlyInstantiated(ent, *(unsigned short*)((char*)ent + 0x5C));
    if (!fixedRange && v != 1 && (recoverFreshInstance(ent, v) || recoverStartupLod(ent, v))) v = 1;
    diagnoseLodCandidate(ent, v, raw, d, fresh, v != raw);
#ifdef REMIXCORE_EMBEDDED
    if (v == 1 && !request) {
        auto* entity = static_cast<CBuilding*>(ent);
        if (entity->m_nType == 1) {
            if (distantVegetation::replaceOffscreenNear(entity)) return 0;
            distantVegetation::traceSelection("native-near", entity, nullptr);
        }
    }
#endif
    return v;
}
static void diagnoseSkylineLod(void* ent,unsigned id,int setupVerdict,int finalVerdict) {
    if(!diagnostics || logFile==INVALID_HANDLE_VALUE || scanFrames<=kLodStartupFrames)return;
    static unsigned lastSample[7]{};
    unsigned slot;
    switch(id) {
    case 1772: slot=0; break;
    case 1898: slot=1; break;
    case 1922: slot=2; break;
    case 1933: slot=3; break;
    case 1934: slot=4; break;
    case 1946: slot=5; break;
    case 1947: slot=6; break;
    default: return;
    }
    if(scanFrames-lastSample[slot]<120)return;
    const auto* mi=exteriorBigLodModel(ent,id);
    const char* name=skylineLodName(id);
    if(!skylineLodMatches(mi,name))return;
    lastSample[slot]=scanFrames;
    const float distanceSq=entityDistanceSq(ent);
    const bool nativeFront=((bool(__thiscall*)(void*))originalSimple)(ent);
    const bool reflection=nativeFrontEnabled && distanceSq<=reflectionRadius*reflectionRadius;
    const bool skyline=nativeFrontEnabled && skylineShadowCanReachView(ent,distanceSq);
    char b[240];
    sprintf_s(b,"SKYLINE_LOD frame=%u id=%u name=%s d=%.1f radius=%.1f nativeFront=%d reflection=%d skyline=%d setup=%d final=%d rw=%d\r\n",
        scanFrames,id,name,sqrtf(distanceSq),skylineLodRadius,nativeFront,reflection,skyline,setupVerdict,finalVerdict,
        *(void**)((char*)ent+0x4C)!=nullptr);
    logText(b);
}

namespace distantVegetation {

constexpr UINT_PTR kOpaqueSceneCall = 0x4A6584;
constexpr UINT_PTR kRenderOpaqueWorld = 0x4C9F40;
constexpr UINT_PTR kRenderOneNonRoad = 0x4C9DA0;
constexpr UINT_PTR kBigCachedVisible = 0x4C856D;

static bool installed;
static const UINT_PTR fullBigSetup = 0x4C8574;
static const UINT_PTR cachedBigResume = 0x4C8585;
static unsigned queueFrame = ~0u;
static CPool<CBuilding>* queuePool;
static CBuilding* queueObjects;
static tPoolObjectFlags* queueSlots;
static std::vector<int> references;
static std::vector<bool> selected;
static unsigned peakQueued;
static unsigned long long submitted, staleRefs;
static float maxSubmittedDistanceSq;
static unsigned long long outdoorRenderCalls, outdoorRangeWitnesses;
static float outdoorMaxDistanceSq;
static int outdoorMaxModelId = -1;
#ifdef REMIXCORE_EMBEDDED
struct OffscreenPair {
    int nearRef, lodRef;
    unsigned short nearModel, lodModel;
    size_t pairIndex;
};
static std::vector<OffscreenPair> offscreenPairs;
static char traceModel[32];
static unsigned long long offscreenQueued, offscreenDrawn, offscreenFallback;

static unsigned pendingOffscreenDraws() {
    return !offscreenPairs.empty() && queueFrame == CTimer::m_FrameCounter
        ? static_cast<unsigned>(offscreenPairs.size()) : 0u;
}

static void traceSelection(const char* path, const CBuilding* nearEntity, const CBuilding* lod) {
    if (!traceModel[0]) return;
    const auto* model = CModelInfo::GetModelInfo(nearEntity->m_nModelIndex);
    if (!model || _stricmp(model->m_szName, traceModel) != 0) return;
    char line[250];
    sprintf_s(line, "VEGETATION_OFFSCREEN_LOD frame=%u path=%s near=%d lod=%d pos=(%.3f,%.3f,%.3f)\r\n",
        CTimer::m_FrameCounter, path, nearEntity->m_nModelIndex, lod ? lod->m_nModelIndex : -1,
        nearEntity->pos.x, nearEntity->pos.y, nearEntity->pos.z);
    logText(line);
}
#endif

static void prepareQueue(CPool<CBuilding>* pool) {
    const unsigned frame = CTimer::m_FrameCounter;
    if (queueFrame == frame && queuePool == pool && queueObjects == pool->m_pObjects
        && queueSlots == pool->m_byteMap) return;
    queueFrame = frame;
    queuePool = pool;
    queueObjects = pool->m_pObjects;
    queueSlots = pool->m_byteMap;
    references.clear();
    references.reserve(pool->m_nSize);
    selected.assign(pool->m_nSize, false);
#ifdef REMIXCORE_EMBEDDED
    offscreenPairs.clear();
#endif
}

static bool outsideSharedDistance(void* entity) {
    return entityDistanceSq(entity) > kVegetationSharedDistance * kVegetationSharedDistance;
}

static bool __cdecl bypassCachedVisibility(void* entity) {
    return installed && ((masterEnabled && fixedRangeVegetation(entity)) ||
        (outsideSharedDistance(entity) && ringMarkedVegetationEntity(entity)) ||
        pairedReflectionLod::candidateLod(static_cast<CEntity*>(entity)) ||
        pairedReflectionLod::midRangeOffscreenCacheBypass(static_cast<CEntity*>(entity)));
}

// The retail big-building scan can reuse a previous visible result without calling SetupBig.
// Let distant vegetation reach its current distance/density checks through the regular setup.
static __declspec(naked) void cachedVisibility() {
    __asm {
        push ecx
        push edx
        push esi
        call bypassCachedVisibility
        add esp, 4
        pop edx
        pop ecx
        test al, al
        jnz useFullSetup
        mov eax, 1
        jmp dword ptr [cachedBigResume]
    useFullSetup:
        jmp dword ptr [fullBigSetup]
    }
}

static bool collect(CBuilding* entity) {
    if (!installed || entity->m_nType != 1 || !entity->bIsBigBuilding || !entity->m_pRwObject)
        return false;
    if (!outsideSharedDistance(entity)) return false;

    auto* pool = CPools::ms_pBuildingPool;
    if (!pool || !pool->IsObjectValid(entity)) return false;
    prepareQueue(pool);
    const int ref = pool->GetRef(entity);
    const size_t index = static_cast<size_t>(ref >> 8);
    if (!selected[index]) {
        references.push_back(ref);
        selected[index] = true;
    }
    // Match the success path of the retail big-building scan at 0x4C85BF.
    reinterpret_cast<unsigned char*>(entity)[0x55] &= ~4u;
    return true;
}

#ifdef REMIXCORE_EMBEDDED
static bool offscreenScanCameraReady(RwCamera* camera) {
    static RwCamera* checkedCamera;
    static unsigned checkedFrame = ~0u;
    static bool ready;
    const unsigned frame = CTimer::m_FrameCounter;
    if (checkedFrame != frame || checkedCamera != camera) {
        checkedFrame = frame;
        checkedCamera = camera;
        ready = vegetation_ipl::offscreen_lod_camera_ready(camera);
    }
    return ready;
}

static bool replaceOffscreenNear(CBuilding* nearEntity) {
    if (!installed || !vegetation_ipl::offscreen_lod_enabled() || nearEntity->bIsBigBuilding) return false;
    auto* camera = Scene.m_pCamera;
    if (!offscreenScanCameraReady(camera)) return false;
    size_t pairIndex;
    auto* lod = vegetation_ipl::offscreen_lod_for(nearEntity, camera, pairIndex);
    if (!lod) return false;
    auto* pool = CPools::ms_pBuildingPool;
    if (!pool || !pool->IsObjectValid(nearEntity) || !pool->IsObjectValid(lod)) return false;
    // Instantiate only the already-loaded LOD's RenderWare object. A failure leaves the
    // standard near submission intact; no streaming request or shared model flag is needed.
    if (!lod->m_pRwObject) {
        lod->CreateRwObject();
        camera = Scene.m_pCamera;
        if (!offscreenScanCameraReady(camera) ||
            !vegetation_ipl::offscreen_lod_still_matches(nearEntity, lod, camera, pairIndex)) return false;
    }
    if (!lod->m_pRwObject || lod->m_pRwObject->type != rpATOMIC) return false;
    prepareQueue(pool);
    const int nearRef = pool->GetRef(nearEntity);
    const int lodRef = pool->GetRef(lod);
    const size_t index = static_cast<size_t>(lodRef >> 8);
    if (selected[index]) {
        return std::any_of(offscreenPairs.begin(), offscreenPairs.end(), [nearRef, lodRef](const OffscreenPair& pair) {
            return pair.nearRef == nearRef && pair.lodRef == lodRef;
        });
    }
    selected[index] = true;
    offscreenPairs.push_back({nearRef, lodRef,
                              static_cast<unsigned short>(nearEntity->m_nModelIndex),
                              static_cast<unsigned short>(lod->m_nModelIndex), pairIndex});
    if (diagnostics) ++offscreenQueued;
    return true;
}
#endif

static void __cdecl renderOpaqueWorld() {
    pairedReflectionLod::finalizeNativeVisibleList();
    reinterpret_cast<void (__cdecl*)()>(kRenderOpaqueWorld)();
    auto* pool = CPools::ms_pBuildingPool;
    if (queueFrame != CTimer::m_FrameCounter || !pool || queuePool != pool ||
        queueObjects != pool->m_pObjects || queueSlots != pool->m_byteMap) return;

    const auto renderEntity = reinterpret_cast<void (__cdecl*)(CBuilding*)>(kRenderOneNonRoad);
#ifdef REMIXCORE_EMBEDDED
    auto* camera = Scene.m_pCamera;
    bool cameraReady = !offscreenPairs.empty() && vegetation_ipl::offscreen_lod_camera_ready(camera);
    for (const auto& pair : offscreenPairs) {
        auto* nearEntity = pool->GetAtRef(pair.nearRef);
        auto* lod = pool->GetAtRef(pair.lodRef);
        if (!nearEntity || nearEntity->m_nModelIndex != pair.nearModel ||
            !nearEntity->bIsVisible || !nearEntity->m_pRwObject) continue;
        // The render camera is current after BeginUpdate. On a turn across the frustum edge,
        // submit the near geometry in this same frame even if scanning queued the LOD.
        if (camera != Scene.m_pCamera) {
            camera = Scene.m_pCamera;
            cameraReady = vegetation_ipl::offscreen_lod_camera_ready(camera);
        }
        if (cameraReady && lod && lod->m_nModelIndex == pair.lodModel && lod->m_pRwObject &&
            vegetation_ipl::offscreen_lod_still_matches(nearEntity, lod, camera, pair.pairIndex)) {
            renderEntity(lod);
            if (diagnostics) ++offscreenDrawn;
            traceSelection("lod", nearEntity, lod);
        } else {
            renderEntity(nearEntity);
            if (diagnostics) ++offscreenFallback;
            traceSelection("near-fallback", nearEntity, nullptr);
        }
    }
#endif
    if (diagnostics) peakQueued = (std::max)(peakQueued, static_cast<unsigned>(references.size()));
    for (const int ref : references) {
        CBuilding* entity = pool->GetAtRef(ref);
        if (!entity || !entity->bIsVisible || !entity->m_pRwObject) {
            if (diagnostics) ++staleRefs;
            continue;
        }
        // Use the same RenderWare and WorldMesh path as ordinary static buildings.
        renderEntity(entity);
        if (diagnostics) {
            const float distanceSq = entityDistanceSq(entity);
            ++submitted;
            maxSubmittedDistanceSq = (std::max)(maxSubmittedDistanceSq, distanceSq);
            if (isOutdoorVegetationLod(entity)) {
                ++outdoorRenderCalls;
                if (distanceSq >= 1950.0f * 1950.0f && distanceSq <= 2000.0f * 2000.0f)
                    ++outdoorRangeWitnesses;
                if (distanceSq > outdoorMaxDistanceSq) {
                    outdoorMaxDistanceSq = distanceSq;
                    outdoorMaxModelId = entity->m_nModelIndex;
                }
            }
        }
    }
}

static void report() {
    if (!installed) return;
    const size_t queued = queueFrame == CTimer::m_FrameCounter ? references.size() : 0;
    char line[210];
    sprintf_s(line, "VEGETATION_LOD frame=%u queued=%zu peak=%u submitted=%llu stale=%llu maxDistance=%.1f\r\n",
        scanFrames, queued, peakQueued, submitted, staleRefs, sqrtf(maxSubmittedDistanceSq));
    logText(line);
    char outdoorLine[300];
    sprintf_s(outdoorLine,
        "OUTDOOR_VEGETATION_LOD frame=%u nativeFrustum=%d bigChecks=%llu bigRejected=%llu visibilityChecks=%llu occlusionChecks=%llu renderCalls=%llu at1950to2000=%llu maxDistance=%.1f maxModelId=%d\r\n",
        scanFrames, outdoorVegetationNativeFrustum, outdoorLodBigChecks, outdoorLodBigRejected,
        outdoorLodVisibilityChecks, outdoorLodOcclusionChecks, outdoorRenderCalls,
        outdoorRangeWitnesses, sqrtf(outdoorMaxDistanceSq), outdoorMaxModelId);
    logText(outdoorLine);
#ifdef REMIXCORE_EMBEDDED
    if (vegetation_ipl::offscreen_lod_enabled()) {
        char offscreenLine[220];
        sprintf_s(offscreenLine, "VEGETATION_OFFSCREEN_LOD frame=%u queued=%llu drawn=%llu nearFallback=%llu\r\n",
            scanFrames, offscreenQueued, offscreenDrawn, offscreenFallback);
        logText(offscreenLine);
    }
#endif
}

static void install() {
    unsigned char savedRender[5];
    const unsigned char cachedExpected[] = {0xB8,0x01,0,0,0,0xEB,0x11};
    if (!expectedCall(kOpaqueSceneCall, kRenderOpaqueWorld) || !matches(kBigCachedVisible, cachedExpected, sizeof(cachedExpected)) ||
        !readBytes(kOpaqueSceneCall, savedRender, sizeof(savedRender))) {
        logText("VEGETATION_LOD hooks skipped: opaque renderer or cached scan signature differs.\r\n");
        return;
    }
    if (!makeBranch(kOpaqueSceneCall, reinterpret_cast<void*>(renderOpaqueWorld), 0xE8) ||
        !makeBranch(kBigCachedVisible, reinterpret_cast<void*>(cachedVisibility), 0xE9)) {
        const bool restoredRender = writeBytes(kOpaqueSceneCall, savedRender, sizeof(savedRender));
        const bool restoredScan = writeBytes(kBigCachedVisible, cachedExpected, 5);
        logText(restoredRender && restoredScan ? "VEGETATION_LOD installation was rolled back.\r\n" :
            "VEGETATION_LOD hooks failed to restore original instructions.\r\n");
        return;
    }
    installed = true;
    const DWORD lodTraceLen = GetEnvironmentVariableA("VC_NATIVE_PAIRED_LOD_TRACE", pairedReflectionLod::traceModel,
                                                      sizeof(pairedReflectionLod::traceModel));
    if (lodTraceLen >= sizeof(pairedReflectionLod::traceModel)) pairedReflectionLod::traceModel[0] = '\0';
#ifdef REMIXCORE_EMBEDDED
    const DWORD len = GetEnvironmentVariableA("VC_OFFSCREEN_LOD_TRACE", traceModel, sizeof(traceModel));
    if (len >= sizeof(traceModel)) traceModel[0] = '\0';
#endif
    logText("VEGETATION_LOD separate opaque submission installed for vegetation beyond 300 m.\r\n");
}

} // namespace distantVegetation

static int __cdecl bigSetupWrapper(void* ent) {
    if(!masterEnabled)return ringNativeBig(ent);
    const bool fixedRange = fixedRangeVegetation(ent);
    const bool vegetation = fixedRange || ringMarkedVegetationEntity(ent);
    // Respect VegetationIPL's world-distance and density visibility before recovery.
    if (vegetation && !(static_cast<unsigned char*>(ent)[0x52] & 4)) return 0;
    const bool cutsceneHd = !fixedRange && cutsceneHdEntity(ent);
    auto* nearForLod = distantVegetation::installed && !vegetation && !cutsceneHd
        ? pairedReflectionLod::offscreenNear(static_cast<CBuilding*>(ent)) : nullptr;
    const bool outerOffscreenLod = distantVegetation::installed && !nearForLod && !vegetation && !cutsceneHd &&
        pairedReflectionLod::outerOffscreenLod(static_cast<CBuilding*>(ent));
    const int setupVerdict = fixedRange ? ringNativeBig(ent)
        : ringSetupBig(ent, cutsceneHd, nearForLod != nullptr || outerOffscreenLod);
    const bool scopedOutdoorLod = useOutdoorVegetationNativeFrustum(ent);
    if (diagnostics && scopedOutdoorLod) {
        ++outdoorLodBigChecks;
        if (setupVerdict != 1) ++outdoorLodBigRejected;
    }
    int v = setupVerdict;
    if(!fixedRange && v==3 && streamRecovery && streamRecoveryCutscenes && cutsceneLodRadius>0 && *(unsigned char*)0xA10B63 && *(int*)0x978810==0) {
        ringUpdateMap();
        unsigned char* mi=ringEntityModel(ent);
        if(mi && (*(unsigned short*)(mi+0x42)&0x10))rememberPendingBuilding(ent,v,entityDistanceSq(ent),true);
    }
    // The big-building setup returns 0 for the frustum/occlusion rejection.
    // A resident verdict 0 can prewarm the camera-position cache without
    // entering the render or streaming list. Only verdict 1 can be suppressed.
    if(!fixedRange && buildingocc::enabled && (v==1 || (v==0 && *(void**)((char*)ent+0x4C))) &&
       ringPairedLodEntity(ent) && ringDistanceSq(ent)>ringRadiusSq && !cutsceneHd && !keepBigLod(ent)) {
        if(!buildingocc::observe(ent,v==1))v=0;
    }
    if (v == 1 && vegetation && distantVegetation::collect(static_cast<CBuilding*>(ent))) return 0;
    if (v == 1 && visibleBudgetReached()) { ++budgetDenied; v=0; }
    if ((unsigned)v<4)++bigVerdicts[v];
    if(v==1) { float d=entityDistanceSq(ent);if(d>maxBigVisibleSq)maxBigVisibleSq=d; }
    unsigned id=*(unsigned short*)((char*)ent+0x5C);
    if((id>=2601 && id<=2633)||id==2635) {
        ++seabedSeen;
        if(*(void**)((char*)ent+0x4C))++seabedReady;
        if(v==1)++seabedVisible;
    }
    const int raw = v;
    const bool fresh = freshlyInstantiated(ent, (unsigned short)id);
    if (!fixedRange && !scopedOutdoorLod && v != 1 &&
        (recoverFreshInstance(ent, v) || recoverStartupLod(ent, v))) v = 1;
    if (nearForLod && setupVerdict == 1 && v == 1)
        pairedReflectionLod::record(nearForLod, static_cast<CBuilding*>(ent));
    else if (outerOffscreenLod && setupVerdict == 1 && v == 1)
        pairedReflectionLod::noteOuterSelected(static_cast<CBuilding*>(ent));
    diagnoseSkylineLod(ent,id,setupVerdict,v);
    diagnoseLodCandidate(ent, v, raw, entityDistanceSq(ent), fresh, v != raw);
    return v;
}
// ECX is the entity. Local stack storage avoids the original global saved-this.
// A tail jump preserves the original CALL site's return address.
static __declspec(naked) void simpleWrapper() {
    __asm {
        cmp byte ptr [masterEnabled],0
        je deferSimple
        push ecx
        push ecx
        call forceVisible
        add esp, 4
        pop ecx
        test eax, eax
        jz deferSimple
        mov eax, 1
        ret
    deferSimple:
        jmp dword ptr [originalSimple]
    }
}
// LOD renderer first calls IsVisible(), which itself calls GetIsOnScreen().
// Keep the rwObject/visible-bit gates and replace ONLY the nested frustum test.
static __declspec(naked) void visibleWrapper() {
    __asm {
        cmp byte ptr [masterEnabled],0
        je deferVisible
        cmp dword ptr [ecx+4Ch], 0
        je notVisible
        test byte ptr [ecx+52h], 4
        jz notVisible
        jmp simpleWrapper
    deferVisible:
        jmp dword ptr [originalVisible]
    notVisible:
        xor eax, eax
        ret
    }
}
static __declspec(naked) void complexWrapper() {
    __asm {
        cmp byte ptr [masterEnabled],0
        je deferComplex
        push ecx
        push ecx
        call forceVisible
        add esp, 4
        pop ecx
        test eax, eax
        jz deferComplex
        mov eax, 1
        ret
    deferComplex:
        jmp dword ptr [originalComplex]
    }
}
static __declspec(naked) void occlusionWrapper() {
    __asm {
        cmp byte ptr [masterEnabled],0
        je deferOcclusion
        push ecx
        push ecx
        call bypassOcclusion
        add esp, 4
        pop ecx
        test eax, eax
        jz deferOcclusion
        xor eax, eax
        ret
    deferOcclusion:
        jmp dword ptr [originalOcclusion]
    }
}

static int sectorIndex(float f) {
    if (f < 0) return 0;
    if (f > 79) return 79;
    return (int)f;
}
namespace sectorfeed {
static unsigned groups = groupCount;
static HANDLE statsFile = INVALID_HANDLE_VALUE;
static bool statsEnabled, scheduling;
static NativeMode nativeMode;
static bool disableNativeReuse;
static unsigned frame, generation, phase;
static History history[8192];
struct Stats {
    unsigned frames, phaseMask, indoor, exterior, eligible, deferred, onscreen, bypass, warm;
    unsigned nativeCalls, nativeAccepted, retainedBypass, resets;
    unsigned nativeShadow, nativeReused, rawMismatch, listMismatch, stateMismatch;
    unsigned feeds[groupCount], accepted[groupCount];
};
static Stats stats{};

static void writeStats(const char* line) {
    if (statsFile != INVALID_HANDLE_VALUE) {
        DWORD written;
        WriteFile(statsFile, line, (DWORD)strlen(line), &written, nullptr);
    }
}
static void configure(const char* ini) {
    int requested = nocull_ini::readIntA("Culling", "StaticSectorTrickle", 8, ini);
    int trace = nocull_ini::readIntA("Culling", "SectorFeedDiagnostics", 0, ini);
    char value[16]{};
    if (GetEnvironmentVariableA("VC_SECTOR_FEED_GROUPS", value, sizeof(value)) == 1)
        requested = *value == '8' ? 8 : 0;
    if (GetEnvironmentVariableA("VC_SECTOR_FEED_STATS", value, sizeof(value)) == 1)
        trace = *value == '1';
    groups = requested == 8 ? groupCount : 0;
    const bool nativeEnabled = nocull_ini::readIntA("Culling", "NativeSectorVisibilityReuse", 1, ini) != 0;
    const char nativeOverride = GetEnvironmentVariableA("VC_SECTOR_NATIVE_REUSE", value, sizeof(value)) == 1 ? *value : 0;
    nativeMode = nativeModeFor(groups, nativeEnabled, nativeOverride);
    if (trace)
        statsFile = CreateFileA(GameLogPath("SectorFeed.log"), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    statsEnabled = statsFile != INVALID_HANDLE_VALUE;
    char line[100];
    sprintf_s(line, "[SectorFeed] configured groups=%u diagnostics=%u retainedCatalogOnly=1 nativeReuse=%u\r\n", groups, unsigned(statsEnabled), unsigned(nativeMode));
    logText(line);
    writeStats(line);
}
static void report(int area) {
    if (!stats.frames) return;
    char b[560];
    sprintf_s(b, "[SectorFeed] frame=%u frames=%u area=%d groups=%u phaseMask=0x%02X interior=%u outdoor=%u eligible=%u deferred=%u onscreen=%u bypass=%u warm=%u nativeCalls=%u nativeAccepted=%u retainedBypass=%u resets=%u feeds=%u,%u,%u,%u,%u,%u,%u,%u accepted=%u,%u,%u,%u,%u,%u,%u,%u\r\n",
        frame, stats.frames, area, groups, stats.phaseMask, stats.indoor, stats.exterior, stats.eligible,
        stats.deferred, stats.onscreen, stats.bypass, stats.warm, stats.nativeCalls, stats.nativeAccepted, stats.retainedBypass, stats.resets,
        stats.feeds[0],stats.feeds[1],stats.feeds[2],stats.feeds[3],stats.feeds[4],stats.feeds[5],stats.feeds[6],stats.feeds[7],
        stats.accepted[0],stats.accepted[1],stats.accepted[2],stats.accepted[3],stats.accepted[4],stats.accepted[5],stats.accepted[6],stats.accepted[7]);
    writeStats(b);
    if (nativeMode != NativeMode::Off) {
        sprintf_s(b, "[NativeSectorReuse] frame=%u area=%d mode=%u shadow=%u reused=%u rawMismatch=%u listMismatch=%u stateMismatch=%u disabled=%u\r\n",
            frame, area, unsigned(nativeMode), stats.nativeShadow, stats.nativeReused, stats.rawMismatch,
            stats.listMismatch, stats.stateMismatch, unsigned(disableNativeReuse));
        writeStats(b);
    }
    stats = {};
}
static void beginScan() {
    if (!groups && !statsEnabled) return;
    const int area = *(const int*)0x978810;
    const bool cutscene = *(const unsigned char*)0xA10B63 != 0;
    const float* camera = (const float*)0x7E46B8;
    static unsigned lastFrame;
    static int lastArea;
    static bool lastCutscene, initialized;
    static float previous[3], prevForward[3], prevFov;
    frame = CTimer::m_FrameCounter;
    if (statsEnabled && (stats.frames >= 120 || (initialized && lastArea != area))) report(lastArea);
    const float dx = camera[0] - previous[0], dy = camera[1] - previous[1], dz = camera[2] - previous[2];
    const float* forward = (const float*)0x7E4698; // CCamera's world matrix forward axis
    const float fov = *(const float*)0x696658;
    const float dot = forward[0]*prevForward[0] + forward[1]*prevForward[1] + forward[2]*prevForward[2];
    if (!initialized || frame - lastFrame > 1u || area != lastArea || cutscene != lastCutscene ||
        dx*dx + dy*dy + dz*dz > 2500.0f || dot < 0.7071f || fabsf(fov - prevFov) > 12.0f) {
        ++generation;
        if (statsEnabled) ++stats.resets;
    }
    std::memcpy(previous, camera, sizeof(previous));
    std::memcpy(prevForward, forward, sizeof(prevForward));
    prevFov = fov;
    lastFrame = frame;
    lastArea = area;
    lastCutscene = cutscene;
    initialized = true;
    phase = frame % groupCount;
    scheduling = groups && !area && !cutscene;
    if (statsEnabled) {
        ++stats.frames;
        if (area) ++stats.indoor; else ++stats.exterior;
        if (scheduling) stats.phaseMask |= 1u << phase;
    }
}
static unsigned char* staticModel(void* entity) {
    auto* e = (unsigned char*)entity;
    const unsigned type = e[0x50] & 7;
    if ((type != 1 && type != 5) || !(e[0x52] & 4) || (e[0x52] & 0xD0) ||
        (e[0x53] & 0x81) || (e[0x54] & 0xD0) || (e[0x55] & 0x68) ||
        (e[0x5F] != 0 && e[0x5F] != 13)) return nullptr;
    auto* rw = *(RwObject**)(e + 0x4C);
    if (!rw || rw->type != rpATOMIC || !reinterpret_cast<RpAtomic*>(rw)->geometry) return nullptr;
    unsigned id = *(const unsigned short*)(e + 0x5C);
    auto** models = *(unsigned char***)0x40B824;
    const int count = *(const int*)0x40B818;
    if (!models || count <= 0 || count > 65536 || id >= unsigned(count)) return nullptr;
    auto* mi = models[id];
    // Only fully resident single-atomic static models without time switches,
    // pre-render effects, damaged variants, special alpha passes or glass.
    if (!mi || mi[0x19] != 1 || mi[0x1A] || !*(void**)(mi + 0x1C) ||
        mi[0x40] != 1 || mi[0x41] != 255 ||
        (*(const unsigned short*)(mi + 0x42) & 0x64D8) || ringVegetationModel(mi)) return nullptr;
    return mi;
}
constexpr unsigned rearRefreshFrames = 2 * groupCount;

// Back-facing, resident statics may use a longer native refresh interval when
// WorldMesh can keep their complete instance group visible for the current scan.
struct RearStaticCull {
    const float* camera = reinterpret_cast<const float*>(0x7E46B8);
    const float* forward = reinterpret_cast<const float*>(0x7E4698);
    bool enabled;

    explicit RearStaticCull(bool supplementalPlayerCircle) : enabled(false) {
        if (!supplementalPlayerCircle || rearStaticCullDistance <= 0.0f) return;
        const float lengthSq = forward[0]*forward[0] + forward[1]*forward[1] + forward[2]*forward[2];
        enabled = aerialWorldBounds(camera[0], camera[1]) && _finite(camera[2]) &&
            lengthSq >= 0.99f && lengthSq <= 1.01f;
    }

    bool qualifies(CEntity* entity, const CSimpleModelInfo& model, float playerX, float playerY) const {
        if (!enabled) return false;
        if (entity->m_nAreaCode != 0 || model.m_nFlags.bIsRoad || model.m_nFlags.bIsBigBuilding) return false;
        const auto* bound = RpAtomicGetWorldBoundingSphere(entity->m_pRwAtomic);
        constexpr float rearMargin = 12.0f;
        if (!bound || !(bound->radius > 0.0f)) return false;
        const float dx = bound->center.x - camera[0];
        const float dy = bound->center.y - camera[1];
        const float dz = bound->center.z - camera[2];
        const float depth = dx*forward[0] + dy*forward[1] + dz*forward[2];
        if (!(depth < -rearMargin - 1.01f*bound->radius)) return false;
        const float minCentreDistance = rearStaticCullDistance + bound->radius;
        const float minDistanceSq = minCentreDistance * minCentreDistance;
        const float playerDx = bound->center.x - playerX, playerDy = bound->center.y - playerY;
        return dx*dx + dy*dy > minDistanceSq && playerDx*playerDx + playerDy*playerDy > minDistanceSq;
    }
};
// Null history means immediate native submission. A deferred entry never
// writes the game's scan code, preserving later independent native scans.
static bool shouldDefer(void* entity, History*& track, unsigned& groupIndex, const RearStaticCull& rearCull,
                        float playerX, float playerY) {
    const auto* model = scheduling ? reinterpret_cast<const CSimpleModelInfo*>(staticModel(entity)) : nullptr;
    if (!model) {
        if (statsEnabled) ++stats.bypass;
        return false;
    }
    if (((bool(__thiscall*)(void*))originalSimple)(entity)) {
        if (statsEnabled) ++stats.onscreen;
        return false;
    }
    // A same-frame LOD can replace this building only if its HD entry is
    // still under native list ownership, rather than submitted by retention.
    if (distantVegetation::installed && pairedReflectionLod::requiresNativeScan(static_cast<CEntity*>(entity)))
        return false;
    auto* e = (unsigned char*)entity;
    const float* p = (float*)(e + 0x34);
    if (!_finite(p[0]) || !_finite(p[1]) || !_finite(p[2])) return false;
    const float scale = *(const float*)0x690230;
    groupIndex = group(sectorIndex(p[0]*scale + *(const float*)0x690234),
                       sectorIndex(p[1]*scale + *(const float*)0x690238));
    auto* rw = *(RpAtomic**)(e + 0x4C);
    const uintptr_t key = reinterpret_cast<uintptr_t>(entity);
    track = &history[((key >> 4) ^ (key >> 17)) % (sizeof(history)/sizeof(*history))];
    track->visit(entity, rw, rw->geometry, *(const unsigned short*)(e + 0x5C),
                 (const float*)(e + 4), generation, frame);
    if (track->deferredScan == scanFrames && scanFrames) return true;
    if (statsEnabled) ++stats.eligible;
    const bool ready = track->ready(frame);
    const bool normalDefer = ready && groupIndex != phase;
    const bool rearDefer = !normalDefer && track->streak == 2 && frame - track->lastAccepted < rearRefreshFrames &&
        rearCull.qualifies(static_cast<CEntity*>(entity), *model, playerX, playerY);
    if (!normalDefer && !rearDefer) {
        if (statsEnabled && !ready) ++stats.warm;
        return false;
    }
#ifdef REMIXCORE_EMBEDDED
    if (!worldmesh::DeferOutdoorStatic(static_cast<CEntity*>(entity))) {
        if (statsEnabled) ++stats.retainedBypass;
        if (diagnostics && rearDefer) ++rearStaticFallbacks;
        return false;
    }
#else
    return false;
#endif
    track->deferredScan = scanFrames;
    if (statsEnabled) ++stats.deferred;
    if (diagnostics && rearDefer) ++rearStaticRetained;
    return true;
}

static void recordNative(History& track, bool accepted, const RearStaticCull& rearCull) {
    const unsigned age = frame - track.lastAccepted;
    const bool verifiedThroughPreviousScan = rearCull.enabled && accepted && track.streak == 2 &&
        age > groupCount && age <= rearRefreshFrames && track.deferredScan != 0 &&
        scanFrames - track.deferredScan == 1;
    track.record(frame, accepted);
    // Consecutive WorldMesh reservations kept the group live until this
    // successful native refresh. History::visit clears the proof on a reset.
    if (verifiedThroughPreviousScan) track.streak = 2;
}
struct NativeProbe {
    NativeContext context{};
    unsigned char* modelInfo{};
    unsigned modelFlags{}, entityFlags{};
};
static bool prepareNativeProbe(void* entity, History& track, unsigned groupIndex, bool playerCircle, NativeProbe& probe) {
    if (disableNativeReuse || nativereuse::scope.active || !playerCircle || !rendererInstalled ||
        nativeFrontDepth || scanFrames <= kLodStartupFrames || !track.ready(frame)) return false;
    // The caller already required current exterior area, an unchanged stable simple
    // entity, its original camera sphere to be offscreen and this node to be inside
    // the player reflection circle. In that circle the installed wrappers explicitly
    // accept visibility and bypass occlusion. Leave other NoCull modes untouched.
    auto* e = static_cast<unsigned char*>(entity);
    auto* mi = (*(unsigned char***)0x40B824)[track.model];
    auto* rw = *(RpAtomic**)(e + 0x4C);
    auto* primary = *(RpAtomic**)(mi + 0x28);
    const unsigned flags = *(unsigned short*)(mi + 0x42);
    if ((flags & 3) || (e[0x55] & 0x10) || !primary || !primary->geometry ||
        primary->geometry != rw->geometry || rw->geometry->numMorphTargets != 1) return false;
    // Unlike the full ring path, never depend on a temporary LOD distance
    // extension. A single resident, undamaged atomic must win native selection.
    const float multiplier = *(const float*)0x7E4778;
    const float lod = *(const float*)(mi + 0x34) * multiplier;
    const float stockThreshold = *(const float*)0x69022C;
    const float limit = (std::min)(lod, stockThreshold) - 2.0f;
    const auto* p = reinterpret_cast<const float*>(e + 0x34);
    const auto* camera = reinterpret_cast<const float*>(0x975398);
    const float dx=p[0]-camera[0], dy=p[1]-camera[1], dz=p[2]-camera[2];
    const float distanceSq=dx*dx+dy*dy+dz*dz;
    if (!_finite(lod) || !_finite(stockThreshold) || multiplier <= 0.0001f ||
        limit <= 0 || !(distanceSq < limit * limit)) return false;
    probe.modelInfo = mi;
    probe.modelFlags = *(const unsigned short*)(mi + 0x42);
    std::memcpy(&probe.entityFlags, e + 0x52, sizeof(probe.entityFlags));
    probe.context.candidate = entity;
    probe.context.reuse = track.native.allows(nativeMode, frame, groupIndex, phase);
    return true;
}
static void finishNativeProbe(void* entity, History& track, unsigned before, const NativeProbe& probe) {
    const bool reused = probe.context.reuse;
    auto* e = static_cast<unsigned char*>(entity);
    const bool rawOk = probe.context.consumed && probe.context.observed == 1;
    const bool listOk = registeredOnce(before, *(const unsigned*)0xA0D1E4,
                                       *(const unsigned short*)(e + 0x58), *(const unsigned short*)0xA1098E);
    unsigned nowFlags;
    std::memcpy(&nowFlags, e + 0x52, sizeof(nowFlags));
    // ScanSectorList clears bOffscreen before calling SetupEntityVisibility.
    const bool stateOk = track.entity == entity && track.epoch == generation &&
                         nativeFlagsMatch(probe.entityFlags, nowFlags) &&
                         probe.modelInfo[0x41] == 255 &&
                         *(unsigned short*)(probe.modelInfo+0x42) == probe.modelFlags &&
                         *(void**)(e + 0x4C) == track.atomic &&
                         (*(RpAtomic**)(e + 0x4C))->geometry == track.geometry;
    if (statsEnabled) {
        if (reused) ++stats.nativeReused; else ++stats.nativeShadow;
        if (!rawOk) ++stats.rawMismatch;
        if (!listOk) ++stats.listMismatch;
        if (!stateOk) ++stats.stateMismatch;
    }
    if (!rawOk || !listOk || !stateOk) {
        disableNativeReuse = true;
        const char* message = "[NativeSectorReuse] prediction mismatch; further native reuse disabled\r\n";
        logText(message);
        writeStats(message);
    } else if (!reused) {
        track.native.confirm(frame);
    }
}
}
static bool scanOneSector(int sx, int sy, unsigned short code, bool playerCircle, float x, float y,
                          const sectorfeed::RearStaticCull& rearCull, bool cutsceneOnlySector) {
    void*** sector = (void***)(0x792D30 + 40 * (sy * 80 + sx));
    for (int list=0;list<10;++list) {
        if(playerCircle && list>=2 && list<8)continue;
        void** node=sector[list];
        void* batchNodes[128][3];
        unsigned batchCount = 0;
        auto flushBatch = [&]() {
            if (!batchCount) return;
            batchNodes[batchCount - 1][2] = NULL;
            void* lists[10] = {};
            lists[list] = batchNodes[0];
            nativereuse::scan(lists, nullptr);
            batchCount = 0;
        };
        while(node) {
            void* ent=node[0]; node=(void**)node[2];
            if(*(unsigned short*)((char*)ent+0x58)==code)continue;
            if(playerCircle && horizontalDistanceSq(ent,x,y)>ringRadiusSq)continue;
            // Flagged near models are submitted by the dedicated candidate pass.
            if (fixedRangeVegetation(ent)) continue;
            if (cutsceneOnlySector) {
                const float distanceSq=entityDistanceSq(ent);
                if(distanceSq<=ringRadiusSq || !cutsceneHdEntity(ent,distanceSq))continue;
            }
            ++scanCandidates;
            if (visibleBudgetReached()) {
                flushBatch();
                if(cappedFrames++==0)logText("Supplemental scan reached 1900 visible entities; stopped.\r\n");
                return false;
            }
            sectorfeed::History* track = nullptr;
            unsigned groupIndex = 0;
            if ((sectorfeed::scheduling || sectorfeed::statsEnabled) &&
                sectorfeed::shouldDefer(ent, track, groupIndex, rearCull, x, y)) continue;
            if (!track && !sectorfeed::statsEnabled) {
                batchNodes[batchCount][0] = ent;
                batchNodes[batchCount][1] = NULL;
                if (batchCount > 0) batchNodes[batchCount - 1][2] = batchNodes[batchCount];
                ++batchCount;
                if (batchCount == 128) flushBatch();
                continue;
            }
            flushBatch();
            sectorfeed::NativeProbe nativeProbe;
            const bool predicted = track && sectorfeed::nativeMode != sectorfeed::NativeMode::Off &&
                sectorfeed::prepareNativeProbe(ent, *track, groupIndex, playerCircle, nativeProbe);
            const unsigned before = track || sectorfeed::statsEnabled ? *(const unsigned*)0xA0D1E4 : 0;
            void* oneNode[3]={ent,NULL,NULL}; void* lists[10]={};
            lists[list]=oneNode;
            nativereuse::scan(lists, predicted ? &nativeProbe.context : nullptr);
            if (predicted) sectorfeed::finishNativeProbe(ent, *track, before, nativeProbe);
            if (sectorfeed::statsEnabled) {
                ++sectorfeed::stats.nativeCalls;
                if (*(const unsigned*)0xA0D1E4 > before) ++sectorfeed::stats.nativeAccepted;
            }
            if (track) {
                const bool accepted = *(const unsigned*)0xA0D1E4 > before;
                sectorfeed::recordNative(*track, accepted, rearCull);
                if (sectorfeed::statsEnabled) {
                    ++sectorfeed::stats.feeds[groupIndex];
                    if (accepted) ++sectorfeed::stats.accepted[groupIndex];
                }
            }
        }
        flushBatch();
    }
    return true;
}
#ifdef REMIXCORE_EMBEDDED
static bool scanFixedRangeNear(CBuilding* ent) {
    if (visibleBudgetReached()) return false;
    // Preserve the authored reach for in-frustum entities in sectors the stock
    // scan missed. Use the same scan code and native area and occlusion tests.
    if (static_cast<unsigned short>(ent->m_nScanCode) == *(const unsigned short*)0xA1098E) return true;
    if (nativeFrontEnabled ? !nativeFrontEntity(ent)
                           : !((bool(__thiscall*)(void*))originalSimple)(ent)) return true;
    void* node[3] = {ent, nullptr, nullptr};
    void* lists[10] = {node};
    nativereuse::scan(lists, nullptr);
    return true;
}
#endif

static void __cdecl scanExtra() {
    ++scanFrames;
    effectiveSupplementalScanRadius = 0.0f;
    if (!masterEnabled) { reportScan(); return; }
#ifdef REMIXCORE_EMBEDDED
    vegetation_ipl::visit_fixed_range_near(scanFixedRangeNear);
#endif
    if (!extraScan || scanRadius <= 0) { reportScan(); return; }
    if (airborneSupplementalTrimmed()) {
        ++aerialTrimmedScans;
        reportScan();
        return;
    }
    // Reuse the CURRENT scan code: entities already processed stay processed.
    sectorfeed::beginScan();
    float x = *(float*)0x7E46B8, y = *(float*)0x7E46BC;
    float playerX,playerY;
    const bool playerCircle=collectPlayerCircle(playerX,playerY);
    const sectorfeed::RearStaticCull rearCull(playerCircle);
    const float scale = *(float*)0x690230;
    // Far scenery uses native BigBuilding lists. Do not revisit the whole
    // world's ordinary entities every frame merely to obtain distant LODs.
    float effectiveRadius=scanRadius<nearScanRadius?scanRadius:nearScanRadius;
    if(playerCircle) {
        x=playerX;
        y=playerY;
        effectiveRadius=ringRadius;
    }
    const float baseScanRadius=effectiveRadius;
    // The ordinary scan cap must also expand, otherwise distant HD entities
    // never reach the visibility/recovery wrappers. In the added sectors,
    // only the frustum-qualified HD extension may enter the native scan.
    if(cutsceneHdActive()) {
        const float hdRadius=cutsceneHdRadius>ringRadius?cutsceneHdRadius:ringRadius;
        if(effectiveRadius<hdRadius+50.0f)effectiveRadius=hdRadius+50.0f;
    }
    effectiveSupplementalScanRadius = effectiveRadius;
    const unsigned visibleBefore = diagnostics ? *(const unsigned*)0xA0D1E4 : 0;
    int x0 = sectorIndex((x - effectiveRadius) * scale + *(float*)0x690234);
    int x1 = sectorIndex((x + effectiveRadius) * scale + *(float*)0x690234);
    int y0 = sectorIndex((y - effectiveRadius) * scale + *(float*)0x690238);
    int y1 = sectorIndex((y + effectiveRadius) * scale + *(float*)0x690238);
    const int baseX0=sectorIndex((x-baseScanRadius)*scale+*(float*)0x690234);
    const int baseX1=sectorIndex((x+baseScanRadius)*scale+*(float*)0x690234);
    const int baseY0=sectorIndex((y-baseScanRadius)*scale+*(float*)0x690238);
    const int baseY1=sectorIndex((y+baseScanRadius)*scale+*(float*)0x690238);
    const unsigned short code = *(unsigned short*)0xA1098E;
    // Near-to-far square rings prevent a whole-map request from spending the
    // finite visible-list budget at the opposite corner of the map first.
    int cx=sectorIndex(x*scale+*(float*)0x690234);
    int cy=sectorIndex(y*scale+*(float*)0x690238);
    for(int ring=0;ring<80;++ring) {
        if(cx-ring>x1 || cx+ring<x0 || cy-ring>y1 || cy+ring<y0)continue;
        for(int sy=cy-ring;sy<=cy+ring;++sy) {
            if(sy<y0 || sy>y1)continue;
            int step=(ring && sy!=cy-ring && sy!=cy+ring)?2*ring:1;
            for(int sx=cx-ring;sx<=cx+ring;sx+=step) {
                if(sx<x0 || sx>x1)continue;
                const bool cutsceneOnlySector=sx<baseX0 || sx>baseX1 || sy<baseY0 || sy>baseY1;
                if(!scanOneSector(sx,sy,code,playerCircle,x,y,rearCull,cutsceneOnlySector))goto finishScan;
            }
        }
        if(cx-ring<=x0 && cx+ring>=x1 && cy-ring<=y0 && cy+ring>=y1)break;
    }
finishScan:
    if (diagnostics) supplementalVisible += *(const unsigned*)0xA0D1E4 - visibleBefore;
    reportScan();
}
static __declspec(naked) void scanWrapper() {
    __asm {
        cmp byte ptr [masterEnabled],0
        je resumeScan
        pushfd
        pushad
        // Preserve live x87/SSE state as this is a mid-function insertion.
        mov eax, esp
        sub esp, 528
        and esp, 0FFFFFFF0h
        mov [esp+512], eax
        fxsave [esp]
        call scanExtra
        fxrstor [esp]
        mov esp, [esp+512]
        popad
        popfd
    resumeScan:
        add esp, 0E8h
        jmp dword ptr [scanResume]
    }
}
struct Site { UINT_PTR address, target; };
static const Site sites[] = {
    {0x4C7B59,0x488250}, {0x4C7C51,0x488250}, {0x4C7CBA,0x4885D0},
    {0x4C8022,0x4885D0}, {0x4C811A,0x4885D0}, {0x4C8332,0x4885D0},
    {0x4C8492,0x4885D0},
    {0x4C7B64,0x634AE0}, {0x4C7C5C,0x634AE0}, {0x4C8031,0x634AE0},
    {0x4C8129,0x634AE0}, {0x4C8341,0x634AE0}, {0x4C849D,0x634AE0},
    {0x4C779B,0x4C7E70}, {0x4C75BB,0x4C7E70}, {0x4C857F,0x4C7920},
    {0x4C79D6,0x488720}, {0x4C7B4E,0x488720}, {0x4C7C46,0x488720}
};
static const unsigned siteCount = sizeof(sites)/sizeof(sites[0]);
static void* wrapperFor(UINT_PTR target) {
    if(target==0x488250) return (void*)complexWrapper;
    if(target==0x634AE0) return (void*)occlusionWrapper;
    if(target==0x4C7E70) return (void*)setupWrapper;
    if(target==0x4C7920) return (void*)bigSetupWrapper;
    if(target==0x488720) return (void*)visibleWrapper;
    return (void*)simpleWrapper;
}
static void reportEntry() {
    unsigned char b[5]; char msg[180];
    if (!readBytes(0x4885D0,b,5)) return;
    UINT_PTR dst = 0x4885D0;
    if (b[0] == 0xE9) { LONG d; memcpy(&d,b+1,4); dst += 5+d; }
    sprintf_s(msg,"CEntity entry bytes %02X %02X %02X %02X %02X; target=%08lX; MVL=%p\r\n",
        b[0],b[1],b[2],b[3],b[4],(unsigned long)dst,GetModuleHandleA("vehmod_retail.dll"));
    logText(msg);
}
static void reportScan() {
    buildingocc::run();
    if(!diagnostics || !(scanFrames==1 || scanFrames==60 || scanFrames%600==0)) return;
    distantVegetation::report();
    char b[512];
    sprintf_s(b,"NATIVE_FRONT calls=%u depth=%u gameFov=%.2f\r\n",nativeFrontCalls,nativeFrontDepth,*(float*)0x696658);logText(b);
    sprintf_s(b,"RING active=%d radius=%.1f pairs=%u vegetationSkipped=%u inner=%u outerHDHidden=%u lodEvaluations=%u occlusionBypass=%d\r\n",ringEnabled,ringRadius,ringPairCount,ringVegetationPairs,ringInnerCount,ringOuterHidden,ringBigCount,skipOcclusion);
    logText(b);
    sprintf_s(b, "NATIVE_PAIRED_LOD frame=%u selected=%llu replaced=%llu outer=%llu\r\n", scanFrames,
        pairedReflectionLod::selectedCount, pairedReflectionLod::suppressedCount,
        pairedReflectionLod::outerSelectedCount);
    logText(b);
    sprintf_s(b,"SCAN frame=%u candidates=%u forced=%u occlusionBypass=%u verdicts[hidden,visible,offscreen,stream]=%u,%u,%u,%u maxVisible=%.1f maxRequest=%.1f list=%u capFrames=%u\r\n",
        scanFrames,scanCandidates,forcedVisibility,bypassedOcclusion,
        verdicts[0],verdicts[1],verdicts[2],verdicts[3],sqrt(maxVisibleSq),sqrt(maxRequestSq),*(unsigned*)0xA0D1E4,cappedFrames);
    logText(b);
    sprintf_s(b,"NearScanRadius=%.1f visibleBudget=%u budgetDenied=%u LOD[hidden,visible,offscreen,stream]=%u,%u,%u,%u maxLOD=%.1f seabed[seen,rwReady,visible]=%u,%u,%u\r\n",nearScanRadius,visibleBudget,budgetDenied,bigVerdicts[0],bigVerdicts[1],bigVerdicts[2],bigVerdicts[3],sqrt(maxBigVisibleSq),seabedSeen,seabedReady,seabedVisible);logText(b);
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    const double probeUs = frequency.QuadPart > 0 ? 1000000.0 * aerialLongestProbe / frequency.QuadPart : 0.0;
    sprintf_s(b,"SUPPLEMENTAL_SCAN frame=%u addedVisible=%u radius=%.1f airborneTrim=%d trimmed=%d trimmedScans=%u groundFound=%d groundZ=%.2f height=%.2f probes=%u misses=%u longestProbeUs=%.1f groundSource=%s\r\n",
        scanFrames,supplementalVisible,effectiveSupplementalScanRadius,airborneTrimSupplemental,
        airborneSupplementalTrimmed(),aerialTrimmedScans,aerialView.groundSource!=nullptr,aerialView.groundZ,aerialView.height,
        aerialProbeCount,aerialProbeMisses,probeUs,aerialView.groundSource?aerialView.groundSource:"none");
    logText(b);
    supplementalVisible=aerialTrimmedScans=aerialProbeCount=aerialProbeMisses=0;
    if (rearStaticCullDistance > 0.0f) {
        sprintf_s(b,"REAR_STATIC_CULL frame=%u skipped=%u retained=%u fallback=%u\r\n",
            scanFrames,rearStaticRetained,rearStaticRetained,rearStaticFallbacks);
        logText(b);
    }
    aerialLongestProbe=0;
    sprintf_s(b,"FRESH_INSTANCE promotions=%u diagnostics=%u tracked=%u frame=%u\r\n",s_freshPromotions,s_freshDiagnostics,s_freshCount,scanFrames);logText(b);
    sprintf_s(b,"LOD_GATE forced=%u promoted=%u candidates=%u rwReady=%u instantiated=%u frame=%u\r\n",s_lodGateForced,s_lodGatePromoted,s_lodGateCandidates,s_lodGateRwReady,s_lodGateInstantiated,scanFrames);logText(b);
    {
        // Evidence for the "camera/frustum matrices not ready after a save
        // load" hypothesis: widerBuildingFrustum() rejects everything when the
        // basis vectors are not unit length or farZ <= nearZ.
        const float* m=(const float*)0x7E4EA8;
        const float len2=m[0]*m[0]+m[4]*m[4]+m[8]*m[8];
        sprintf_s(b,"LOD_CAM nearZ=%.2f farZ=%.2f m0len=%.3f wideAvail=%d accepted=%u frame=%u\r\n",
            *(float*)0x978534,*(float*)0xA10678,sqrt((double)len2),
            wideFrustumAvailable?1:0,wideFrustumAccepted,scanFrames);logText(b);
    }
    sprintf_s(b,"OFFSCREEN_ANIM calls=%u forcedNearbyPed=%u patchedSites=%u radius=%.1f\r\n",offscreenAnimCalls,offscreenAnimForced,offscreenAnimCallSites,offscreenPedAnimationRadius);logText(b);
    if(scanFrames==1 || scanFrames==60) {
        reportEntry();
        for(unsigned i=0;i<siteCount;++i) if(!expectedCall(sites[i].address,(UINT_PTR)wrapperFor(sites[i].target))) {
            sprintf_s(b,"RUNTIME CALL overwritten at %08lX\r\n",(unsigned long)sites[i].address); logText(b);
        }
        sprintf_s(b,"LOD constants: scale=%.3f scanScale=%.3f normalThreshold=%.1f\r\n",*(float*)0x690220,*(float*)0x690228,*(float*)0x69022C);logText(b);
    }
    scanCandidates=forcedVisibility=bypassedOcclusion=0;
    for(unsigned i=0;i<4;++i){verdicts[i]=0;bigVerdicts[i]=0;}
    seabedSeen=seabedReady=seabedVisible=0;maxBigVisibleSq=0;
    maxVisibleSq=maxRequestSq=0;
    if(logFile!=INVALID_HANDLE_VALUE)FlushFileBuffers(logFile);
}
// Both native water passes: preserve their 500-unit split, water-cell masks,
// flat/wavy selection, distance tests and x87 cleanup.
struct WaterPatch { UINT_PTR address; unsigned size; unsigned char before[6], after[6]; };
static const WaterPatch waterPatches[] = {
    {0x5C17C0,5,{0xC6,0x44,0x24,0x10,1},{0xC6,0x44,0x24,0x10,0}},
    {0x5C17C7,5,{0xC6,0x44,0x24,0x04,1},{0xC6,0x44,0x24,0x04,0}},
    {0x5C17DF,5,{0xC6,0x44,0x24,0x0C,1},{0xC6,0x44,0x24,0x0C,0}},
    {0x5C17E6,5,{0xC6,0x44,0x24,0x08,1},{0xC6,0x44,0x24,0x08,0}},
    {0x5C2014,6,{0x0F,0x84,0xA6,0x09,0,0},{0x90,0x90,0x90,0x90,0x90,0x90}},
    {0x5C22C7,6,{0x0F,0x84,0x0A,0x07,0,0},{0x90,0x90,0x90,0x90,0x90,0x90}},
    {0x5C2497,6,{0x0F,0x84,0x53,0x05,0,0},{0x90,0x90,0x90,0x90,0x90,0x90}},
    {0x5C26C7,6,{0x0F,0x84,0x33,0x03,0,0},{0x90,0x90,0x90,0x90,0x90,0x90}},
    {0x5C28A7,6,{0x0F,0x84,0x6A,0x01,0,0},{0x90,0x90,0x90,0x90,0x90,0x90}},
    {0x5BFFFC,5,{0xC6,0x44,0x24,0x10,1},{0xC6,0x44,0x24,0x10,0}},
    {0x5C0003,2,{0xB3,1},{0xB3,0}},
    {0x5C0016,5,{0xC6,0x44,0x24,0x44,1},{0xC6,0x44,0x24,0x44,0}},
    {0x5C0020,5,{0xC6,0x44,0x24,0x40,1},{0xC6,0x44,0x24,0x40,0}},
    {0x5C0807,6,{0x0F,0x84,0xE3,0x0E,0,0},{0x90,0x90,0x90,0x90,0x90,0x90}},
    {0x5C0AA7,6,{0x0F,0x84,0x03,0x0C,0,0},{0x90,0x90,0x90,0x90,0x90,0x90}},
    // Local decisions after IsAABoxOccluded, never the global function entry.
    {0x5C0BA8,6,{0x0F,0x85,0xE2,0x09,0,0},{0x90,0x90,0x90,0x90,0x90,0x90}},
    {0x5C0D77,6,{0x0F,0x85,0x7A,0x08,0,0},{0x90,0x90,0x90,0x90,0x90,0x90}},
    {0x5C0F4D,6,{0x0F,0x85,0x04,0x07,0,0},{0x90,0x90,0x90,0x90,0x90,0x90}},
    {0x5C1122,6,{0x0F,0x85,0x1A,0x03,0,0},{0x90,0x90,0x90,0x90,0x90,0x90}}
};
static bool installFlatWater() {
    const unsigned n=sizeof(waterPatches)/sizeof(waterPatches[0]);
    const unsigned char entry[]={0x53,0x56,0x57,0x55,0x81,0xEC,0xB0,0,0,0};
    const unsigned char nearEntry[]={0x53,0x56,0x57,0x55,0x81,0xEC,0x58,1,0,0};
    if(!matches(0x5C1710,entry,sizeof(entry)) || !matches(0x5BFF00,nearEntry,sizeof(nearEntry))) {
        logText("FlatWater360 skipped: water renderer entry modified.\r\n"); return false;
    }
    for(unsigned i=0;i<n;++i) {
        const WaterPatch& p=waterPatches[i];
        if(!matches(p.address,p.before,p.size)) {
            char b[120];sprintf_s(b,"FlatWater360 skipped: modified site %08lX.\r\n",(unsigned long)p.address);logText(b);return false;
        }
    }
    for(unsigned i=0;i<n;++i) {
        const WaterPatch& p=waterPatches[i];
        if(!writeBytes(p.address,p.after,p.size)) {
            bool restored=true;
            for(unsigned j=0;j<=i;++j) if(!writeBytes(waterPatches[j].address,waterPatches[j].before,waterPatches[j].size))restored=false;
            logText(restored?"FlatWater360 failed; rolled back.\r\n":"FATAL: water rollback failed; exit game.\r\n");return false;
        }
    }
    flatWaterInstalled=true;
    logText("FlatWater360 installed: near + far water visibility; native 500 split, cell masks and flat/wavy selection retained.\r\n");
    return true;
}
// Native priority bit is 0x08 in this EXE (40E333..40E353), not the
// incompatible value in some SDK headers. The engine clears it on scheduling.
static void recoveryLog(const char* event,unsigned id,int txd,unsigned state,unsigned flags,DWORD elapsed) {
    if(logFile==INVALID_HANDLE_VALUE)return;
    char b[192];sprintf_s(b,"STREAM %s id=%u txd=%d state=%u flags=%02X elapsed=%lu\r\n",event,id,txd,state,flags,elapsed);logText(b);
}
static bool instantiatePendingEntity(PendingBuilding& pending) {
    void* ent=pending.entity;
    if(!ent)return false;
    __try {
        if(*(unsigned short*)((char*)ent+0x5C)!=pending.id)return false;
        if(*(void**)((char*)ent+0x4C))return false;
        void** vtable=*(void***)ent;
        if(!vtable || !vtable[5])return false;
        // This is the same vtable call CStreaming::InstanceLoadedModels (40E4E0)
        // uses after noticing a loaded model with a null RwObject.
        ((void(__thiscall*)(void*))vtable[5])(ent);
        // The renderer may have already visited this entity's sector this
        // frame. Record it so the visibility wrappers can accept it in the
        // scan that follows instead of waiting for another gameProcess frame.
        noteInstantiated(ent);
        recoveryLog("instantiated-after-boost",pending.id,-1,1,0,0);
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        recoveryLog("instantiate-failed",pending.id,-1,0,0,0);
        return false;
    }
}
static void (__cdecl* recoveryRequest)(int,int)=(void(__cdecl*)(int,int))0x40E310;
static bool idleStreamingChannels() {return *(int*)0x8116C8==0 && *(int*)0x811700==0;}
static unsigned pendingBuildingCount() {
    unsigned count=0;
    for(unsigned i=0;i<pendingCapacity;++i)if(pendingBuildings[i].id)++count;
    return count;
}
static unsigned lastStreamingGate=~0u;
static bool lastStreamingAllowed=false;
static DWORD lastStreamingGateLog=0;
static void logStreamingGate(bool allowed,const char* stage,unsigned mask) {
    const DWORD now=GetTickCount();
    if(mask==lastStreamingGate && allowed==lastStreamingAllowed &&
       now-lastStreamingGateLog<1000)return;
    lastStreamingGate=mask;
    lastStreamingAllowed=allowed;
    lastStreamingGateLog=now;
    char b[360];
    sprintf_s(b,
        "STREAM gate=%s frame=%u pending=%u mask=%02X master=%d recovery=%d worldReady=%d disable=%d userPause=%d codePause=%d cutscene=%d area=%d channelError=%d bigModel=%d\r\n",
        stage,scanFrames,pendingBuildingCount(),mask,masterEnabled,streamRecovery,
        !FrontEndMenuManager.m_bGameNotLoaded && CWorld::Players && CWorld::Players[0].m_pPed,
        *(unsigned char*)0xA10B1E,CTimer::m_UserPause,CTimer::m_CodePause,
        *(unsigned char*)0xA10B63,*(int*)0x978810,*(int*)0x94DB60,
        CStreaming::ms_bLoadingBigModel);
    logText(b);
}
static void streamingRecoveryTick() {
    refreshPendingView();
    bool idleBefore=idleStreamingChannels();
    const bool cutscene=*(unsigned char*)0xA10B63!=0;
    const bool worldReady=!FrontEndMenuManager.m_bGameNotLoaded &&
        CWorld::Players && CWorld::Players[0].m_pPed && !CStreaming::ms_bLoadingBigModel;
    unsigned gateMask=0;
    if(!masterEnabled || !streamRecovery || (!ringEnabled && !GetModuleHandleA("vehmod_retail.dll")))
        gateMask|=1u<<0;
    if(!worldReady)gateMask|=1u<<1;
    if(*(unsigned char*)0xA10B1E)gateMask|=1u<<2;
    // UserPause is common while the load fade, help box or front-end overlay is
    // active. A valid player/world is enough to keep the asynchronous priority
    // queue moving. CodePause, disabled streaming and channel errors stay strict.
    if(CTimer::m_CodePause)gateMask|=1u<<3;
    if(cutscene && !streamRecoveryCutscenes)gateMask|=1u<<4;
    if(*(int*)0x978810!=0)gateMask|=1u<<5;
    if(*(int*)0x94DB60!=-1)gateMask|=1u<<6;
    const bool allowed=gateMask==0;
    if(!allowed) {
        logStreamingGate(false,"gated",gateMask);
        return;
    }
    // Cutscenes suppress some native population/animation streaming; they do
    // not disable the outdoor building/TXD queue. Keep all other load guards.
    DWORD now=GetTickCount();
    UINT_PTR table=0,models=0;unsigned modelCount=0,txdBase=0;
    if(!readBytes(0x40B6E3,&table,4) || !readBytes(0x40B824,&models,4) ||
       !readBytes(0x40B818,&modelCount,4) || !readBytes(0x40BD0F,&txdBase,4) ||
       !table || !models || !modelCount || modelCount>65536 || txdBase!=modelCount) {
        // A load/restart can invalidate the tables for a few frames. The scan
        // queue is still useful when they return; clearing it here made a
        // pause or loading gate consume every candidate gathered so far.
        logStreamingGate(false,"table unavailable",gateMask|(1u<<7));
        return;
    }
    logStreamingGate(true,"allowed",gateMask);
    if(ringEnabled || cutscene)qsort(pendingBuildings,pendingCapacity,sizeof(PendingBuilding),[](const void* a,const void* b)->int {
        const PendingBuilding& x=*(const PendingBuilding*)a;const PendingBuilding& y=*(const PendingBuilding*)b;
        if(!x.id)return y.id?1:0;if(!y.id)return -1;
        if(x.lod!=y.lod)return x.lod?1:-1;
        return x.distanceSq<y.distanceSq?-1:x.distanceSq>y.distanceSq?1:0;
    });
    unsigned promoted=0,lodPromoted=0;
    bool instantiatedAny=false;
    // The inner-ring queue is deliberately conservative while the native
    // streaming channels are busy.  Once both channels are idle, allow one
    // extra batch so a camera turn can finish warming the nearby models
    // sooner without increasing the peak request rate during active loads.
    const unsigned ringPassBudget = (ringEnabled && idleBefore && idleStreamingChannels()) ? 16u : 8u;
    for(unsigned i=0;i<pendingCapacity;++i) {
        PendingBuilding& p=pendingBuildings[i];if(!p.id)continue;
        if(p.lod && (!cutscene || !streamRecoveryCutscenes || cutsceneLodRadius<=0)) {p={};continue;}
        if(!p.lod && ringEnabled && p.distanceSq>ringRadiusSq && !pendingCutsceneHdStillEligible(p)) {
            p={};
            continue;
        }
        unsigned char si[20];UINT_PTR mi=0;
        if(p.id>=modelCount || !readBytes(table+p.id*20,si,20)) {p={};continue;}
        if(si[8]==1) {
            if(p.lastBoost)recoveryLog("loaded-after-boost",p.id,-1,si[8],si[9],now-p.lastBoost);
            instantiatedAny=instantiatePendingEntity(p) || instantiatedAny;
            p={};
            continue;
        }
        if(scanFrames-p.seen>2) {p={};continue;}
        if(ringEnabled || p.lod) {
            // Newly required inner-circle models should enter the asynchronous
            // priority queue promptly, even while a channel is doing useful work.
            if(si[8]!=0 && si[8]!=2)continue;
            if(promoted>=ringPassBudget || (p.lastBoost && now-p.lastBoost<250))continue;
            if(p.lod && lodPromoted>=2)continue;
        } else {
            if(si[8]!=2 || !idleBefore || !idleStreamingChannels()) {p.waiting=false;continue;}
            if(!p.waiting){p.waiting=true;p.since=now;continue;}
            if(now-p.since<2000 || promoted>=4 || (p.lastBoost && now-p.lastBoost<10000))continue;
        }
        unsigned char info[0x44];
        if(!readBytes(models+p.id*4,&mi,4)||!mi||!readBytes(mi,info,sizeof(info)))continue;
        if(info[0x19]!=1 && info[0x19]!=3)continue; // simple/time map models
        if(p.lod && !(info[0x42]&0x10)) {p={};continue;}
        short txd;memcpy(&txd,info+0x26,2);
        // Original VC has 1385 TXD slots. Fail closed for expanded TXD layouts.
        if(txd<0 || txd>=1385)continue;
        unsigned char dep[20];if(!readBytes(table+(txdBase+txd)*20,dep,20))continue;
        recoveryLog(p.lod?"cutscene-lod-priority":cutscene?"cutscene-priority":ringEnabled?"ring-priority":"boost",p.id,txd,si[8],si[9],p.since?now-p.since:0);
        recoveryLog("dependency",txdBase+txd,txd,dep[8],dep[9],0);
        // Request through the current entry: retain MVL and other loader hooks.
        // No forced load, removal, camera write, persistent pin, or distance edit.
        auto request=recoveryRequest;
        if(dep[8]==0 || dep[8]==2)request((int)txdBase+txd,8);
        request((int)p.id,8);
        p.lastBoost=now;p.since=now;++promoted;
        if(p.lod)++lodPromoted;
    }
    if(instantiatedAny) {
        // Keep the native sector sweep as a second pass for any loaded entity
        // whose model/RwObject transitioned outside the bounded priority queue.
        ((void(__cdecl*)(void*))0x40E4E0)((void*)0x7E46B8);
        recoveryLog("native-instance-sweep",0,-1,0,0,0);
    }
}
static void __cdecl streamingUpdateWrapper() {
    // Inspect renderer requests BEFORE Update cancels unretained requests.
    // Requests boosted here can be scheduled by this same native update.
    if(masterEnabled)streamingRecoveryTick();
    ((void(__cdecl*)())0x40EE80)();
}
static void installStreamingRecovery() {
    if(streamRecoveryInstalled)return;
    if(!expectedCall(0x4A449C,0x40EE80) || *(unsigned char*)0x40B6E2!=0xBB ||
       !matches(0x40BD0D,"\x81\xFB",2)) {
        streamRecovery=false;logText("STREAM recovery skipped: incompatible update/table signatures.\r\n");return;
    }
    unsigned char saved[5];if(!readBytes(0x4A449C,saved,5)) {streamRecovery=false;return;}
    if(!makeBranch(0x4A449C,(void*)streamingUpdateWrapper,0xE8)) {
        bool restored=writeBytes(0x4A449C,saved,5);streamRecovery=false;
        logText(restored?"STREAM installation rolled back.\r\n":"FATAL: streaming rollback failed.\r\n");return;
    }
    streamRecoveryInstalled=true;
    logText(ringEnabled?"STREAM inner ring: 256 candidates, nearest first, max 8 priorities/pass while busy, 16 when idle, retry 250ms; asynchronous.\r\n":"STREAM conditional async recovery installed: idle 2s, max 4 boosts/pass, per-model cooldown 10s.\r\n");
}
static bool installAll() {
    unsigned char saved[siteCount][5], epilogue[5];
    const unsigned char scanExpected[] = {0x81,0xC4,0xE8,0,0,0,0x5D,0x5F,0x5E,0x5B,0xC3};
    // Check stable call sites, not the entry MVL legitimately changes.
    for (unsigned i=0;i<siteCount;++i) {
        if (!expectedCall(sites[i].address,sites[i].target)) {
            char b[120]; sprintf_s(b,"Refusing modified/mismatched call site %08lX.\r\n",(unsigned long)sites[i].address);
            logText(b); return false;
        }
        if (!readBytes(sites[i].address,saved[i],5)) return false;
    }
    if (!matches(0x4C8F53,scanExpected,sizeof(scanExpected))) {
        logText("Refusing modified/mismatched ScanWorld epilogue.\r\n"); return false;
    }
    if (!readBytes(0x4C8F53,epilogue,5)) return false;
    unsigned i=0;
    for (;i<siteCount;++i) if (!makeBranch(sites[i].address,wrapperFor(sites[i].target),0xE8)) break;
    if (i!=siteCount || !makeBranch(0x4C8F53,(void*)scanWrapper,0xE9)) {
        // Include the failed site: protection restoration can fail after writing.
        bool restored = true;
        for (unsigned j=0;j<siteCount;++j) if (!writeBytes(sites[j].address,saved[j],5)) restored=false;
        if (!writeBytes(0x4C8F53,epilogue,5)) restored=false;
        logText(restored?"Installation failed; original bytes restored.\r\n":"FATAL: rollback failed. Exit game before continuing.\r\n");
        return false;
    }
    return true;
}
static void installRuntime(HMODULE module) {
    if(rendererInstalled)return;
    wchar_t perfBaseline[2]{};
    nocullPerfBaseline=GetEnvironmentVariableW(L"REMIXCORE_NOCULL_PERF_BASELINE",perfBaseline,2)==1 && perfBaseline[0]==L'1';
    if(module)DisableThreadLibraryCalls(module);
    char path[MAX_PATH], msg[160];
    strcpy_s(path, GameLogPath("NoCull.log"));
    if(nocull_log::PluginLogEnabled()) logFile=CreateFileA(path,GENERIC_WRITE,FILE_SHARE_READ,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
    logText("NoCull v21 experimental x86; nearby off-screen ped animation update plus culling/LOD recovery.\r\n");
    const auto iniPath=configPath();
    const char* ini=iniPath.c_str();
    masterEnabled=nocull_ini::readIntA("Culling","Enabled",1,ini)!=0;
    float r=readRadius(ini,"RearRadius",300.0f);
    scanRadius=readRadius(ini,"ScanRadius",r);
    if(scanRadius<r) scanRadius=r;
    radiusSq=r*r;
    nearScanRadius=readRadius(ini,"NearScanRadius",350.0f);
    airborneTrimSupplemental=nocull_ini::readIntA("Culling","AirborneTrimSupplemental",0,ini)!=0;
    extraScan=nocull_ini::readIntA("Culling","ExtraSectorScan",1,ini)!=0;
    sectorfeed::configure(ini);
    rearStaticCullDistance=readRadius(ini,"RearStaticCullDistance",0.0f);
    char rearOverride[16]{};
    const DWORD rearOverrideSize=GetEnvironmentVariableA("VC_REAR_STATIC_CULL_DISTANCE",rearOverride,sizeof(rearOverride));
    if (rearOverrideSize && rearOverrideSize < sizeof(rearOverride)) {
        char* end=nullptr;
        const float distance=strtof(rearOverride,&end);
        if (end!=rearOverride && !*end && _finite(distance) && distance>=0.0f) rearStaticCullDistance=distance;
    }
    if (rearStaticCullDistance > 0.0f) rearStaticCullDistance=std::clamp(rearStaticCullDistance,50.0f,5000.0f);
    sprintf_s(msg,"REAR_STATIC_CULL distance=%.1f supplementalOnly=1 retainedOnly=1 refresh=%u\r\n",
        rearStaticCullDistance,sectorfeed::rearRefreshFrames);
    logText(msg);
    skipOcclusion=nocull_ini::readIntA("Culling","DisableOcclusionInRadius",1,ini)!=0;
    diagnostics=nocull_ini::readIntA("Culling","Diagnostics",1,ini)!=0;
    outdoorVegetationNativeFrustum=nocull_ini::readIntA("Culling","OutdoorVegetationNativeFrustum",0,ini)!=0;
    char outdoorOverride[2]{};
    if (GetEnvironmentVariableA("REMIXCORE_OUTDOOR_VEGETATION_NATIVE_FRUSTUM", outdoorOverride, sizeof(outdoorOverride)) == 1 &&
        (outdoorOverride[0] == '0' || outdoorOverride[0] == '1'))
        outdoorVegetationNativeFrustum = outdoorOverride[0] == '1';
    sprintf_s(msg, "OUTDOOR_VEGETATION_LOD nativeFrustum=%d\r\n", outdoorVegetationNativeFrustum);
    logText(msg);
    offscreenPedAnimation=nocull_ini::readIntA("Culling","AnimateOffscreenPeds",1,ini)!=0;
    offscreenPedAnimationRadius=readRadius(ini,"OffscreenPedAnimRadius",200.0f);
    offscreenPedAnimationRadiusSq=offscreenPedAnimationRadius*offscreenPedAnimationRadius;
    sprintf_s(msg,"RearRadius=%.1f ScanRadius=%.1f ExtraSectorScan=%d; no draw-distance writes.\r\n",r,scanRadius,extraScan);
    logText(msg);
    float degrees=readRadius(ini,"BuildingFrustumHorizontalDegrees",120.0f);
    if(degrees>0 && (degrees<30 || degrees>170))degrees=120;
    setBuildingFrustumDegrees(degrees);
    wideFrustumAvailable=*(unsigned char*)0x4885FA==0x68 && *(unsigned*)0x4885FB==0x7E4EA8 && *(unsigned short*)0x488682==0x0DD8 && *(unsigned*)0x488684==0x7E4F44;
    sprintf_s(msg,"WIDE_FRUSTUM available=%d horizontal=%.1f vertical=native cameraFov=unchanged\r\n",wideFrustumAvailable,buildingFrustumDegrees);logText(msg);
    nativeFrontEnabled=nocull_ini::readIntA("Culling","NativeFrontVisibility",1,ini)!=0;
    reflectionRadius=readRadius(ini,"ReflectionLodRadius",1000.0f);
    sprintf_s(msg,"NATIVE_FRONT enabled=%d reflectionLOD=%.1f; camera FOV unchanged\r\n",nativeFrontEnabled,reflectionRadius);logText(msg);
    skylineLodRadius=(std::min)(readRadius(ini,"SkylineLodRadius",0.0f),maxSkylineLodRadius);
    sprintf_s(msg,"SKYLINE_LOD radius=%.1f; retain selected exterior LODs within native model distances.\r\n",skylineLodRadius);logText(msg);
    reportEntry();
    installOffscreenAnimationFix();
    buildingocc::load(ini);
    rendererInstalled=installAll();
    if(rendererInstalled) {
        plugin::Events::gameProcessEvent.after += sampleAerialView;
        if (masterEnabled) distantVegetation::install();
    }
    logText(rendererInstalled?"Installed 19 renderer CALL hooks; original/MVL entry preserved.\r\n":"NOT INSTALLED.\r\n");
    ringConfiguredEnabled=nocull_ini::readIntA("Culling","DistanceRing",1,ini)!=0;
    if(rendererInstalled && installFadeGuard()) {
        ringRadius=readRadius(ini,"InnerModelRadius",300.0f);
        ringRadiusSq=ringRadius*ringRadius;
        if(ringConfiguredEnabled && ringRadius>0) {
            if(nearScanRadius<ringRadius+50.0f)nearScanRadius=ringRadius+50.0f;
            if(scanRadius<nearScanRadius)scanRadius=nearScanRadius;
            if(radiusSq<ringRadiusSq)radiusSq=ringRadiusSq;
        }
        installRingPolicy();
    }
    flatWaterConfigured=nocull_ini::readIntA("Culling","FlatWater360",1,ini)!=0;
    if(masterEnabled && flatWaterConfigured) installFlatWater();
    else logText(masterEnabled?"FlatWater360 disabled.\r\n":"FlatWater360 deferred because the NoCull master switch is off.\r\n");
    streamRecovery=nocull_ini::readIntA("Culling","StreamingRecovery",1,ini)!=0;
    streamRecoveryCutscenes=nocull_ini::readIntA("Culling","StreamingRecoveryCutscenes",1,ini)!=0;
    cutsceneLodRadius=readRadius(ini,"CutsceneLodRadius",1500.0f);
    cutsceneHdRadius=readRadius(ini,"CutsceneHdRadius",600.0f);
    sprintf_s(msg,"STREAM CutsceneHdRadius=%.1f; native-frustum HD extension for selection, scan and requests; normal radius=%.1f.\r\n",cutsceneHdRadius,ringRadius);logText(msg);
    sprintf_s(msg,"STREAM CutsceneLodRadius=%.1f; native LOD requests, max 2 LODs/pass within shared budget, HD first.\r\n",cutsceneLodRadius);logText(msg);
    logText(streamRecoveryCutscenes?"STREAM outdoor cutscene recovery enabled; camera-cut candidates reset.\r\n":"STREAM outdoor cutscene recovery disabled by config.\r\n");
    installStreamingRecovery();
    sprintf_s(msg,"RUNTIME extended visibility=%d rearLOD=%.1f; flat water remains a restart-time option.\r\n",
        masterEnabled,reflectionRadius);
    logText(msg);
    if(logFile!=INVALID_HANDLE_VALUE) FlushFileBuffers(logFile);
}

#ifdef REMIXCORE_EMBEDDED
namespace nocull {
namespace {
float clampRadiusValue(float value) {
    return std::clamp(value,0.0f,5000.0f);
}
int readRadiusAsInt(const char* ini,const char* key,float fallback) {
    return static_cast<int>(clampRadiusValue(readRadius(ini,key,fallback))+0.5f);
}
}

void install() {
    installRuntime(nullptr);
}
bool available() {
    return rendererInstalled;
}
bool enabled() {
    return rendererInstalled && masterEnabled;
}
bool flatWaterActive() {
    return flatWaterInstalled;
}
bool buildingRayAvailable() {
    return buildingocc::isAvailable();
}
void applySettings(const RuntimeSettings& settings) {
    const bool wasEnabled=masterEnabled;
    masterEnabled=settings.enabled;

    const float rear=clampRadiusValue(static_cast<float>(settings.rearRadius));
    radiusSq=rear*rear;
    scanRadius=clampRadiusValue(static_cast<float>(settings.scanRadius));
    if(scanRadius<rear)scanRadius=rear;
    nearScanRadius=clampRadiusValue(static_cast<float>(settings.nearScanRadius));
    if(airborneTrimSupplemental!=settings.airborneTrimSupplemental || !masterEnabled || !settings.nativeFrontVisibility)
        aerialView={};
    airborneTrimSupplemental=settings.airborneTrimSupplemental;
    extraScan=settings.extraSectorScan;
    skipOcclusion=settings.disableOcclusionInRadius;
    diagnostics=settings.diagnostics;

    offscreenPedAnimation=settings.animateOffscreenPeds;
    offscreenPedAnimationRadius=clampRadiusValue(static_cast<float>(settings.offscreenPedAnimRadius));
    offscreenPedAnimationRadiusSq=offscreenPedAnimationRadius*offscreenPedAnimationRadius;

    int degrees=std::clamp(settings.buildingFrustumHorizontalDegrees,0,170);
    if(degrees>0 && degrees<30)degrees=30;
    setBuildingFrustumDegrees(static_cast<float>(degrees));
    nativeFrontEnabled=settings.nativeFrontVisibility;
    reflectionRadius=clampRadiusValue(static_cast<float>(settings.reflectionLodRadius));
    skylineLodRadius=std::clamp(static_cast<float>(settings.skylineLodRadius),0.0f,maxSkylineLodRadius);

    ringConfiguredEnabled=settings.distanceRing;
    ringRadius=clampRadiusValue(static_cast<float>(settings.innerModelRadius));
    ringRadiusSq=ringRadius*ringRadius;
    if(masterEnabled && ringConfiguredEnabled && ringRadius>0) {
        if(nearScanRadius<ringRadius+50.0f)nearScanRadius=ringRadius+50.0f;
        if(scanRadius<nearScanRadius)scanRadius=nearScanRadius;
        if(radiusSq<ringRadiusSq)radiusSq=ringRadiusSq;
    }
    ringEnabled=masterEnabled&&ringConfiguredEnabled&&ringInstallValid;
    if(!masterEnabled) {
        ringNormalThreshold=*(float*)0x69022C;
        ringBigThreshold=*(float*)0x69022C;
    }

    streamRecovery=settings.streamingRecovery;
    streamRecoveryCutscenes=settings.streamingRecoveryCutscenes;
    cutsceneLodRadius=clampRadiusValue(static_cast<float>(settings.cutsceneLodRadius));
    cutsceneHdRadius=clampRadiusValue(static_cast<float>(settings.cutsceneHdRadius));

    buildingocc::setEnabled(settings.buildingRayOcclusion);
    buildingocc::setBudget(static_cast<unsigned>(std::clamp(settings.buildingRayBudget,1,256)));
    buildingocc::setBudgetMs(std::clamp(settings.buildingRayBudgetMs,0.1f,5.0f));
    buildingocc::setKeep(clampRadiusValue(static_cast<float>(settings.buildingNearKeepRadius)));

    if(rendererInstalled)installStreamingRecovery();
    if(wasEnabled!=masterEnabled) {
        char message[96];
        sprintf_s(message,"RUNTIME NoCull master %s.\r\n",masterEnabled?"enabled":"disabled");
        logText(message);
    }
}
RuntimeSettings currentSettings() {
    RuntimeSettings settings;
    settings.enabled=masterEnabled;
    settings.rearRadius=static_cast<int>(sqrtf(radiusSq)+0.5f);
    settings.scanRadius=static_cast<int>(scanRadius+0.5f);
    settings.nearScanRadius=static_cast<int>(nearScanRadius+0.5f);
    settings.airborneTrimSupplemental=airborneTrimSupplemental;
    settings.extraSectorScan=extraScan;
    settings.disableOcclusionInRadius=skipOcclusion;
    settings.diagnostics=diagnostics;
    settings.animateOffscreenPeds=offscreenPedAnimation;
    settings.offscreenPedAnimRadius=static_cast<int>(offscreenPedAnimationRadius+0.5f);
    settings.buildingFrustumHorizontalDegrees=static_cast<int>(buildingFrustumDegrees+0.5f);
    settings.nativeFrontVisibility=nativeFrontEnabled;
    settings.reflectionLodRadius=static_cast<int>(reflectionRadius+0.5f);
    settings.skylineLodRadius=static_cast<int>(skylineLodRadius+0.5f);
    settings.distanceRing=ringConfiguredEnabled;
    settings.innerModelRadius=static_cast<int>(ringRadius+0.5f);
    settings.streamingRecovery=streamRecovery;
    settings.streamingRecoveryCutscenes=streamRecoveryCutscenes;
    settings.cutsceneLodRadius=static_cast<int>(cutsceneLodRadius+0.5f);
    settings.cutsceneHdRadius=static_cast<int>(cutsceneHdRadius+0.5f);
    settings.buildingRayOcclusion=buildingocc::requested;
    settings.buildingRayBudget=buildingocc::budget;
    settings.buildingRayBudgetMs=buildingocc::budgetMs;
    settings.buildingNearKeepRadius=static_cast<int>(buildingocc::keep+0.5f);
    settings.flatWater360=flatWaterConfigured;
    return settings;
}
void reloadSettings() {
    const auto iniPath=configPath();
    const char* ini=iniPath.c_str();
    RuntimeSettings settings;
    settings.enabled=nocull_ini::readIntA("Culling","Enabled",1,ini)!=0;
    settings.rearRadius=readRadiusAsInt(ini,"RearRadius",300);
    settings.scanRadius=readRadiusAsInt(ini,"ScanRadius",static_cast<float>(settings.rearRadius));
    settings.nearScanRadius=readRadiusAsInt(ini,"NearScanRadius",350);
    settings.airborneTrimSupplemental=nocull_ini::readIntA("Culling","AirborneTrimSupplemental",0,ini)!=0;
    settings.extraSectorScan=nocull_ini::readIntA("Culling","ExtraSectorScan",1,ini)!=0;
    settings.disableOcclusionInRadius=nocull_ini::readIntA("Culling","DisableOcclusionInRadius",1,ini)!=0;
    settings.diagnostics=nocull_ini::readIntA("Culling","Diagnostics",1,ini)!=0;
    settings.animateOffscreenPeds=nocull_ini::readIntA("Culling","AnimateOffscreenPeds",1,ini)!=0;
    settings.offscreenPedAnimRadius=readRadiusAsInt(ini,"OffscreenPedAnimRadius",200);
    settings.buildingFrustumHorizontalDegrees=readRadiusAsInt(ini,"BuildingFrustumHorizontalDegrees",120);
    settings.nativeFrontVisibility=nocull_ini::readIntA("Culling","NativeFrontVisibility",1,ini)!=0;
    settings.reflectionLodRadius=readRadiusAsInt(ini,"ReflectionLodRadius",1000);
    settings.skylineLodRadius=readRadiusAsInt(ini,"SkylineLodRadius",0);
    settings.distanceRing=nocull_ini::readIntA("Culling","DistanceRing",1,ini)!=0;
    settings.innerModelRadius=readRadiusAsInt(ini,"InnerModelRadius",300);
    settings.streamingRecovery=nocull_ini::readIntA("Culling","StreamingRecovery",1,ini)!=0;
    settings.streamingRecoveryCutscenes=nocull_ini::readIntA("Culling","StreamingRecoveryCutscenes",1,ini)!=0;
    settings.cutsceneLodRadius=readRadiusAsInt(ini,"CutsceneLodRadius",1500);
    settings.cutsceneHdRadius=readRadiusAsInt(ini,"CutsceneHdRadius",600);
    settings.buildingRayOcclusion=nocull_ini::readIntA("Culling","BuildingRayOcclusion",1,ini)!=0;
    settings.buildingRayBudget=readRadiusAsInt(ini,"BuildingRayBudget",64);
    settings.buildingRayBudgetMs=readRadius(ini,"BuildingRayBudgetMs",2);
    settings.buildingNearKeepRadius=readRadiusAsInt(ini,"BuildingNearKeepRadius",60);
    settings.flatWater360=nocull_ini::readIntA("Culling","FlatWater360",1,ini)!=0;
    flatWaterConfigured=settings.flatWater360;
    applySettings(settings);
}
} // namespace nocull
#else
BOOL WINAPI DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) installRuntime(module);
    return TRUE;
}
#endif
