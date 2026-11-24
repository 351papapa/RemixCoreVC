#include "CoreIni.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <new>
#include "CPed.h"
#include "CCamera.h"
#include "CBoat.h"
#include "CClumpModelInfo.h"
#include "CSimpleModelInfo.h"
#include "CPools.h"
#include "CStreaming.h"
#include "CProjectileInfo.h"
#include "CBulletTraces.h"
#include "CWorld.h"
#include "CTimer.h"
#include "enums/eModelID.h"
#include "enums/eVehicleType.h"
#include <remixapi/bridge_remix_api.h>
#include "waterlab/GameLogPath.h"
#include "DiagnosticLog.h"
#include "WaveField.h"
#include "OceanWaves.h"
#include "WaterContact.h"
#include "FootWake.h"
#include "waterlab/WeaponWaterEffects.h"
#include "eWeather.h"
#include "CColPoint.h"
#include "SurfaceFoam.h"
#include "ShoreGeometry.h"
#include "GpuWaterBridge.h"
#include <remixapi/water_controls.h>

namespace waterlab {
using SceneFn = void(__cdecl*)();
SceneFn originalScene = nullptr;
SceneFn originalFarWater=nullptr,originalNearWater=nullptr;
unsigned weaponTraceHooks=0,weaponDetonationHooks=0;
bool weaponSniperHook=false,weaponProjectileHook=false;
template<class T> T& at(uintptr_t address) { return *reinterpret_cast<T*>(address); }

bool readable(const void* p, size_t bytes) {
  const uintptr_t start = reinterpret_cast<uintptr_t>(p), end = start + bytes;
  if(!p || end < start)return false;
  for(uintptr_t cursor=start;cursor<end;){
    MEMORY_BASIC_INFORMATION info{};
    if(!VirtualQuery(reinterpret_cast<void*>(cursor),&info,sizeof(info)) || info.State!=MEM_COMMIT || (info.Protect&(PAGE_NOACCESS|PAGE_GUARD)))return false;
    const uintptr_t next=reinterpret_cast<uintptr_t>(info.BaseAddress)+info.RegionSize;
    if(next<=cursor)return false;
    cursor=next;
  }
  return true;
}
CPed* player() {
  const unsigned index = at<unsigned char>(0xA10AFB);
  if (index > 1) return nullptr;
  auto p = at<CPed*>(0x94AD28 + index*0x170);
  return readable(p,sizeof(CPed)) && p->m_nType == ENTITY_TYPE_PED ? p : nullptr;
}
bool nativeWater(float x,float y,float& level) {
  if(!std::isfinite(x)||!std::isfinite(y))return false;
  const float fx=(x+2448.0f)/32.0f,fy=(y+2048.0f)/32.0f;
  if(fx<0||fx>=128||fy<0||fy>=128)return false;
  const unsigned id=at<unsigned char>(0x864C70+128*int(fx)+int(fy));
  if(id>=48)return false;
  level=at<float>(0x78D658+4*id);return std::isfinite(level);
}

// Find the first descending crossing in a wet cell, even if the muzzle and
// the endpoint are both above dry cells. Long shots advance by native 32 m
// water cell boundaries, not by repeating a physics raycast.
bool waterCrossing(const CVector& from,const CVector& to,CVector& hit) {
  const CVector delta=to-from;
  if(!std::isfinite(from.x+from.y+from.z+delta.x+delta.y+delta.z)||
     std::abs(from.x)>8192.f||std::abs(from.y)>8192.f||
     delta.z>=-.001f||std::abs(delta.x)+std::abs(delta.y)>1024.f)return false;
  struct Axis {
    int cell,step;
    float next,interval;
  };
  const auto axis=[](float start,float movement,float mapOffset) {
    const float coordinate=(start+mapOffset)/32.f;
    int cell=static_cast<int>(std::floor(coordinate));
    if(std::abs(movement)<.00001f)return Axis{cell,0,2.f,2.f};
    const int step=movement>0.f?1:-1;
    if(step<0&&coordinate==float(cell))--cell;
    const float interval=32.f/std::abs(movement);
    const float edge=float(step>0?cell+1:cell);
    return Axis{cell,step,std::abs(edge-coordinate)*interval,interval};
  };
  auto x=axis(from.x,delta.x,2448.f),y=axis(from.y,delta.y,2048.f);
  float cursor=0.f;
  for(unsigned cell=0;cell<48&&cursor<1.f;++cell){
    const float next=std::min(1.f,std::min(x.next,y.next));
    float level=0.f;
    if(nativeWater((x.cell+.5f)*32.f-2448.f,(y.cell+.5f)*32.f-2048.f,level)){
      const float t=(level-from.z)/delta.z;
      if(t>=cursor&&t<=next){
        const CVector contact(from.x+delta.x*t,from.y+delta.y*t,level);
        float contactLevel=0.f;
        if(nativeWater(contact.x,contact.y,contactLevel)&&contactLevel==level){
          hit=contact;
          return true;
        }
      }
    }
    if(x.next<=next){x.cell+=x.step;x.next+=x.interval;}
    if(y.next<=next){y.cell+=y.step;y.next+=y.interval;}
    cursor=next;
  }
  return false;
}

struct WeaponWaterContact {
  WeaponSpray spray{};
  DWORD time=0;
  bool pending=false,sprayPending=false,reboundPending=false,seen=false;
};

class WaterLab {
public:
  bool weaponEffectsActive() const {
    return weaponEffects&&enabled&&controls.enabled&&mode==2&&placed&&oceanReady&&
      !failed&&!testFreezeWater&&!testSkipWaterDraw&&snapshotMs<0&&
      !CTimer::m_UserPause&&!CTimer::m_CodePause&&at<int>(0x978810)==0;
  }
  bool weaponTrace(const CVector& from,const CVector& to,WeaponWaterEvent kind){
    if(!weaponEffectsActive())return false;
    CVector hit{};
    if(!waterCrossing(from,to,hit))return false;
    queueWeaponImpact(hit,kind,1.f);
    return true;
  }
  void weaponExplosion(const CVector& pos,float radius){
    if(!weaponEffectsActive()||!std::isfinite(pos.z)||!std::isfinite(radius)||radius<=0.f)return;
    float water=0.f;
    if(!nativeWater(pos.x,pos.y,water))return;
    const float depth=water-pos.z;
    if(depth<-1.35f||depth>7.f)return;
    const float gain=std::clamp(radius/7.f,.35f,1.f)*(1.f-std::max(depth,0.f)/8.f);
    if(gain>.08f)queueWeaponImpact(CVector(pos.x,pos.y,water),WeaponWaterEvent::Explosion,gain);
  }
  size_t collectWeaponSprays(std::array<WeaponSpray,kWeaponSprayCount>& sprays){
    if(!weaponEffectsActive())return 0;
    size_t count=0;
    const DWORD now=GetTickCount();
    for(auto it=weaponContacts.rbegin();it!=weaponContacts.rend();++it){
      if(!it->sprayPending)continue;
      it->sprayPending=false;
      if (now-it->time >= 120) continue;
      auto spray = it->spray;
      float surfaceZ = spray.z;
      float gradientX = 0.f, gradientY = 0.f;
      if (foamHeight(spray.x, spray.y, surfaceZ, gradientX, gradientY) &&
          std::isfinite(surfaceZ) && std::abs(surfaceZ - spray.z) <= 0.8f) {
        spray.z = surfaceZ;
      }
      sprays[count++] = spray;
    }
    return count;
  }
  bool sternWashSurface(float x,float y,float z,float& level) const {
    // The nozzle must be near the native water surface. This suppresses spray
    // when the boat is airborne or the stern has reached dry land.
    return boatPropWash&&enabled&&controls.enabled&&mode==2&&oceanReady&&!failed&&
      !testFreezeWater&&!testSkipWaterDraw&&snapshotMs<0&&at<int>(0x978810)==0&&
      std::isfinite(z)&&nativeWater(x,y,level)&&z>=level-.9f&&z<=level+.42f;
  }
  bool replacesNativeWater() const { return !testSkipWaterDraw&&hideNativeWater&&enabled&&controls.enabled&&(snapshotMs>=0||gpuSurfaceFrame)&&mode==2&&placed&&oceanReady&&!failed&&at<int>(0x978810)==0; }
  void prepareFrame() {
    if (!initialized) initialize();
    const bool wasActive=enabled&&controls.enabled;
    const DWORD wall = GetTickCount();
    if (wall - lastConfig > 500) { readConfig(); lastConfig = wall; }
    readControls();
    if (!replacesNativeWater()) { updateCameraMedium(false); }
    const bool active=enabled&&controls.enabled;
    if(active!=wasActive){
      placed=false;oceanReady=false;lastTime=0;ballActive=false;
      weaponContacts={};
      field.reset();const float life=footWake.lifetime;footWake={};footWake.lifetime=life;pedWaterImpact={};pedWakeTime=0;
      objectContacts.clear();vehicleContacts.clear();
      if(!active&&apiReady){
        for(auto& mesh:meshes){if(mesh)api.DestroyMesh(mesh);mesh=nullptr;}
        if(nearSea)api.DestroyMesh(nearSea);nearSea=nullptr;
        if(distantSea)api.DestroyMesh(distantSea);distantSea=nullptr;
      }
      log("New water system %s; INI=%d runtime=%u",active?"enabled":"disabled (original water/texture path)",enabled,controls.enabled);
    }
  }
  void tick() {
    const DWORD wall=GetTickCount();
    auto ped = player();
    if (!enabled || !controls.enabled || !ped || failed) { gpuBridge.deactivate(); updateCameraMedium(false); return; }
    if (testSkipWaterDraw) { gpuBridge.deactivate(); gpuSurfaceFrame=false; updateCameraMedium(false); return; }
    LARGE_INTEGER tickStart{};QueryPerformanceCounter(&tickStart);
    if (!apiReady && !initializeApi()) { gpuBridge.deactivate(); updateCameraMedium(false); return; }
    gpuBridge.poll();
    if(testBoat&&testBoat->m_fHealth<1000.0f)testBoat->m_fHealth=1000.0f;
    if(testObjectRequested){testObjectRequested=false;spawnTestObject(ped);}
    const unsigned now = at<unsigned>(0x974B2C);
    const float dt = lastTime ? std::min((now-lastTime)*0.001f,0.1f) : 0;
    lastTime = now;
    const float radius=std::isfinite(controls.simulationRadius)?std::round(std::clamp(controls.simulationRadius,16.0f,96.0f)):54.0f;
    if(mode!=2&&field.circular){field=WaveField{};placed=false;}
    if(mode==2&&(!field.circular||std::abs(field.center-radius)>0.1f)) {
      field.setRadius(radius);placed=false;
      log("Simulation radius changed: %.2f; grid spacing %.3f; fixed 61x61 grid",radius,field.spacing);
    }
    if (!placed) place(ped);
    if (!placed) return;
    if(testBoatRequested&&wall>=nextTestBoatAttempt){
      if(spawnTestBoat(ped))testBoatRequested=false;
      else nextTestBoatAttempt=wall+1000;
    }
    if (resetRequested) { place(ped); resetRequested=false; }
    if (mode != 0 && at<int>(0x978810) != 0) { gpuBridge.deactivate(); updateCameraMedium(false); return; }
    if(mode!=0)follow(ped);
    if(mode==2&&!oceanReady&&!buildOcean())return;
    const bool gpuAllowed=snapshotMs<0;
    if (gpuAllowed && (!gpuBridge.surfaceReady || !gpuBridge.simulationReady)) {
      field.setGpuRecording(true);
      surfaceFoam.field.setGpuRecording(foamEnabled);
      publishGpuSurface(0.0f);
      gpuSurfaceFrame=false;
      updateCameraMedium(false);
      return;
    }
    field.setGpuRecording(gpuAllowed&&gpuBridge.surfaceReady&&gpuBridge.simulationReady);
    surfaceFoam.field.setGpuRecording(gpuAllowed&&foamEnabled);
    if (snapshotMs >= 0) {
      gpuBridge.deactivate();gpuSurfaceFrame=false;
      if (snapshotDirty) {
        field.reset();
        if (snapshotMs > 0) {
          field.impulse(field.center,field.center,0.85f,-5);
          for (int i=0;i<snapshotMs*120/1000;++i) field.advance(WaveField::step);
        }
        snapshotDirty=false;
        log("Snapshot at %d ms",snapshotMs);
      }
      draw();
      return;
    }
    if (impulseRequested) {
      field.impulse(field.extent*0.5f,field.extent*0.5f,0.85f,-5.0f);
      impulseRequested=false; ++impactCount;
    }
    if (dt > 0) {
      elapsed += dt;
      if(testBoat&&testBoatDropHeight>1&&!testDropDone&&elapsed>3){
        testDropDone=true;testBoat->pos.z+=testBoatDropHeight;testBoat->m_vecMoveSpeed.z=0;
        reinterpret_cast<void(__thiscall*)(CMatrix*)>(0x4DF8F0)(testBoat);
        reinterpret_cast<void(__thiscall*)(CEntity*)>(0x489360)(testBoat);
        log("Delayed test vehicle drop at %.2f",testBoat->pos.z);
      }
      if(testCruise&&testBoat&&ped->m_pVehicle==testBoat&&elapsed>2&&elapsed<17){
        testBoat->m_vecMoveSpeed.x=testBoat->up.x*0.15f;
        testBoat->m_vecMoveSpeed.y=testBoat->up.y*0.15f;
      }
      if (autoDrop && elapsed >= nextDrop) {
        ballZ=3.5f;ballSpeed=0;ballActive=true;ballWasWet=false;nextDrop=elapsed+8;
        log("Test sphere released from 3.5 units above water");
      }
      if (autoImpulse && elapsed >= nextImpulse) {
        field.impulse(field.center,field.center,0.85f,-5); nextImpulse=elapsed+5; ++impactCount;
      }
      surfaceFoam.center(ped->pos.x,ped->pos.y);
      interactWorld(dt);
      footWake.advance(dt);
      interactFeet(ped,dt);
      applyWeaponImpacts();
      updateBall(dt);
      waveTime+=dt*controls.speed;
      field.propagationSpeed=controls.propagationSpeed;field.dampingRate=controls.damping;
      field.advance(dt,controls.reduceOffscreen&&!inExpandedView()?1.0f/30.0f:1.0f/120.0f);
      // Runtime contact-noise pass owns shoreline foam (including USD geometry).
      surfaceFoam.advance(dt);
    }
    if(testFreezeWater){waveTime=0;field.reset();const float life=footWake.lifetime;footWake={};footWake.lifetime=life;}
    gpuSurfaceFrame=publishGpuSurface(dt);
    draw();
    updateCameraMedium(replacesNativeWater());
    drawCaustics(dt);
    LARGE_INTEGER tickEnd{};QueryPerformanceCounter(&tickEnd);
    const double cpuMs=1000.0*double(tickEnd.QuadPart-tickStart.QuadPart)/double(performanceFrequency.QuadPart);
    cpuTotalMs+=cpuMs;cpuMaxMs=std::max(cpuMaxMs,cpuMs);++cpuSamples;
    if (wall - lastLog > 2000) {
      float lo=0,hi=0; for(float h:field.height){lo=std::min(lo,h);hi=std::max(hi,h);}
      log("frame=%u mode=%d origin=%.3f,%.3f,%.3f player=%.3f,%.3f,%.3f height=%.4f..%.4f impulses=%u draws=%u status=%d foam=%u",
        now,mode,originX,originY,baseZ,ped->pos.x,ped->pos.y,ped->pos.z,lo,hi,impactCount,drawCount,lastStatus,surfaceFoam.alive);
      log("Foam: shore=%u wake=%u alive=%u contact=%u objectContact=%u",surfaceFoam.shoreCount,surfaceFoam.wakeCount,surfaceFoam.alive,surfaceFoam.contactCount,objectFoamContacts);
      log("Contact pools objects=%u vehicles=%u sampled=%u lastObjectBottom=%.3f feet=%u footRadius=%.3f footStrength=%.3f soleOffset=%.3f",unsigned(objectContacts.size()),unsigned(vehicleContacts.size()),objectsSampled,lastObjectBottom,footImpactCount,footRadius,footStrength,footSoleOffset);
      if(weaponImpactCounts[0]||weaponImpactCounts[1]||weaponImpactCounts[2]){
        log("Weapon water impacts: bullets=%u entries=%u explosions=%u",
            weaponImpactCounts[0],weaponImpactCounts[1],weaponImpactCounts[2]);
        weaponImpactCounts={};
      }
      float surfaceLo=0,surfaceHi=0;for(const auto& p:surfacePositions){surfaceLo=std::min(surfaceLo,p.z);surfaceHi=std::max(surfaceHi,p.z);}
      log("Water controls live=%d amplitude=%.2f wavelength=%.2f interaction=%.2f radius=%.2f surface=%.3f..%.3f solverHz=%d",sharedControls&&GetTickCount()-controls.tick<2000,controls.amplitude,controls.wavelength,controls.interactionStrength,controls.interactionRadius,surfaceLo,surfaceHi,controls.reduceOffscreen&&!inExpandedView()?30:120);
      log("WaterLab CPU including API submission: average=%.3f ms max=%.3f ms samples=%u",cpuTotalMs/std::max(cpuSamples,1u),cpuMaxMs,cpuSamples);
      log("GPU bridge: surface=%d solver=%d flow=%d frame=%u queueResets=%u; CPU records events only while solver active",gpuSurfaceFrame,field.gpuRecording,surfaceFoam.field.gpuRecording,gpuBridge.frame.sequence,gpuBridge.queueResets);
      log("Simulation domain: radius=%.1f spacing=%.3f circular=%d footPatchSpacing=%.3f",field.center,field.spacing,field.circular,fineSpacing());
      log("Caustics: factor=%.3f level=%d sheet=%d weather=%d hour=%u:%02u",causticFactor(),causticLevel,causticMesh?1:0,int(gameWeather()),unsigned(gameHour()),unsigned(gameMinute()));
      cpuTotalMs=0;cpuMaxMs=0;cpuSamples=0;
      lastLog=wall;
    }
  }
private:
  bool weaponEffects=true;
  bool boatPropWash=true;
  std::array<WeaponWaterContact,kWeaponSprayCount> weaponContacts{};
  std::array<unsigned,3> weaponImpactCounts{};

