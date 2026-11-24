#pragma once
#include <windows.h>
#include <cstring>
#include <algorithm>
#include <remixapi/water_gpu_surface.h>
#include <remixapi/water_gpu_simulation.h>
#include "WaveField.h"
#include "FoamField.h"

namespace waterlab {
namespace watergpu=remixapi::water::gpu;
namespace watersim=remixapi::water::simulation;

// The Win32 plugin owns input mappings; the runtime acknowledges their ABI and
// owns GPU buffers, numerical solvers, vertex deformation and draw submission.
class GpuWaterBridge {
  template<class T> struct Mapping {
    HANDLE handle=nullptr,mutex=nullptr;
    T* data=nullptr;
    ~Mapping(){if(data)UnmapViewOfFile(data);if(handle)CloseHandle(handle);if(mutex)CloseHandle(mutex);}
    bool lock() const {
      if(!mutex)return false;
      const DWORD result=WaitForSingleObject(mutex,0);
      return result==WAIT_OBJECT_0||result==WAIT_ABANDONED;
    }
    void unlock() const {ReleaseMutex(mutex);}
    bool open(const wchar_t* name,const wchar_t* mutexName,uint32_t version) {
      if(data)return true;
      if(!mutex)mutex=CreateMutexW(nullptr,FALSE,mutexName);
      if(!mutex)return false;
      bool created=false;
      if(!handle){
        handle=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,DWORD(sizeof(T)),name);
        created=handle&&GetLastError()!=ERROR_ALREADY_EXISTS;
      }
      if(!handle)return false;
      data=static_cast<T*>(MapViewOfFile(handle,FILE_MAP_ALL_ACCESS,0,0,sizeof(T)));
      if(!data)return false;
      if(created){
        if(!lock()){UnmapViewOfFile(data);data=nullptr;CloseHandle(handle);handle=nullptr;return false;}
        std::memset(data,0,sizeof(T));data->version=version;data->bytes=sizeof(T);
        unlock();
      }
      return true;
    }
  };
  const wchar_t* surfaceName;
  const wchar_t* surfaceMutexName;
  const wchar_t* simulationName;
  const wchar_t* simulationMutexName;
  Mapping<watergpu::Frame> surface;
  Mapping<watersim::Shared> simulation;
  watersim::Packet packet{};
  uint32_t sequence=0,lastResetSerial=~0u;
  DWORD lastSurfaceAck=0,lastSimulationAck=0;
public:
  explicit GpuWaterBridge(const wchar_t* surfaceName=watergpu::kMappingName,
      const wchar_t* surfaceMutexName=watergpu::kMutexName,
      const wchar_t* simulationName=watersim::kMappingName,
      const wchar_t* simulationMutexName=watersim::kMutexName)
    :surfaceName(surfaceName),surfaceMutexName(surfaceMutexName),
     simulationName(simulationName),simulationMutexName(simulationMutexName){}
  watergpu::Frame frame{};
  bool surfaceReady=false,simulationReady=false;
  uint32_t flowFlags=0,forceCount=0,queueResets=0;
  std::array<watersim::FlowForce,watersim::kMaxFlowForces> forces{};

