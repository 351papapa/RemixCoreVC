#pragma once
#include <cmath>
#include <algorithm>
#include <cstdint>

namespace engineparticles {
constexpr unsigned fireAtlasSide=7, fireAtlasFrames=49, fireAnimationFps=18;
inline uint32_t fireHash(uint32_t v) {v^=v>>16;v*=0x7feb352du;v^=v>>15;v*=0x846ca68bu;return v^(v>>16);}
struct FireLayerSample {unsigned tile; float x,y,z,width,height;};
inline float fireFrameOpacity(unsigned tile) {
    const float age=(tile+.5f)/fireAtlasFrames;
    const float in=(std::min)(1.f,age/.14f),out=(std::min)(1.f,(1.f-age)/.22f);
    return .62f*(in*in*(3-2*in))*(out*out*(3-2*out));
}
inline FireLayerSample fireLayer(uint32_t source,unsigned layer,uint32_t ms,float strength) {
    const uint32_t seed=fireHash(source);
    // Evenly stagger lifetimes; each source has its own stable phase. Never
    // seed from moving world coordinates, which would flicker on movement.
    const unsigned phase=(seed%49+layer*8)%49;
    const uint64_t tick=uint64_t(ms)*fireAnimationFps+phase*1000;
    const float age=float(tick%49000)/49000.f;
    const unsigned tile=unsigned(tick/1000%49);
    const uint32_t variant=fireHash(seed+layer*0x9e3779b9u);
    const float scale=std::sqrt((std::max)(.1f,(std::min)(3.f,strength)));
    const float angle=(layer*1.047197551f)+(seed%1024)*.006135923f;
    const float radius=(layer ? .27f : .08f)*scale;
    return {tile,std::cos(angle)*radius,std::sin(angle)*radius,.24f*age*scale,
        (.65f+float(variant&255)/255.f*.25f)*scale*(.85f+.15f*age),
        (1.15f+float((variant>>8)&255)/255.f*.45f)*scale*(.8f+.2f*age)};
}
inline unsigned fireLayerCount(float distanceSquared) {return distanceSquared<18.f*18.f?6:distanceSquared<35.f*35.f?4:2;}
constexpr uint32_t fireWaveDurationMs=900;
inline FireLayerSample fireWave(unsigned sector,uint32_t ageMs) {
    const float t=(std::min)(1.f,float(ageMs)/fireWaveDurationMs);
    const float radius=.15f+3.65f*(t*(2-t)); // Fast push, then deceleration.
    const float angle=sector*.5235987756f;
    return {(std::min)(48u,unsigned(t*49)+sector%3),
        std::cos(angle)*radius,std::sin(angle)*radius,.03f,
        .38f+.28f*t,.28f+.22f*std::sin(t*3.141592654f)};
}
// The source is the bottom centre for every camera angle. Only the card turns;
// neither particle velocity nor a previous source position enters this transform.
inline void fireCoreTransform(float (&m)[3][4],float x,float y,float z,
    float cameraX,float cameraY,float strength) {
    const float scale=std::sqrt((std::max)(.1f,(std::min)(3.f,strength)));
    const float width=1.5f*scale,height=1.8f*scale;
    const float dx=x-cameraX,dy=y-cameraY,length=std::sqrt(dx*dx+dy*dy);
    const float rx=length>.0001f ? -dy/length : 1.f,ry=length>.0001f ? dx/length : 0.f;
    for(auto& row:m) for(auto& value:row) value=0;
    m[0][0]=rx*width/.05f;m[1][0]=ry*width/.05f;
    m[2][1]=height/.05f;m[0][2]=ry;m[1][2]=-rx;
    m[0][3]=x;m[1][3]=y;m[2][3]=z+height*.5f;
}
}