  void queueWeaponImpact(const CVector& hit,WeaponWaterEvent kind,float gain){
    const auto* camera=TheCamera.m_pRwCamera;
    auto* frame=camera?RwCameraGetFrame(camera):nullptr;
    if(!frame)return;
    const auto& view=*RwFrameGetLTM(frame);
    const float x=hit.x-view.pos.x,y=hit.y-view.pos.y,z=hit.z-view.pos.z;
    const float maxDistance=kind==WeaponWaterEvent::Explosion?70.f:45.f;
    if(x*x+y*y+z*z>maxDistance*maxDistance)return;
    const float depth=x*view.at.x+y*view.at.y+z*view.at.z;
    const float margin=kind==WeaponWaterEvent::Explosion?11.f:3.f;
    if(depth<-margin||
       std::abs(x*view.right.x+y*view.right.y+z*view.right.z)>std::max(depth,0.f)*camera->viewWindow.x+margin||
       std::abs(x*view.up.x+y*view.up.y+z*view.up.z)>std::max(depth,0.f)*camera->viewWindow.y+margin)return;

    constexpr size_t slotEnd[]={0,6,9,kWeaponSprayCount};
    const size_t group=static_cast<size_t>(kind);
    const DWORD now=GetTickCount();
    const DWORD interval=kind==WeaponWaterEvent::Explosion?340:175;
    const float mergeDistance=kind==WeaponWaterEvent::Bullet?.65f:.22f;
    WeaponWaterContact* available=nullptr;
    for(size_t i=slotEnd[group];i<slotEnd[group+1];++i){
      auto& entry=weaponContacts[i];
      if(!entry.seen||now-entry.time>=interval){
        if(!available)available=&entry;
        continue;
      }
      const float dx=hit.x-entry.spray.x,dy=hit.y-entry.spray.y,dz=hit.z-entry.spray.z;
      if(dx*dx+dy*dy+dz*dz<mergeDistance*mergeDistance)return;
    }
    if(available){
      const auto slot=static_cast<uint8_t>(available-weaponContacts.data());
      *available={{hit.x,hit.y,hit.z,gain,kind,slot},now,true,false,false,true};
    }
  }

  void applyWeaponImpacts(){
    if(!weaponEffectsActive())return;
    const DWORD now=GetTickCount();
    const float master=std::clamp(controls.interactionStrength,0.f,1.f);
    for(auto it=weaponContacts.rbegin();it!=weaponContacts.rend();++it){
      if(!it->pending&&!it->reboundPending)continue;
      const auto& spray=it->spray;
      const DWORD age=now-it->time;
      const float x=spray.x-originX,y=spray.y-originY;
      const bool inField=x>0&&y>0&&x<field.extent&&y<field.extent;
      if(it->reboundPending&&age>=145){
        it->reboundPending=false;
        if(age<300&&inField&&master>0.f){
          field.impulse(x,y,1.4f+1.9f*spray.gain,(1.2f+3.2f*spray.gain)*master);
        }
      }
      if(!it->pending)continue;
      it->pending=false;
      if(age>=120)continue;
      const bool blast=spray.kind==WeaponWaterEvent::Explosion;
      if(blast){
        // The wet grid can reach under a dock or shoreline terrain. Reject a
        // solid surface between the explosion's spray and the water plane.
        CColPoint point{};
        CEntity* entity=nullptr;
        if(CWorld::ProcessVerticalLine(CVector(spray.x,spray.y,spray.z+1.1f),spray.z-.06f,
             point,entity,true,false,false,true,true,false,nullptr))continue;
      }
      it->sprayPending=true;
      ++weaponImpactCounts[static_cast<size_t>(spray.kind)];
      if(master<=0.f)continue;
      const float nearStart=fineStart(),nearEnd=nearStart+90*fineSpacing();
      if(blast&&inField){
        // Give the depression time to spread before the water rises back.
        field.impulse(x,y,2.3f+3.2f*spray.gain,-(2.2f+5.6f*spray.gain)*master);
        it->reboundPending=true;
        emitFoam(x,y,0,0,spray.gain);
        ++impactCount;
      }
      if(x<nearStart||y<nearStart||x>nearEnd||y>nearEnd)continue;
      // Weapon rings may use an idle analytic splash slot. Pedestrian and
      // object splashes still own their existing overwrite and lifetime rules.
      for(auto& ring:footWake.splashes){
        if(ring.age<2.f&&ring.gain>0.f)continue;
        const float gain=blast?1.8f:spray.kind==WeaponWaterEvent::Projectile?.49f:.23f;
        ring={spray.x,spray.y,0.f,gain*spray.gain*master};
        break;
      }
    }
  }

  WaveField field;
  GpuWaterBridge gpuBridge;
  bool gpuSurfaceFrame=false;
  FootWake footWake;
  PedWaterImpact pedWaterImpact;
  float pedWakeTime=0,pedBottomOffset=-1,pedImpactStrength=1;
  int pedBoundsModel=-1;
  unsigned pedSplashCount=0;
  // Foot-wake diagnostics. Logging only; it never changes the emission decision.
  // footBlock bit 1=in vehicle, 2=no clump, 4=not shallow, 8=prev invalid,
  // 16=distance jump, 32=too slow, 64=too fast.
  unsigned footBlock=0,footBlockPrev=0;
  DWORD lastFootDiag=0;
  int diagVeh=0,diagRiding=0,diagClump=0,diagShallow=0,diagPrevValid=0;
  float footDist=0,footSpeed=0,footDt=0;
  void* diagVehPtr=nullptr;float diagVehDist=-1;int diagVehType=-1;
  int diagFoot[2]={-1,-1};      // -1 not reached, 0 frame unreadable, 1 non-finite,
  float diagDepth[2]={0,0};     // 2 no native water, 3 depth out of range, 4 shallow
  // Keep the existing 91x91 GPU patch while extending resolved ocean crests around the player.
  static constexpr int coarseTilesPerSide=4, fineTilesPerSide=6;
  static constexpr int coarseTileCount=coarseTilesPerSide*coarseTilesPerSide;
  static constexpr int fineTileCount=fineTilesPerSide*fineTilesPerSide;
  static constexpr int tileCount=coarseTileCount+fineTileCount;
  static constexpr int fineCellsPerSide=15*fineTilesPerSide;
  static constexpr int finePointsPerSide=fineCellsPerSide+1;
  static constexpr float fineHalfExtent=16.0f;
  // Coarse cells spanned by half the patch; rounded up so the patch always ends
  // on a coarse cell boundary; keep an outer coarse ring even at the smallest radius.
  int fineHalfCells() const {
    int half=std::clamp(int(std::floor(fineHalfExtent/field.spacing)),1,15);
    // Every coarse edge vertex must also exist on the fine boundary to avoid T-junction cracks.
    while(fineCellsPerSide%(2*half)!=0)--half;
    return half;
  }
  float fineStart() const { return (30-fineHalfCells())*field.spacing; }
  float fineSpacing() const { return 2.0f*fineHalfCells()*field.spacing/fineCellsPerSide; }
  std::array<bool,WaveField::size*WaveField::size> nativeMask{};
  std::array<bool,fineCellsPerSide*fineCellsPerSide> fineMask{};
  std::array<float,finePointsPerSide*finePointsPerSide> wakeGrid{};
  remixapi::water::Controls controls{};
  HANDLE controlMapping=nullptr,controlMutex=nullptr;
  const remixapi::water::Controls* sharedControls=nullptr;
  float waveTime=0;
  LARGE_INTEGER performanceFrequency{};
  double cpuTotalMs=0,cpuMaxMs=0;
  unsigned cpuSamples=0;
  std::array<WaveOffset,WaveField::size*WaveField::size> surfacePositions{};
  void readControls() {
    if(!controlMutex)controlMutex=OpenMutexW(SYNCHRONIZE|MUTEX_MODIFY_STATE,FALSE,remixapi::water::kMutexName);
    if(!controlMapping)controlMapping=OpenFileMappingW(FILE_MAP_READ,FALSE,remixapi::water::kMappingName);
    if(controlMapping&&!sharedControls)sharedControls=static_cast<const remixapi::water::Controls*>(MapViewOfFile(controlMapping,FILE_MAP_READ,0,0,sizeof(controls)));
    if(!sharedControls||!controlMutex){controls.enabled=0;return;}
    const DWORD wait=WaitForSingleObject(controlMutex,0);
    if(wait!=WAIT_OBJECT_0&&wait!=WAIT_ABANDONED)return;
    if(sharedControls->version==remixapi::water::kVersion&&sharedControls->bytes==sizeof(controls)&&GetTickCount()-sharedControls->tick<2000)controls=*sharedControls;
    ReleaseMutex(controlMutex);
    if(GetTickCount()-controls.tick>=2000)controls.enabled=0;
  }
  bool inExpandedView() const {
    if(!controls.cameraValid || GetTickCount()-controls.tick>2000)return true;
    const auto& m=controls.worldToClip;
    // Conservative five-plane rejection; retain a generous margin for camera turns.
    bool left=true,right=true,top=true,bottom=true,behind=true;
    for(int i=0;i<8;++i){
      const float x=originX+((i&1)?field.extent:0),y=originY+((i&2)?field.extent:0),z=baseZ+((i&4)?5:-5);
      const float cx=m[0]*x+m[4]*y+m[8]*z+m[12],cy=m[1]*x+m[5]*y+m[9]*z+m[13],w=m[3]*x+m[7]*y+m[11]*z+m[15];
      left&=cx<-1.4f*w;right&=cx>1.4f*w;bottom&=cy<-1.4f*w;top&=cy>1.4f*w;behind&=w<=0;
    }
    return !(left||right||top||bottom||behind);
  }
  void disturb(float x,float y,float radius,float strength) {
    field.impulse(x,y,radius*controls.interactionRadius,strength*controls.interactionStrength);
  }
  remixapi_Interface api{};
  remixapi_MaterialHandle material{};
  remixapi_MaterialHandle cameraMediumMaterial{};
  bool cameraInWater = false;
  bool cameraMediumInitialized = false;
  remixapi_MaterialHandle ballMaterial{};
  remixapi_MeshHandle ballMesh{};
  SurfaceFoam surfaceFoam;
  std::wstring foamTexturePath;
  unsigned objectFoamContacts=0;
  float testBoatDropHeight=.5f;
  bool vehicleFoam=true,testFreezeWater=false,testSkipWaterDraw=false;
  struct Contact {float x=0,y=0,bottom=0,cooldown=0;bool valid=false,nativeWet=false;unsigned generation=0;};
  struct BodyContact {
    Contact point{};
    RwV3d center{},half{};
    bool boundsValid=false;
    unsigned generation=0;
    int model=-1;
    float x=0,y=0,wakeTime=0,foamTime=0,submergedTime=0,contactTime=0,contactFade=0;
    bool valid=false;
  };
  std::vector<BodyContact> objectContacts,vehicleContacts;
  std::array<Contact,2> footContacts{};
  std::array<FootRipple,2> footRipples{};
  float footRadius=.16f,footStrength=.3f,footSoleOffset=.1f;
  unsigned objectImpactCount=0,footImpactCount=0;
  unsigned objectsSampled=0;
  float lastObjectBottom=0;

