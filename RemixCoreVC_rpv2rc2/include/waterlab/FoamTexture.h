#pragma once
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace waterlab {
inline float foamRandom(uint32_t n) {
  n ^= n >> 16; n *= 0x7feb352du; n ^= n >> 15; n *= 0x846ca68bu; n ^= n >> 16;
  return float(n & 0xffffffu) / 16777216.0f;
}
inline bool writeFoamTexture(const wchar_t* path,const wchar_t* source) {
  constexpr unsigned size=512;
  std::vector<uint32_t> authored;unsigned sourceSize=0;
  FILE* input=nullptr;
  if(source&&_wfopen_s(&input,source,L"rb")==0&&input){
    std::array<uint32_t,32> header{};
    if(fread(header.data(),sizeof(header),1,input)==1&&header[0]==0x20534444&&header[3]==header[4]&&header[4]<=4096&&header[22]==32&&header[26]==0xff000000&&header[21]==0){
      sourceSize=header[4];authored.resize(sourceSize*sourceSize);
      if(fread(authored.data(),authored.size()*4,1,input)!=1){authored.clear();sourceSize=0;}
    }
    fclose(input);
  }
  std::vector<uint32_t> pixels(size*size);
  for(unsigned y=0;y<size;++y)for(unsigned x=0;x<size;++x){
    const float u=(x+.5f)/size*2-1,v=(y+.5f)/size*2-1;
    float coverage=0;
    for(unsigned b=0;b<(sourceSize?0u:95u);++b){
      const float cx=(foamRandom(b*7+1)*2-1)*.8f,cy=(foamRandom(b*7+2)*2-1)*.8f;
      const float radius=.018f+foamRandom(b*7+3)*.115f;
      const float dx=u-cx,dy=v-cy,r=std::sqrt(dx*dx+dy*dy);
      const float ring=std::clamp(1-std::abs(r-radius)/(.012f+radius*.22f),0.0f,1.0f);
      const float fleck=b%4==0?std::clamp((radius-r)*35,0.0f,1.0f):0;
      coverage=std::max(coverage,std::max(ring,fleck));
    }
    if(sourceSize)coverage=std::clamp(float(authored[(y*sourceSize/size)*sourceSize+x*sourceSize/size]>>24)/255,0.0f,1.0f);
    coverage=std::clamp((coverage-.12f)*1.35f,0.0f,1.0f);

    const uint32_t alpha=uint32_t(coverage*255+.5f);
    pixels[y*size+x]=(alpha<<24)|0x00f2f6f4;
  }
  std::array<uint32_t,32> h{};
  h[0]=0x20534444;h[1]=124;h[2]=0x2100f;h[3]=size;h[4]=size;h[5]=size*4;h[7]=10;
  h[19]=32;h[20]=0x41;h[22]=32;h[23]=0xff0000;h[24]=0xff00;h[25]=0xff;h[26]=0xff000000;h[27]=0x401008;
  FILE* file=nullptr;if(_wfopen_s(&file,path,L"wb")||!file)return false;
  bool ok=fwrite(h.data(),sizeof(h),1,file)==1;
  for(unsigned n=size;;n/=2){
    ok=ok&&fwrite(pixels.data(),pixels.size()*4,1,file)==1;
    if(n==1)break;
    std::vector<uint32_t> next(n*n/4);
    for(unsigned y=0;y<n/2;++y)for(unsigned x=0;x<n/2;++x){
      unsigned a=0;for(unsigned j=0;j<2;++j)for(unsigned i=0;i<2;++i)a+=pixels[(y*2+j)*n+x*2+i]>>24;
      next[y*(n/2)+x]=((a/4)<<24)|0x00f2f6f4;
    }
    pixels.swap(next);
  }
  ok=fclose(file)==0&&ok;return ok;
}
}
