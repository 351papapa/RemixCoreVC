#pragma once
#include <algorithm>
#include <cmath>

namespace waterlab {
struct WaveOffset { float x=0,y=0,z=0; };
inline WaveOffset oceanWave(float x,float y,float time,float amplitude,float wavelength,float steepness) {
  constexpr float directions[4][2]={{0.96f,0.28f},{-0.6f,0.8f},{0.28f,-0.96f},{0.8f,0.6f}};
  constexpr float weights[4]={1.0f,0.48f,0.24f,0.3f};
  constexpr float lengths[4]={1.0f,0.61f,0.37f,1.73f};
  WaveOffset out;
  amplitude=std::clamp(amplitude,0.0f,2.0f);wavelength=std::clamp(wavelength,6.0f,40.0f);
  float slope=0;
  for(int i=0;i<4;++i)slope+=6.2831853f/(wavelength*lengths[i])*amplitude*weights[i];
  const float q=std::min(std::clamp(steepness,0.0f,0.9f),0.75f/std::max(slope,0.001f));
  for(int i=0;i<4;++i){
    const float k=6.2831853f/(wavelength*lengths[i]);
    const float phase=k*(directions[i][0]*x+directions[i][1]*y)-std::sqrt(9.81f*k)*time+i*1.7f;
    const float a=amplitude*weights[i],horizontal=q*a*std::cos(phase);
    out.x+=horizontal*directions[i][0];out.y+=horizontal*directions[i][1];out.z+=a*std::sin(phase);
  }
  return out;
}
}