  remixapi_MeshHandle distantSea{},nearSea{};
  bool oceanReady=false;
  int seaBlockX=-1000,seaBlockY=-1000;
  uint64_t seaGeneration=0;
  std::array<remixapi_MeshHandle,tileCount> meshes{};
  std::array<std::vector<uint32_t>,tileCount> meshTopology{};
  float meshSpacing=-1,meshFineStart=-1;
  uint64_t nearSeaContentHash=0,farSeaContentHash=0;
  std::vector<remixapi_HardcodedVertex> seaVertices;
  std::vector<uint32_t> seaIndices;
  bool seaBuffersReady=false,seaRetryPending=false;
  DWORD seaFailureTime=0;
  std::array<remixapi_Transform,256> bones{};
  // Caustics: a scrolling emissive sheet a little under the water plane.
  //
  // Land sits above sea level, so the sheet hides itself under terrain and
  // needs no water clipping at all. That also means it can stay world-locked
  // and be animated by translating the instance, instead of rebuilding UVs
  // every frame - WaterLab bakes texcoords from vertex position, so moving the
  // instance *is* a texture scroll.
  static constexpr float kCausticTile=8.0f;       // world units per tile repeat
  float causticDrop=0.65f;
  float causticIntensity=0.18f;
  bool causticsEnabled=true;
  static constexpr float kCausticSpan=5000.0f;    // covers the whole Vice City map
  static constexpr unsigned long long kCausticMaterialHash=0x574154434D415431ull;
  static constexpr unsigned long long kCausticMeshHash=0x574154434D455348ull;
  remixapi_MaterialHandle causticMaterial=nullptr;
  remixapi_MeshHandle causticMesh=nullptr;
  std::wstring causticDdsPath;
  int causticLevel=-1;          // brightness bucket currently baked into the material
  bool causticInit=false;       // texture uploaded; deferred until baseZ is known
  float causticBaseZ=0;         // water plane the sheet was built under
  float causticPhase[2][2]{};
  char iniPath[MAX_PATH]{}, logPath[MAX_PATH]{};
  bool initialized=false,apiReady=false,failed=false,placed=false;
  bool enabled=false,autoImpulse=false,resetRequested=false,impulseRequested=false;
  int mode=0,resetSerial=-1,impulseSerial=-1,lastStatus=0;
  int snapshotMs=-1;
  unsigned meshGeneration=0,shiftCount=0;
  int testBoatSerial=0;
  bool testBoatRequested=false,testDropDone=false;
  bool debugBoatSpawnIssued=false;
  DWORD nextTestBoatAttempt=0;
  bool testObjectRequested=false;
  int testObjectSerial=0;
  bool testCruise=false;
  bool foamEnabled=false;
  bool hideNativeWater=true;
  CVehicle* testBoat=nullptr;
  bool snapshotDirty=true;
  bool autoDrop=false,ballActive=false,ballWasWet=false;
  float ballX=field.center,ballY=field.center,ballZ=3.5f,ballSpeed=0,nextDrop=1;
  DWORD lastConfig=0,lastLog=0,lastApiAttempt=0;
  unsigned lastTime=0,impactCount=0,drawCount=0;
  float originX=0,originY=0,baseZ=0,elapsed=0,nextImpulse=1;
  struct CoverageKey {
    float x=0.f,y=0.f,spacing=0.f,fineBase=0.f,fineStep=0.f;
    int mode=-1;
    bool operator==(const CoverageKey&) const=default;
  };
  CoverageKey coverageKey{};
  std::array<uint8_t,128*128> coverageCells{};
  std::array<float,48> coverageLevels{};





