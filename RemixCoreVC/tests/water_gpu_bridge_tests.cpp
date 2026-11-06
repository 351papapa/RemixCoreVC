#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include "waterlab/GpuWaterBridge.h"
#define CHECK(x) do {if(!(x)){std::fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
template<class T> struct View {
  HANDLE handle; T* data;
  explicit View(const wchar_t* name) {
    handle=OpenFileMappingW(FILE_MAP_ALL_ACCESS,FALSE,name);CHECK(handle);
    data=static_cast<T*>(MapViewOfFile(handle,FILE_MAP_ALL_ACCESS,0,0,sizeof(T)));CHECK(data);
  }
  ~View(){UnmapViewOfFile(data);CloseHandle(handle);}
};
int main() {
  using namespace waterlab;
  const std::wstring prefix=L"Local\\RTXVC.WaterBridgeTest."+std::to_wstring(GetCurrentProcessId());
  const auto surfaceName=prefix+L".Surface",surfaceMutex=surfaceName+L".Lock";
  const auto simulationName=prefix+L".Simulation",simulationMutex=simulationName+L".Lock";
  auto bridge=std::make_unique<GpuWaterBridge>(surfaceName.c_str(),surfaceMutex.c_str(),simulationName.c_str(),simulationMutex.c_str());
  auto field=std::make_unique<WaveField>();auto foam=std::make_unique<FoamField>();
  bridge->poll();CHECK(!bridge->surfaceReady&&!bridge->simulationReady);
  View<watergpu::Frame> surface(surfaceName.c_str());View<watersim::Shared> simulation(simulationName.c_str());
  CHECK(surface.data->version==1&&surface.data->bytes==sizeof(watergpu::Frame));
  CHECK(simulation.data->version==3&&simulation.data->bytes==sizeof(watersim::Shared));
  surface.data->ready=simulation.data->ready=1;
  surface.data->readyTick=simulation.data->readyTick=GetTickCount();
  simulation.data->flowReady=watersim::kFoamFlow|watersim::kHullWater;
  bridge->poll();CHECK(bridge->surfaceReady&&bridge->simulationReady&&bridge->flowReady());
  field->setRadius(54);field->setGpuRecording(true);
  foam->setGpuRecording(true);foam->center(10,20);
  field->impulse(54,54,.5f,2);field->advance(1.f/60);
  CHECK(field->gpuImpulseCount==1&&field->gpuSteps==2);
  CHECK(field->height[30*61+30]==0&&field->velocity[30*61+30]==0);
  foam->inject(10,20,.8f,.7f,1,2);foam->advance(1.f/60,7);
  CHECK(foam->gpuSourceCount==1&&foam->cells[64*129+64].density==0);
  bridge->frame.data[0]=123;bridge->frame.data[1]=456;bridge->frame.data[3]=1.8f;
  bridge->addForce(10,20,4,5,1,3);
  bridge->uploadWaterMap([](float x,float,float& z){z=6;return x<0;});
  CHECK(simulation.data->waterMapReady==1);
  CHECK(simulation.data->waterMap[0]==6&&simulation.data->waterMap[127]<-10000);
  CHECK(bridge->publish(*field,*foam,1.f/60,7,true));
  CHECK(surface.data->active==1&&surface.data->ready==1&&surface.data->sequence==1);
  CHECK(simulation.data->active==1&&simulation.data->writeSequence==1&&simulation.data->readSequence==0);
  const auto& p=simulation.data->packets[0];
  CHECK(p.sequence==1&&p.surface.sequence==1&&p.originX==123&&p.originY==456);
  CHECK(p.steps==2&&p.impulseCount==1&&p.impulses[0].minX==26&&p.impulses[0].maxX==34);
  CHECK(p.mask[30*61+30][0]==1&&p.mask[0][0]==0);
  CHECK(p.flow.enabled==3&&p.flow.sourceCount==1&&p.flow.forceCount==1);
  CHECK(p.flow.sources[0].amount==.7f&&p.flow.forces[0].length==3);
  CHECK(field->gpuImpulseCount==0&&field->gpuSteps==0&&foam->gpuSourceCount==0&&bridge->forceCount==0);
  bridge->publish(*field,*foam,0,7,true);
  CHECK(simulation.data->packets[1].sequence==2&&simulation.data->packets[1].impulseCount==0);
  simulation.data->readSequence=simulation.data->writeSequence;
  const uint32_t epoch=simulation.data->epoch;
  for(unsigned i=0;i<9;++i)bridge->publish(*field,*foam,0,7,true);
  CHECK(bridge->queueResets==1&&simulation.data->epoch==epoch+1);
  CHECK(simulation.data->writeSequence-simulation.data->readSequence==1);
  CHECK(simulation.data->packets[0].sequence==11);
  // GPU pending impulses must move with the domain without changing their world position.
  field->impulse(54,54,.5f,2);field->shift(1,-2);
  CHECK(field->gpuImpulseCount==1&&std::abs(field->gpuImpulses[0].x-52.2f)<.0001f);
  CHECK(field->gpuImpulses[0].minX==25&&field->gpuImpulses[0].minY==28);
  surface.data->readyTick=simulation.data->readyTick=GetTickCount()-501;
  bridge->poll();CHECK(!bridge->surfaceReady&&!bridge->simulationReady);
  field->setGpuRecording(false);field->impulse(54,54,.5f,2);field->advance(1.f/60);
  CHECK(field->height[30*61+30]!=0&&field->gpuImpulseCount==0);
  bridge->deactivate();CHECK(surface.data->active==0&&simulation.data->active==0);
  std::printf("PASS GPU IPC handshake, queue ordering/reset, event-only GPU mode, world shifts, stale fallback. ABI Frame=%zu Packet=%zu Shared=%zu\n",
    sizeof(watergpu::Frame),sizeof(watersim::Packet),sizeof(watersim::Shared));
}
