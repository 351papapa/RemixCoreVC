#include "GameLogPath.h"
#pragma once
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <algorithm>
namespace lightperf {
enum Section { Total,PoolScan,Spatial,Orico,Disk,Additional,NativeSubmit,Rays,Count };
struct Metric { double total=0,max=0,recent[512]{}; unsigned count=0; };
inline Metric metrics[Count];
inline unsigned creates=0,destroys=0,draws=0;
inline long long tick(){LARGE_INTEGER t;QueryPerformanceCounter(&t);return t.QuadPart;}
inline void end(Section s,long long start){
    static double scale=[](){LARGE_INTEGER f;QueryPerformanceFrequency(&f);return 1000.0/f.QuadPart;}();
    double ms=(tick()-start)*scale;auto& m=metrics[s];m.total+=ms;if(ms>m.max)m.max=ms;m.recent[m.count%512]=ms;++m.count;
}
inline void flush(){
    static DWORD last=GetTickCount();DWORD now=GetTickCount();if(now-last<5000)return;last=now;
    const char* path = GameLogPath("RTXLights_Performance.log");
    FILE* f=nullptr;PluginLogFopenS(&f,path,"a");if(!f)return;
    const char* names[]={"total","pool","spatial","orico","disk","additional","nativeSubmit","rays"};
    fprintf(f,"[v4 cpu] tick=%lu createsOrUpdates=%u destroys=%u draws=%u\n",now,creates,destroys,draws);
    for(int i=0;i<Count;++i){auto& m=metrics[i];if(m.count){
        unsigned nRecent=m.count<512?m.count:512;double sorted[512];std::copy(m.recent,m.recent+nRecent,sorted);std::sort(sorted,sorted+nRecent);
        fprintf(f," %s count=%u avg=%.4f max=%.4f recentP95=%.4f ms\n",names[i],m.count,m.total/m.count,m.max,sorted[(nRecent*95-1)/100]);
    }m={};}
    fclose(f);creates=destroys=draws=0;
}
}
#define LIGHT_PERF(section, expression) do { const auto perfStart=lightperf::tick(); expression; lightperf::end(lightperf::section,perfStart); } while(0)
