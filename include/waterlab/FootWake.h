#pragma once
#include <array>
#include <algorithm>
#include <cmath>
namespace waterlab {
// Cross-sections stay on the travelled path and spread sideways into a V.
struct FootWake {
  struct Section { float x=0,y=0,dx=1,dy=0,age=10,width=.16f,gain=0,length=.25f; };
  struct Splash { float x=0,y=0,age=10,gain=0; };
  // 0.1 s emission interval, enough history for the maximum eight-second life.
  std::array<Section,84> sections{};
  float lifetime=5.0f;
  std::array<Splash,4> splashes{};
  unsigned cursor=0,splashCursor=0;
  void advance(float dt) {
    if(!std::isfinite(dt)||dt<=0)return;
    for(auto& c:sections)c.age+=dt;
    for(auto& c:splashes)c.age+=dt;
  }
  // maxWidth/maxLength widen the cross-section for vehicles, whose V wake is
  // metres across instead of a foot's width. Defaults keep pedestrian wakes
  // exactly as they were.
  void emit(float x,float y,float dx,float dy,float width,float gain,float speed,
            float maxWidth=.3f,float maxLength=.5f) {
    if(!std::isfinite(x+y+dx+dy+width+gain+speed)||speed<.15f)return;
    const float norm=std::sqrt(dx*dx+dy*dy);if(norm<.001f)return;
    if(!std::isfinite(maxWidth))maxWidth=.3f;
    if(!std::isfinite(maxLength))maxLength=.5f;
    const float widthCap=(std::max)(maxWidth,.08f),lengthCap=(std::max)(maxLength,.18f);
    sections[cursor++%sections.size()]={x,y,dx/norm,dy/norm,0,std::clamp(width,.08f,widthCap),
      std::clamp(gain,0.0f,1.0f)*std::clamp(speed/.8f,0.0f,1.0f),std::clamp(speed*.06f+.12f,.18f,lengthCap)};
  }
  void impact(float x,float y,float gain) {
    if(std::isfinite(x+y+gain))splashes[splashCursor++%splashes.size()]={x,y,0,std::clamp(gain,0.0f,2.0f)};
  }
  float height(float x,float y) const {
    float trail=0,splash=0;
    const float duration=std::isfinite(lifetime)?std::clamp(lifetime,2.0f,8.0f):5.0f;
    for(const auto& c:sections){
      if(c.age>=duration||c.gain<=0)continue;
      const float dx=x-c.x,dy=y-c.y;
      const float along=dx*c.dx+dy*c.dy,side=std::abs(-dx*c.dy+dy*c.dx);
      if(std::abs(along)>c.length*3||side>c.width+.5f*c.age+.88f)continue;
      const float q=(side-c.width-.5f*c.age)/.22f;
      const float t=c.age/duration,life=1-t*t*(3-2*t),birth=std::min(c.age/.08f,1.0f);
      const float ridge=(1-2*q*q)*std::exp(-q*q);
      const float middle=.22f*std::cos(c.age*15)*std::exp(-side*side/.08f);
      trail+=.07f*c.gain*birth*life*std::exp(-along*along/(c.length*c.length))*(ridge+middle);
    }
    for(const auto& c:splashes){
      if(c.age>=2||c.gain<=0)continue;
      const float dx=x-c.x,dy=y-c.y,r=std::sqrt(dx*dx+dy*dy);
      const float q=(r-.2f-1.2f*c.age)/.3f,life=1-c.age/2;
      splash+=.1f*c.gain*std::min(c.age/.06f,1.0f)*life*life*(1-2*q*q)*std::exp(-q*q);
    }
    return .08f*std::tanh(trail/.08f)+.12f*std::tanh(splash/.12f);
  }
  // Writes exactly what height() returns on an n*n lattice of `step` spacing
  // covering [ox, ox+(n-1)*step] x [oy, oy+(n-1)*step]. Each live section is
  // visited once over its own footprint instead of scanning every section per
  // lattice point, which is what made a larger foot patch unaffordable.
  void rasterize(float* out,int n,float ox,float oy,float step) const {
    if(!out||n<1||!std::isfinite(ox+oy+step)||step<=0)return;
    const int count=n*n;
    for(int i=0;i<count;++i)out[i]=0;
    const float duration=std::isfinite(lifetime)?std::clamp(lifetime,2.0f,8.0f):5.0f;
    for(const auto& c:sections){
      if(c.age>=duration||c.gain<=0)continue;
      const float t=c.age/duration,life=1-t*t*(3-2*t),birth=std::min(c.age/.08f,1.0f);
      const float alongMax=c.length*3,sideMax=c.width+.5f*c.age+.88f;
      const float ax=std::abs(c.dx),ay=std::abs(c.dy);
      const float rx=ax*alongMax+ay*sideMax,ry=ay*alongMax+ax*sideMax;
      int x0=std::max(0,int(std::floor((c.x-rx-ox)/step)));
      int x1=std::min(n-1,int(std::ceil((c.x+rx-ox)/step)));
      int y0=std::max(0,int(std::floor((c.y-ry-oy)/step)));
      int y1=std::min(n-1,int(std::ceil((c.y+ry-oy)/step)));
      if(x0>x1||y0>y1)continue;
      const float gain=.07f*c.gain*birth*life;
      const float swing=.22f*std::cos(c.age*15);
      const float invLength2=1.0f/(c.length*c.length);
      for(int gy=y0;gy<=y1;++gy){
        const float wy=oy+gy*step;
        float* row=out+gy*n;
        for(int gx=x0;gx<=x1;++gx){
          const float wx=ox+gx*step;
          const float dx=wx-c.x,dy=wy-c.y;
          const float along=dx*c.dx+dy*c.dy;
          if(std::abs(along)>alongMax)continue;
          const float side=std::abs(-dx*c.dy+dy*c.dx);
          if(side>sideMax)continue;
          const float q=(side-c.width-.5f*c.age)/.22f;
          const float ridge=(1-2*q*q)*std::exp(-q*q);
          const float middle=swing*std::exp(-side*side/.08f);
          row[gx]+=gain*std::exp(-along*along*invLength2)*(ridge+middle);
        }
      }
    }
    // Splashes are only four points; fold them in while applying the same
    // saturating transfer height() uses.
    for(int gy=0;gy<n;++gy){
      const float wy=oy+gy*step;
      for(int gx=0;gx<n;++gx){
        const float wx=ox+gx*step;
        float splash=0;
        for(const auto& c:splashes){
          if(c.age>=2||c.gain<=0)continue;
          const float dx=wx-c.x,dy=wy-c.y,r=std::sqrt(dx*dx+dy*dy);
          const float q=(r-.2f-1.2f*c.age)/.3f,life=1-c.age/2;
          splash+=.1f*c.gain*std::min(c.age/.06f,1.0f)*life*life*(1-2*q*q)*std::exp(-q*q);
        }
        float& v=out[gy*n+gx];
        v=.08f*std::tanh(v/.08f)+.12f*std::tanh(splash/.12f);
      }
    }
  }
};
// Root motion distinguishes a falling body from animated feet taking a step.
struct PedWaterImpact {
  float bottom=0,x=0,y=0,cooldown=0;
  bool valid=false;
  float advance(float px,float py,float currentBottom,bool water,float level,float dt,float mass) {
    if(!std::isfinite(px+py+currentBottom+level+dt+mass)||dt<=0){valid=false;return 0;}
    cooldown=std::max(0.0f,cooldown-dt);
    const float dx=px-x,dy=py-y,down=(bottom-currentBottom)/dt;
    const bool hit=valid&&water&&cooldown==0&&dx*dx+dy*dy<4&&bottom>level&&currentBottom<=level&&down>1.2f;
    x=px;y=py;bottom=currentBottom;valid=true;
    if(!hit)return 0;
    cooldown=.6f;
    return std::clamp(down*.16f*std::sqrt(std::clamp(mass,20.0f,200.0f)/80),.15f,2.0f);
  }
};
}
