#pragma once
#include <algorithm>
#include <cmath>

namespace waterlab {
struct ContactFootprint {
  float width, length, radius, massGain, areaGain;
  static ContactFootprint make(float width, float length, float mass) {
    width=std::clamp(std::isfinite(width)?width:1.0f,0.1f,40.0f);
    length=std::clamp(std::isfinite(length)?length:1.0f,0.1f,80.0f);
    mass=std::clamp(std::isfinite(mass)&&mass>0?mass:1200.0f,1.0f,50000.0f);
    const float area=width*length;
    return {width,length,std::clamp(std::sqrt(area/3.14159265f),0.08f,6.0f),
      std::clamp(std::sqrt(mass/1200.0f),0.1f,2.5f),std::clamp(std::sqrt(area/8.0f),0.15f,3.0f)};
  }
  float impactGain() const { return std::min(massGain*areaGain,2.5f); }
};
struct FootRipple {
  float time=0,travel=0;
  bool advance(float distance,float depth,float dt) {
    if(!std::isfinite(distance+depth+dt)||distance<0||distance>0.5f||depth<-.03f||depth>.4f){time=travel=0;return false;}
    time=std::min(time+dt,.2f);travel=std::min(travel+distance,.2f);
    if(time>=.12f&&travel>=.06f){time=travel=0;return true;}
    return false;
  }
};
inline float boxVerticalExtent(float rightZ,float forwardZ,float upZ,float halfX,float halfY,float halfZ) {
  return std::abs(rightZ)*halfX+std::abs(forwardZ)*halfY+std::abs(upZ)*halfZ;
}
}