  void log(const char* format,...) {
    if (!WaterLabLogEnabled() || !logPath[0]) return;
    static DiagnosticLog output(logPath);
    char prefix[32];
    std::snprintf(prefix, sizeof(prefix), "[%lu] ", GetTickCount());
    va_list args;
    va_start(args, format);
    output.appendV(format, args, prefix, true);
    va_end(args);
  }
  void initialize() {
    QueryPerformanceFrequency(&performanceFrequency);
    GetModuleFileNameA(nullptr,iniPath,MAX_PATH);
    char* slash=std::strrchr(iniPath,'\\'); if(slash)slash[1]=0;
    strcpy_s(logPath,GameLogPath("WaterLab.log"));
    strcat_s(iniPath,"WaterLab.ini"); initialized=true;
    readConfig(); log("WaterLab GPU bridge surface-v1/simulation-v3; Runtime master switch, original water fallback, five-second pedestrian wake; native buoyancy unchanged.");
    log("Weapon water hooks: traces=%u/6 sniper=%d projectile=%d detonations=%u/2",
        weaponTraceHooks,weaponSniperHook,weaponProjectileHook,weaponDetonationHooks);
  }
  void readConfig() {
    const bool wasEnabled=enabled;
    enabled=coreini::readIntA("WaterLab","Enabled",0,iniPath)!=0;
    const bool nextWeaponEffects=coreini::readIntA("WaterLab","WeaponWaterEffects",1,iniPath)!=0;
    if(weaponEffects!=nextWeaponEffects)weaponContacts={};
    weaponEffects=nextWeaponEffects;
    boatPropWash=coreini::readIntA("WaterLab","BoatPropWash",1,iniPath)!=0;
    const int newMode=coreini::readIntA("WaterLab","Mode",0,iniPath);
    if(newMode!=mode || (enabled&&!wasEnabled)) { placed=false;lastTime=0;oceanReady=false; }
    mode=std::clamp(newMode,0,2);
    testCruise=coreini::readIntA("WaterLab","TestCruise",0,iniPath)!=0;
    const bool hadFoam=foamEnabled;
    foamEnabled=coreini::readIntA("WaterLab","Foam",1,iniPath)!=0;
    if(hadFoam&&!foamEnabled)surfaceFoam.clear();
    surfaceFoam.enabled=foamEnabled;
    testFreezeWater=coreini::readIntA("WaterLab","TestFreezeWater",0,iniPath)!=0;
    testSkipWaterDraw=coreini::readIntA("WaterLab","TestSkipWaterDraw",0,iniPath)!=0;
    vehicleFoam=coreini::readIntA("WaterLab","VehicleFoam",1,iniPath)!=0;
    hideNativeWater=coreini::readIntA("WaterLab","HideNativeWater",1,iniPath)!=0;
    char heightLimit[64]{};
    coreini::readStringA("WaterLab","MaxInteractionHeight","0.75",heightLimit,sizeof(heightLimit),iniPath);
    char* heightEnd=nullptr;
    const float parsedHeight=std::strtof(heightLimit,&heightEnd);
    field.maxHeight=heightEnd!=heightLimit&&std::isfinite(parsedHeight)?std::clamp(parsedHeight,0.05f,3.0f):0.75f;
    auto readFloat=[&](const char* key,float fallback,float low,float high){
      char value[64]{};coreini::readStringA("WaterLab",key,"",value,sizeof(value),iniPath);
      char* end=nullptr;const float parsed=std::strtof(value,&end);
      return end!=value&&std::isfinite(parsed)?std::clamp(parsed,low,high):fallback;
    };
    testBoatDropHeight=readFloat("TestBoatDropHeight",.5f,.5f,8.0f);
    surfaceFoam.lifetime=readFloat("FoamLifetime",7.0f,2.0f,12.0f);
    footRadius=readFloat("FootRadius",.16f,.08f,.3f);
    const float nextCausticDrop=readFloat("CausticDrop",.65f,.05f,10.0f);
    const float nextCausticIntensity=readFloat("CausticIntensity",.18f,0.0f,2.0f);
    if(nextCausticDrop!=causticDrop||nextCausticIntensity!=causticIntensity)causticLevel=-1;
    causticDrop=nextCausticDrop;causticIntensity=nextCausticIntensity;
    causticsEnabled=coreini::readIntA("WaterLab","Caustics",1,iniPath)!=0;
    footStrength=readFloat("FootStrength",.3f,0.0f,1.0f);
    footSoleOffset=readFloat("FootSoleOffset",.1f,0.0f,.2f);
    pedImpactStrength=readFloat("PedImpactStrength",1.0f,0.0f,2.0f);
    footWake.lifetime=readFloat("FootWakeLifetime",5.0f,2.0f,8.0f);
    const int boatSerial=coreini::readIntA("WaterLab","TestBoatSerial",0,iniPath);
    if(boatSerial!=testBoatSerial){testBoatSerial=boatSerial;if(boatSerial>0)testBoatRequested=true;debugBoatSpawnIssued=false;}
    const int objectSerial=coreini::readIntA("WaterLab","TestObjectSerial",0,iniPath);
    if(objectSerial!=testObjectSerial){testObjectSerial=objectSerial;if(objectSerial>0)testObjectRequested=true;}
    autoImpulse=coreini::readIntA("WaterLab","AutoImpulse",0,iniPath)!=0;
    autoDrop=coreini::readIntA("WaterLab","AutoDrop",0,iniPath)!=0;
    const int newSnapshot=std::clamp(static_cast<int>(coreini::readIntA("WaterLab","SnapshotMs",-1,iniPath)),-1,15000);
    if(newSnapshot!=snapshotMs){snapshotMs=newSnapshot;snapshotDirty=true;field.reset();}
    int serial=coreini::readIntA("WaterLab","ResetSerial",0,iniPath);
    if(serial!=resetSerial){resetRequested=true;resetSerial=serial;}
    serial=coreini::readIntA("WaterLab","ImpulseSerial",0,iniPath);
    if(serial!=impulseSerial){if(impulseSerial>=0)impulseRequested=true;impulseSerial=serial;}
  }
  bool initializeApi() {
    const DWORD wall=GetTickCount(); if(wall-lastApiAttempt<2000)return false;lastApiAttempt=wall;
    lastStatus=remixapi::bridge_initRemixApi(&api);
    if(lastStatus!=REMIXAPI_ERROR_CODE_SUCCESS){log("API init failed: %d",lastStatus);return false;}
    if(!api.CreateMaterial||!api.DestroyMaterial||!api.CreateMesh||!api.DestroyMesh||!api.DrawInstance){failed=true;log("Required API entry missing");return false;}
    remixapi_MaterialInfoTranslucentEXT water{};
    water.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_TRANSLUCENT_EXT;
    // Preserve the authored sea material (mat_598AB9796945B09E).
    water.refractiveIndex=1.5f;
    water.transmittanceColor={0.51138175f,0.8944833f,0.98841697f};
    water.transmittanceMeasurementDistance=7.5f;
    water.thinWallThickness_hasvalue=0;water.thinWallThickness_value=0;
    remixapi_MaterialInfo info{};
    info.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;info.pNext=&water;info.hash=0x57415445524C4142ull;
    info.spriteSheetRow=1;info.spriteSheetCol=1;
    lastStatus=api.CreateMaterial(&info,&material);
    if(lastStatus!=REMIXAPI_ERROR_CODE_SUCCESS){failed=true;log("Material failed: %d",lastStatus);return false;}
    if (api.SetCameraMediumMaterial) {
      // The existing underwater pass owns absorption and scattering.
      water.transmittanceColor = {1.0f, 1.0f, 1.0f};
      info.hash = 0x574154455243414Dull;
      lastStatus = api.CreateMaterial(&info, &cameraMediumMaterial);
      if (lastStatus != REMIXAPI_ERROR_CODE_SUCCESS) { return false; }
      log("Camera medium bridge available; separate non-absorbing water medium created");
    } else {
      log("Runtime lacks SetCameraMediumMaterial; camera medium unavailable");
    }
    if(!createWaterMeshes())return false;
    if (!createBall()||!createFoam()) { failed=true;return false; }
    apiReady=true;log("API initialized. Water and test sphere meshes created successfully.");return true;
  }
  bool readCameraPosition(CVector& position) const {
    if (controls.cameraValid && GetTickCount() - controls.tick < 500) {
      // The perspective center satisfies clip x = y = w = 0, including Remix free camera.
      const int rows[3] = {0, 1, 3};
      double equations[3][4];
      for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) { equations[r][c] = controls.worldToClip[c * 4 + rows[r]]; }
        equations[r][3] = -controls.worldToClip[12 + rows[r]];
      }
      bool valid = true;
      for (int c = 0; c < 3; ++c) {
        int pivot = c;
        for (int r = c + 1; r < 3; ++r) {
          if (std::abs(equations[r][c]) > std::abs(equations[pivot][c])) { pivot = r; }
        }
        if (std::abs(equations[pivot][c]) < 1e-12) { valid = false; break; }
        for (int k = c; k < 4; ++k) { std::swap(equations[c][k], equations[pivot][k]); }
        const double divisor = equations[c][c];
        for (int k = c; k < 4; ++k) { equations[c][k] /= divisor; }
        for (int r = 0; r < 3; ++r) {
          if (r == c) { continue; }
          const double factor = equations[r][c];
          for (int k = c; k < 4; ++k) { equations[r][k] -= factor * equations[c][k]; }
        }
      }
      if (valid) {
        position = CVector(float(equations[0][3]), float(equations[1][3]), float(equations[2][3]));
        if (std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z)) { return true; }
      }
    }
    const auto* camera = TheCamera.m_pRwCamera;
    const auto* frame = camera ? RwCameraGetFrame(camera) : nullptr;
    if (!readable(frame, sizeof(RwFrame))) { return false; }
    position = CVector(frame->ltm.pos.x, frame->ltm.pos.y, frame->ltm.pos.z);
    return true;
  }
  void updateCameraMedium(bool active) {
    if (!apiReady || !api.SetCameraMediumMaterial || !cameraMediumMaterial) { return; }
    bool submerged = false;
    float depth = 0.0f;
    if (active) {
      CVector position;
      if (readCameraPosition(position)) {
        float level;
        if (std::isfinite(position.z) && nativeWater(position.x, position.y, level)) {
          depth = level - position.z;
          submerged = depth > (cameraInWater ? -0.03f : 0.03f);
        }
      }
    }
    if (cameraMediumInitialized && submerged == cameraInWater) { return; }
    remixapi_CameraMediumInfo info {};
    info.sType = REMIXAPI_STRUCT_TYPE_CAMERA_MEDIUM_INFO;
    info.medium = submerged ? cameraMediumMaterial : nullptr;
    const auto result = api.SetCameraMediumMaterial(&info);
    if (result == REMIXAPI_ERROR_CODE_SUCCESS) {
      cameraInWater = submerged;
      cameraMediumInitialized = true;
      log("Camera medium: %s depth=%.3f", submerged ? "water" : "air", depth);
    } else {
      log("Camera medium update failed: %d", result);
    }
  }
  bool createWaterMeshes() {
    std::array<remixapi_HardcodedVertex,256> vertices{};
    std::array<float,256> weights{};weights.fill(1.0f);
    std::array<uint32_t,256> boneIndices{};
    std::array<uint32_t,15*15*6> triangles{};
    const bool sameLayout=meshSpacing==field.spacing&&meshFineStart==fineStart();
    meshSpacing=field.spacing;meshFineStart=fineStart();
    ++meshGeneration;
    for(int tile=0;tile<tileCount;++tile){
      const bool fine=tile>=coarseTileCount;
      const int local=fine?tile-coarseTileCount:tile;
      const int tx=fine?local%fineTilesPerSide:local%coarseTilesPerSide;
      const int ty=fine?local/fineTilesPerSide:local/coarseTilesPerSide;
      const float step=fine?fineSpacing():field.spacing,start=fine?fineStart():0;
      int k=0;
      for(int y=0;y<15;++y)for(int x=0;x<15;++x){
        const int gx=x+tx*15,gy=y+ty*15,h=fineHalfCells();
        if(!fine&&gx>=30-h&&gx<30+h&&gy>=30-h&&gy<30+h)continue;
        float level;
        if(mode!=0&&placed&&!nativeWater(originX+start+(gx+.5f)*step,originY+start+(gy+.5f)*step,level))continue;
        uint32_t a=y*16+x,b=a+1,c=a+16,d=c+1;
        triangles[k++]=a;triangles[k++]=b;triangles[k++]=d;
        triangles[k++]=a;triangles[k++]=d;triangles[k++]=c;
      }
      if(sameLayout&&meshes[tile]&&meshTopology[tile].size()==size_t(k)&&std::equal(meshTopology[tile].begin(),meshTopology[tile].end(),triangles.begin()))continue;
      meshTopology[tile].assign(triangles.begin(),triangles.begin()+k);
      if(meshes[tile]){api.DestroyMesh(meshes[tile]);meshes[tile]=nullptr;}
      if(k==0)continue;
      for(int y=0;y<16;++y)for(int x=0;x<16;++x){
        const int j=y*16+x; auto& v=vertices[j];
        v.position[0]=start+(x+tx*15)*step;
        v.position[1]=start+(y+ty*15)*step;
        v.normal[2]=1;v.texcoord[0]=v.position[0];v.texcoord[1]=v.position[1];v.color=0xFFFFFFFF;boneIndices[j]=j;
      }
      remixapi_MeshInfoSurfaceTriangles surface{};
      surface.vertices_values=vertices.data();surface.vertices_count=vertices.size();
      surface.indices_values=triangles.data();surface.indices_count=k;surface.material=material;
      surface.skinning_hasvalue=1;surface.skinning_value.bonesPerVertex=1;
      surface.skinning_value.blendWeights_values=weights.data();surface.skinning_value.blendWeights_count=weights.size();
      surface.skinning_value.blendIndices_values=boneIndices.data();surface.skinning_value.blendIndices_count=boneIndices.size();
      remixapi_MeshInfo mesh{};mesh.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO;mesh.hash=0x5741544500000100ull+meshGeneration*64ull+tile;
      mesh.surfaces_count=1;mesh.surfaces_values=&surface;
      lastStatus=api.CreateMesh(&mesh,&meshes[tile]);
      if(lastStatus!=REMIXAPI_ERROR_CODE_SUCCESS){failed=true;log("Mesh %d failed: %d",tile,lastStatus);return false;}
    }
    return true;
  }
  bool createBall() {
    remixapi_MaterialInfoOpaqueEXT opaque{};opaque.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
    // API sync 2026-10-19: the runtime now reads these (caller reports 0.1000.1).
    // Old callers fell back to 1/1/1 in the runtime, so keep that behaviour explicit.
    opaque.enableDlssControlMask = 1;
    opaque.dlssControlMaskIntensity = 1.0f;
    opaque.dlssControlMaskToneStrength = 1.0f;
    opaque.dlssControlMaskStructuralStrength = 1.0f;
    opaque.albedoConstant={0.9f,0.2f,0.025f};opaque.opacityConstant=1;opaque.roughnessConstant=0.24f;
    opaque.alphaTestType=7; // Always pass, matching the Remix API wrapper default.
    remixapi_MaterialInfo info{};info.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;info.pNext=&opaque;info.hash=0x574154455242414Cull;
    info.spriteSheetCol=1;info.spriteSheetRow=1;
    info.emissiveIntensity=2;info.emissiveColorConstant={0.9f,0.2f,0.025f};
    lastStatus=api.CreateMaterial(&info,&ballMaterial);
    if(lastStatus!=REMIXAPI_ERROR_CODE_SUCCESS){log("Sphere material failed %d",lastStatus);return false;}
    std::vector<remixapi_HardcodedVertex> vertices(17*25);
    std::vector<uint32_t> indices;
    for(int y=0;y<=16;++y)for(int x=0;x<=24;++x){
      const float theta=y*3.14159265359f/16,phi=x*6.28318530718f/24;
      auto& v=vertices[y*25+x];v.normal[0]=std::sin(theta)*std::cos(phi);v.normal[1]=std::sin(theta)*std::sin(phi);v.normal[2]=std::cos(theta);
      for(int i=0;i<3;++i)v.position[i]=v.normal[i]*0.45f;
      v.texcoord[0]=x/24.0f;v.texcoord[1]=y/16.0f;v.color=0xFFFFFFFF;
      if(x<24&&y<16){const uint32_t a=y*25+x,b=a+1,c=a+25,d=c+1;indices.insert(indices.end(),{a,c,b,b,c,d});}
    }
    remixapi_MeshInfoSurfaceTriangles surface{};
    surface.vertices_values=vertices.data();surface.vertices_count=vertices.size();surface.indices_values=indices.data();surface.indices_count=indices.size();surface.material=ballMaterial;
    remixapi_MeshInfo mesh{};mesh.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO;mesh.hash=0x574154455242414Cull;mesh.surfaces_count=1;mesh.surfaces_values=&surface;
    lastStatus=api.CreateMesh(&mesh,&ballMesh);if(lastStatus!=REMIXAPI_ERROR_CODE_SUCCESS)log("Sphere mesh failed %d",lastStatus);
    return lastStatus==REMIXAPI_ERROR_CODE_SUCCESS;
  }
  bool createFoam() {
    wchar_t path[MAX_PATH]{};GetModuleFileNameW(nullptr,path,MAX_PATH);
    wchar_t* slash=std::wcsrchr(path,L'\\');if(slash)slash[1]=0;
    const std::wstring root=std::wstring(path)+L"VCRTXRemix";
    if(!CreateDirectoryW(root.c_str(),nullptr)&&GetLastError()!=ERROR_ALREADY_EXISTS)return false;
    const std::wstring textures=root+L"\\Textures";
    if(!CreateDirectoryW(textures.c_str(),nullptr)&&GetLastError()!=ERROR_ALREADY_EXISTS)return false;
    foamTexturePath=textures+L"\\wake_foam_color_v2.dds";
    const std::wstring normalTexturePath=textures+L"\\wake_foam_normal_v2.dds";
    if(GetFileAttributesW(foamTexturePath.c_str())==INVALID_FILE_ATTRIBUTES || GetFileAttributesW(normalTexturePath.c_str())==INVALID_FILE_ATTRIBUTES){
      log("Missing v2 wake foam color/normal DDS assets");return false;
    }
    return surfaceFoam.create(api,foamTexturePath.c_str(),normalTexturePath.c_str());
  }
  void emitFoam(float x,float y,float,float,float strength) {
    surfaceFoam.impact(originX+x,originY+y,std::clamp(strength*.2f,.3f,1.8f),strength);
  }
  bool foamHeight(float wx,float wy,float& z,float& dx,float& dy) const {
    if(mode!=0&&!nativeWater(wx,wy,z))return false;
    if(mode==0)z=baseZ;
    const float gx=(wx-originX)/field.spacing,gy=(wy-originY)/field.spacing;
    if(gx>=0&&gy>=0&&gx<60&&gy<60){
      const float px=wx-originX,py=wy-originY;
      const float fineLo=fineStart(),fineHi=fineLo+fineCellsPerSide*fineSpacing();
      if(px<fineLo||py<fineLo||px>fineHi||py>fineHi){
        auto triangle=[&](const WaveOffset& a,const WaveOffset& b,const WaveOffset& c){
          if(!sampleWaterTriangle(a,b,c,px,py,z,dx,dy))return false;
          z+=baseZ;return true;
        };
        auto cell=[&](int x,int y){
          if(x<0||y<0||x>=60||y>=60)return false;
          const auto& a=surfacePositions[y*61+x];const auto& b=surfacePositions[y*61+x+1];
          const auto& c=surfacePositions[(y+1)*61+x];const auto& d=surfacePositions[(y+1)*61+x+1];
          return triangle(a,b,d)||triangle(a,d,c);
        };
        if(cell(int(gx),int(gy)))return true;
        for(int j=-1;j<=1;++j)for(int i=-1;i<=1;++i)if((i||j)&&cell(int(gx)+i,int(gy)+j))return true;
      }
      const int ix=int(gx),iy=int(gy);const float fx=gx-ix,fy=gy-iy;
      const auto& a=surfacePositions[iy*61+ix];const auto& b=surfacePositions[iy*61+ix+1];
      const auto& c=surfacePositions[(iy+1)*61+ix];const auto& d=surfacePositions[(iy+1)*61+ix+1];
      z=baseZ+(1-fy)*(a.z+(b.z-a.z)*fx)+fy*(c.z+(d.z-c.z)*fx);
      dx=((b.z-a.z)*(1-fy)+(d.z-c.z)*fy)/field.spacing;
      dy=((c.z-a.z)*(1-fx)+(d.z-b.z)*fx)/field.spacing;
    } else {
      // The transition sea outside the simulated mesh is flat, not Gerstner-displaced.
      dx=0;dy=0;
    }
    return true;
  }
  void drawFoam() {
    if(!surfaceFoam.draw(api,[&](float x,float y,float& z,float& dx,float& dy){return foamHeight(x,y,z,dx,dy);})) {
      log("Foam draw failed");failed=true;
    }
  }
  void updateBall(float dt) {
    if(!ballActive)return;
    const int steps=std::max(1,static_cast<int>(std::ceil(dt*120)));const float ds=dt/steps;
    for(int i=0;i<steps;++i){
      const float level=field.at(int(ballX/field.spacing),int(ballY/field.spacing));
      const float cap=std::clamp(level-(ballZ-0.45f),0.0f,0.9f);
      const float fraction=cap*cap*(1.35f-cap)/(4*0.45f*0.45f*0.45f);
      const bool wet=cap>0;
      if(wet&&!ballWasWet&&ballSpeed<-0.5f){
        disturb(ballX,ballY,0.85f,-std::min(-ballSpeed*0.65f,7.0f));++impactCount;
        log("Sphere impact: downward speed %.3f; impulse %u",-ballSpeed,impactCount);
      }
      ballWasWet=wet;
      ballSpeed+=(1000.0f/700.0f*fraction-1)*9.81f*ds;
      ballSpeed*=std::exp(-4.0f*fraction*ds);ballZ+=ballSpeed*ds;
    }
  }
  void place(CPed* ped) {
    originX=ped->pos.x-field.center;originY=ped->pos.y-field.center;baseZ=ped->pos.z-0.65f;
    if(mode!=0){
      float waterZ=0;
      if(!nativeWater(ped->pos.x,ped->pos.y,waterZ)) {
        if(mode!=2)return;
        // The replacement ocean must also initialize when a save starts on land.
        bool found=false;
        float nearestDistance=0;
        for(int x=0;x<128;++x)for(int y=0;y<128;++y) {
          const float wx=x*32.0f-2448+16,wy=y*32.0f-2048+16;
          float level;
          if(!nativeWater(wx,wy,level))continue;
          const float dx=wx-ped->pos.x,dy=wy-ped->pos.y;
          const float distance=dx*dx+dy*dy;
          if(!found||distance<nearestDistance) {
            found=true;nearestDistance=distance;waterZ=level;
          }
        }
        if(!found)return;
        log("Ocean initialized from land: native water level %.3f",waterZ);
      }
      // Contact mode is an overlay probe, not the final replacement sea.
      baseZ=waterZ+(mode==1?0.12f:0.0f);
    }
    field.reset();placed=true;objectContacts.clear();vehicleContacts.clear();footContacts={};footRipples={};{const float life=footWake.lifetime;footWake={};footWake.lifetime=life;}pedWaterImpact={};pedWakeTime=0;elapsed=0;nextImpulse=1;lastTime=0;snapshotDirty=true;
    surfaceFoam.clear();
    updateMask();createWaterMeshes();oceanReady=false;
    ballX=field.center+ped->up.x*0.8f+ped->right.x*1.0f;
    ballY=field.center+ped->up.y*0.8f+ped->right.y*1.0f;ballActive=false;nextDrop=1;
    log("Sphere location %.3f %.3f; base %.3f",originX+ballX,originY+ballY,baseZ);
    log("Placed mode %d at %.3f %.3f %.3f",mode,originX,originY,baseZ);
  }
  void updateMask() {
    for(int y=0;y<fineCellsPerSide;++y)for(int x=0;x<fineCellsPerSide;++x){
      float level;
      fineMask[y*fineCellsPerSide+x]=mode==0||nativeWater(originX+fineStart()+(x+.5f)*fineSpacing(),originY+fineStart()+(y+.5f)*fineSpacing(),level);
    }
    for(int y=0;y<WaveField::size;++y)for(int x=0;x<WaveField::size;++x){
      float z;
      const bool nativeWet=mode==0||nativeWater(originX+x*field.spacing,originY+y*field.spacing,z);
      nativeMask[y*WaveField::size+x]=nativeWet;
      field.setWet(x,y,nativeWet&&field.contains(x*field.spacing,y*field.spacing));
    }
  }
  void follow(CPed* ped) {
    const float dx=ped->pos.x-originX-field.center,dy=ped->pos.y-originY-field.center;
    const float threshold=std::min(3.0f,fineHalfCells()*field.spacing-1.0f);
    if(std::abs(dx)<threshold&&std::abs(dy)<threshold)return;
    const int sx=int(std::round(dx/field.spacing)),sy=int(std::round(dy/field.spacing));
    field.shift(sx,sy);originX+=sx*field.spacing;originY+=sy*field.spacing;

    ballX-=sx*field.spacing;ballY-=sy*field.spacing;
    const auto previousMask=nativeMask;const auto previousFineMask=fineMask;updateMask();
    if(previousMask!=nativeMask||previousFineMask!=fineMask)createWaterMeshes();
    if(mode==2)oceanReady=false;
    ++shiftCount;log("Domain shift %u: cells %d %d; origin %.3f %.3f",shiftCount,sx,sy,originX,originY);
  }
  bool spawnTestBoat(CPed* ped) {
    auto enterTestVehicle = [ped](CVehicle* vehicle) {
      // WarpPedIntoCar needs the driver objective before it grants player control.
      reinterpret_cast<void(__thiscall*)(CPed*,int,void*)>(0x521F10)(ped,18,vehicle);
      reinterpret_cast<void(__thiscall*)(CPed*,CVehicle*)>(0x4EF8B0)(ped,vehicle);
    };
    auto readCoordinate=[&](const char* key,float fallback,float& out){
      char value[64]{};coreini::readStringA("WaterLab",key,"",value,sizeof(value),iniPath);
      char* end=nullptr;const float parsed=std::strtof(value,&end);
      if(!*value||end==value||!std::isfinite(parsed)){out=fallback;return false;}
      out=parsed;return true;
    };
    float waterZ=0,testX=0,testY=0,testZ=0;
    readCoordinate("TestBoatX",-400.0f,testX);
    readCoordinate("TestBoatY",-1000.0f,testY);
    const bool explicitZ=readCoordinate("TestBoatZ",0.0f,testZ);
    if(!explicitZ){
      if(!nativeWater(testX,testY,waterZ)){log("Boat test location has no water; retrying");return false;}
      testZ=waterZ+.5f;
    }
    const bool car=coreini::readIntA("WaterLab","TestVehicleCar",0,iniPath)!=0;
    const int defaultModel=car?MODEL_INFERNUS:MODEL_SPEEDER;
    const int modelId=std::clamp(static_cast<int>(coreini::readIntA("WaterLab","TestBoatModel",defaultModel,iniPath)),1,32767);
    if(!testBoat&&ped->m_pVehicle){
      if(ped->m_pVehicle->m_nModelIndex==modelId){
        testBoat=ped->m_pVehicle;
        log("Test boat attached to driven model=%d",modelId);
      }else{
        log("Test boat attach refused: driven model=%d expected=%d",ped->m_pVehicle->m_nModelIndex,modelId);
        return false;
      }
    }
    auto vehiclePool=CPools::ms_pVehiclePool;
    if(!testBoat&&readable(vehiclePool,sizeof(*vehiclePool))){
      float bestDistance=1.0e30f;
      for(int i=0;i<vehiclePool->m_nSize;i++){
        auto vehicle=vehiclePool->GetAt(i);
        if(!vehicle||vehicle->m_nModelIndex!=modelId||vehicle->m_pDriver)continue;
        bool passengerOccupied=false;
        for(auto passenger:vehicle->m_passengers)if(passenger){passengerOccupied=true;break;}
        if(passengerOccupied)continue;
        const float dx=vehicle->pos.x-ped->pos.x,dy=vehicle->pos.y-ped->pos.y,dz=vehicle->pos.z-ped->pos.z;
        const float distance=dx*dx+dy*dy+dz*dz;
        if(distance<bestDistance){testBoat=vehicle;bestDistance=distance;}
      }
      if(testBoat)log("Test boat found in vehicle pool model=%d distance=%.3f",modelId,std::sqrt(bestDistance));
    }
    if(testBoat){
      testBoat->Teleport(CVector(testX,testY,testZ));
      testBoat->m_vecMoveSpeed=CVector(0,0,0);testBoat->m_vecTurnSpeed=CVector(0,0,0);
      if (ped->m_pVehicle != testBoat) enterTestVehicle(testBoat);
      if(testBoat->m_pDriver!=ped){
        for(auto& passenger:testBoat->m_passengers)if(passenger==ped)passenger=nullptr;
        reinterpret_cast<void(__thiscall*)(CVehicle*,CPed*)>(0x5B89F0)(testBoat,ped);
      }
      testBoat->m_fHealth=1000.0f;
      placed=false;
      log("Test boat teleported model=%d at %.3f %.3f %.3f; explicitZ=%d driver=%d",testBoat->m_nModelIndex,testX,testY,testBoat->pos.z,int(explicitZ),int(testBoat->m_pDriver==ped));
      return true;
    }
    if(coreini::readIntA("WaterLab","TestBoatUseDebugSpawner",0,iniPath)!=0){
      HMODULE debug=GetModuleHandleA("vc_debug.asi");
      if(!debug){log("Test boat debug spawner unavailable");return false;}
      if(!debugBoatSpawnIssued){
        reinterpret_cast<int(__cdecl*)(int)>(reinterpret_cast<uintptr_t>(debug)+0x3970)(modelId);
        debugBoatSpawnIssued=true;
        log("Test boat requested through vc_debug model=%d; waiting for pool",modelId);
      }
      return false;
    }
    if(coreini::readIntA("WaterLab","TestBoatAllowCreate",0,iniPath)==0){
      log("Test boat request needs the player in model=%d; creation disabled",modelId);
      return false;
    }
    if(ped->m_pVehicle){log("Boat test refused: player already in vehicle");return false;}
    if(!CStreaming::HasModelLoaded(modelId)){
      CStreaming::RequestModel(modelId,GAME_REQUIRED);
      log("Boat model %d streaming; waiting for load",modelId);
      return false;
    }
    auto model=at<CClumpModelInfo*>(0x92D4C8+modelId*4);
    if(!readable(model,sizeof(CClumpModelInfo))||!model->m_pClump){log("Boat model failed to load; retrying");return false;}
    auto memory=reinterpret_cast<void*(__cdecl*)(unsigned)>(0x5BAB20)(car?sizeof(CAutomobile):sizeof(CBoat));
    if(!memory){log("Vehicle pool full");return false;}
    testBoat=reinterpret_cast<CVehicle*(__thiscall*)(void*,int,unsigned char)>(car?0x59E620:0x5A6470)(memory,modelId,2);
    testBoat->pos.x=testX;testBoat->pos.y=testY;testBoat->pos.z=testZ;
    reinterpret_cast<void(__thiscall*)(CMatrix*)>(0x4DF8F0)(testBoat);
    reinterpret_cast<void(__thiscall*)(CEntity*)>(0x489360)(testBoat);
    reinterpret_cast<void(__cdecl*)(CEntity*)>(0x4DB3F0)(testBoat);
    ped->m_nAreaCode=0;at<int>(0x978810)=0;
    if(coreini::readIntA("WaterLab","TestNoon",0,iniPath)){
      at<unsigned char>(0xA10B6B)=12;at<unsigned char>(0xA10B92)=0;
    }
    enterTestVehicle(testBoat);
    for(auto& passenger:testBoat->m_passengers)if(passenger==ped)passenger=nullptr;
    reinterpret_cast<void(__thiscall*)(CVehicle*,CPed*)>(0x5B89F0)(testBoat,ped);
    placed=false;
    log("Native test boat spawned model=%d at %.3f %.3f %.3f; explicitZ=%d driver=%p",modelId,testX,testY,testBoat->pos.z,int(explicitZ),testBoat->m_pDriver);
    return true;
  }
  void spawnTestObject(CPed* ped) {
    const int modelId=coreini::readIntA("WaterLab","TestObjectModel",526,iniPath);
    if(modelId<300||modelId>6000)return;
    const bool staticTest=coreini::readIntA("WaterLab","TestObjectStatic",0,iniPath)!=0;
    reinterpret_cast<void(__cdecl*)(int,int)>(0x40E310)(modelId,2);
    reinterpret_cast<void(__cdecl*)(bool)>(0x40B5F0)(false);
    auto model=at<CSimpleModelInfo*>(0x92D4C8+modelId*4);
    if(!readable(model,sizeof(CSimpleModelInfo))||!model->m_apAtomics[0]){log("Test object model unavailable");return;}
    float x=ped->pos.x+ped->right.x*4,y=ped->pos.y+ped->right.y*4,z=0;
    if(!nativeWater(x,y,z)){log("Test object needs water nearby");return;}
    auto memory=reinterpret_cast<void*(__cdecl*)(unsigned)>(0x4E4070)(sizeof(CObject));
    if(!memory)return;
    auto object=reinterpret_cast<CObject*(__thiscall*)(void*,int,bool)>(0x4E41B0)(memory,modelId,true);
    object->pos.x=x;object->pos.y=y;object->pos.z=z+5;
    if(staticTest&&readable(model->m_pColModel,sizeof(CColModel)))object->pos.z=z-(model->m_pColModel->m_boundBox.m_vecMin.z+model->m_pColModel->m_boundBox.m_vecMax.z)*.5f;
    object->bIsStatic=staticTest;object->m_nObjectType=OBJECT_MISSION;
    object->m_vecMoveSpeed.x=0;object->m_vecMoveSpeed.y=0;object->m_vecMoveSpeed.z=0;
    reinterpret_cast<void(__thiscall*)(CMatrix*)>(0x4DF8F0)(object);
    reinterpret_cast<void(__thiscall*)(CEntity*)>(0x489360)(object);
    reinterpret_cast<void(__cdecl*)(CEntity*)>(0x4DB3F0)(object);
    log("Native test object model=%d static=%d at %.3f %.3f %.3f",modelId,staticTest,x,y,object->pos.z);
  }
  bool sampleContact(Contact& state,float wx,float wy,float bottom,float radius,float dt,bool nativeWet=false,float gain=1.0f) {
    const float x=wx-originX,y=wy-originY;
    if(x<1||y<1||x>field.extent-1||y>field.extent-1||!field.contains(x,y)){state.valid=false;return false;}
    float z=baseZ;
    if(mode!=0&&!nativeWater(wx,wy,z)){state.valid=false;return false;}
    // Native bodies do not respond to the simulated surface; don't feed its waves back into impacts.
    const float level=mode==0?baseZ:z;
    state.cooldown=std::max(0.0f,state.cooldown-dt);
    bool impact=false;
    const bool crossed=(state.bottom>level&&bottom<=level)||(nativeWet&&!state.nativeWet);
    if(state.valid&&state.cooldown==0&&crossed&&state.bottom-bottom>dt*0.3f){
      const float fraction=std::clamp((state.bottom-level)/(state.bottom-bottom),0.0f,1.0f);
      const float ix=state.x+(wx-state.x)*fraction-originX,iy=state.y+(wy-state.y)*fraction-originY;
      const float force=std::clamp((state.bottom-bottom)/dt*0.4f,0.0f,6.0f)*gain;
      disturb(ix,iy,radius,-force);emitFoam(ix,iy,0,0,force);
      ++impactCount;state.cooldown=0.2f;impact=true;
    }
    state.x=wx;state.y=wy;state.bottom=bottom;state.valid=true;state.nativeWet=nativeWet;return impact;
  }
  // Probe actual loaded collision surfaces at the water plane. No bounding-box ring.
  void bodyFoamLine(CPhysical* body,BodyContact& state,float wx,float wy,float waterZ,float speed,float dt) {
    const float target=stationaryFoamWeight(speed);
    state.contactFade+=(target-state.contactFade)*std::min(dt*(target>state.contactFade?1.5f:.7f),1.0f);
    state.contactTime+=dt;
    if(state.contactTime<.15f)return;
    const float step=std::min(state.contactTime,.25f);state.contactTime=0;
    if(state.contactFade<.025f)return;
    const auto& h=state.half;
    const float radius=std::sqrt(h.x*h.x+h.y*h.y+h.z*h.z)+1.0f;
    const int samples=std::clamp(int(radius*12),32,80);
    using Probe=bool(__cdecl*)(const CVector&,const CVector&,CColPoint&,CEntity*&,bool,bool,bool,bool,bool,bool,bool,bool);
    for(int j=0;j<samples;++j){
      const float a=6.2831853f*j/samples,nx=std::cos(a),ny=std::sin(a);
      CVector from,to;from.x=wx+nx*radius;from.y=wy+ny*radius;from.z=waterZ+.02f;
      to.x=wx;to.y=wy;to.z=from.z;
      CColPoint hit{};CEntity* found=nullptr;
      if(!reinterpret_cast<Probe>(0x4D92D0)(from,to,hit,found,false,true,false,true,false,false,false,false)||found!=body)continue;
      const float x=hit.m_vecPoint.x+nx*.13f,y=hit.m_vecPoint.y+ny*.13f;
      float level;if(!nativeWater(x,y,level))continue;
      const float pulse=.65f+.35f*std::sin(elapsed*1.3f+a*2);
      surfaceFoam.field.inject(x,y,.30f,step*.60f*state.contactFade*pulse,nx*.035f,ny*.035f);
      ++surfaceFoam.contactCount;if(body->m_nType==ENTITY_TYPE_OBJECT)++objectFoamContacts;
    }
  }
  template<class A,class B> void scanPool(CPool<A,B>* pool,std::vector<BodyContact>& contacts,float dt) {
    if(!readable(pool,sizeof(*pool))||pool->m_nSize<0||pool->m_nSize>65536)return;
    if(!readable(pool->m_byteMap,pool->m_nSize)||!readable(pool->m_pObjects,sizeof(B)*pool->m_nSize))return;
    contacts.resize(pool->m_nSize);
    for(int i=0;i<pool->m_nSize;++i){
      auto& state=contacts[i];
      if(pool->m_byteMap[i].bEmpty){state={};continue;}
      auto entity=static_cast<CPhysical*>(pool->GetAt(i));
      const unsigned generation=pool->m_byteMap[i].nId;
      if(state.generation!=generation||state.model!=entity->m_nModelIndex){state={};state.generation=generation;state.model=entity->m_nModelIndex;}
      auto invalidate=[&](){state.valid=false;state.wakeTime=0;state.contactTime=0;state.contactFade=0;state.point.valid=false;};
      if(entity->m_nAreaCode!=0&&entity->m_nAreaCode!=13){invalidate();continue;}
      if(!state.boundsValid){
        if(entity->m_nModelIndex<0||entity->m_nModelIndex>=6500){invalidate();continue;}
        auto model=at<CBaseModelInfo*>(0x92D4C8+entity->m_nModelIndex*4);
        if(!readable(model,sizeof(CBaseModelInfo))||!readable(model->m_pColModel,sizeof(CColModel))){invalidate();continue;}
        const auto& lo=model->m_pColModel->m_boundBox.m_vecMin;
        const auto& hi=model->m_pColModel->m_boundBox.m_vecMax;
        if(!std::isfinite(lo.x+lo.y+lo.z+hi.x+hi.y+hi.z)||hi.x<=lo.x||hi.y<=lo.y||hi.z<lo.z){invalidate();continue;}
        state.center={(lo.x+hi.x)*.5f,(lo.y+hi.y)*.5f,(lo.z+hi.z)*.5f};
        state.half={(hi.x-lo.x)*.5f,(hi.y-lo.y)*.5f,(hi.z-lo.z)*.5f};
        state.boundsValid=true;
      }
      const auto& c=state.center;const auto& h=state.half;
      // Cached COL extent permits rejection before water queries or contact work.
      const float reach=std::abs(c.x)+std::abs(c.y)+std::abs(c.z)+h.x+h.y+h.z;
      if(entity->pos.x+reach<originX||entity->pos.x-reach>originX+field.extent||entity->pos.y+reach<originY||entity->pos.y-reach>originY+field.extent){invalidate();continue;}
      const float wx=entity->pos.x+entity->right.x*c.x+entity->up.x*c.y+entity->at.x*c.z;
      const float wy=entity->pos.y+entity->right.y*c.x+entity->up.y*c.y+entity->at.y*c.z;
      const float wz=entity->pos.z+entity->right.z*c.x+entity->up.z*c.y+entity->at.z*c.z;
      const float hz=boxVerticalExtent(entity->right.z,entity->up.z,entity->at.z,h.x,h.y,h.z);
      const float bottom=wz-hz;
      const auto footprint=ContactFootprint::make(h.x*2,h.y*2,entity->m_fMass);
      ++objectsSampled;
      const float dx=entity->pos.x-state.x,dy=entity->pos.y-state.y;
      if(state.valid&&dx*dx+dy*dy>16){invalidate();}
      const float speed=state.valid?std::sqrt(dx*dx+dy*dy)/dt:0;
      if(sampleContact(state.point,wx,wy,bottom,footprint.radius,dt,false,footprint.impactGain())){
        ++objectImpactCount;
        log("Body entered water: model=%d radius=%.2f bottom=%.2f",entity->m_nModelIndex,footprint.radius,bottom);
        if(entity->m_nType==ENTITY_TYPE_VEHICLE&&vehicleFoam)surfaceFoam.impact(wx,wy,footprint.radius,5);
      }
      if(entity->m_nModelIndex==526)lastObjectBottom=bottom;
      const bool vehicle=entity->m_nType==ENTITY_TYPE_VEHICLE;
      float waterZ=0;
      const bool wet=nativeWater(wx,wy,waterZ)&&bottom<waterZ&&wz+hz>waterZ;
      const bool boat=vehicle&&static_cast<CVehicle*>(entity)->m_nVehicleClass==VEHICLE_BOAT;
      // Objects use runtime intersection foam only; the wake field is reserved for vehicles.
      if(foamEnabled&&vehicle&&vehicleFoam&&!boat&&wet&&state.valid)bodyFoamLine(entity,state,wx,wy,waterZ,speed,dt);
      else {state.contactTime=0;state.contactFade=0;}
      const bool canWake=state.valid&&vehicle&&wet&&speed>(boat?.45f:.2f)&&std::isfinite(dx+dy)&&field.contains(wx-originX,wy-originY);
      if(canWake){
        const float distance=std::max(speed*dt,.001f);
        const float ux=dx/distance,uy=dy/distance;
        const float along=ux*entity->up.x+uy*entity->up.y;
        const float halfLength=std::abs(ux*entity->right.x+uy*entity->right.y)*h.x+std::abs(along)*h.y;
        const float forceLength=std::max(halfLength,.6f);
        const float forceOffset=boat?forceLength:halfLength;
        const float immersion=boat?std::clamp((waterZ-bottom)/std::max(hz,.25f),0.f,1.f):1.f;
        const float forceGain=boat?.45f+.55f*immersion:1.f;
        // The hull pass reconstructs its pressure center one force length ahead.
        gpuBridge.addForce(wx-ux*forceOffset,wy-uy*forceOffset,dx/dt*forceGain,dy/dt*forceGain,
          std::clamp(h.x,.35f,3.f),forceLength,boat);
        const float shoulderAlong=boat?.34f*h.y*std::clamp(2.f*along,-1.f,1.f):0.f;
        const float shoulderX=wx+entity->up.x*shoulderAlong;
        const float shoulderY=wy+entity->up.y*shoulderAlong;
        const float boatMotion=boat?std::clamp((speed-.45f)/5.5f,0.f,1.f):1.f;
        state.wakeTime+=dt;
        if(state.wakeTime>=.1f){
          state.wakeTime=0;
          const float halfWidth=std::clamp((std::max)(h.x,0.0f),.3f,3.0f);
          const float gain=std::clamp(footprint.impactGain()*.8f,.25f,1.0f);
          if(boat){
            const float fallback=(gpuBridge.flowFlags&watersim::kHullWater)?.48f:.80f;
            footWake.emit(shoulderX,shoulderY,dx,dy,halfWidth*(.65f+.27f*immersion),
              gain*fallback*boatMotion*immersion,speed,halfWidth,3.0f);
          }else{
            footWake.emit(wx,wy,dx,dy,halfWidth,gain,speed,halfWidth,3.0f);
          }
        }
        if(vehicleFoam&&foamEnabled){
          state.submergedTime=0;state.foamTime+=dt;
          if(state.foamTime>=.1f){
            state.foamTime=std::fmod(state.foamTime,.1f);
            const float width=std::clamp(h.x,.35f,3.0f);
            if(boat){
              const float throttle=std::clamp(std::abs(static_cast<CVehicle*>(entity)->m_fGasPedal),0.f,1.f);
              const float sternAlong=-h.y*.96f;
              const float scatter=(foamRandom(surfaceFoam.wakeCount+11)-.5f)*width*.42f;
              const float sternX=wx+entity->up.x*sternAlong+entity->right.x*scatter;
              const float sternY=wy+entity->up.y*sternAlong+entity->right.y*scatter;
              const float sternBottom=wz+entity->up.z*sternAlong-entity->at.z*h.z*.88f;
              float level=0;
              if(boatMotion>.04f&&nativeWater(sternX,sternY,level)&&std::abs(level-waterZ)<.1f&&sternBottom<level){
                const float churn=boatMotion*immersion*(.23f+.77f*throttle);
                surfaceFoam.emit(false,sternX,sternY,-ux*(.35f+.73f*churn),-uy*(.35f+.73f*churn),
                  std::clamp(width*(.25f+.55f*churn),.20f,1.3f),surfaceFoam.lifetime);
              }
              for(float side:{-1.f,1.f}){
                const float sideOffset=(.80f+.15f*foamRandom(surfaceFoam.wakeCount+2))*h.x*side;
                const float x=shoulderX+entity->right.x*sideOffset;
                const float y=shoulderY+entity->right.y*sideOffset;
                const float bottomZ=wz+entity->up.z*shoulderAlong+entity->right.z*sideOffset-entity->at.z*h.z*.88f;
                if(!nativeWater(x,y,level)||std::abs(level-waterZ)>=.1f)continue;
                const float edgeWet=std::clamp((level-bottomZ)/std::max(h.z,.25f),0.f,1.f);
                const float aeration=boatMotion*edgeWet;
                if(aeration<.10f)continue;
                const float lateral=side*(.36f+.60f*aeration);
                surfaceFoam.emit(false,x,y,entity->right.x*lateral-ux*.34f,entity->right.y*lateral-uy*.34f,
                  std::clamp(width*(.14f+.29f*aeration),.18f,.82f),surfaceFoam.lifetime);
              }
            }else{
              const float tx=wx-ux*halfLength,ty=wy-uy*halfLength;
              for(float side:{-1.0f,0.0f,1.0f}){
                const float spread=(side*.85f+(foamRandom(surfaceFoam.wakeCount+11)-.5f)*.7f)*width;
                surfaceFoam.emit(false,tx-uy*spread,ty+ux*spread,-uy*side*.55f-ux*.7f,ux*side*.55f-uy*.7f,
                  std::clamp(.55f+speed*.06f,.6f,1.35f),surfaceFoam.lifetime*(.8f+.4f*foamRandom(surfaceFoam.wakeCount)));
              }
            }
          }
        }
      }else{
        state.wakeTime=0;
        if(vehicle&&vehicleFoam&&foamEnabled){
          if(state.valid&&nativeWater(wx,wy,waterZ)&&wz+hz<waterZ&&waterZ-wz<8){
            state.submergedTime+=dt;state.foamTime+=dt;
            if(state.submergedTime<6&&state.foamTime>.2f){
              state.foamTime=0;
              const float a=foamRandom(surfaceFoam.wakeCount)*6.2831853f;
              surfaceFoam.emit(false,wx+std::cos(a)*h.x,wy+std::sin(a)*h.x,.03f*std::cos(a),.03f*std::sin(a),.18f+.15f*foamRandom(surfaceFoam.wakeCount+2),3);
            }
          }else{state.foamTime=0;state.submergedTime=0;}
        }
      }
      state.x=entity->pos.x;state.y=entity->pos.y;state.valid=true;
    }
  }
  void interactWorld(float dt) {
    objectsSampled=0;
    scanPool(at<CPool<CObject,CCutsceneObject>*>(0x94DBE0),objectContacts,dt);
    scanPool(at<CPool<CVehicle,CAutomobile>*>(0xA0FDE4),vehicleContacts,dt);
  }
  void footDiag() {
    const DWORD wall=GetTickCount();
    if(footBlock==0&&footBlockPrev==0)return;
    if(wall-lastFootDiag<2000)return;
    lastFootDiag=wall;footBlockPrev=footBlock;
    if(footBlock==0){log("Feet diag: wakes resumed; wakes=%u",footImpactCount);return;}
    log("Feet diag: reason=0x%X veh=%d riding=%d vehPtr=%p vehType=%d vehDist=%.2f clump=%d shallow=%d prev=%d dist=%.2f spd=%.2f dt=%.4f footA=%d depA=%.2f footB=%d depB=%.2f wakes=%u",
      footBlock,diagVeh,diagRiding,diagVehPtr,diagVehType,diagVehDist,diagClump,diagShallow,diagPrevValid,
      footDist,footSpeed,footDt,diagFoot[0],diagDepth[0],diagFoot[1],diagDepth[1],footImpactCount);
  }
  // m_pVehicle can stay set after the player leaves a car, which used to disable
  // foot wakes for the rest of the session. Only treat the ped as riding when the
  // pointer is a live vehicle and the ped actually sits at its position: the game
  // places a seated ped exactly on the vehicle every frame, while a ped standing
  // on foot next to a stale pointer is far away from it.
  bool isRiding(CPed* ped) {
    diagVehPtr=ped->m_pVehicle;diagVehType=-1;diagVehDist=-1;
    if(!ped->m_pVehicle)return false;
    if(!readable(ped->m_pVehicle,sizeof(CVehicle)))return false;
    diagVehType=int(ped->m_pVehicle->m_nType);
    if(ped->m_pVehicle->m_nType!=ENTITY_TYPE_VEHICLE)return false;
    const float ox=ped->pos.x-ped->m_pVehicle->pos.x;
    const float oy=ped->pos.y-ped->m_pVehicle->pos.y;
    const float oz=ped->pos.z-ped->m_pVehicle->pos.z;
    diagVehDist=std::sqrt(ox*ox+oy*oy+oz*oz);
    return diagVehDist<.5f;
  }
  void interactFeet(CPed* ped,float dt) {
    diagVeh=ped->m_pVehicle?1:0;diagClump=ped->m_pRwClump?1:0;
    diagFoot[0]=-1;diagFoot[1]=-1;diagDepth[0]=0;diagDepth[1]=0;
    const bool riding=isRiding(ped);diagRiding=riding?1:0;
    if(riding||!ped->m_pRwClump){
      footBlock=riding?1u:2u;
      pedWaterImpact={};pedWakeTime=0;footDiag();return;
    }
    if(pedBoundsModel!=ped->m_nModelIndex){
      pedBottomOffset=-1;
      if(ped->m_nModelIndex>=0&&ped->m_nModelIndex<6500){
        const auto model=at<CBaseModelInfo*>(0x92D4C8+ped->m_nModelIndex*4);
        if(readable(model,sizeof(CBaseModelInfo))&&readable(model->m_pColModel,sizeof(CColModel))){
          const float bottom=model->m_pColModel->m_boundBox.m_vecMin.z;
          if(std::isfinite(bottom)&&bottom>=-2&&bottom<0)pedBottomOffset=bottom;
        }
      }
      pedBoundsModel=ped->m_nModelIndex;
    }
    const bool previousValid=pedWaterImpact.valid;
    const float dx=ped->pos.x-pedWaterImpact.x,dy=ped->pos.y-pedWaterImpact.y;
    const float distance=previousValid?std::sqrt(dx*dx+dy*dy):0;
    const float speed=distance/dt;
    float level=baseZ;
    const bool water=nativeWater(ped->pos.x,ped->pos.y,level);
    const float hit=pedWaterImpact.advance(ped->pos.x,ped->pos.y,ped->pos.z+pedBottomOffset,water,level,dt,ped->m_fMass);
    const float master=std::clamp(controls.interactionStrength,0.0f,1.0f);
    if(hit>0&&master>0&&pedImpactStrength>0){
      const float force=hit*pedImpactStrength*master;
      // Real solver momentum for the propagating impact, plus its fine near-field crest.
      field.impulse(ped->pos.x-originX,ped->pos.y-originY,.45f,-force);
      footWake.impact(ped->pos.x,ped->pos.y,force);
      ++impactCount;++pedSplashCount;
      log("Ped water entry: force=%.3f mass=%.1f count=%u",force,ped->m_fMass,pedSplashCount);
    }
    bool shallow=false;
    for(unsigned i=0;i<2;++i){
      const unsigned node=9+i;
      if(!readable(ped->m_apFrames[node],sizeof(AnimBlendFrameData))){diagFoot[i]=0;continue;}
      RwV3d position{};
      reinterpret_cast<void(__thiscall*)(CPedIK*,RwV3d&,unsigned)>(0x52F9B0)(&ped->m_PedIK,position,node);
      if(!std::isfinite(position.x+position.y+position.z)){diagFoot[i]=1;continue;}
      float footLevel;
      if(nativeWater(position.x,position.y,footLevel)){
        const float depth=footLevel-(position.z-footSoleOffset);
        const bool wet=depth>=-.03f&&depth<=.65f;
        diagDepth[i]=depth;diagFoot[i]=wet?4:3;
        shallow|=wet;
      } else diagFoot[i]=2;
    }
    diagShallow=shallow?1:0;diagPrevValid=previousValid?1:0;
    footDist=distance;footSpeed=speed;footDt=dt;
    // Body displacement provides direction and speed; animated feet cannot emit at rest.
    if(!shallow||!previousValid||distance>1||speed<.15f||speed>8){
      footBlock=0;
      if(!shallow)footBlock|=4;
      if(!previousValid)footBlock|=8;
      if(distance>1)footBlock|=16;
      if(speed<.15f)footBlock|=32;
      if(speed>8)footBlock|=64;
      pedWakeTime=0;footDiag();return;
    }
    pedWakeTime+=dt;
    if(pedWakeTime>=.1f){
      footWake.emit(ped->pos.x,ped->pos.y,dx,dy,footRadius,footStrength*master,speed);
      pedWakeTime=std::fmod(pedWakeTime,.1f);++footImpactCount;
    }
    footBlock=0;footDiag();
  }
  bool buildSeaMesh(bool ring,int bx,int by,remixapi_MeshHandle& handle) try {
    auto& vertices=seaVertices;
    auto& indices=seaIndices;
    vertices.clear();indices.clear();
    if(!seaBuffersReady){
      // Count the static wet cells once. Four extra quads extend to the horizon.
      size_t maxQuads=4;
      for(int x=0;x<128;++x)for(int y=0;y<128;++y){
        float level;
        if(nativeWater(x*32.0f-2432,y*32.0f-2032,level))++maxQuads;
      }
      // Two clipping edges per axis can add at most two rows and columns.
      maxQuads=std::max(maxQuads,size_t{18*18});
      vertices.reserve(4*maxQuads);
      indices.reserve(6*maxQuads);
      seaBuffersReady=true;
    }
    auto quad=[&](float x0,float y0,float x1,float y1,float z){
      const uint32_t n=uint32_t(vertices.size());
      for(auto p:std::array<std::array<float,2>,4>{{{x0,y0},{x1,y0},{x1,y1},{x0,y1}}}){
        remixapi_HardcodedVertex v{};v.position[0]=p[0];v.position[1]=p[1];v.position[2]=z;
        v.normal[2]=1;v.texcoord[0]=p[0]/32;v.texcoord[1]=p[1]/32;v.color=0xFFFFFFFF;vertices.push_back(v);
      }
      indices.insert(indices.end(),{n,n+1,n+2,n,n+2,n+3});
    };
    for(int x=0;x<128;++x)for(int y=0;y<128;++y){
      const bool inBlock=x>=bx&&x<bx+16&&y>=by&&y<by+16;
      if(inBlock!=ring)continue;
      const float wx=x*32.0f-2448,wy=y*32.0f-2048;
      float z;if(!nativeWater(wx+16,wy+16,z))continue;
      if(!ring){quad(wx,wy,wx+32,wy+32,z);continue;}
      std::array<float,4> xs{wx,wx+32},ys{wy,wy+32};
      size_t nx=2,ny=2;
      for(float edge:{originX,originX+field.extent})if(edge>wx&&edge<wx+32)xs[nx++]=edge;
      for(float edge:{originY,originY+field.extent})if(edge>wy&&edge<wy+32)ys[ny++]=edge;
      std::sort(xs.begin(),xs.begin()+nx);std::sort(ys.begin(),ys.begin()+ny);
      for(size_t i=1;i<nx;++i)for(size_t j=1;j<ny;++j){
        const float cx=(xs[i-1]+xs[i])/2,cy=(ys[j-1]+ys[j])/2;
        if(cx>=originX&&cx<originX+field.extent&&cy>=originY&&cy<originY+field.extent)continue;
        quad(xs[i-1],ys[j-1],xs[i],ys[j],z);
      }
    }
    if(!ring){
      // Offshore strips extend the outermost sea to the horizon.
      quad(-10000,-10000,-2448,10000,baseZ);quad(1648,-10000,10000,10000,baseZ);
      quad(-2448,-10000,1648,-2048,baseZ);quad(-2448,2048,1648,10000,baseZ);
    }
    if(vertices.empty()){if(handle){api.DestroyMesh(handle);handle=nullptr;}return true;}
    uint64_t content=1469598103934665603ull;
    auto hashBytes=[&](const void* data,size_t size){const auto bytes=static_cast<const unsigned char*>(data);for(size_t i=0;i<size;++i){content^=bytes[i];content*=1099511628211ull;}};
    hashBytes(vertices.data(),vertices.size()*sizeof(vertices[0]));hashBytes(indices.data(),indices.size()*sizeof(indices[0]));
    auto& previousHash=ring?nearSeaContentHash:farSeaContentHash;
    if(handle&&content==previousHash)return true;
    remixapi_MeshInfoSurfaceTriangles surface{};
    surface.vertices_values=vertices.data();surface.vertices_count=vertices.size();surface.indices_values=indices.data();surface.indices_count=indices.size();surface.material=material;
    remixapi_MeshInfo mesh{};mesh.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO;mesh.hash=0x5741545300000000ull+(++seaGeneration);
    mesh.surfaces_values=&surface;mesh.surfaces_count=1;
    remixapi_MeshHandle next{};lastStatus=api.CreateMesh(&mesh,&next);
    if(lastStatus!=REMIXAPI_ERROR_CODE_SUCCESS){log("Sea mesh failed %d",lastStatus);failed=true;return false;}
    if(handle)api.DestroyMesh(handle);handle=next;previousHash=content;
    return true;
  } catch(const std::bad_alloc&){
    seaRetryPending=true;seaFailureTime=GetTickCount();
    gpuBridge.deactivate();updateCameraMedium(false);
    log("Sea mesh allocation failed (%s cell %d %d); retrying with native water fallback",
        ring?"near":"far",bx,by);
    return false;
  }
  // --- caustics -------------------------------------------------------------
  static float clamp01(float v){return v<0?0:(v>1?1:v);}
  // Read straight from the game instead of the SDK's static references, whose
  // definitions live in plugin-sdk .cpp files this plugin does not link.
  // VC 1.0 EN: CClock::ms_nGameClockHours/Minutes at 0xA10B6B/0xA10B92,
  // CWeather::NewWeatherType at 0xA10A2E.
  static unsigned char gameHour(){return at<unsigned char>(0xA10B6B);}
  static unsigned char gameMinute(){return at<unsigned char>(0xA10B92);}
  static short gameWeather(){return at<short>(0xA10A2E);}
  // Caustics are focused sunlight, so they fade out at night and behind cloud.
  // Vice City weather is a type index rather than SA's float fields, so the
  // transmission is a small table over eWeather.
  float causticFactor() const {
    const float hour=float(gameHour())+float(gameMinute())/60.0f;
    const float daylight=clamp01((hour-5.5f)/1.5f)*clamp01((20.5f-hour)/2.0f);
    float sky=0.7f;
    switch(int(gameWeather())){
      case WEATHER_SUNNY: sky=1.0f;break;
      case WEATHER_EXTRA_SUNNY: sky=1.0f;break;
      case WEATHER_CLOUDY: sky=0.65f;break;
      case WEATHER_EXTRA_COLOURS: sky=0.6f;break;
      case WEATHER_FOGGY: sky=0.5f;break;
      case WEATHER_RAINY: sky=0.3f;break;
      case WEATHER_HURRICANE: sky=0.2f;break;
      default: break;
    }
    return daylight*sky;
  }
  const wchar_t* causticPath() const { return causticDdsPath.c_str(); }
  bool buildCausticSheet(float intensity) {
    if(causticMesh){api.DestroyMesh(causticMesh);causticMesh=nullptr;}
    if(causticMaterial){api.DestroyMaterial(causticMaterial);causticMaterial=nullptr;}
    if(intensity<=0.005f)return true;                 // nothing to draw at night
    remixapi_MaterialInfoOpaqueEXT sheet{};
    sheet.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
    // API sync 2026-10-19: explicit old-runtime defaults (see CoronaBoard).
    sheet.enableDlssControlMask = 1;
    sheet.dlssControlMaskIntensity = 1.0f;
    sheet.dlssControlMaskToneStrength = 1.0f;
    sheet.dlssControlMaskStructuralStrength = 1.0f;
    sheet.albedoConstant={0,0,0};
    sheet.opacityConstant=1;sheet.roughnessConstant=1;
    sheet.alphaTestType=7;
    // Additive light uses the unordered blend path, without introducing a water boundary.
    sheet.blendType_hasvalue=1;sheet.blendType_value=6; // BlendType::kEmissive
    remixapi_MaterialInfo info{};
    info.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;
    info.pNext=&sheet;
    info.hash=kCausticMaterialHash;
    info.emissiveTexture=causticPath();
    info.emissiveColorConstant={0.55f,0.78f,0.92f};
    info.emissiveIntensity=intensity;
    info.spriteSheetRow=1;info.spriteSheetCol=1;
    lastStatus=api.CreateMaterial(&info,&causticMaterial);
    if(lastStatus!=REMIXAPI_ERROR_CODE_SUCCESS){log("Caustic material failed %d",lastStatus);return false;}
    const float z=causticBaseZ-causticDrop;
    const float cx[4]={-kCausticSpan,-kCausticSpan, kCausticSpan, kCausticSpan};
    const float cy[4]={-kCausticSpan, kCausticSpan, kCausticSpan,-kCausticSpan};
    std::array<remixapi_HardcodedVertex,4> v{};
    for(int i=0;i<4;++i){
      v[i].position[0]=cx[i];v[i].position[1]=cy[i];v[i].position[2]=z;
      v[i].normal[2]=1;
      v[i].texcoord[0]=cx[i]/kCausticTile;v[i].texcoord[1]=cy[i]/kCausticTile;
      v[i].color=0xFFFFFFFF;
    }
    const uint32_t idx[6]={0,1,2,0,2,3};
    remixapi_MeshInfoSurfaceTriangles surface{};
    surface.vertices_values=v.data();surface.vertices_count=v.size();
    surface.indices_values=idx;surface.indices_count=6;surface.material=causticMaterial;
    remixapi_MeshInfo mesh{};
    mesh.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO;mesh.hash=kCausticMeshHash;
    mesh.surfaces_count=1;mesh.surfaces_values=&surface;
    lastStatus=api.CreateMesh(&mesh,&causticMesh);
    if(lastStatus!=REMIXAPI_ERROR_CODE_SUCCESS){log("Caustic mesh failed %d",lastStatus);return false;}
    return true;
  }
  bool createCaustics() {
    // The pattern ships in VCRTXRemix/Textures and is bound by
    // path.
    //
    // Uploading it through remixapi_CreateTexture instead desynced the bridge on
    // every attempt: bridge64.log showed "[RemixApi_CreateTexture] Remix API call
    // failed!" immediately followed by "Data not in sync" and the channel
    // overflow dialog. Cutting the payload from 256 KB to 16 KB changed nothing,
    // so that path is broken for this fork regardless of size.
    //
    // A file never enters the bridge's data channel. Note .dds is the only format
    // AssetDataManager::findAsset accepts - anything else is rejected with
    // "Unsupported image file format".
    wchar_t module[MAX_PATH]{};
    if(!GetModuleFileNameW(nullptr,module,MAX_PATH)){log("Caustics: cannot locate the game directory");return false;}
    std::wstring directory(module);
    const std::size_t slash=directory.find_last_of(L"\\/");
    if(slash==std::wstring::npos){log("Caustics: cannot split %ls",module);return false;}
    directory.resize(slash+1);
    causticDdsPath=directory+L"VCRTXRemix\\Textures\\waterlab_caustics.dds";
    if(GetFileAttributesW(causticDdsPath.c_str())==INVALID_FILE_ATTRIBUTES){
      log("Caustics: %ls is missing; the scrolling sheet stays off",causticDdsPath.c_str());
      return false;
    }
    causticBaseZ=baseZ;causticLevel=-1;
    log("Caustic sheet bound to %ls; %.1f units per repeat",causticDdsPath.c_str(),kCausticTile);
    return true;
  }
  void drawCaustics(float dt) {
    if(!causticsEnabled)return;
    // initializeApi() runs before place(), so baseZ is only meaningful here.
    if(!causticInit){
      if(!placed)return;
      causticInit=true;
      if(!createCaustics()){causticDdsPath.clear();return;}
    }
    if(causticDdsPath.empty())return;
    const int level=int(causticFactor()*7.0f+0.5f);
    if(level!=causticLevel||std::abs(causticBaseZ-baseZ)>0.01f){
      causticBaseZ=baseZ;
      if(!buildCausticSheet(level/7.0f*causticIntensity))return;
      causticLevel=level;
    }
    if(!causticMesh)return;
    // Two layers drifting in different directions: their sum reshapes instead
    // of reading as one pattern sliding past.
    for(int layer=0;layer<2;++layer){
      const float ang=layer?2.3f:0.6f;
      const float tempo=layer?-0.025f:0.04f;
      causticPhase[layer][0]=std::fmod(causticPhase[layer][0]+std::cos(ang)*dt*tempo*kCausticTile,kCausticTile);
      causticPhase[layer][1]=std::fmod(causticPhase[layer][1]+std::sin(ang)*dt*tempo*kCausticTile,kCausticTile);
      const float ox=causticPhase[layer][0],oy=causticPhase[layer][1];
      remixapi_InstanceInfo instance{};
      instance.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
      instance.mesh=causticMesh;instance.doubleSided=1;
      instance.categoryFlags=REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_ANTI_CULLING|REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_LIGHTS;
      instance.transform.matrix[0][0]=1;instance.transform.matrix[1][1]=1;instance.transform.matrix[2][2]=1;
      instance.transform.matrix[0][3]=ox;instance.transform.matrix[1][3]=oy;
      instance.transform.matrix[2][3]=layer?0.02f:0.0f;
      lastStatus=api.DrawInstance(&instance);
      if(lastStatus!=REMIXAPI_ERROR_CODE_SUCCESS){failed=true;log("Caustic draw failed %d",lastStatus);return;}
    }
    ++drawCount;
  }
  bool buildOcean() {
    if(seaRetryPending){
      if(GetTickCount()-seaFailureTime<1000)return false;
      seaRetryPending=false;
    }
    const int cx=int((originX+field.center+2448)/32),cy=int((originY+field.center+2048)/32);
    const bool rebase=!distantSea||cx<seaBlockX+3||cx>seaBlockX+12||cy<seaBlockY+3||cy>seaBlockY+12;
    if(rebase){
      const int nextX=cx-8,nextY=cy-8;
      if(!buildSeaMesh(false,nextX,nextY,distantSea))return false;
      seaBlockX=nextX;seaBlockY=nextY;
      log("Distant sea rebuilt around water cell %d %d",cx,cy);
    }
    if(!buildSeaMesh(true,seaBlockX,seaBlockY,nearSea))return false;
    oceanReady=true;return true;
  }
  void drawSea(remixapi_MeshHandle mesh) {
    if(!mesh)return;
    remixapi_InstanceInfo instance{};instance.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
    instance.mesh=mesh;instance.doubleSided=1;
    instance.categoryFlags=REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_ANTI_CULLING|REMIXAPI_INSTANCE_CATEGORY_BIT_ANIMATED_WATER;
    instance.transform.matrix[0][0]=1;instance.transform.matrix[1][1]=1;instance.transform.matrix[2][2]=1;
    lastStatus=api.DrawInstance(&instance);
    if(lastStatus!=REMIXAPI_ERROR_CODE_SUCCESS){failed=true;log("Sea draw failed %d",lastStatus);}
  }
  void updatePublishedCoverage(float* frame) {
    // The CPU-owned transport frame persists across submissions. Sample each
    // coarse cell and fine vertex only when the geometry or coverage changes.
    // Compare the native tables exactly so a level reload also invalidates it.
    const CoverageKey key{originX,originY,field.spacing,fineStart(),fineSpacing(),mode};
    const auto* cells=reinterpret_cast<const void*>(0x864C70);
    const auto* levels=reinterpret_cast<const void*>(0x78D658);
    const bool unchanged=mode==0||
        (!std::memcmp(coverageCells.data(),cells,sizeof(coverageCells))&&
         !std::memcmp(coverageLevels.data(),levels,sizeof(coverageLevels)));
    if(coverageKey==key&&unchanged)return;
    coverageKey=key;
    if(mode!=0&&!unchanged){
      std::memcpy(coverageCells.data(),cells,sizeof(coverageCells));
      std::memcpy(coverageLevels.data(),levels,sizeof(coverageLevels));
    }
    for(int y=0;y<60;++y)for(int x=0;x<60;++x){
      float level;
      frame[watergpu::kCoarseMask+y*60+x]=mode==0||
          nativeWater(originX+(x+.5f)*key.spacing,originY+(y+.5f)*key.spacing,level)?1.f:0.f;
    }
    for(int y=0;y<91;++y)for(int x=0;x<91;++x){
      float level;
      frame[watergpu::kFineWet+y*91+x]=mode==0||
          nativeWater(originX+key.fineBase+x*key.fineStep,originY+key.fineBase+y*key.fineStep,level)?1.f:0.f;
    }
  }

  bool publishGpuSurface(float dt) {
    if(testSkipWaterDraw){gpuBridge.deactivate();return false;}
    auto& frame=gpuBridge.frame;
    float* f=frame.data;
    f[0]=originX;f[1]=originY;f[2]=baseZ;f[3]=field.spacing;
    f[4]=waveTime;f[5]=controls.amplitude;f[6]=controls.wavelength;f[7]=controls.steepness;
    f[8]=fineStart();f[9]=fineSpacing();f[10]=float(fineHalfCells());
    f[11]=field.circular?1.f:0.f;f[12]=field.extent;f[13]=0;f[14]=footWake.lifetime;f[15]=0;
    watergpu::prepareWaveConstants(f);
    for(uint32_t i=0;i<watergpu::kCoarseCount;++i){
      f[watergpu::kHeight+i]=field.height[i];
      f[watergpu::kWet+i]=field.wet[i]?1.f:0.f;
      f[watergpu::kFade+i]=field.fade[i];
    }
    updatePublishedCoverage(f);
    for(uint32_t i=0;i<90u*90u;++i)f[watergpu::kFineMask+i]=fineMask[i]?1.f:0.f;
    static_assert(sizeof(FootWake::Section)==8*sizeof(float)&&sizeof(FootWake::Splash)==4*sizeof(float));
    std::memcpy(f+watergpu::kSections,footWake.sections.data(),sizeof(footWake.sections));
    std::memcpy(f+watergpu::kSplashes,footWake.splashes.data(),sizeof(footWake.splashes));
    gpuBridge.uploadWaterMap(nativeWater);
    return gpuBridge.publish(field,surfaceFoam.field,dt,surfaceFoam.lifetime,foamEnabled);
  }
  void draw() {
    if(testSkipWaterDraw)return;
    if(mode==2&&oceanReady){drawSea(distantSea);drawSea(nearSea);}
    if(snapshotMs>=0){
    for(int y=0;y<WaveField::size;++y)for(int x=0;x<WaveField::size;++x){
      const float px=x*field.spacing,py=y*field.spacing;
      auto wave=snapshotMs<0&&field.wet[y*WaveField::size+x]?oceanWave(originX+px,originY+py,waveTime,controls.amplitude,controls.wavelength,controls.steepness):WaveOffset{};
      const float edge=std::min({px,py,field.extent-px,field.extent-py});
      const float a=std::clamp(edge/9.0f,0.0f,1.0f);
      const float fade=field.circular?field.fade[y*WaveField::size+x]:a*a*(3-2*a);
      if(!field.wet[y*WaveField::size+x])wave={};
      surfacePositions[y*WaveField::size+x]={px+wave.x*fade,py+wave.y*fade,field.at(x,y)+wave.z*fade};
    }
    std::array<WaveOffset,finePointsPerSide*finePointsPerSide> finePoints{};
    const bool haveFineWater=std::any_of(meshes.begin()+coarseTileCount,meshes.end(),[](auto mesh){return mesh!=nullptr;});
    if(haveFineWater){
    // One splat pass over the live sections replaces a scan of all of them per
    // lattice point; rasterize() was verified to return exactly what height()
    // returns on this lattice.
    if(snapshotMs<0)footWake.rasterize(wakeGrid.data(),finePointsPerSide,
        originX+fineStart(),originY+fineStart(),fineSpacing());
    for(int y=0;y<finePointsPerSide;++y)for(int x=0;x<finePointsPerSide;++x){
      const float px=fineStart()+x*fineSpacing(),py=fineStart()+y*fineSpacing();
      const float gx=px/field.spacing,gy=py/field.spacing;
      const int ix=std::min(int(gx),59),iy=std::min(int(gy),59);
      const float fx=gx-ix,fy=gy-iy;
      const auto a=surfacePositions[iy*61+ix],b=surfacePositions[iy*61+ix+1],c=surfacePositions[(iy+1)*61+ix],d=surfacePositions[(iy+1)*61+ix+1];
      auto mix=[&](float av,float bv,float cv,float dv){return (1-fy)*(av+(bv-av)*fx)+fy*(cv+(dv-cv)*fx);};
      auto& p=finePoints[y*finePointsPerSide+x];p={mix(a.x,b.x,c.x,d.x),mix(a.y,b.y,c.y,d.y),mix(a.z,b.z,c.z,d.z)};
      const float edge=std::min({x,y,fineCellsPerSide-x,fineCellsPerSide-y})*fineSpacing();
      float fade=std::clamp(edge/.7f,0.0f,1.0f);fade=fade*fade*(3-2*fade);
      float level;
      if(snapshotMs<0&&(mode==0||nativeWater(originX+px,originY+py,level)))p.z+=wakeGrid[y*finePointsPerSide+x]*fade;
    }
    }
    for(int tile=0;tile<tileCount;++tile){
      if(!meshes[tile])continue;
      const bool fine=tile>=coarseTileCount;
      const int local=fine?tile-coarseTileCount:tile;
      const int tx=fine?local%fineTilesPerSide:local%coarseTilesPerSide;
      const int ty=fine?local/fineTilesPerSide:local/coarseTilesPerSide;
      for(int y=0;y<16;++y)for(int x=0;x<16;++x){
        const int ix=x+tx*15,iy=y+ty*15;
        const float px=(fine?fineStart():0)+ix*(fine?fineSpacing():field.spacing),py=(fine?fineStart():0)+iy*(fine?fineSpacing():field.spacing);
        auto point=[&](int x,int y){return fine?finePoints[std::clamp(y,0,fineCellsPerSide)*finePointsPerSide+std::clamp(x,0,fineCellsPerSide)]:surfacePositions[std::clamp(y,0,60)*61+std::clamp(x,0,60)];};
        const auto l=point(ix-1,iy),r=point(ix+1,iy),d=point(ix,iy-1),u=point(ix,iy+1),p=point(ix,iy);
        const WaveOffset tx{r.x-l.x,r.y-l.y,r.z-l.z},ty{u.x-d.x,u.y-d.y,u.z-d.z};
        float nx=tx.y*ty.z-tx.z*ty.y,ny=tx.z*ty.x-tx.x*ty.z,nz=tx.x*ty.y-tx.y*ty.x;
        const float inv=1/std::sqrt(std::max(nx*nx+ny*ny+nz*nz,1e-8f));nx*=inv;ny*=inv;nz*=inv;
        if(fine){
          const float edge=std::min({ix,iy,fineCellsPerSide-ix,fineCellsPerSide-iy})*fineSpacing();
          float blend=std::clamp(edge/.7f,0.0f,1.0f);blend=blend*blend*(3-2*blend);
          if(blend<1){
            auto coarseNormal=[&](int x,int y){
              auto atPoint=[&](int a,int b){return surfacePositions[std::clamp(b,0,60)*61+std::clamp(a,0,60)];};
              const auto l=atPoint(x-1,y),r=atPoint(x+1,y),d=atPoint(x,y-1),u=atPoint(x,y+1);
              const WaveOffset a{r.x-l.x,r.y-l.y,r.z-l.z},b{u.x-d.x,u.y-d.y,u.z-d.z};
              WaveOffset n{a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};
              const float k=1/std::sqrt(std::max(n.x*n.x+n.y*n.y+n.z*n.z,1e-8f));
              return WaveOffset{n.x*k,n.y*k,n.z*k};
            };
            const float gx=px/field.spacing,gy=py/field.spacing;const int cx=int(gx),cy=int(gy);
            const auto a=coarseNormal(cx,cy),b=coarseNormal(cx+1,cy),c=coarseNormal(cx,cy+1),d=coarseNormal(cx+1,cy+1);
            auto mix=[&](float a,float b,float c,float d){return (1-(gy-cy))*(a+(b-a)*(gx-cx))+(gy-cy)*(c+(d-c)*(gx-cx));};
            nx=nx*blend+mix(a.x,b.x,c.x,d.x)*(1-blend);ny=ny*blend+mix(a.y,b.y,c.y,d.y)*(1-blend);nz=nz*blend+mix(a.z,b.z,c.z,d.z)*(1-blend);
            const float k=1/std::sqrt(std::max(nx*nx+ny*ny+nz*nz,1e-8f));nx*=k;ny*=k;nz*=k;
          }
        }
        const float a=1/(1+nz);
        auto& m=bones[y*16+x].matrix;
        // Minimal rotation maps the rest normal to the height-field normal.
        m[0][0]=1-nx*nx*a;m[0][1]=-nx*ny*a;m[0][2]=nx;
        m[1][0]=-nx*ny*a;m[1][1]=1-ny*ny*a;m[1][2]=ny;
        m[2][0]=-nx;m[2][1]=-ny;m[2][2]=nz;
        m[0][3]=p.x-m[0][0]*px-m[0][1]*py;
        m[1][3]=p.y-m[1][0]*px-m[1][1]*py;
        m[2][3]=p.z-m[2][0]*px-m[2][1]*py;
      }
      remixapi_InstanceInfoBoneTransformsEXT skin{};
      skin.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_BONE_TRANSFORMS_EXT;
      skin.boneTransforms_values=bones.data();skin.boneTransforms_count=bones.size();
      remixapi_InstanceInfo instance{};instance.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;instance.pNext=&skin;
      instance.mesh=meshes[tile];instance.doubleSided=1;
      instance.categoryFlags=REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_ANTI_CULLING|REMIXAPI_INSTANCE_CATEGORY_BIT_ANIMATED_WATER;
      instance.transform.matrix[0][0]=1;instance.transform.matrix[1][1]=1;instance.transform.matrix[2][2]=1;
      instance.transform.matrix[0][3]=originX;instance.transform.matrix[1][3]=originY;instance.transform.matrix[2][3]=baseZ;
      lastStatus=api.DrawInstance(&instance);
      if(lastStatus!=REMIXAPI_ERROR_CODE_SUCCESS){failed=true;log("Draw failed %d",lastStatus);return;}
      ++drawCount;
    }
    } // Runtime supplies the local GPU mesh after a current IPC acknowledgement.
    if(ballActive&&snapshotMs<0){
      remixapi_InstanceInfo ball{};ball.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;ball.mesh=ballMesh;
      ball.categoryFlags=REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_ANTI_CULLING;
      ball.transform.matrix[0][0]=1;ball.transform.matrix[1][1]=1;ball.transform.matrix[2][2]=1;
      ball.transform.matrix[0][3]=originX+ballX;ball.transform.matrix[1][3]=originY+ballY;ball.transform.matrix[2][3]=baseZ+ballZ;
      lastStatus=api.DrawInstance(&ball);
      if(lastStatus!=REMIXAPI_ERROR_CODE_SUCCESS){failed=true;log("Sphere draw failed %d",lastStatus);}
    }
  }
};
WaterLab lab;

