#pragma once
#include "ConfigIni.h"
// VC 1.0 EN. Fixed storage, render-thread only. No native scan-code changes escape.
namespace buildingocc {
struct V { float x,y,z; };
static V sub(V a,V b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
static V add(V a,V b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
static V mul(V a,float s){return {a.x*s,a.y*s,a.z*s};}
static float dot(V a,V b){return a.x*b.x+a.y*b.y+a.z*b.z;}
static bool valid(V v){return _finite(v.x)&&_finite(v.y)&&_finite(v.z);}
static float distanceSq(V a,V b){V delta=sub(a,b);return dot(delta,delta);}
static V transform(void* ent,V p){
    char* e=(char*)ent;
    return add(*(V*)(e+0x34),add(mul(*(V*)(e+4),p.x),add(mul(*(V*)(e+0x14),p.y),mul(*(V*)(e+0x24),p.z))));
}
static constexpr float kReuseDistanceSq=4.0f, kBlockerRetestDistanceSq=16.0f;
static constexpr DWORD kRefreshMs=1000, kResultLifetimeMs=6000, kBlockedConfirmationMs=250;
static constexpr unsigned kDormantFrames=900;
struct Pose { V right,up,at,position; };
static Pose pose(void* ent) {
    const char* e=(const char*)ent;
    return {*(const V*)(e+4),*(const V*)(e+0x14),*(const V*)(e+0x24),*(const V*)(e+0x34)};
}
struct Blocker {
    void* entity; void* model; void* collision; unsigned id;
    Pose transform;
};
struct Entry {
    void* ent; void* targetModel; void* targetCollision;
    Pose targetTransform; V localMin,localMax;
    unsigned id,seen,context; V points[9],camera,resultCamera,latestCamera; float radius; void* blocker;
    Blocker resultBlocker;
    DWORD tested,firstBlocked; unsigned step; bool result,blocked,pending,visible,prewarmed,prewarming;
    bool retestBlocker;
};
static Entry cache[4096];
static unsigned visibleCursor,warmCursor,lastFrame=~0u,casts,hidden,clears,blocked,errors,frames,nativeTests,nativeHits;
static unsigned warmObserved,warmRays,warmEligibleHits,context=1,contextFrame=~0u;
static unsigned blockerRetestRays,blockerRetestHits,blockerRetestMisses;
static int lastArea=-1;
static bool lastCutscene=false;
static DWORD lastLog;
static bool enabled=true;
static bool requested=true;
static bool available=true;
static unsigned budget=64;
static float budgetMs=2,keep=300;
static bool profileRayPass=false;
static LONGLONG rayTicksTotal,rayTicksMax;
static unsigned measuredRayFrames,rayMissCacheHits;
static void setEnabled(bool value){if(value!=requested)++context;requested=value;enabled=requested&&available;}
static void setAvailable(bool value){available=value;enabled=requested&&available;}
static void setBudget(unsigned value){budget=value<1?1:(value>256?256:value);}
static void setBudgetMs(float value){budgetMs=value<.1f?.1f:(value>5?5:value);}
static void setKeep(float value){keep=value<60?60:value;}
static bool isAvailable(){return available;}
static bool world(V v){return valid(v)&&v.x>-2399&&v.x<1599&&v.y>-1999&&v.y<1999;}
static void* model(void* ent){
    unsigned id=*(unsigned short*)((char*)ent+0x5C);
    void** table=*(void***)0x40B824; int count=*(int*)0x40B818;
    return table && id<(unsigned)count && count>0 && count<65536?table[id]:nullptr;
}
static void refreshContext(unsigned frame) {
    if(frame==contextFrame)return;
    contextFrame=frame;
    const int area=*(int*)0x978810;
    const bool cutscene=*(unsigned char*)0xA10B63!=0;
    if(area!=lastArea || cutscene!=lastCutscene)++context;
    lastArea=area;lastCutscene=cutscene;
}
static Blocker captureBlocker(void* ent) {
    if(!ent)return {};
    __try {
        const char* e=(const char*)ent;
        auto mi=model(ent);
        if(!mi || !(*(const unsigned char*)(e+0x51)&1))return {};
        auto collision=*(void**)((char*)mi+0x1C);
        if(!collision)return {};
        return {ent,mi,collision,*(const unsigned short*)(e+0x5C),pose(ent)};
    } __except(EXCEPTION_EXECUTE_HANDLER) {++errors;return {};}
}
static bool sameBlocker(const Blocker& saved,const Blocker& current) {
    return saved.entity && current.entity==saved.entity && current.model==saved.model &&
        current.collision==saved.collision && current.id==saved.id &&
        !memcmp(&current.transform,&saved.transform,sizeof(Pose));
}
static bool sameBlocker(const Blocker& saved) {
    return saved.entity && sameBlocker(saved,captureBlocker(saved.entity));
}
static bool pairedEntity(void* a,void* b) {
    if(a==b)return true;
    void* ma=model(a);void* mb=model(b);
    if(!ma||!mb)return false;
    if(ma==mb)return a==b;
    void* ra=*(void**)((char*)ma+0x30);
    void* rb=*(void**)((char*)mb+0x30);
    return ra==mb || rb==ma;
}

// Single-node native narrow phase. Restores the entity scan code even on faults.
static bool hitEntity(void* ent, const void* line, void** hitOut) {
    unsigned short* code=(unsigned short*)((char*)ent+0x58);
    unsigned short saved=*code;
    bool hit=false;void* hitObject=nullptr;
    __try {
        *code=(unsigned short)(*(unsigned short*)0xA1098E-1);
        void* node[3]={ent,nullptr,nullptr}; void* list=node;
        __declspec(align(16)) unsigned char point[64]={};
        float distance=1;
        ++nativeTests;
        hit=((bool(__cdecl*)(void*,const void*,void*,float*,void**,bool,bool,bool))0x4D8C60)
            (&list,line,point,&distance,&hitObject,true,false,false);
        if(hit)++nativeHits;
    } __finally { *code=saved; }
    if(hit && hitOut)*hitOut=hitObject;
    return hit;
}
struct Line { V a; float pad; V b; };
static bool hitKnownBlocker(const Blocker& blocker,V a,V b,void* target) {
    if(!world(a)||!world(b)||distanceSq(a,b)<4)return false;
    __try {
        if(!sameBlocker(blocker) || pairedEntity(blocker.entity,target))return false;
        Line line={a,0,b};
        void* hit=nullptr;
        return hitEntity(blocker.entity,&line,&hit) && hit==blocker.entity;
    } __except(EXCEPTION_EXECUTE_HANDLER) {++errors;return false;}
}
template<bool cacheMisses>
static bool segmentBlocked(V a,V b,void* target,void** blockerOut) {
    if(!world(a)||!world(b))return false;
    Line line={a,0,b};
    V d=sub(b,a); float length2=dot(d,d); if(length2<4)return false;
    int x=(int)((a.x+2400)/50),y=(int)((a.y+2000)/50);
    int endX=(int)((b.x+2400)/50),endY=(int)((b.y+2000)/50);
    int sx=d.x>0?1:-1,sy=d.y>0?1:-1;
    float tx=d.x==0?FLT_MAX:((x+(sx>0?1:0))*50-2400-a.x)/d.x;
    float ty=d.y==0?FLT_MAX:((y+(sy>0?1:0))*50-2000-a.y)/d.y;
    float dx=d.x==0?FLT_MAX:fabsf(50/d.x),dy=d.y==0?FLT_MAX:fabsf(50/d.y);
    constexpr unsigned missSlots=64;
    void* missed[cacheMisses?missSlots:1]{};
    __try {
        void* targetModel=nullptr;
        void* targetRelated=nullptr;
        if constexpr(cacheMisses) {
            targetModel=model(target);
            if(targetModel)targetRelated=*(void**)((char*)targetModel+0x30);
        }
        for(unsigned steps=0;steps<161;++steps) {
            if(x<0||x>=80||y<0||y>=80)return false;
            void*** sector=(void***)(0x792D30+40*(y*80+x));
            const int lists[]={0,1,8,9}; // Static buildings and dummies only.
            for(int k:lists) {
                void** node=sector[k]; unsigned guard=0;
                while(node && ++guard<16384) {
                    void* e=node[0]; node=(void**)node[2];
                    void* mi=nullptr;
                    void** miss=nullptr;
                    if constexpr(cacheMisses) {
                        if(e==target || !(*(unsigned char*)((char*)e+0x51)&1))continue;
                        const auto address=reinterpret_cast<UINT_PTR>(e);
                        miss=&missed[((address>>4)^(address>>12))&(missSlots-1)];
                        if(*miss==e) {
                            if(profileRayPass)++rayMissCacheHits;
                            continue;
                        }
                        mi=model(e); if(!mi)continue;
                        if(targetModel && mi!=targetModel &&
                            (mi==targetRelated || *(void**)((char*)mi+0x30)==targetModel))continue;
                    } else {
                        if(pairedEntity(e,target) || !(*(unsigned char*)((char*)e+0x51)&1))continue;
                        mi=model(e); if(!mi)continue;
                    }
                    char* col=*(char**)((char*)mi+0x1C); if(!col)continue;
                    V center=transform(e,*(V*)col); float radius=*(float*)(col+12);
                    if(!valid(center)||!_finite(radius)||radius<=0)continue;
                    float t=dot(sub(center,a),d)/length2; t=t<0?0:(t>1?1:t);
                    V delta=sub(center,add(a,mul(d,t)));
                    if(dot(delta,delta)>(radius+2)*(radius+2))continue;
                    void* hitObject=nullptr;
                    if(hitEntity(e,&line,&hitObject)){if(blockerOut)*blockerOut=hitObject?hitObject:e;return true;}
                    if constexpr(cacheMisses) {
                        // Buildings and dummies can recur in overlap lists. Reuse exact,
                        // completed misses on this segment. Slot conflicts only reduce reuse.
                        const unsigned type=*(unsigned char*)((char*)e+0x50)&7;
                        if(type==1 || type==5)*miss=e;
                    }
                }
            }
            if(x==endX&&y==endY)return false;
            if(tx<ty){x+=sx;tx+=dx;}else{y+=sy;ty+=dy;}
        }
    } __except(EXCEPTION_EXECUTE_HANDLER){++errors;}
    return false;
}
static auto testSegment=&segmentBlocked<true>;
static Entry* find(void* ent,unsigned frame) {
    const unsigned slot=((unsigned)(UINT_PTR)ent>>4)%4096;
    Entry* reusable=nullptr;
    for(unsigned i=0;i<4096;++i) {
        Entry& e=cache[(slot+i)%4096];
        if(e.ent==ent && e.context==context)return &e;
        if(!e.ent)return reusable?reusable:&e;
        if(!reusable && (e.context!=context || frame-e.seen>kDormantFrames))reusable=&e;
    }
    return reusable;
}
static bool outsideNear(V center,V camera,float radius) {
    const V delta=sub(center,camera);
    const float limit=keep+50+radius;
    return delta.x*delta.x+delta.y*delta.y>limit*limit;
}
static bool observeUnsafe(void* ent,bool visible) {
    if(!enabled)return true;
    unsigned type=*(unsigned char*)((char*)ent+0x50)&7;
    if(type!=1&&type!=5)return true;
    void* mi=model(ent); if(!mi)return true;
    unsigned modelType=*(unsigned char*)((char*)mi+0x19);
    if(modelType!=1&&modelType!=3)return true;
    char* col=*(char**)((char*)mi+0x1C); if(!col)return true;
    const V lo=*(V*)(col+16),hi=*(V*)(col+28),camera=*(V*)0x975398;
    if(!valid(lo)||!valid(hi)||!world(camera)||hi.x<=lo.x||hi.y<=lo.y||hi.z<=lo.z)return true;
    const unsigned frame=*(unsigned*)0xA0D898,id=*(unsigned short*)((char*)ent+0x5C);
    refreshContext(frame);
    auto entry=find(ent,frame);
    if(!entry)return true;
    Entry& e=*entry;
    const Pose current=pose(ent);
    if(e.ent!=ent || e.id!=id || e.context!=context || e.targetModel!=mi || e.targetCollision!=col ||
       memcmp(&current,&e.targetTransform,sizeof(Pose)) || distanceSq(lo,e.localMin)!=0 || distanceSq(hi,e.localMax)!=0) {
        V points[9];points[0]=transform(ent,mul(add(lo,hi),.5f));float radius=0;
        for(unsigned i=0;i<8;++i) {
            points[i+1]=transform(ent,{i&1?hi.x:lo.x,i&2?hi.y:lo.y,i&4?hi.z:lo.z});
            const float distance=distanceSq(points[i+1],points[0]);if(distance>radius)radius=distance;
        }
        if(!valid(points[0])||!_finite(radius)||radius<=0)return true;
        radius=sqrtf(radius);
        if(!outsideNear(points[0],camera,radius))return true;
        e={};e.ent=ent;e.id=id;e.context=context;e.targetModel=mi;e.targetCollision=col;
        e.targetTransform=current;e.localMin=lo;e.localMax=hi;e.camera=camera;e.radius=radius;
        memcpy(e.points,points,sizeof(points));
    }
    // Keep geometry whose bounds reach the near ring plus margin.
    if(!outsideNear(e.points[0],camera,e.radius))return true;
    if(!visible && e.seen!=frame)++warmObserved;
    e.visible=visible || (e.seen==frame && e.visible);
    e.latestCamera=camera;
    if(e.result || e.retestBlocker) {
        const DWORD now=GetTickCount();
        const float movedSq=distanceSq(camera,e.resultCamera);
        if(e.result && movedSq>kReuseDistanceSq) {
            // Drop the verdict. A mature result can supply a blocker candidate at the new camera.
            e.retestBlocker=e.blocked && e.pending && now-e.firstBlocked>=kBlockedConfirmationMs;
            e.result=false;e.pending=false;e.step=0;
        }
        if(e.retestBlocker && (movedSq>kBlockerRetestDistanceSq || now-e.tested>kResultLifetimeMs)) {
            e.retestBlocker=false;e.step=0;
        }
    }
    if(e.step && distanceSq(camera,e.camera)>kReuseDistanceSq)e.step=0;
    e.seen=frame;
    if(!visible || !e.result || !e.blocked || !e.pending)return true;
    const DWORD now=GetTickCount();
    if(now-e.tested>kResultLifetimeMs || now-e.firstBlocked<kBlockedConfirmationMs)return true;
    if(!sameBlocker(e.resultBlocker)){e.result=false;e.pending=false;e.step=0;return true;}
    ++hidden;
    if(e.prewarmed)++warmEligibleHits;
    return false;
}
static bool observe(void* ent,bool visible){__try{return observeUnsafe(ent,visible);}__except(EXCEPTION_EXECUTE_HANDLER){++errors;return true;}}
static bool runPass(bool visible,unsigned& cursor,unsigned frame,unsigned& rays,unsigned& retestRays,
    DWORD now,LONGLONG deadline,LONGLONG retestDeadline) {
    const unsigned retestBudget=(std::max)(1u,budget/2);
    unsigned visited=0;
    while(rays<budget&&visited<4096){
        Entry& e=cache[cursor%4096];
        if(!e.ent || e.context!=context || frame-e.seen>1 || e.visible!=visible ||
           (e.result && !e.step && now-e.tested<kRefreshMs)){++cursor;++visited;continue;}
        LARGE_INTEGER t;QueryPerformanceCounter(&t);if(t.QuadPart>=deadline)return false;
        if(e.retestBlocker && (retestRays>=retestBudget || t.QuadPart>=retestDeadline)) {
            ++cursor;++visited;continue;
        }
        if(e.step==0){e.camera=e.latestCamera;e.blocker=nullptr;e.prewarming=!visible;}
        // Stop before the target's enclosing sphere: even related HD/LOD cannot self-occlude.
        V d=sub(e.points[e.step],e.camera),center=sub(e.points[0],e.camera);
        float len=sqrtf(dot(d,d)),front=sqrtf(dot(center,center))-e.radius-2;
        bool hit=false;void* blocker=nullptr;
        if(len>1&&front>1) {
            const V a=add(e.camera,mul(d,.5f/len)),b=add(e.camera,mul(d,front/len));
            if(e.retestBlocker) {
                hit=hitKnownBlocker(e.resultBlocker,a,b,e.ent);
                blocker=e.resultBlocker.entity;
            } else {
                hit=testSegment(a,b,e.ent,&blocker);
            }
        }
        ++rays;++casts;
        if(!visible)++warmRays;
        if(e.retestBlocker) {
            ++retestRays;++blockerRetestRays;
            if(!hit) {
                // A prior blocker can miss while another one still occludes. Retry with the normal sector walk.
                ++blockerRetestMisses;e.retestBlocker=false;e.step=0;continue;
            }
        }
        if(hit && e.step==0)e.blocker=blocker;
        const bool same=hit && (e.step==0 || blocker==e.blocker);
        if(!same || ++e.step==9) {
            const Blocker confirmed=same?captureBlocker(e.blocker):Blocker{};
            const bool keepConfirmation=now-e.firstBlocked>=kBlockedConfirmationMs &&
                now-e.tested<=kResultLifetimeMs && sameBlocker(e.resultBlocker,confirmed) &&
                (e.retestBlocker || (e.result && e.blocked && e.pending &&
                    distanceSq(e.camera,e.resultCamera)<=kReuseDistanceSq));
            if(e.retestBlocker) {
                e.retestBlocker=false;
                if(!keepConfirmation) {++blockerRetestMisses;e.step=0;continue;}
                ++blockerRetestHits;
            }
            e.resultCamera=e.camera;e.result=true;e.tested=now;e.step=0;
            e.resultBlocker=confirmed;
            e.blocked=e.resultBlocker.entity!=nullptr;e.prewarmed=e.prewarming;e.blocker=nullptr;
            e.pending=e.blocked;
            if(e.blocked){++blocked;if(!keepConfirmation)e.firstBlocked=now;}
            else ++clears;
            ++cursor;++visited;
        }
    }
    return rays<budget;
}
static void run(){
    unsigned frame=*(unsigned*)0xA0D898;if(frame==lastFrame||!enabled)return;lastFrame=frame;++frames;
    refreshContext(frame);
    LARGE_INTEGER start,freq;QueryPerformanceCounter(&start);QueryPerformanceFrequency(&freq);
    const LONGLONG timeBudget=(LONGLONG)(double(freq.QuadPart)*budgetMs/1000.0);
    const LONGLONG deadline=start.QuadPart+timeBudget,retestDeadline=start.QuadPart+timeBudget/2;
    unsigned rays=0,retestRays=0;DWORD now=GetTickCount();
    if(runPass(true,visibleCursor,frame,rays,retestRays,now,deadline,retestDeadline))
        runPass(false,warmCursor,frame,rays,retestRays,now,deadline,retestDeadline);
    if(profileRayPass) {
        LARGE_INTEGER end;
        if(QueryPerformanceCounter(&end)) {
            const LONGLONG elapsed=end.QuadPart-start.QuadPart;
            rayTicksTotal+=elapsed;
            if(elapsed>rayTicksMax)rayTicksMax=elapsed;
            ++measuredRayFrames;
        }
    }
    if(now-lastLog>=5000){
        lastLog=now;char b[384];sprintf_s(b,"BUILDING v17 rays frames=%u casts=%u hidden=%u blockedChecks=%u clearChecks=%u errors=%u nativeTests=%u nativeHits=%u budget=%u/%.1fms near=%.1f prewarmObserved=%u prewarmRays=%u prewarmHidden=%u\r\n",frames,casts,hidden,blocked,clears,errors,nativeTests,nativeHits,budget,budgetMs,keep,warmObserved,warmRays,warmEligibleHits);
        if(profileRayPass && measuredRayFrames && freq.QuadPart>0) {
            const double msPerTick=1000.0/freq.QuadPart;
            char timing[256];
            sprintf_s(timing,"BUILDING CPU baseline=%d frames=%u meanMs=%.4f maxMs=%.4f casts=%u nativeTests=%u cacheHits=%u\r\n",
                nocullPerfBaseline,measuredRayFrames,rayTicksTotal*msPerTick/measuredRayFrames,
                rayTicksMax*msPerTick,casts,nativeTests,rayMissCacheHits);
            logText(timing);
            rayTicksTotal=rayTicksMax=0;
            measuredRayFrames=rayMissCacheHits=0;
        }
        if(diagnostics) {
            logText(b);
            char retests[128];
            sprintf_s(retests,"BUILDING blocker retest rays=%u confirmed=%u fallback=%u\r\n",
                blockerRetestRays,blockerRetestHits,blockerRetestMisses);
            logText(retests);
        }
        casts=hidden=blocked=clears=errors=frames=nativeTests=nativeHits=0;
        warmObserved=warmRays=warmEligibleHits=0;
        blockerRetestRays=blockerRetestHits=blockerRetestMisses=0;
    }
}
static void load(const char* ini){
    testSegment=nocullPerfBaseline?&segmentBlocked<false>:&segmentBlocked<true>;
    wchar_t profile[2]{};
    profileRayPass=GetEnvironmentVariableW(L"REMIXCORE_NOCULL_PERF",profile,2)==1 && profile[0]==L'1';
    requested=nocull_ini::readIntA("Culling","BuildingRayOcclusion",1,ini)!=0;
    const unsigned char signature[]={0x53,0x56,0x57,0x55,0x81,0xEC,0x08,0x01,0,0};
    setAvailable(matches(0x4D8C60,signature,sizeof(signature)));
    if(!available)logText("BUILDING disabled: native collision entry signature mismatch.\r\n");
    setBudget((unsigned)readRadius(ini,"BuildingRayBudget",64));
    setBudgetMs(readRadius(ini,"BuildingRayBudgetMs",2));
    setKeep(readRadius(ini,"BuildingNearKeepRadius",60));
    logText("BUILDING v17: resident offscreen prewarm, 2m position cache, 9 probes with same blocker, native scan-code preservation.\r\n");
}
}
