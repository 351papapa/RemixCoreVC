#include "CoreIni.h"
#include "GameLogPath.h"
#include "ModuleLogSwitch.h"
#include "LightRayOcclusion.h"
#include "RayProbeMath.h"
#include "CWorld.h"
#include "CGame.h"
#include <algorithm>
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <deque>

namespace {
using citycull::Vec;
struct Entry {
    Vec camera{},light{},latestLight{},resultLight{},latestCamera{},resultCamera{};
    bool moving=false,autoMoving=false;
    uint32_t lastMotion=0;
    float radius=20;
    uint32_t lastSeen=0,lastTest=0,queuedFrame=0;
    bool hasResult=false,blocked=false,probing=false,queued=false;
    citycull::ProbeProgress progress;
};
std::unordered_map<uint64_t,Entry> entries;
std::deque<uint64_t> workQueue, movingQueue;
unsigned queueTurn=0;
uint32_t frame=0,now=0,lastLog=0,refreshMs=1500,maxAgeMs=6000;
bool enabled=true,diagnostics=true,deferUnverified=true;
unsigned rayBudget=64;
float timeBudgetMs=2.f,probeRadius=20.f,moveTolerance=5.f,moveHoldDistance=50.f;
uint64_t castCount=0,blockedResults=0,clearResults=0,blockedUses=0,errors=0,pendingCount=0,deferredUses=0;
uint32_t logFrames=0;
uint64_t clearMoveHolds=0,blockedMoveInvalidations=0;
uint64_t movingClear=0,movingBlocked=0,movingPending=0;
uint64_t clearRefreshHolds=0,expiredClear=0,priorityCasts=0,motionResets=0,areaResets=0;
int lastArea=-1;
// Native corona IDs can be position-animated even when the API caller labels
// them static. Promote only observed small motion; a teleport stays invalid.
constexpr float autoMotionEnterSq=.01f; // 10 cm accumulated motion from probe anchor
constexpr float autoMotionHoldSq=1.f;  // at most 1 m from a verified clear endpoint
constexpr float autoMotionJumpSq=4.f;  // 2 m jump invalidates instead of reusing
constexpr uint32_t autoMotionSettleMs=1500,autoMotionMaxAgeMs=3000;
uint64_t autoMotionPromotions=0,autoMotionSettles=0,autoMotionJumps=0;
bool usableResult(const Entry& e) {
    if (!e.hasResult) return false;
    const uint32_t age=uint32_t(now-e.lastTest);
    if (e.autoMoving && age>autoMotionMaxAgeMs) return false;
    if (age<=maxAgeMs) return true;
    return citycull::clearRefreshGrace(e.hasResult,e.blocked,e.moving,e.queued || e.probing,
        age,maxAgeMs,refreshMs,citycull::distanceSq(e.latestCamera,e.resultCamera),
        citycull::distanceSq(e.latestLight,e.resultLight),moveTolerance);
}
bool needsPriority(const Entry& e) {
    return !e.moving && citycull::prioritizeClearRefresh(e.hasResult,e.blocked,
        uint32_t(now-e.lastTest),maxAgeMs,refreshMs);
}
float readFloat(const char* path,const char* key,float def,float lo,float hi) {
    char buf[64],fallback[32]; sprintf_s(fallback,"%g",def);
    coreini::readStringA("LightCulling",key,fallback,buf,sizeof(buf),path);
    char* end=nullptr; float v=strtof(buf,&end);
    if (end==buf || !std::isfinite(v)) return def;
    return v<lo ? lo : (v>hi ? hi : v);
}
bool worldContains(Vec p) {
    return p.x>WORLD_MIN_X+1 && p.x<WORLD_MAX_X-1 && p.y>WORLD_MIN_Y+1 && p.y<WORLD_MAX_Y-1
        && std::isfinite(p.z);
}
bool clearSegment(Vec origin,Vec target) {
    // Do not index VC's fixed sector array outside its bounds.
    if (!worldContains(origin) || !worldContains(target)) return true;
    Vec d={target.x-origin.x,target.y-origin.y,target.z-origin.z};
    const float length=std::sqrt(citycull::dot(d,d));
    if (length<2.f) return true;
    const float inv=1.f/length;
    const CVector a(origin.x+d.x*inv*.5f,origin.y+d.y*inv*.5f,origin.z+d.z*inv*.5f);
    const CVector b(target.x-d.x*inv,target.y-d.y*inv,target.z-d.z*inv);
    __try {
        // Static buildings, objects and dummies; traffic and pedestrians cannot switch city lights off.
        return CWorld::GetIsLineOfSightClear(a,b,true,false,false,true,true,true,true);
    } __except(EXCEPTION_EXECUTE_HANDLER) { ++errors; return true; }
}
}
void LightRay_LoadConfig(const char* path) {
    enabled=coreini::readIntA("LightCulling","RayOcclusionEnabled",1,path)!=0;
    deferUnverified=coreini::readIntA("LightCulling","RayDeferUnverified",1,path)!=0;
    diagnostics=coreini::readIntA("LightCulling","Diagnostics",1,path)!=0;
    rayBudget=(unsigned)readFloat(path,"RayBudget",64,1,512);
    timeBudgetMs=readFloat(path,"RayBudgetMs",2,.1f,10);
    probeRadius=readFloat(path,"RayProbeRadius",20,0,500);
    moveTolerance=readFloat(path,"RayMoveTolerance",5,.1f,100);
    moveHoldDistance=readFloat(path,"RayMoveHoldDistance",50,moveTolerance,500);
    refreshMs=(uint32_t)readFloat(path,"RayRefreshMs",1500,100,10000);
    maxAgeMs=(uint32_t)readFloat(path,"RayMaxCacheAgeMs",6000,(float)refreshMs,30000);
    entries.clear(); workQueue.clear(); movingQueue.clear(); queueTurn=0;
}
void LightRay_BeginFrame(uint32_t stamp) {
    now=stamp; ++frame; ++logFrames;
    const int area=CGame::currArea;
    if (lastArea!=-1 && area!=lastArea) {
        entries.clear(); workQueue.clear(); movingQueue.clear(); ++areaResets;
    }
    lastArea=area;
}
bool LightRay_Blocked(uint64_t hash,Vec camera,Vec light,float influence,bool moving) {
    if (!enabled) return false;
    auto& e=entries[hash];
    const float radius=influence<probeRadius ? influence : probeRadius;
    const bool wasMoving=e.moving;
    if (!moving && e.lastSeen) {
        const float stepSq=citycull::distanceSq(light,e.latestLight);
        if (stepSq>autoMotionJumpSq) {
            e.autoMoving=false; e.hasResult=false; e.probing=false; e.progress={};
            ++autoMotionJumps;
        } else {
            if (!e.autoMoving && stepSq>1.e-6f && citycull::distanceSq(light,e.light)>autoMotionEnterSq) {
                e.autoMoving=true; e.lastMotion=now; ++autoMotionPromotions;
            }
            if (e.autoMoving && stepSq>1.e-6f) e.lastMotion=now;
            if (e.autoMoving && uint32_t(now-e.lastMotion)>=autoMotionSettleMs) {
                e.autoMoving=false; ++autoMotionSettles;
            }
        }
    }
    e.moving=moving || e.autoMoving;
    // Do not leave a newly animated source behind thousands of static probes.
    if (e.queued && wasMoving!=e.moving) {
        auto& oldQueue=wasMoving ? movingQueue : workQueue;
        oldQueue.erase(std::remove(oldQueue.begin(),oldQueue.end(),hash),oldQueue.end());
        (e.moving ? movingQueue : workQueue).push_back(hash);
    }
    e.latestLight=light;
    // Static lights keep the original strict invalidation. Moving sources use
    // a bounded, verified result; the in-flight probe keeps a stable endpoint.
    if (!e.moving && (citycull::distanceSq(light,e.light)>.01f || e.radius!=radius)) {
        e.hasResult=false; e.probing=false; e.progress={};
        e.camera=camera; e.light=light; e.radius=radius;
    }
    if (e.moving) {
        const float clearHoldSq=e.autoMoving ? autoMotionHoldSq : 3600.f;
        const float blockedHoldSq=e.autoMoving ? .0001f : .01f;
        if (e.hasResult && (uint32_t(now-e.lastTest)>3000
            || citycull::distanceSq(light,e.resultLight)>(e.blocked?blockedHoldSq:clearHoldSq))) {
            e.hasResult=false;
        }
        const float restartSq=e.autoMoving ? autoMotionJumpSq : 3600.f;
        if (e.radius!=radius || citycull::distanceSq(light,e.light)>restartSq) {
            e.hasResult=false; e.probing=false; e.progress={};
            e.light=light; e.camera=camera; e.radius=radius;
        }
    }
    // Large camera jumps invalidate both visibility verdicts.
    if (e.hasResult && citycull::distanceSq(camera,e.resultCamera)>moveHoldDistance*moveHoldDistance) {
        if (e.blocked) ++blockedMoveInvalidations;
        ++motionResets;
        e.hasResult=false; e.probing=false; e.progress={};
    }
    if (e.probing && citycull::distanceSq(camera,e.camera)>moveHoldDistance*moveHoldDistance) {
        e.probing=false; e.progress={};
    }
    e.lastSeen=now;
    e.latestCamera=camera;
    if (!e.queued) { (e.moving?movingQueue:workQueue).push_back(hash); e.queued=true; }
    if (!usableResult(e)) {
        if (e.hasResult && !e.blocked) ++expiredClear;
        ++pendingCount; return false;
    }
    if (uint32_t(now-e.lastTest)>maxAgeMs) ++clearRefreshHolds;
    if (e.blocked) ++blockedUses;
    return e.blocked;
}
bool LightRay_DeferUnverified(uint64_t hash) {
    if (!enabled || !deferUnverified) return false;
    const auto it=entries.find(hash);
    const bool pending=it==entries.end() || !usableResult(it->second);
    if(it!=entries.end() && it->second.moving) {
        if(pending) ++movingPending;
        else if(it->second.blocked) ++movingBlocked;
        else ++movingClear;
    }
    if(pending)++deferredUses;
    return pending;
}
void LightRay_EndFrame() {
    LARGE_INTEGER start,freq,current;
    QueryPerformanceCounter(&start); QueryPerformanceFrequency(&freq);
    unsigned casts=0; size_t examined=0;
    const size_t jobs=workQueue.size()+movingQueue.size();
    // Refresh visible static lights before their cached verdict expires.
    std::stable_partition(workQueue.begin(),workQueue.end(),[](uint64_t hash) {
        const auto it=entries.find(hash);
        return it!=entries.end() && needsPriority(it->second);
    });
    // Other work keeps the existing moving/static split and total ray/time budget.
    while ((!workQueue.empty() || !movingQueue.empty()) && casts<rayBudget && examined<jobs) {
        bool priority=false;
        if (!workQueue.empty()) {
            const auto it=entries.find(workQueue.front());
            priority=it!=entries.end() && needsPriority(it->second);
        }
        bool takeMoving=!priority && (workQueue.empty() || (!movingQueue.empty() && (queueTurn++%4)!=3));
        auto& queue=takeMoving?movingQueue:workQueue;
        auto found=entries.find(queue.front());
        if (found==entries.end()) { queue.pop_front(); ++examined; continue; }
        auto& e=found->second;
        if (uint32_t(now-e.lastSeen)>250) {
            e.queued=false; e.probing=false; e.progress={}; queue.pop_front(); ++examined; continue;
        }
        if (!e.probing && e.hasResult && uint32_t(now-e.lastTest)<(e.moving?250u:refreshMs)
            && citycull::distanceSq(e.latestCamera,e.resultCamera)<=moveTolerance*moveTolerance) {
            e.queued=false; queue.pop_front(); ++examined; continue;
        }
        QueryPerformanceCounter(&current);
        if (double(current.QuadPart-start.QuadPart)*1000.0/double(freq.QuadPart)>=timeBudgetMs) break;
        if (!e.probing) {
            e.camera=e.latestCamera;
            if(e.moving) e.light=e.latestLight;
        }
        e.probing=true;
        const Vec target=citycull::probeTarget(e.camera,e.light,e.radius,e.progress.step);
        const bool clear=clearSegment(e.camera,target);
        ++casts; ++castCount;
        if (priority) ++priorityCasts;
        if (e.progress.observe(clear)) {
            e.resultCamera=e.camera; e.resultLight=e.light; e.hasResult=true; e.blocked=e.progress.blocked; e.lastTest=now; e.probing=false;
            if (e.blocked) ++blockedResults; else ++clearResults;
            e.queued=false; queue.pop_front(); ++examined;
        } else {
            // Give each waiting light an early clear-path test before spending its next probe.
            const auto hash=queue.front();queue.pop_front();queue.push_back(hash);++examined;
        }
    }
    if (uint32_t(now-lastLog)<5000) return;
    lastLog=now;
    for (auto it=entries.begin();it!=entries.end();) {
        if (uint32_t(now-it->second.lastSeen)>10000) it=entries.erase(it); else ++it;
    }
    FILE* f = diagnostics ? modulelog::open<modulelog::RtxLights>("LightCulling.log", "a") : nullptr;
    if (f && logFrames) {
        fprintf(f,"[v7 rays] enabled=%d frames=%u castsPerFrame=%.1f blockedUsesPerFrame=%.1f pendingPerFrame=%.1f deferredPerFrame=%.1f completedBlocked=%llu completedClear=%llu errors=%llu cache=%zu budget=%u/%.1fms probeRadius=%.1f\n",
            enabled,logFrames,double(castCount)/logFrames,double(blockedUses)/logFrames,double(pendingCount)/logFrames,double(deferredUses)/logFrames,
            (unsigned long long)blockedResults,(unsigned long long)clearResults,(unsigned long long)errors,entries.size(),rayBudget,timeBudgetMs,probeRadius);
    }
    if (f) {
        fprintf(f,"[v10 motion] clearHeldPerFrame=%.1f blockedInvalidations=%llu maxAgeMs=%u\n",
            logFrames?double(clearMoveHolds)/logFrames:0.0,(unsigned long long)blockedMoveInvalidations,maxAgeMs);
        fprintf(f,"[v12 moving] verifiedClear=%llu verifiedBlocked=%llu pending=%llu holdMs=3000 holdDistance=60 refreshMs=250\n",
            (unsigned long long)movingClear,(unsigned long long)movingBlocked,(unsigned long long)movingPending);
        fprintf(f,"[v13 refresh] clearHeld=%llu expiredClear=%llu priorityCasts=%llu motionResets=%llu areaResets=%llu maxClearAgeMs=%u\n",
            (unsigned long long)clearRefreshHolds,(unsigned long long)expiredClear,(unsigned long long)priorityCasts,
            (unsigned long long)motionResets,(unsigned long long)areaResets,maxAgeMs+refreshMs);
        fprintf(f,"[v14 auto-motion] promoted=%llu settled=%llu jumps=%llu enterCm=10 holdMeters=1 maxAgeMs=3000 refreshMs=250 settleMs=1500\n",
            (unsigned long long)autoMotionPromotions,(unsigned long long)autoMotionSettles,(unsigned long long)autoMotionJumps);
        fclose(f);
    }
    autoMotionPromotions=autoMotionSettles=autoMotionJumps=0;
    clearRefreshHolds=expiredClear=priorityCasts=motionResets=areaResets=0;
    movingClear=movingBlocked=movingPending=0;
    clearMoveHolds=blockedMoveInvalidations=0;
    castCount=blockedResults=clearResults=blockedUses=errors=pendingCount=deferredUses=0; logFrames=0;
}

LightRayDebugState LightRay_DebugState(uint64_t hash) {
    LightRayDebugState out; const auto it=entries.find(hash);
    if(it==entries.end())return out; const auto& e=it->second;
    out.exists=true; out.hasResult=e.hasResult; out.blocked=e.blocked;
    out.pending=e.queued || e.probing; out.moving=e.moving; out.autoMoving=e.autoMoving;
    out.age=e.hasResult ? uint32_t(now-e.lastTest) : 0; out.probeStep=e.progress.step;
    return out;
}