#if defined(VC_WATER_QA)
// Test candidates only. Exercise the real water-effects queue independently
// of the game's downstream bullet tracer and native explosion visuals.
extern "C" void __cdecl RemixCoreVC_QAWaterTrace(
    int projectile,float fromX,float fromY,float fromZ,float toX,float toY,float toZ) {
  lab.weaponTrace(CVector(fromX,fromY,fromZ),CVector(toX,toY,toZ),
      projectile?WeaponWaterEvent::Projectile:WeaponWaterEvent::Bullet);
}

extern "C" void __cdecl RemixCoreVC_QAWaterBlast(
    float x,float y,float z,float radius) {
  lab.weaponExplosion(CVector(x,y,z),radius);
}
#endif

size_t takeWeaponSprays(std::array<WeaponSpray,kWeaponSprayCount>& sprays){
  return lab.collectWeaponSprays(sprays);
}

bool boatSternWashSurface(float x,float y,float z,float& level){
  return lab.sternWashSurface(x,y,z,level);
}

void __cdecl weaponTrace(CVector* from,CVector* to,int weapon,CEntity* shooter){
  if(from&&to)lab.weaponTrace(*from,*to,WeaponWaterEvent::Bullet);
  CBulletTraces::AddTrace(from,to,weapon,shooter);
}

