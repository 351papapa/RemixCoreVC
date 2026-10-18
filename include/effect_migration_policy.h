#pragma once
#include <cmath>
namespace migrationfx {
// Submission failures change ownership only at the next frame boundary. This
// prevents a partially submitted multi-source effect also drawing its fallback.
struct FrameOwner {
    unsigned frame=~0u;
    bool owns=false, failed=false;
    bool begin(unsigned next,bool enabled,bool ready) {
        if(frame!=next){frame=next;owns=enabled && ready && !failed;}
        return owns;
    }
    void reject(){failed=true;}
};
inline bool finitePosition(float x,float y,float z){return std::isfinite(x)&&std::isfinite(y)&&std::isfinite(z);}
inline bool flameCurrent(bool active,unsigned observed,unsigned current){return active && observed==current;}
inline float bounded(float value,float low,float high,float fallback){return std::isfinite(value)?(value<low?low:value>high?high:value):fallback;}
}
