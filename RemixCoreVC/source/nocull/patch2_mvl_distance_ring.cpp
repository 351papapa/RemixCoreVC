#include "nocull/GameLogPath.h"
#include "CPools.h"
#include "CMenuManager.h"
#include "CStreaming.h"
#include "CTimer.h"
#include "CWorld.h"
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
static unsigned verdicts[4];
static float maxVisibleSq, maxRequestSq;
static float nearScanRadius = 350.0f;
static unsigned budgetDenied;
static unsigned bigVerdicts[4], seabedSeen, seabedVisible, seabedReady;
static float maxBigVisibleSq;
static const unsigned visibleBudget = 1900;
static void reportScan();
static bool streamRecovery=false;
static bool streamRecoveryCutscenes=true;
static bool streamRecoveryInstalled=false;
static float cutsceneLodRadius=1500.0f;
static bool masterEnabled=true;
static bool rendererInstalled=false;
static bool flatWaterConfigured=false;
static bool flatWaterInstalled=false;
static bool logConfigured=true;
static bool runtimeLogEnabled=true;
static bool ringConfiguredEnabled=false;
static bool ringInstallValid=false;
static bool ringEnabled=false;
static float ringRadius=300.0f,ringRadiusSq=90000.0f;
static float cutsceneHdRadius=600.0f;
static bool cutsceneHdActive() {
    return ringEnabled && streamRecovery && streamRecoveryCutscenes && cutsceneHdRadius>0 &&
        *(unsigned char*)0xA10B63 && *(int*)0x978810==0;
}
static float currentHdRadiusSq() {
    if(cutsceneHdActive() && cutsceneHdRadius>ringRadius)return cutsceneHdRadius*cutsceneHdRadius;
    return ringRadiusSq;
}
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
    if(streamRecovery)refreshPendingView();
    const float limit=lod?cutsceneLodRadius*cutsceneLodRadius:(ringEnabled?currentHdRadiusSq():300.0f*300.0f);
    if(lod && (!streamRecoveryCutscenes || cutsceneLodRadius<=0 || !*(unsigned char*)0xA10B63 || *(int*)0x978810!=0))return;
    if(!streamRecovery || verdict!=3 || distanceSq>limit)return;
    unsigned type=*(unsigned char*)((char*)ent+0x50)&7;
    if(type!=1 && type!=5)return; // buildings/dummies only; no vehicles/peds
    unsigned id=*(unsigned short*)((char*)ent+0x5C);
    if(!id)return;
    for(unsigned i=0;i<pendingCapacity;++i)if(pendingBuildings[i].id==id){pendingBuildings[i].distanceSq=pendingBuildings[i].seen==scanFrames?(pendingBuildings[i].distanceSq<distanceSq?pendingBuildings[i].distanceSq:distanceSq):distanceSq;pendingBuildings[i].seen=scanFrames;pendingBuildings[i].entity=ent;return;}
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
    CPool<CPed, CPlayerPed>* pool = CPools::ms_pPedPool;
    if (!pool || !pool->m_pObjects || !pool->m_byteMap || pool->m_nSize <= 0 || pool->m_nSize > 1024)
        return false;
    for (int i = 0; i < pool->m_nSize; ++i) {
        if (pool->m_byteMap[i].bEmpty) continue;
        CPed* ped = pool->GetAt(i);
        if (!ped || ped->m_pRwClump != clump) continue;
        const float* p = (const float*)((const char*)ped + 0x34);
        const float dx = p[0] - *(const float*)0x7E46B8;
        const float dy = p[1] - *(const float*)0x7E46BC;
        const float dz = p[2] - *(const float*)0x7E46C0;
        return _finite(dx) && _finite(dy) && _finite(dz) &&
            dx * dx + dy * dy + dz * dz <= offscreenPedAnimationRadiusSq;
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
    return vcconfig::path(std::filesystem::path(exe).parent_path(),L"GTAVC_NoCull_MVL.ini").string();
}
static float readRadius(const char* ini, const char* key, float fallback) {
    char b[64], *end;
    GetPrivateProfileStringA("Culling", key, "", b, sizeof(b), ini);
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
static bool cutsceneHdEntity(void* ent) {
    if(!cutsceneHdActive())return false;
    const unsigned type=*((unsigned char*)ent+0x50)&7;
    return (type==1 || type==5) && entityDistanceSq(ent)<=currentHdRadiusSq();
}
#include "NativeFront.h"
#include "WideFrustum.h"
static float reflectionRadius=1000.0f;
static bool reflectionKeep(void* ent) {
    if(!nativeFrontEnabled || nativeFrontDepth)return false;
    unsigned type=*((unsigned char*)ent+0x50)&7;
    if(type!=1 && type!=5)return false;
    unsigned id=*(unsigned short*)((char*)ent+0x5C);
    void** table=*(void***)0x40B824;int count=*(int*)0x40B818;
    if(!table || count<=0 || count>65536 || id>=(unsigned)count)return false;
    unsigned char* mi=(unsigned char*)table[id];if(!mi)return false;
    unsigned mt=mi[0x19];
    return (mt==1 || mt==3) && (*(unsigned short*)(mi+0x42)&0x10)
        && entityDistanceSq(ent)<=reflectionRadius*reflectionRadius;
}
static bool nativeFrontEntity(void* ent) {
    if(!nativeFrontEnabled)return false;
    // Use the original sphere/frustum query without modifying the camera.
    return ((bool(__thiscall*)(void*))originalSimple)(ent) || widerBuildingFrustum(ent);
}
static bool ringMarkedVegetationEntity(void* ent);
namespace buildingocc { static bool allow(void* ent); }
static int __cdecl forceVisible(void* ent) {
    if(nativeFrontDepth)return widerBuildingFrustum(ent);
    if(nativeFrontEnabled) {
        // Preserve the native result first. The wide frustum only adds rear /
        // side candidates; it must not hide a native-visible object while the
        // custom camera matrices are still initialising after a save load.
        const bool nativeVisible=nativeFrontEntity(ent);
        const bool reflection=reflectionKeep(ent);
        bool visible=nativeVisible || reflection ||
            (ringEnabled && entityDistanceSq(ent)<=ringRadiusSq) || cutsceneHdEntity(ent);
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
    if(nativeFrontDepth)return 0;
    if(reflectionKeep(ent)){++bypassedOcclusion;return 1;}
    int bypass = skipOcclusion && entityDistanceSq(ent) < radiusSq;
    if (bypass) ++bypassedOcclusion;
    return bypass;
}
#include "ring_model_policy.h"
#include "FadingLodGuard.h"
#include "BuildingOcclusion.h"

static int __cdecl setupWrapper(void* ent) {
    if(!masterEnabled)return ringNativeNormal(ent);
    // Preserve native model distances and the HD-to-LOD transition.
    int v = ringSetupNormal(ent);
    // BuildingOcclusion is fail-open and filters to static buildings/dummies.
    // Normal HD entities are never distance/occlusion-gated here.
    if (v == 1 && *(unsigned*)0xA0D1E4 >= visibleBudget) { ++budgetDenied; v=0; }
    if ((unsigned)v < 4) ++verdicts[v];
    float d = entityDistanceSq(ent);
    rememberPendingBuilding(ent,v,d);
    if (v == 1 && d > maxVisibleSq) maxVisibleSq = d;
    if (v == 3 && d > maxRequestSq) maxRequestSq = d;
    return v;
}
static int __cdecl bigSetupWrapper(void* ent) {
    if(!masterEnabled)return ringNativeBig(ent);
    int v = ringSetupBig(ent);
    if(v==3 && streamRecovery && streamRecoveryCutscenes && cutsceneLodRadius>0 && *(unsigned char*)0xA10B63 && *(int*)0x978810==0) {
        ringUpdateMap();
        unsigned char* mi=ringEntityModel(ent);
        if(mi && (*(unsigned short*)(mi+0x42)&0x10))rememberPendingBuilding(ent,v,entityDistanceSq(ent),true);
    }
    // BuildingOcclusion is fail-open and filters to static buildings/dummies.
    // Only an outer paired LOD may be rejected by building occlusion.
    if(v==1 && ringPairedLodEntity(ent) && entityDistanceSq(ent)>currentHdRadiusSq() &&
       !reflectionKeep(ent) && !buildingocc::allow(ent))v=0;
    if (v == 1 && *(unsigned*)0xA0D1E4 >= visibleBudget) { ++budgetDenied; v=0; }
    if ((unsigned)v<4)++bigVerdicts[v];
    if(v==1) { float d=entityDistanceSq(ent);if(d>maxBigVisibleSq)maxBigVisibleSq=d; }
    unsigned id=*(unsigned short*)((char*)ent+0x5C);
    if((id>=2601 && id<=2633)||id==2635) {
        ++seabedSeen;
        if(*(void**)((char*)ent+0x4C))++seabedReady;
        if(v==1)++seabedVisible;
    }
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
static bool scanOneSector(int sx, int sy, unsigned short code) {
    void*** sector = (void***)(0x792D30 + 40 * (sy * 80 + sx));
    for (int list=0;list<10;++list) {
        void** node=sector[list];
        while(node) {
            void* ent=node[0]; node=(void**)node[2];
            if(*(unsigned short*)((char*)ent+0x58)==code)continue;
            ++scanCandidates;
            if(*(unsigned*)0xA0D1E4>=visibleBudget) {
                if(cappedFrames++==0)logText("Supplemental scan reached 1900 visible entities; stopped.\r\n");
                return false;
            }
            void* oneNode[3]={ent,NULL,NULL}; void* lists[10]={};
            lists[list]=oneNode;
            ((void(__cdecl*)(void*))0x4C7740)(lists);
        }
    }
    return true;
}
static void __cdecl scanExtra() {
    ++scanFrames;
    if (!masterEnabled || !extraScan || scanRadius <= 0) { reportScan(); return; }
    // Reuse the CURRENT scan code: entities already processed stay processed.
    const float x = *(float*)0x7E46B8, y = *(float*)0x7E46BC;
    const float scale = *(float*)0x690230;
    // Far scenery uses native BigBuilding lists. Do not revisit the whole
    // world's ordinary entities every frame merely to obtain distant LODs.
    float effectiveRadius=scanRadius<nearScanRadius?scanRadius:nearScanRadius;
    // The ordinary scan cap must also expand, otherwise distant HD entities
    // never reach the visibility/recovery wrappers in the first place.
    if(cutsceneHdActive()) {
        const float hdRadius=cutsceneHdRadius>ringRadius?cutsceneHdRadius:ringRadius;
        if(effectiveRadius<hdRadius+50.0f)effectiveRadius=hdRadius+50.0f;
    }
    int x0 = sectorIndex((x - effectiveRadius) * scale + *(float*)0x690234);
    int x1 = sectorIndex((x + effectiveRadius) * scale + *(float*)0x690234);
    int y0 = sectorIndex((y - effectiveRadius) * scale + *(float*)0x690238);
    int y1 = sectorIndex((y + effectiveRadius) * scale + *(float*)0x690238);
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
                if(!scanOneSector(sx,sy,code)){reportScan();return;}
            }
        }
        if(cx-ring<=x0 && cx+ring>=x1 && cy-ring<=y0 && cy+ring>=y1)break;
    }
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
    char b[512];
    sprintf_s(b,"NATIVE_FRONT calls=%u depth=%u gameFov=%.2f\r\n",nativeFrontCalls,nativeFrontDepth,*(float*)0x696658);logText(b);
    sprintf_s(b,"RING active=%d radius=%.1f pairs=%u vegetationSkipped=%u inner=%u outerHDHidden=%u lodEvaluations=%u occlusionBypass=%d\r\n",ringEnabled,ringRadius,ringPairCount,ringVegetationPairs,ringInnerCount,ringOuterHidden,ringBigCount,skipOcclusion);
    logText(b);
    sprintf_s(b,"SCAN frame=%u candidates=%u forced=%u occlusionBypass=%u verdicts[hidden,visible,offscreen,stream]=%u,%u,%u,%u maxVisible=%.1f maxRequest=%.1f list=%u capFrames=%u\r\n",
        scanFrames,scanCandidates,forcedVisibility,bypassedOcclusion,
        verdicts[0],verdicts[1],verdicts[2],verdicts[3],sqrt(maxVisibleSq),sqrt(maxRequestSq),*(unsigned*)0xA0D1E4,cappedFrames);
    logText(b);
    sprintf_s(b,"NearScanRadius=%.1f visibleBudget=%u budgetDenied=%u LOD[hidden,visible,offscreen,stream]=%u,%u,%u,%u maxLOD=%.1f seabed[seen,rwReady,visible]=%u,%u,%u\r\n",nearScanRadius,visibleBudget,budgetDenied,bigVerdicts[0],bigVerdicts[1],bigVerdicts[2],bigVerdicts[3],sqrt(maxBigVisibleSq),seabedSeen,seabedReady,seabedVisible);logText(b);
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
    if(module)DisableThreadLibraryCalls(module);
    char path[MAX_PATH], msg[160];
    strcpy_s(path, GameLogPath("GTAVC_NoCull_MVL.log"));
    if(PluginLogEnabled()) logFile=CreateFileA(path,GENERIC_WRITE,FILE_SHARE_READ,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
    logText("NoCull MVL-compatible v21 experimental x86; nearby off-screen ped animation update plus culling/LOD recovery.\r\n");
    const auto iniPath=configPath();
    const char* ini=iniPath.c_str();
    runtimeLogEnabled=PluginLogEnabled();
    logConfigured=GetPrivateProfileIntA("GTAVC_NoCull_MVL","EnableLog",1,ini)!=0;
    masterEnabled=GetPrivateProfileIntA("Culling","Enabled",1,ini)!=0;
    float r=readRadius(ini,"RearRadius",300.0f);
    scanRadius=readRadius(ini,"ScanRadius",r);
    if(scanRadius<r) scanRadius=r;
    radiusSq=r*r;
    nearScanRadius=readRadius(ini,"NearScanRadius",350.0f);
    extraScan=GetPrivateProfileIntA("Culling","ExtraSectorScan",1,ini)!=0;
    skipOcclusion=GetPrivateProfileIntA("Culling","DisableOcclusionInRadius",1,ini)!=0;
    diagnostics=GetPrivateProfileIntA("Culling","Diagnostics",1,ini)!=0;
    offscreenPedAnimation=GetPrivateProfileIntA("Culling","AnimateOffscreenPeds",1,ini)!=0;
    offscreenPedAnimationRadius=readRadius(ini,"OffscreenPedAnimRadius",200.0f);
    offscreenPedAnimationRadiusSq=offscreenPedAnimationRadius*offscreenPedAnimationRadius;
    sprintf_s(msg,"RearRadius=%.1f ScanRadius=%.1f ExtraSectorScan=%d; no draw-distance writes.\r\n",r,scanRadius,extraScan);
    logText(msg);
    buildingFrustumDegrees=readRadius(ini,"BuildingFrustumHorizontalDegrees",120.0f);
    if(buildingFrustumDegrees>0 && (buildingFrustumDegrees<30 || buildingFrustumDegrees>170))buildingFrustumDegrees=120;
    wideFrustumAvailable=*(unsigned char*)0x4885FA==0x68 && *(unsigned*)0x4885FB==0x7E4EA8 && *(unsigned short*)0x488682==0x0DD8 && *(unsigned*)0x488684==0x7E4F44;
    sprintf_s(msg,"WIDE_FRUSTUM available=%d horizontal=%.1f vertical=native cameraFov=unchanged\r\n",wideFrustumAvailable,buildingFrustumDegrees);logText(msg);
    nativeFrontEnabled=GetPrivateProfileIntA("Culling","NativeFrontVisibility",1,ini)!=0;
    reflectionRadius=readRadius(ini,"ReflectionLodRadius",1000.0f);
    sprintf_s(msg,"NATIVE_FRONT enabled=%d reflectionLOD=%.1f; camera FOV unchanged\r\n",nativeFrontEnabled,reflectionRadius);logText(msg);
    reportEntry();
    installOffscreenAnimationFix();
    buildingocc::load(ini);
    rendererInstalled=installAll();
    logText(rendererInstalled?"Installed 19 renderer CALL hooks; original/MVL entry preserved.\r\n":"NOT INSTALLED.\r\n");
    ringConfiguredEnabled=GetPrivateProfileIntA("Culling","DistanceRing",1,ini)!=0;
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
    flatWaterConfigured=GetPrivateProfileIntA("Culling","FlatWater360",1,ini)!=0;
    if(masterEnabled && flatWaterConfigured) installFlatWater();
    else logText(masterEnabled?"FlatWater360 disabled.\r\n":"FlatWater360 deferred because the NoCull master switch is off.\r\n");
    streamRecovery=GetPrivateProfileIntA("Culling","StreamingRecovery",1,ini)!=0;
    streamRecoveryCutscenes=GetPrivateProfileIntA("Culling","StreamingRecoveryCutscenes",1,ini)!=0;
    cutsceneLodRadius=readRadius(ini,"CutsceneLodRadius",1500.0f);
    cutsceneHdRadius=readRadius(ini,"CutsceneHdRadius",600.0f);
    sprintf_s(msg,"STREAM CutsceneHdRadius=%.1f; temporary HD selection + scan + request radius; normal radius=%.1f.\r\n",cutsceneHdRadius,ringRadius);logText(msg);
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
    extraScan=settings.extraSectorScan;
    skipOcclusion=settings.disableOcclusionInRadius;
    diagnostics=settings.diagnostics;

    offscreenPedAnimation=settings.animateOffscreenPeds;
    offscreenPedAnimationRadius=clampRadiusValue(static_cast<float>(settings.offscreenPedAnimRadius));
    offscreenPedAnimationRadiusSq=offscreenPedAnimationRadius*offscreenPedAnimationRadius;

    int degrees=std::clamp(settings.buildingFrustumHorizontalDegrees,0,170);
    if(degrees>0 && degrees<30)degrees=30;
    buildingFrustumDegrees=static_cast<float>(degrees);
    nativeFrontEnabled=settings.nativeFrontVisibility;
    reflectionRadius=clampRadiusValue(static_cast<float>(settings.reflectionLodRadius));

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
    settings.extraSectorScan=extraScan;
    settings.disableOcclusionInRadius=skipOcclusion;
    settings.diagnostics=diagnostics;
    settings.animateOffscreenPeds=offscreenPedAnimation;
    settings.offscreenPedAnimRadius=static_cast<int>(offscreenPedAnimationRadius+0.5f);
    settings.buildingFrustumHorizontalDegrees=static_cast<int>(buildingFrustumDegrees+0.5f);
    settings.nativeFrontVisibility=nativeFrontEnabled;
    settings.reflectionLodRadius=static_cast<int>(reflectionRadius+0.5f);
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
    settings.enableLog=logConfigured;
    return settings;
}
void reloadSettings() {
    const auto iniPath=configPath();
    const char* ini=iniPath.c_str();
    RuntimeSettings settings;
    settings.enabled=GetPrivateProfileIntA("Culling","Enabled",1,ini)!=0;
    settings.rearRadius=readRadiusAsInt(ini,"RearRadius",300);
    settings.scanRadius=readRadiusAsInt(ini,"ScanRadius",static_cast<float>(settings.rearRadius));
    settings.nearScanRadius=readRadiusAsInt(ini,"NearScanRadius",350);
    settings.extraSectorScan=GetPrivateProfileIntA("Culling","ExtraSectorScan",1,ini)!=0;
    settings.disableOcclusionInRadius=GetPrivateProfileIntA("Culling","DisableOcclusionInRadius",1,ini)!=0;
    settings.diagnostics=GetPrivateProfileIntA("Culling","Diagnostics",1,ini)!=0;
    settings.animateOffscreenPeds=GetPrivateProfileIntA("Culling","AnimateOffscreenPeds",1,ini)!=0;
    settings.offscreenPedAnimRadius=readRadiusAsInt(ini,"OffscreenPedAnimRadius",200);
    settings.buildingFrustumHorizontalDegrees=readRadiusAsInt(ini,"BuildingFrustumHorizontalDegrees",120);
    settings.nativeFrontVisibility=GetPrivateProfileIntA("Culling","NativeFrontVisibility",1,ini)!=0;
    settings.reflectionLodRadius=readRadiusAsInt(ini,"ReflectionLodRadius",1000);
    settings.distanceRing=GetPrivateProfileIntA("Culling","DistanceRing",1,ini)!=0;
    settings.innerModelRadius=readRadiusAsInt(ini,"InnerModelRadius",300);
    settings.streamingRecovery=GetPrivateProfileIntA("Culling","StreamingRecovery",1,ini)!=0;
    settings.streamingRecoveryCutscenes=GetPrivateProfileIntA("Culling","StreamingRecoveryCutscenes",1,ini)!=0;
    settings.cutsceneLodRadius=readRadiusAsInt(ini,"CutsceneLodRadius",1500);
    settings.cutsceneHdRadius=readRadiusAsInt(ini,"CutsceneHdRadius",600);
    settings.buildingRayOcclusion=GetPrivateProfileIntA("Culling","BuildingRayOcclusion",1,ini)!=0;
    settings.buildingRayBudget=readRadiusAsInt(ini,"BuildingRayBudget",64);
    settings.buildingRayBudgetMs=readRadius(ini,"BuildingRayBudgetMs",2);
    settings.buildingNearKeepRadius=readRadiusAsInt(ini,"BuildingNearKeepRadius",60);
    settings.flatWater360=GetPrivateProfileIntA("Culling","FlatWater360",1,ini)!=0;
    settings.enableLog=GetPrivateProfileIntA("GTAVC_NoCull_MVL","EnableLog",1,ini)!=0;
    flatWaterConfigured=settings.flatWater360;
    logConfigured=settings.enableLog;
    applySettings(settings);
}
} // namespace nocull
#else
BOOL WINAPI DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) installRuntime(module);
    return TRUE;
}
#endif
