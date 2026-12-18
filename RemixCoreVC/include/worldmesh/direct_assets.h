#pragma once
#include "mesh_conversion.h"
#include <cstring>

namespace vcdirect {
enum class Failure { None, Geometry, Material, TextureAlpha, TextureResource, Budget, Create, Identity };
inline bool Alpha255Passes(uint32_t function,uint32_t reference) {
  if(reference>255)return false;
  switch(function) {
  case 1:return false; case 2:return 255<reference; case 3:return 255==reference;
  case 4:return 255<=reference; case 5:return 255>reference; case 6:return 255!=reference;
  case 7:return 255>=reference; case 8:return true; default:return false;
  }
}
inline bool NoAlphaFormat(uint32_t format) {
  return format==20 || format==22 || format==23 || format==24 || format==33;
}
inline uint16_t Read16(const uint8_t* p) { return uint16_t(p[0]) | (uint16_t(p[1])<<8); }
// D3D format values; this decoder is also used by the CPU-only test target.
inline bool OpaqueLevel(uint32_t format,uint32_t width,uint32_t height,const void* data,size_t pitch) {
  if(!width || !height || width>16384 || height>16384)return false;
  if(NoAlphaFormat(format))return true;
  if(!data)return false;
  const auto* bytes=static_cast<const uint8_t*>(data);
  const bool dxt1=format==0x31545844u,dxt3=format==0x33545844u,dxt5=format==0x35545844u;
  if(dxt1 || dxt3 || dxt5) {
    const size_t blockSize=dxt1?8:16;
    if(pitch<size_t((width+3)/4)*blockSize || pitch>SIZE_MAX/((height+3)/4))return false;
    for(uint32_t by=0;by<(height+3)/4;++by)for(uint32_t bx=0;bx<(width+3)/4;++bx) {
      const auto* block=bytes+size_t(by)*pitch+size_t(bx)*blockSize;
      if(dxt1 && Read16(block)>Read16(block+2))continue;
      if(dxt3) {
        uint64_t aBits=0;memcpy(&aBits,block,8);
        if(aBits==~0ull)continue;
        if(bx*4+4<=width && by*4+4<=height)return false;
      }
      // Note: BC3/DXT5 with block[0] == block[1] == 255 takes the 6-value branch where selector 6 is alpha 0,
      // so do not skip selector inspection here.
      uint8_t alpha[8]{};
      if(dxt5) {
        alpha[0]=block[0];alpha[1]=block[1];
        if(alpha[0]>alpha[1])for(unsigned i=1;i<=6;++i)alpha[i+1]=uint8_t(((7-i)*alpha[0]+i*alpha[1])/7);
        else {for(unsigned i=1;i<=4;++i)alpha[i+1]=uint8_t(((5-i)*alpha[0]+i*alpha[1])/5);alpha[7]=255;}
      }
      uint64_t selectors=0;
      if(dxt5)for(unsigned i=0;i<6;++i)selectors|=uint64_t(block[i+2])<<(8*i);
      for(uint32_t y=0;y<4 && by*4+y<height;++y)for(uint32_t x=0;x<4 && bx*4+x<width;++x) {
        const unsigned pixel=y*4+x;
        if(dxt1 && Read16(block)<=Read16(block+2) && ((block[4+y]>>(2*x))&3)==3)return false;
        if(dxt3 && ((block[pixel/2]>>((pixel%2)*4))&15)!=15)return false;
        if(dxt5 && alpha[(selectors>>(3*pixel))&7]!=255)return false;
      }
    }
    return true;
  }
  const size_t stride=(format==21 || format==32)?4:(format==25 || format==26)?2:format==28?1:0;
  if(!stride || pitch<size_t(width)*stride || pitch>SIZE_MAX/height)return false;
  for(uint32_t y=0;y<height;++y)for(uint32_t x=0;x<width;++x) {
    const auto* pixel=bytes+size_t(y)*pitch+size_t(x)*stride;
    if(stride==4 && pixel[3]!=255)return false;
    if(format==25 && !(pixel[1]&0x80))return false;
    if(format==26 && (pixel[1]&0xf0)!=0xf0)return false;
    if(format==28 && pixel[0]!=255)return false;
  }
  return true;
}
inline uint32_t ModulateColor(uint32_t vertex,uint32_t material) {
  uint32_t result=0;
  for(unsigned shift=0;shift<32;shift+=8)result|=((((vertex>>shift)&255)*((material>>shift)&255)+127)/255)<<shift;
  return result;
}
}
