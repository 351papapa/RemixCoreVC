#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

// Geometry/envelope adapted from Project2DFX d80844f DistantTraffic.hpp and
// DistantCarRenderer.ixx. See docs/Project2DFX-LICENSE.txt (MIT).
// This file owns no simulation state and never writes into Project2DFX.
namespace Stock2DFX {
struct Vec {
    float x, y, z;
    Vec operator+(Vec b) const { return {x+b.x,y+b.y,z+b.z}; }
    Vec operator-(Vec b) const { return {x-b.x,y-b.y,z-b.z}; }
    Vec operator*(float s) const { return {x*s,y*s,z*s}; }
};
inline float Dot(Vec a, Vec b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
inline Vec Cross(Vec a, Vec b) { return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x}; }
inline float Sat(float a) { return (std::max)(0.f,(std::min)(1.f,a)); }
inline bool Finite(Vec v) { return std::isfinite(v.x)&&std::isfinite(v.y)&&std::isfinite(v.z); }
inline bool Normalize(Vec& v) {
    float n=Dot(v,v); if(!std::isfinite(n)||n<1e-8f)return false;
    v=v*(1.f/std::sqrt(n)); return true;
}
struct State {
    uint8_t sampled, grounded, pad0[2];
    uint32_t sampleTime;
    Vec samplePosition, groundNormal;
    float groundHeight;
    uint8_t appearanceSet, paint, pad1[2];
    float fade;
    uint8_t dying, pad2[3];
};
// Only copy the 104-byte visual prefix; skip route/collision simulation data.
struct Car {
    uint8_t active, boat, pad[2];
    Vec position, direction, previousPosition, previousDirection;
    uint32_t id;
    State visual;
};
static_assert(sizeof(State)==48 && sizeof(Car)==104, "stock visual prefix layout");
static_assert(offsetof(Car,id)==52 && offsetof(Car,visual)==56, "stock car layout");
static_assert(offsetof(State,fade)==40 && offsetof(State,groundHeight)==32, "stock ground layout");
constexpr uint32_t CarStride=472, MaxCars=10000;
struct Vector32 { uint32_t begin,end,capacity; };
inline bool ValidVector(Vector32 v, uint32_t& count) {
    count=0;
    if(!v.begin)return v.end==0 && v.capacity==0;
    if(v.begin%4 || v.end<v.begin || v.capacity<v.end)return false;
    uint32_t bytes=v.end-v.begin, cap=v.capacity-v.begin;
    if(bytes%CarStride || cap%CarStride || cap/CarStride>MaxCars)return false;
    count=bytes/CarStride;return true;
}
struct Context {
    Vec camera;
    float interpolation, farClip, nearScale, groundOffset, radiusMultiplier, lamps;
    uint32_t now;
};
struct Pose { Vec position,forward,right,up; float fade; };
inline bool MakePose(const Car& c,const Context& ctx,Pose& out) {
    if(c.active!=1 || c.boat>1 || c.id<0x7F000000u || c.id>=0x7F000000u+MaxCars ||
       !Finite(c.position)||!Finite(c.previousPosition)||!Finite(c.direction)||!Finite(c.previousDirection)||
       !std::isfinite(c.visual.fade)||c.visual.fade<0.f||c.visual.fade>1.001f)return false;
    Vec p=c.previousPosition+(c.position-c.previousPosition)*ctx.interpolation;
    Vec delta=p-ctx.camera;
    float dist2=delta.x*delta.x+delta.y*delta.y;
    if(!std::isfinite(dist2)||dist2<140.f*140.f||dist2>ctx.farClip*ctx.farClip)return false;
    float dist=std::sqrt(dist2);
    float fade=Sat(Sat((ctx.farClip-dist)/250.f)*Sat((dist*ctx.nearScale-140.f)/120.f)*c.visual.fade);
    if(fade<=.01f)return false;
    Vec forward=c.previousDirection+(c.direction-c.previousDirection)*ctx.interpolation;
    if(!Normalize(forward))return false;
    p.z-=.55f;
    if(c.boat) { forward.z=0; if(!Normalize(forward))return false; }
    Vec right={forward.y,-forward.x,0}; if(!Normalize(right))return false;
    Vec up=Cross(right,forward); if(!Normalize(up))return false;
    const State& ground=c.visual;
    Vec d=p-ground.samplePosition;
    if(!c.boat && ground.grounded==1 && ctx.now-ground.sampleTime<1000u &&
       Finite(d) && Dot(d,d)<144.f && Finite(ground.groundNormal) &&
       ground.groundNormal.z>.01f && std::isfinite(ground.groundHeight)) {
        Vec normal=ground.groundNormal;
        float height=ground.groundHeight-(normal.x*d.x+normal.y*d.y)/normal.z;
        if(std::abs(height-p.z)<2.f) {
            p.z=height; up=normal;
            forward=forward-up*Dot(forward,up); if(!Normalize(forward))return false;
            right=Cross(forward,up); if(!Normalize(right))return false;
        }
    }
    if(!c.boat)p.z+=ctx.groundOffset;
    out={p,forward,right,up,fade}; return true;
}
struct Lamp { uint32_t id,rgba; Vec position; float size; float baseSize; };
// Fog and water height are sampled once by the caller, never by a new simulation.
template<class Emit> void EmitLamps(const Car& c,const Context& ctx,const Pose& pose,float fog,Emit emit) {
    Vec view=ctx.camera-pose.position;if(!Normalize(view))return;
    float lightFade=pose.fade*Sat((pose.fade-.10f)/.90f)*Sat(fog);
    if(lightFade<=0)return;
    float size=std::sqrt(lightFade)*ctx.radiusMultiplier;
    float facing=Dot(view,pose.forward), side=Dot(view,pose.right);
    float vertical=Sat((.95f-std::abs(Dot(view,pose.up)))/.45f);
    for(uint32_t i=0;i<(c.boat?3u:4u);++i) {
        Vec local{}; float strength; uint32_t r=255,g,b,alpha; float radius;
        if(c.boat) {
            bool port=i==0,starboard=i==1;
            strength=i==2?1.f:Sat((facing+.38f)/.15f)*Sat(.5f+(port?-side:side)*4.f);
            alpha=uint32_t(220.f*lightFade*strength*(.4f+.6f*ctx.lamps));
            local={port?-1.6f:starboard?1.6f:0.f,i==2?-3.f:2.f,1.4f};
            r=starboard?30:255;g=port?25:240;b=i==2?220:20;radius=.8f*size;
        } else {
            bool front=i<2;
            strength=Sat(((front?facing:-facing)+.45f)/.90f)*vertical*(.55f+.45f*ctx.lamps);
            alpha=uint32_t(255.f*lightFade*strength);
            local={(i%2)?.70f:-.70f,front?2.42f:-2.42f,.74f};
            g=front?246:28;b=front?220:18;radius=1.6f*size;
        }
        if(alpha<4)continue;
        Vec p=pose.position+(pose.right*local.x+pose.forward*local.y+pose.up*local.z)*(c.boat?1.f:1.2f);
        emit(Lamp{0x7C000000u+(c.id-0x7F000000u)*4+i,r|(g<<8)|(b<<16)|(alpha<<24),p,radius,(c.boat?.8f:1.6f)*ctx.radiusMultiplier});
    }
}
}
