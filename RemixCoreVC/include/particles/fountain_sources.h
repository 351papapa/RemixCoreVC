#pragma once
#include <cstdint>
#include <cmath>
#include <algorithm>
namespace engineparticles {
// Retail VC UpdateClose branches for POBJECT_WATER_FOUNTAIN_VERT/HORIZ.
// Return addresses, not a range: neighbouring branches are other water effects.
constexpr uintptr_t fountainCalls[]={0x4e7b25,0x4e7c85,0x4e7de5,0x4e7f32,0x4e8028};
inline int fountainType(int nativeType,uintptr_t caller) {
    if(nativeType==26) for(unsigned i=0;i<4;++i) if(caller==fountainCalls[i]) return 103;
    return nativeType==46 && caller==fountainCalls[4]?104:-1;
}
inline bool isFountain(int type) {return type==103 || type==104;}
// Automobile wheel-render branches gated by bHoverCheat and water contact.
constexpr uintptr_t seawaysCalls[]={0x58f519,0x58fae6,0x590d41,0x591351};
inline bool isSeawaysSource(int type,uintptr_t caller) {
    if(type!=46) return false;
    for(auto address:seawaysCalls) if(caller==address)return true;
    return false;
}
struct FountainDirection {float x,y,z;};
inline FountainDirection fountainDirection(int type,unsigned arm,float x,float y,float z) {
    // Narrow the cross: 30 degrees from vertical, previously 45.
    // Horizontal fountains keep their azimuth, with polar angle reduced by 1/3.
    const float horizontal=std::sqrt(x*x+y*y);
    if(type==103 || horizontal<.001f) {x=.5f;y=0;z=.8660254f;}
    else {
        const float angle=std::atan2(horizontal,z)*(2.f/3.f);
        const float scale=std::sin(angle)/horizontal;
        x*=scale;y*=scale;z=std::cos(angle);
    }
    for(unsigned i=0;i<(arm&3u);++i) {const float old=x;x=-y;y=old;}
    return {x,y,z};
}
inline float fountainSpeed(float nativeSpeed) {
    // VC velocity is metres per nominal 1/50 second; Remix uses cm/second.
    if(!std::isfinite(nativeSpeed) || nativeSpeed<=0) return 0;
    return (std::min)(2000.f,std::round(nativeSpeed*5000.f/25.f)*25.f);
}
}