  void poll() {
    const DWORD now=GetTickCount();
    surface.open(surfaceName,surfaceMutexName,watergpu::kVersion);
    simulation.open(simulationName,simulationMutexName,watersim::kVersion);
    if(surface.data&&surface.lock()){
      const auto& s=*surface.data;
      surfaceReady=s.version==watergpu::kVersion&&s.bytes==sizeof(s)&&s.ready&&now-s.readyTick<500u;
      lastSurfaceAck=s.readyTick;surface.unlock();
    }else if(now-lastSurfaceAck>=500u){surfaceReady=false;}
    if(simulation.data&&simulation.lock()){
      const auto& s=*simulation.data;
      simulationReady=s.version==watersim::kVersion&&s.bytes==sizeof(s)&&s.ready&&now-s.readyTick<500u;
      flowFlags=simulationReady?s.flowReady:0;lastSimulationAck=s.readyTick;simulation.unlock();
    }else if(now-lastSimulationAck>=500u){simulationReady=false;flowFlags=0;}
    simulationReady=simulationReady&&surfaceReady;
  }
  bool flowReady() const {return simulationReady&&(flowFlags&watersim::kFoamFlow);}
  void deactivate() {
    surfaceReady=simulationReady=false;flowFlags=forceCount=0;
    if(surface.data&&surface.lock()){surface.data->active=0;surface.data->tick=GetTickCount();surface.unlock();}
    if(simulation.data&&simulation.lock()){simulation.data->active=0;simulation.data->tick=GetTickCount();simulation.unlock();}
  }
  void addForce(float x,float y,float vx,float vy,float radius,float length,bool boat=false) {
    if(!simulationReady||!std::isfinite(x+y+vx+vy+radius+length)||forceCount>=forces.size())return;
    // The v3 packet already reserves this float. Older runtimes ignore it.
    forces[forceCount++]={x,y,vx,vy,radius,length,boat?1.f:0.f,0.f};
  }
  template<class NativeWater> void uploadWaterMap(NativeWater nativeWater) {
    if(!simulation.data||!simulation.lock())return;
    auto& s=*simulation.data;
    if(s.version==watersim::kVersion&&s.bytes==sizeof(s)&&!s.waterMapReady){
      for(int y=0;y<128;++y)for(int x=0;x<128;++x){
        float level=0;
        s.waterMap[y*128+x]=nativeWater(-2448.f+(x+.5f)*32.f,-2048.f+(y+.5f)*32.f,level)?level:-1e20f;
      }
      s.waterMapReady=1;
    }
    simulation.unlock();
  }
  bool publish(WaveField& field,FoamField& foam,float dt,float lifetime,bool foamEnabled) {
    const DWORD now=GetTickCount();
    frame.version=watergpu::kVersion;frame.bytes=sizeof(frame);
    frame.tick=now;frame.sequence=++sequence;frame.active=1;
    if(surface.data&&surface.lock()){
      auto& s=*surface.data;
      if(s.version==watergpu::kVersion&&s.bytes==sizeof(s)){
        const uint32_t ready=s.ready,readyTick=s.readyTick;
        s=frame;s.ready=ready;s.readyTick=readyTick;
      }
      surface.unlock();
    }
    if(simulation.data&&simulation.lock()){
      auto& s=*simulation.data;
      if(s.version==watersim::kVersion&&s.bytes==sizeof(s)){
        s.active=simulationReady?1u:0u;s.tick=now;
        if(simulationReady){
          // Reset chronology explicitly if the bounded queue overflows.
          if(field.gpuResetSerial!=lastResetSerial||s.writeSequence-s.readSequence>=watersim::kQueueSize){
            if(s.writeSequence-s.readSequence>=watersim::kQueueSize)++queueResets;
            ++s.epoch;s.writeSequence=s.readSequence=0;lastResetSerial=field.gpuResetSerial;
          }
          std::memset(&packet,0,sizeof(packet));
          packet.surface=frame;
          packet.sequence=frame.sequence;packet.resetSerial=field.gpuResetSerial;
          packet.originX=frame.data[0];packet.originY=frame.data[1];packet.spacing=field.spacing;
          packet.stepSeconds=field.gpuStepSeconds;packet.steps=field.gpuSteps;
          packet.speed=field.propagationSpeed;packet.damping=field.dampingRate;
          packet.maxHeight=field.maxHeight;packet.circular=field.circular?1u:0u;
          for(uint32_t i=0;i<watergpu::kCoarseCount;++i){
            packet.mask[i][0]=field.wet[i]?1.f:0.f;packet.mask[i][1]=field.fade[i];
            packet.seed[i][0]=field.height[i];packet.seed[i][1]=field.velocity[i];
          }
          packet.impulseCount=field.gpuImpulseCount;
          std::copy_n(field.gpuImpulses.data(),packet.impulseCount,packet.impulses);
          auto& flow=packet.flow;
          flow.enabled=flowFlags&(foamEnabled?~0u:~watersim::kFoamFlow);
          flow.resetSerial=field.gpuResetSerial;flow.originX=foam.ox;flow.originY=foam.oy;
          flow.dt=std::clamp(dt,0.f,.1f);flow.lifetime=lifetime;flow.time=foam.time;
          flow.sourceCount=foam.gpuSourceCount;
          std::copy_n(foam.gpuSources.data(),flow.sourceCount,flow.sources);
          flow.forceCount=forceCount;std::copy_n(forces.data(),forceCount,flow.forces);
          // The consumer starts at readSequence, then increments toward writeSequence.
          s.packets[s.writeSequence%watersim::kQueueSize]=packet;
          ++s.writeSequence;
          field.clearGpuEvents();foam.gpuSourceCount=0;forceCount=0;
        }
      }
      simulation.unlock();
    }
    // On brief mutex contention the runtime retains its last fresh GPU frame.
    return surfaceReady;
  }
};
}

