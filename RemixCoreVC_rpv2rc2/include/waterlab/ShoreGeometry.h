#pragma once
#include <cmath>
#include <algorithm>
namespace waterlab {
struct ShorePoint {float x,y,z;};
struct ShoreSegment {ShorePoint a,b;float nx,ny;};
inline bool intersectWaterline(const ShorePoint (&v)[3],float level,ShoreSegment& out){
  for(const auto& p:v)if(!std::isfinite(p.x+p.y+p.z))return false;
  if(!std::isfinite(level))return false;
  const float ux=v[1].x-v[0].x,uy=v[1].y-v[0].y,uz=v[1].z-v[0].z;
  const float vx=v[2].x-v[0].x,vy=v[2].y-v[0].y,vz=v[2].z-v[0].z;
  const float nx=uy*vz-uz*vy,ny=uz*vx-ux*vz,n=std::sqrt(nx*nx+ny*ny);
  if(n<1e-5f)return false;
  ShorePoint points[3]{};unsigned count=0;
  auto add=[&](ShorePoint p){for(unsigned i=0;i<count;++i)if(std::abs(p.x-points[i].x)+std::abs(p.y-points[i].y)<1e-5f)return;if(count<3)points[count++]=p;};
  for(unsigned i=0;i<3;++i){const auto& a=v[i];const auto& b=v[(i+1)%3];const float da=a.z-level,db=b.z-level;
    if(std::abs(da)<1e-6f)add({a.x,a.y,level});
    if((da<0&&db>0)||(da>0&&db<0)){const float t=da/(da-db);add({a.x+(b.x-a.x)*t,a.y+(b.y-a.y)*t,level});}
  }
  if(count!=2)return false;
  out={points[0],points[1],nx/n,ny/n};return true;
}
template<class Point> inline bool sampleWaterTriangle(const Point& a,const Point& b,const Point& c,float x,float y,float& z,float& dx,float& dy){
  const float den=(b.y-c.y)*(a.x-c.x)+(c.x-b.x)*(a.y-c.y);
  if(!std::isfinite(den)||std::abs(den)<1e-8f)return false;
  const float u=((b.y-c.y)*(x-c.x)+(c.x-b.x)*(y-c.y))/den;
  const float v=((c.y-a.y)*(x-c.x)+(a.x-c.x)*(y-c.y))/den,w=1-u-v;
  if(!std::isfinite(u+v+w)||u<-.0001f||v<-.0001f||w<-.0001f)return false;
  z=u*a.z+v*b.z+w*c.z;
  const float ux=b.x-a.x,uy=b.y-a.y,uz=b.z-a.z,vx=c.x-a.x,vy=c.y-a.y,vz=c.z-a.z;
  const float nz=ux*vy-uy*vx;dx=-(uy*vz-uz*vy)/nz;dy=-(uz*vx-ux*vz)/nz;
  return std::isfinite(z+dx+dy);
}

}