bool __cdecl sniperTrace(const CVector& from,const CVector& to,CColPoint& point,CEntity*& entity,
    bool buildings,bool vehicles,bool peds,bool objects,bool dummies,bool seeThrough,
    bool cameraIgnore,bool shootThrough){
  const bool hit=CWorld::ProcessLineOfSight(from,to,point,entity,buildings,vehicles,peds,
    objects,dummies,seeThrough,cameraIgnore,shootThrough);
  lab.weaponTrace(from,hit?point.m_vecPoint:to,WeaponWaterEvent::Bullet);
  return hit;
}

void __cdecl weaponProjectiles(){
  // Compare the native 32-slot array's saved positions before and after it
  // steps, so a projectile blocked by collision does not splash beyond it.
  static std::array<bool,32> entered{};
  if(!lab.weaponEffectsActive()){
    entered={};
    CProjectileInfo::Update();
    return;
  }
  std::array<CProjectileInfo,32> before{};
  for(size_t i=0;i<before.size();++i)
    before[i]=CProjectileInfo::ms_apProjectile[i];
  CProjectileInfo::Update();
  for(size_t i=0;i<before.size();++i){
    const auto& old=before[i];
    const auto& next=CProjectileInfo::ms_apProjectile[i];
    if(!old.bInUse||!next.bInUse||old.nWeaponId!=next.nWeaponId||
       old.pSource!=next.pSource||old.dwTimer!=next.dwTimer){
      entered[i]=false;
      continue;
    }
    if(entered[i]||next.nWeaponId==WEAPONTYPE_TEARGAS)continue;
    entered[i]=lab.weaponTrace(old.vecPos,next.vecPos,WeaponWaterEvent::Projectile);
  }
}

