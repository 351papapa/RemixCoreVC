#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <remixapi/water_gpu_simulation.h>

namespace waterlab {
inline float foamHash(uint32_t n){n^=n>>16;n*=0x7feb352du;n^=n>>15;n*=0x846ca68bu;n^=n>>16;return float(n&0xffffffu)/16777216.0f;}
inline float foamNoise(float x,float y){
  const int ix=int(std::floor(x)),iy=int(std::floor(y));float fx=x-ix,fy=y-iy;
  fx=fx*fx*(3-2*fx);fy=fy*fy*(3-2*fy);
  auto h=[](int a,int b){return foamHash(uint32_t(a)*73856093u^uint32_t(b)*19349663u);};
  const float a=h(ix,iy),b=h(ix+1,iy),c=h(ix,iy+1),d=h(ix+1,iy+1);
  return (a+(b-a)*fx)*(1-fy)+(c+(d-c)*fx)*fy;
}
// World units per second: full line below 0.12, absent above 0.35.
inline float stationaryFoamWeight(float speed){
  if(!std::isfinite(speed))return 0;
  const float t=std::clamp((speed-.12f)/.23f,0.0f,1.0f);
  return 1-t*t*(3-2*t);
}
class FoamField {
public:
  static constexpr int side=129,count=side*side;
  static constexpr float spacing=.6f;
  struct Cell{float density=0,vx=0,vy=0;};
  std::array<Cell,count> cells{},scratch{};
  float ox=0,oy=0,time=0;
  bool ready=false,active=false;
  bool gpuRecording=false;
  uint32_t gpuSourceCount=0;
  std::array<remixapi::water::simulation::FlowSource,512> gpuSources{};
  void setGpuRecording(bool enabled) {
    if(gpuRecording==enabled)return;
    gpuRecording=enabled;clear();
  }
  void clear(){cells.fill({});scratch.fill({});active=false;gpuSourceCount=0;}
  void center(float x,float y){
    const float nx=std::floor(x/spacing)*spacing-(side/2)*spacing,ny=std::floor(y/spacing)*spacing-(side/2)*spacing;
    if(!ready){ox=nx;oy=ny;ready=true;return;}
    const int sx=int(std::round((nx-ox)/spacing)),sy=int(std::round((ny-oy)/spacing));
    if(!sx&&!sy)return;
    if(gpuRecording||!active){ox=nx;oy=ny;return;}
    for(int j=0;j<side;++j)for(int i=0;i<side;++i){const int a=i+sx,b=j+sy;scratch[j*side+i]=(a>=0&&b>=0&&a<side&&b<side)?cells[b*side+a]:Cell{};}
    cells.swap(scratch);ox=nx;oy=ny;
  }
  Cell sample(float x,float y) const {
    if(x<0||y<0||x>=side-1||y>=side-1)return {};
    const int ix=int(x),iy=int(y);const float fx=x-ix,fy=y-iy;
    Cell out{};
    for(int j=0;j<2;++j)for(int i=0;i<2;++i){const float w=(i?fx:1-fx)*(j?fy:1-fy);const auto& c=cells[(iy+j)*side+ix+i];out.density+=c.density*w;out.vx+=c.vx*w;out.vy+=c.vy*w;}
    return out;
  }
  void inject(float x,float y,float radius,float amount,float vx,float vy){
    if(!ready||!std::isfinite(x+y+radius+amount+vx+vy)||radius<=0||amount<=0)return;
    if(gpuRecording){
      if(gpuSourceCount<gpuSources.size())gpuSources[gpuSourceCount++]={x,y,radius,amount,vx,vy};
      active=true;return;
    }
    const float gx=(x-ox)/spacing,gy=(y-oy)/spacing,r=radius/spacing;
    const int x0=std::max(1,int(std::floor(gx-r*2))),x1=std::min(side-2,int(std::ceil(gx+r*2)));
    const int y0=std::max(1,int(std::floor(gy-r*2))),y1=std::min(side-2,int(std::ceil(gy+r*2)));
    for(int j=y0;j<=y1;++j)for(int i=x0;i<=x1;++i){
      const float dx=(i-gx)/r,dy=(j-gy)/r,w=std::exp(-(dx*dx+dy*dy)*2);
      auto& c=cells[j*side+i];const float add=amount*w,mix=std::clamp(add,0.0f,1.0f);
      c.density=std::min(c.density+add,1.6f);active|=c.density>0;c.vx+=(vx-c.vx)*mix;c.vy+=(vy-c.vy)*mix;
    }
  }
  void advance(float dt,float lifetime,bool skipEmptyCells=true){
    if(!ready||!std::isfinite(dt+lifetime)||dt<=0||lifetime<=0)return;
    time+=dt;if(gpuRecording||!active)return;active=false;const float decay=std::exp(-dt*3/lifetime),drag=std::exp(-dt*.35f);
    for(int y=0;y<side;++y)for(int x=0;x<side;++x){
      const int k=y*side+x;if(x==0||y==0||x==side-1||y==side-1){scratch[k]={};continue;}
      // A zero velocity cell backtraces by at most the bounded ambient curl.
      // If its entire bilinear neighbourhood is empty, advection and diffusion
      // both return exactly zero; avoid four noise evaluations and sampling.
      if(skipEmptyCells&&dt<=spacing/1.8f&&cells[k].vx==0&&cells[k].vy==0){
        bool empty=true;
        for(int j=-1;j<=1&&empty;++j)for(int i=-1;i<=1;++i){const auto& v=cells[k+j*side+i];if(v.density!=0||v.vx!=0||v.vy!=0){empty=false;break;}}
        if(empty){scratch[k]={};continue;}
      }
      const float wx=ox+x*spacing,wy=oy+y*spacing;
      const float nx=wx*.22f+time*.07f,ny=wy*.22f-time*.05f;
      const float curlX=(foamNoise(nx,ny+.1f)-foamNoise(nx,ny-.1f))*1.8f;
      const float curlY=-(foamNoise(nx+.1f,ny)-foamNoise(nx-.1f,ny))*1.8f;
      const auto& c=cells[k];
      Cell back=sample(x-(c.vx+curlX)*dt/spacing,y-(c.vy+curlY)*dt/spacing);
      const float average=(cells[k-1].density+cells[k+1].density+cells[k-side].density+cells[k+side].density)*.25f;
      back.density=std::max(0.0f,(back.density+(average-back.density)*std::min(dt*.8f,1.0f))*decay);
      if(back.density<.00001f)back={};
      active|=back.density>0;back.vx*=drag;back.vy*=drag;scratch[k]=back;
    }
    cells.swap(scratch);
  }
};
}
