#include "CoreIni.h"
#include "GameLogPath.h"
#include "LightRayOcclusion.h"
#include "RayProbeMath.h"
#include "CWorld.h"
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
    bool moving=false;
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
char logPath[MAX_PATH]="LightCulling.log";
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
    strcpy_s(logPath, GameLogPath("LightCulling.log"));
}
void LightRay_BeginFrame(uint32_t stamp) { now=stamp; ++frame; ++logFrames; }
bool LightRay_Blocked(uint64_t hash,Vec camera,Vec light,float influence,bool moving) {
    if (!enabled) return false;
    auto& e=entries[hash];
    const float radius=influence<probeRadius ? influence : probeRadius;
    e.moving=moving;
    e.latestLight=light;
    // Static lights keep the original strict invalidation. Moving sources use
    // a bounded, verified result; the in-flight probe keeps a stable endpoint.
    if (!moving && (citycull::distanceSq(light,e.light)>.01f || e.radius!=radius)) {
        e.hasResult=false; e.probing=false; e.progress={};
        e.camera=camera; e.light=light; e.radius=radius;
    }
    if (moving) {
        if (e.hasResult && (uint32_t(now-e.lastTest)>3000
            || citycull::distanceSq(light,e.resultLight)>(e.blocked?.01f:3600.f))) {
            e.hasResult=false;
        }
        if (e.radius!=radius || citycull::distanceSq(light,e.light)>3600.f) {
            e.hasResult=false; e.probing=false; e.progress={};
            e.light=light; e.camera=camera; e.radius=radius;
        }
    }
    // Keep a verified clear result during camera-motion refresh, within maxAgeMs.
    // Blocked and unknown entries must never become visible just because we move.
    if (e.hasResult && citycull::distanceSq(camera,e.resultCamera)>moveHoldDistance*moveHoldDistance) {
        if (e.blocked) {
            ++blockedMoveInvalidations;
            e.hasResult=false; e.probing=false; e.progress={};
        } else if (uint32_t(now-e.lastTest)<=maxAgeMs) {
            ++clearMoveHolds;
        }
    }
    if (e.probing && citycull::distanceSq(camera,e.camera)>moveHoldDistance*moveHoldDistance) {
        e.probing=false; e.progress={};
    }
    e.lastSeen=now;
    e.latestCamera=camera;
    if (!e.queued) { (moving?movingQueue:workQueue).push_back(hash); e.queued=true; }
    if (!e.hasResult || uint32_t(now-e.lastTest)>maxAgeMs) { ++pendingCount; return false; }
    if (e.blocked) ++blockedUses;
    return e.blocked;
}
bool LightRay_DeferUnverified(uint64_t hash) {
    if (!enabled || !deferUnverified) return false;
    const auto it=entries.find(hash);
    const bool pending=it==entries.end() || !it->second.hasResult || uint32_t(now-it->second.lastTest)>maxAgeMs;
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
    // Weighted round robin: moving lights receive three of every four queue
    // visits under contention; unused capacity is available to either queue.
    // Keep the existing total ray/time budget, including five-probe occlusion.
    while ((!workQueue.empty() || !movingQueue.empty()) && casts<rayBudget && examined<jobs) {
        bool takeMoving=workQueue.empty() || (!movingQueue.empty() && (queueTurn++%4)!=3);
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
    FILE* f=nullptr;
    if (diagnostics) PluginLogFopenS(&f,logPath,"a");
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
        fclose(f);
    }
    movingClear=movingBlocked=movingPending=0;
    clearMoveHolds=blockedMoveInvalidations=0;
    castCount=blockedResults=clearResults=blockedUses=errors=pendingCount=deferredUses=0; logFrames=0;
}