void __cdecl weaponDetonation(const CVector& pos,float radius,float power,CEntity* source,bool triggerBombs){
  const CVector effectPosition=pos;
  CWorld::TriggerExplosion(pos,radius,power,source,triggerBombs);
  lab.weaponExplosion(effectPosition,radius);
}

bool installWeaponCall(uintptr_t site,uintptr_t expected,uintptr_t hook){
  auto* call=reinterpret_cast<uint8_t*>(site);
  if(!readable(call,5)||*call!=0xe8)return false;
  int32_t target=0;
  std::memcpy(&target,call+1,sizeof(target));
  if(site+5+target!=expected)return false;
  DWORD protection=0;
  if(!VirtualProtect(call,5,PAGE_EXECUTE_READWRITE,&protection))return false;
  const int32_t displacement=static_cast<int32_t>(hook-site-5);
  std::memcpy(call+1,&displacement,sizeof(displacement));
  FlushInstructionCache(GetCurrentProcess(),call,5);
  DWORD ignored=0;
  VirtualProtect(call,5,protection,&ignored);
  return true;
}

void installWeaponEffects(){
  // Only the retail game's weapon call sites. Other users of the native
  // world LOS routine and trace API keep their original behavior.
  for(uintptr_t site:{0x5cbb9e,0x5cbf59,0x5ce162,0x5ced6c,0x5cf1d5,0x5d0097})
    weaponTraceHooks+=installWeaponCall(site,0x573d40,reinterpret_cast<uintptr_t>(&weaponTrace));
  weaponSniperHook=installWeaponCall(0x5c3f8d,0x4d92d0,reinterpret_cast<uintptr_t>(&sniperTrace));
  weaponProjectileHook=installWeaponCall(0x5d4dba,0x5c6a20,reinterpret_cast<uintptr_t>(&weaponProjectiles));
  for(uintptr_t site:{0x5c4c65,0x5c6661})
    weaponDetonationHooks+=installWeaponCall(site,0x4d82d0,reinterpret_cast<uintptr_t>(&weaponDetonation));
}

