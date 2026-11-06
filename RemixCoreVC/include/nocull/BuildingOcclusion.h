#pragma once
#include "CoreIni.h"
// VC 1.0 EN. Fixed storage, render-thread only. No native scan-code changes escape.
namespace buildingocc {
struct V { float x,y,z; };
static V sub(V a,V b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
static V add(V a,V b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
static V mul(V a,float s){return {a.x*s,a.y*s,a.z*s};}
static float dot(V a,V b){return a.x*b.x+a.y*b.y+a.z*b.z;}
static bool valid(V v){return _finite(v.x)&&_finite(v.y)&&_finite(v.z);}
static V transform(void* ent,V p){
    char* e=(char*)ent;
    return add(*(V*)(e+0x34),add(mul(*(V*)(e+4),p.x),add(mul(*(V*)(e+0x14),p.y),mul(*(V*)(e+0x24),p.z))));
}
struct Entry {
    void* ent; unsigned id,seen; V points[9],camera,resultCamera,latestCamera; float radius; void* blocker;
    DWORD tested,firstBlocked; unsigned step; bool result,blocked,pending;
};
static Entry cache[4096];
static unsigned cursor,lastFrame=~0u,casts,hidden,clears,blocked,errors,frames,nativeTests,nativeHits;
static DWORD lastLog;
static bool enabled=true;
static bool requested=true;
static bool available=true;
static unsigned budget=64;
static float budgetMs=2,keep=300;
static void setEnabled(bool value){requested=value;enabled=requested&&available;}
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
static bool segmentBlocked(V a,V b,void* target,void** blockerOut) {
    if(!world(a)||!world(b))return false;
    struct Line { V a; float pad; V b; } line={a,0,b};
    V d=sub(b,a); float length2=dot(d,d); if(length2<4)return false;
    int x=(int)((a.x+2400)/50),y=(int)((a.y+2000)/50);
    int endX=(int)((b.x+2400)/50),endY=(int)((b.y+2000)/50);
    int sx=d.x>0?1:-1,sy=d.y>0?1:-1;
    float tx=d.x==0?FLT_MAX:((x+(sx>0?1:0))*50-2400-a.x)/d.x;
    float ty=d.y==0?FLT_MAX:((y+(sy>0?1:0))*50-2000-a.y)/d.y;
    float dx=d.x==0?FLT_MAX:fabsf(50/d.x),dy=d.y==0?FLT_MAX:fabsf(50/d.y);
    __try {
        for(unsigned steps=0;steps<161;++steps) {
            if(x<0||x>=80||y<0||y>=80)return false;
            void*** sector=(void***)(0x792D30+40*(y*80+x));
            const int lists[]={0,1,8,9}; // Static buildings and dummies only.
            for(int k:lists) {
                void** node=sector[k]; unsigned guard=0;
                while(node && ++guard<16384) {
                    void* e=node[0]; node=(void**)node[2];
                    if(pairedEntity(e,target) || !(*(unsigned char*)((char*)e+0x51)&1))continue;
                    void* mi=model(e); if(!mi)continue;
                    char* col=*(char**)((char*)mi+0x1C); if(!col)continue;
                    V center=transform(e,*(V*)col); float radius=*(float*)(col+12);
                    if(!valid(center)||!_finite(radius)||radius<=0)continue;
                    float t=dot(sub(center,a),d)/length2; t=t<0?0:(t>1?1:t);
                    V delta=sub(center,add(a,mul(d,t)));
                    if(dot(delta,delta)>(radius+2)*(radius+2))continue;
                    void* hitObject=nullptr;
                    if(hitEntity(e,&line,&hitObject)){if(blockerOut)*blockerOut=hitObject?hitObject:e;return true;}
                }
            }
            if(x==endX&&y==endY)return false;
            if(tx<ty){x+=sx;tx+=dx;}else{y+=sy;ty+=dy;}
        }
    } __except(EXCEPTION_EXECUTE_HANDLER){++errors;}
    return false;
}
static bool allowUnsafe(void* ent) {
    if(!enabled)return true;
    unsigned type=*(unsigned char*)((char*)ent+0x50)&7;
    if(type!=1&&type!=5)return true;
    void* mi=model(ent); if(!mi)return true;
    unsigned modelType=*(unsigned char*)((char*)mi+0x19);
    if(modelType!=1&&modelType!=3)return true;
    char* col=*(char**)((char*)mi+0x1C); if(!col)return true;
    V lo=*(V*)(col+16),hi=*(V*)(col+28),camera=*(V*)0x975398;
    if(!valid(lo)||!valid(hi)||!world(camera)||hi.x<=lo.x||hi.y<=lo.y||hi.z<=lo.z)return true;
    V points[9]; points[0]=transform(ent,mul(add(lo,hi),.5f)); float radius=0;
    for(unsigned i=0;i<8;++i){
        points[i+1]=transform(ent,{i&1?hi.x:lo.x,i&2?hi.y:lo.y,i&4?hi.z:lo.z});
        V d=sub(points[i+1],points[0]);float r=sqrtf(dot(d,d));if(r>radius)radius=r;
    }
    if(!valid(points[0])||!_finite(radius)||radius<=0)return true;
    V delta=sub(points[0],camera); float xy=sqrtf(delta.x*delta.x+delta.y*delta.y);
    // Keep any geometry whose bounds reach the near ring (plus 50m margin).
    if(xy<=keep+50+radius)return true;
    unsigned frame=*(unsigned*)0xA0D898,id=*(unsigned short*)((char*)ent+0x5C);
    unsigned slot=((unsigned)(UINT_PTR)ent>>4)%4096; Entry* out=nullptr;
    for(unsigned i=0;i<4096;++i){Entry& e=cache[(slot+i)%4096];
        if(e.ent==ent||!e.ent||frame-e.seen>120){out=&e;break;}}
    if(!out)return true;Entry& e=*out;
    if(e.ent!=ent||e.id!=id||memcmp(points,e.points,sizeof(points))){
        e={};e.ent=ent;e.id=id;e.camera=camera;e.radius=radius;memcpy(e.points,points,sizeof(points));
    }
    e.latestCamera=camera;
    V move=sub(camera,e.resultCamera);
    if(e.result&&dot(move,move)>2500){e.result=false;e.pending=false;e.step=0;}
    V batchMove=sub(camera,e.camera);if(e.step&&dot(batchMove,batchMove)>2500)e.step=0;
    e.seen=frame; DWORD now=GetTickCount();
    if(!e.result||now-e.tested>2000)return true;
    if(e.blocked&&e.pending&&now-e.firstBlocked>=250){++hidden;return false;}
    return true;
}
static bool allow(void* ent){__try{return allowUnsafe(ent);}__except(EXCEPTION_EXECUTE_HANDLER){++errors;return true;}}
static void run(){
    unsigned frame=*(unsigned*)0xA0D898;if(frame==lastFrame||!enabled)return;lastFrame=frame;++frames;
    LARGE_INTEGER start,freq,t;QueryPerformanceCounter(&start);QueryPerformanceFrequency(&freq);
    unsigned rays=0,visited=0;DWORD now=GetTickCount();
    while(rays<budget&&visited<4096){
        Entry& e=cache[cursor%4096];
        if(!e.ent||frame-e.seen>1||(e.result&&e.step==0&&now-e.tested<500&&dot(sub(e.latestCamera,e.resultCamera),sub(e.latestCamera,e.resultCamera))<=4)){++cursor;++visited;continue;}
        QueryPerformanceCounter(&t);if(double(t.QuadPart-start.QuadPart)*1000/freq.QuadPart>=budgetMs)break;
        if(e.step==0){e.camera=e.latestCamera;e.blocker=nullptr;}
        // Stop before the target's enclosing sphere: even related HD/LOD cannot self-occlude.
        V d=sub(e.points[e.step],e.camera),center=sub(e.points[0],e.camera);
        float len=sqrtf(dot(d,d)),front=sqrtf(dot(center,center))-e.radius-2;
        bool hit=false;void* blocker=nullptr;
        if(len>1&&front>1)hit=segmentBlocked(add(e.camera,mul(d,.5f/len)),add(e.camera,mul(d,front/len)),e.ent,&blocker);
        ++rays;++casts;
        if(hit && e.step==0)e.blocker=blocker;
        bool same=hit && (e.step==0 || blocker==e.blocker);
        if(!same || ++e.step==9){
            e.resultCamera=e.camera;e.result=true;e.blocked=same;e.tested=now;e.step=0;e.blocker=nullptr;
            if(same){++blocked;if(!e.pending){e.pending=true;e.firstBlocked=now;}}
            else{++clears;e.pending=false;}
            ++cursor;++visited;
        }
    }
    if(now-lastLog>=5000){
        lastLog=now;char b[384];sprintf_s(b,"BUILDING v16 rays frames=%u casts=%u hidden=%u blockedChecks=%u clearChecks=%u errors=%u nativeTests=%u nativeHits=%u budget=%u/%.1fms near=%.1f\r\n",frames,casts,hidden,blocked,clears,errors,nativeTests,nativeHits,budget,budgetMs,keep);
        if(diagnostics)logText(b);casts=hidden=blocked=clears=errors=frames=nativeTests=nativeHits=0;
    }
}
static void load(const char* ini){
    requested=coreini::readIntA("Culling","BuildingRayOcclusion",1,ini)!=0;
    const unsigned char signature[]={0x53,0x56,0x57,0x55,0x81,0xEC,0x08,0x01,0,0};
    setAvailable(matches(0x4D8C60,signature,sizeof(signature)));
    if(!available)logText("BUILDING disabled: native collision entry signature mismatch.\r\n");
    setBudget((unsigned)readRadius(ini,"BuildingRayBudget",64));
    setBudgetMs(readRadius(ini,"BuildingRayBudgetMs",2));
    setKeep(readRadius(ini,"BuildingNearKeepRadius",60));
    logText("BUILDING v16: 9 probes, same-blocker requirement, target-pair exclusion, native scan-code preservation.\r\n");
}
}
