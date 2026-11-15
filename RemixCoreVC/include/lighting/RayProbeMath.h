#pragma once
#include "LightCullingMath.h"
namespace citycull {
inline float distanceSq(Vec a,Vec b) { const Vec d={a.x-b.x,a.y-b.y,a.z-b.z}; return dot(d,d); }
inline Vec probeTarget(Vec origin,Vec light,float radius,unsigned step) {
    Vec d={light.x-origin.x,light.y-origin.y,light.z-origin.z};
    Vec side=cross(d,{0,0,1});
    float len=std::sqrt(dot(side,side));
    if (len<.001f) side={1,0,0}; else side={side.x/len,side.y/len,side.z/len};
    Vec up=cross(side,d); len=std::sqrt(dot(up,up));
    if (len<.001f) up={0,0,1}; else up={up.x/len,up.y/len,up.z/len};
    Vec offset{};
    if (step==1) offset=side;
    if (step==2) offset={-side.x,-side.y,-side.z};
    if (step==3) offset=up;
    if (step==4) offset={-up.x,-up.y,-up.z};
    return {light.x+radius*offset.x,light.y+radius*offset.y,light.z+radius*offset.z};
}
inline bool clearRefreshGrace(bool hasResult,bool blocked,bool moving,bool pending,
    uint32_t age,uint32_t maxAgeMs,uint32_t refreshMs,float cameraDeltaSq,float lightDeltaSq,float tolerance) {
    return hasResult && !blocked && !moving && pending && age<=uint64_t(maxAgeMs)+refreshMs
        && cameraDeltaSq<=tolerance*tolerance && lightDeltaSq<=.01f;
}
inline bool prioritizeClearRefresh(bool hasResult,bool blocked,uint32_t age,uint32_t maxAgeMs,uint32_t refreshMs) {
    const uint32_t deadline=maxAgeMs>refreshMs?maxAgeMs-refreshMs:0;
    return hasResult && !blocked && age>=deadline;
}
struct ProbeProgress {
    unsigned step=0;
    bool blocked=false;
    bool observe(bool clear) {
        if (clear) { step=0; blocked=false; return true; }
        if (++step==5) { step=0; blocked=true; return true; }
        return false;
    }
};
}