void __cdecl farWater(){if(!lab.replacesNativeWater())originalFarWater();}
void __cdecl nearWater(){if(!lab.replacesNativeWater())originalNearWater();}
void __cdecl renderScene() {
  lab.prepareFrame();
  originalScene();
  lab.tick();
}
bool install() {
  // initGameEvent also runs when starting a new game in the same process.
  // Recapturing an already patched CALL would make originalScene point at
  // renderScene (and likewise for both water calls), causing infinite recursion.
  static bool installed = false;
  if(installed)return true;

  const unsigned char signature[]={0x53,0x56,0x57,0x55,0x81,0xEC,0xF0,0x03,0x00,0x00};
  if(!readable(reinterpret_cast<void*>(0x4B1070),sizeof(signature))||memcmp(reinterpret_cast<void*>(0x4B1070),signature,sizeof(signature)))return false;
  struct CallPatch {
    uintptr_t address;
    SceneFn hook;
    SceneFn* original;
    SceneFn target = nullptr;
    DWORD protection = 0;
  };
  CallPatch patches[] = {
    {0x4A604A, renderScene, &originalScene},
    {0x4A6594, farWater, &originalFarWater},
    {0x4A65AE, nearWater, &originalNearWater},
  };
  // Validate the entire batch before touching code or publishing original targets.
  for(auto& patch:patches){
    auto call=reinterpret_cast<uint8_t*>(patch.address);
    if(!readable(call,5)||*call!=0xE8)return false;
    int32_t displacement;
    memcpy(&displacement,call+1,sizeof(displacement));
    patch.target=reinterpret_cast<SceneFn>(patch.address+5+displacement);
    if(!readable(reinterpret_cast<void*>(patch.target),1))return false;
    for(const auto& own:patches)if(patch.target==own.hook)return false;
  }
  // Acquire all pages first, so a protection failure cannot leave a partial
  // install whose next attempt captures our own hooks. Sites share a page;
  // restore protections in reverse acquisition order.
  size_t acquired=0;
  for(;acquired<std::size(patches);++acquired){
    auto& patch=patches[acquired];
    if(!VirtualProtect(reinterpret_cast<void*>(patch.address),5,PAGE_EXECUTE_READWRITE,&patch.protection))break;
  }
  const bool ready=acquired==std::size(patches);
  if(ready){
    for(const auto& patch:patches)*patch.original=patch.target;
    for(const auto& patch:patches){
      const int32_t displacement=int32_t(reinterpret_cast<uintptr_t>(patch.hook)-patch.address-5);
      memcpy(reinterpret_cast<void*>(patch.address+1),&displacement,sizeof(displacement));
      FlushInstructionCache(GetCurrentProcess(),reinterpret_cast<void*>(patch.address),5);
    }
    installed=true;
  }
  while(acquired){
    const auto& patch=patches[--acquired];
    DWORD ignored=0;
    VirtualProtect(reinterpret_cast<void*>(patch.address),5,patch.protection,&ignored);
  }
  if(ready)installWeaponEffects();
  return ready;
}
}
// DllMain removed: the unified host calls install() from initGameEvent.
