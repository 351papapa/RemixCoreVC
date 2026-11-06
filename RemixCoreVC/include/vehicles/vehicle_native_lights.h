#pragma once
#include "headlight_corona_merge.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <unordered_map>
#include <vector>
#ifndef VEHLIGHTS_NATIVE_TEST
#include "CPointLights.h"
#include "CCoronas.h"
#include "CCamera.h"
#include "CWorld.h"
#include "CColPoint.h"
#endif

namespace vehnative {

// Native units: RGB intensity 0..2, corona size and light range in world units.
static float s_hlIntensity=1.0f,s_hlCoronaSizeX=1.2f,s_hlCoronaSizeY=1.2f;
static float s_hlConeAngle=70.0f,s_hlConeSoftness=0.2f,s_hlFocusExponent=2.0f;
static float s_tlIntensity=0.45f,s_tlCoronaSize=0.22f;
static float s_blIntensity=0.8f,s_blCoronaSize=0.3f;
static float s_rvIntensity=0.7f,s_rvCoronaSize=0.25f;
static float s_indIntensity=0.65f,s_indCoronaSize=0.25f;
static float s_fogIntensity=0.8f,s_fogCoronaSize=0.35f;
static float s_cpIntensity=0.25f,s_cpCoronaSize=0.08f;
static bool s_sirenEnable=true,s_sirenLightEnable=true;
static int s_sirenStepMs=256;
static float s_sirenIntensity=0.9f,s_sirenCoronaSize=0.35f;
// Compatibility arguments used by the copied light-state helpers. Native lights
// have no Remix volumetric-radiance parameter; these do not scale brightness.
static float s_vol_Headlight=1,s_vol_Taillight=1,s_vol_Brakelight=1,s_vol_Reversing=1;
static float s_vol_Indicator=1,s_vol_Foglight=1,s_vol_Carplate=1,s_sirenVolumetricScale=1;
static float s_farClip=160.0f,s_headRange=14.0f,s_pointRange=6.0f,s_sirenRange=8.0f;
static unsigned s_maxCoronas=24,s_maxPoints=12;
static float s_headlightMergeDistance=0.4f;
static bool s_coronas=true,s_points=true,s_losCheck=true,s_reflections=true,s_configLoaded=false;
static unsigned s_frame=0;
struct Light {
    CVehicle* vehicle; unsigned id; CVector pos,dir; float r,g,b,a,intensity,size,range;
    bool directional;float cone;bool taxiRoof=false;
};
struct Identity {unsigned id,lastSeen;};
static std::vector<Light> s_lights;
static std::unordered_map<CVehicle*,unsigned> s_headlightGroups;
static void SetHeadlightGroupCount(CVehicle* v,unsigned count){s_headlightGroups[v]=count;}
struct LightPose {CVector origin,forward;bool bike;unsigned handlingFlags;};
static std::unordered_map<CVehicle*,LightPose> s_lightPoses;
static void SetLightPose(CVehicle* v,CVector origin,CVector forward,bool bike,unsigned flags){
    float length=std::sqrt(forward.x*forward.x+forward.y*forward.y+forward.z*forward.z);
    if(length>0.0001f)forward/=length;
    s_lightPoses[v]={origin,forward,bike,flags};
}
static std::unordered_map<uint64_t,size_t> s_current;
static std::unordered_map<uint64_t,Identity> s_ids;
static unsigned s_nextId=0xE7000000u;
static FILE* s_log=nullptr;
static float Clamp(float x,float lo,float hi) {return std::isfinite(x)?(std::max)(lo,(std::min)(hi,x)):lo;}
static float DistanceSq(const CVector& a,const CVector& b) {float x=a.x-b.x,y=a.y-b.y,z=a.z-b.z;return x*x+y*y+z*z;}
static uint64_t Key(CVehicle* v,unsigned id) {return (uint64_t(uintptr_t(v))<<32)|id;}
static float ReadFloat(const char* ini,const char* section,const char* key,float def,float lo,float hi) {
    char text[64];GetPrivateProfileStringA(section,key,"",text,sizeof(text),ini);
    if(!text[0])return def;char* end=nullptr;float f=strtof(text,&end);
    while(*end==' '||*end=='\t')++end;
    return end==text||*end||!std::isfinite(f)?def:Clamp(f,lo,hi);
}
static void LoadConfig() {
    if(s_configLoaded)return;s_configLoaded=true;
    char ini[MAX_PATH]={};GetModuleFileNameA(nullptr,ini,MAX_PATH);
    char* end=strrchr(ini,'\\');if(!end)return;strcpy_s(end+1,MAX_PATH-(end+1-ini),"VehLights.ini");
    s_headlightMergeDistance=ReadFloat(ini,"Headlight","CoronaMergeDistance",0.4f,0,2);
    s_coronas=GetPrivateProfileIntA("NativeLights","Coronas",1,ini)!=0;
    s_points=GetPrivateProfileIntA("NativeLights","PointLights",1,ini)!=0;
    s_losCheck=GetPrivateProfileIntA("NativeLights","CoronaCheckObstacles",1,ini)!=0;
    s_reflections=GetPrivateProfileIntA("NativeLights","CoronaReflections",1,ini)!=0;
    s_farClip=ReadFloat(ini,"NativeLights","CoronaDrawDistance",160,20,500);
    s_maxCoronas=(unsigned)Clamp((float)GetPrivateProfileIntA("NativeLights","MaxCoronasPerFrame",24,ini),0,48);
    s_maxPoints=(unsigned)Clamp((float)GetPrivateProfileIntA("NativeLights","MaxPointLightsPerFrame",12,ini),0,32);
    s_headRange=ReadFloat(ini,"NativeLights","HeadlightRange",14,0.5f,40);
    s_pointRange=ReadFloat(ini,"NativeLights","PointLightRange",6,0.5f,30);
    s_sirenRange=ReadFloat(ini,"NativeLights","SirenRange",8,0.5f,30);
    struct Config {const char* name;float* intensity;float* size;};
    Config configs[]={{"Headlight",&s_hlIntensity,&s_hlCoronaSizeX},{"Taillight",&s_tlIntensity,&s_tlCoronaSize},
      {"Brake",&s_blIntensity,&s_blCoronaSize},{"Reverse",&s_rvIntensity,&s_rvCoronaSize},
      {"Indicator",&s_indIntensity,&s_indCoronaSize},{"Fog",&s_fogIntensity,&s_fogCoronaSize},
      {"Carplate",&s_cpIntensity,&s_cpCoronaSize},{"Siren",&s_sirenIntensity,&s_sirenCoronaSize}};
    for(auto& c:configs){*c.intensity=ReadFloat(ini,c.name,"Intensity",*c.intensity,0,2);*c.size=ReadFloat(ini,c.name,"CoronaSize",*c.size,0,2);}
    s_hlCoronaSizeY=s_hlCoronaSizeX;
    s_sirenEnable=GetPrivateProfileIntA("Siren","Enabled",1,ini)!=0;
    s_sirenLightEnable=GetPrivateProfileIntA("Siren","Lights",1,ini)!=0;
    s_sirenStepMs=(int)Clamp((float)GetPrivateProfileIntA("Siren","StepMs",256,ini),20,5000);
    s_hlConeAngle=ReadFloat(ini,"Headlight","CoronaConeAngle",70,10,170);
    char log[MAX_PATH];strcpy_s(log,ini);end=strrchr(log,'\\');strcpy_s(end+1,MAX_PATH-(end+1-log),"VehLights.log");
    fopen_s(&s_log,log,"w");if(s_log){fprintf(s_log,"VehLights native VC: coronas=%d points=%d, budgets=%u/%u, native point pool=32; no Remix API.\n",s_coronas,s_points,s_maxCoronas,s_maxPoints);fflush(s_log);}
}
static bool InRange(CVehicle* v) {return DistanceSq(v->GetPosition(),TheCamera.GetPosition())<=(s_farClip+10)*(s_farClip+10);}
static void Reset() {s_lights.clear();s_current.clear();s_ids.clear();s_headlightGroups.clear();s_lightPoses.clear();}
static void BeginFrame() {LoadConfig();++s_frame;s_lights.clear();s_current.clear();s_headlightGroups.clear();s_lightPoses.clear();}
static unsigned CoronaId(const Light& l) {
    // Independent IDs keep custom coronas outside vanilla vehicle+0..15.
    auto key=Key(l.vehicle,l.id);auto it=s_ids.find(key);
    if(it==s_ids.end())it=s_ids.emplace(key,Identity{s_nextId++,s_frame}).first;
    it->second.lastSeen=s_frame;return it->second.id;
}
static void PrepareVehicle(CVehicle* v,bool customSiren) {
    if(!s_coronas)return;
    // Only update stock IDs belonging to this handled vehicle. World coronas and
    // unmodified sirens remain untouched by this per-vehicle cleanup.
    // Existing slots only: registering an absent ID with alpha zero can still
    // allocate a corona in VC. Use the verified 0x68 stride, never a short struct.
    unsigned char* pool=(unsigned char*)CCoronas::aCoronas;
    #ifndef VEHLIGHTS_NATIVE_TEST
    auto operand=(unsigned char*)0x5425BD;
    if(operand[0]==0x3B && operand[1]==0xB1)pool=(unsigned char*)(*(uintptr_t*)(operand+2)-0x0C);
    #endif
    for(unsigned i=0;i<56;++i) {
        unsigned char* slot=pool+i*0x68;unsigned id=*(unsigned*)(slot+0x0C);
        uintptr_t owner=(uintptr_t)v;
        bool main=id>=owner && id<owner+16;
        bool siren=customSiren && s_sirenEnable && id>=owner+21 && id<=owner+26;
        if(!main && !siren)continue;
        CVector p=*(CVector*)slot;
        CCoronas::RegisterCorona(id,0,0,0,0,p,0,s_farClip+20,(unsigned char)0,0,0,0,0,0,false,1.5f);
    }
}
static void Submit(Light light) {
    if(!std::isfinite(light.pos.x)||!std::isfinite(light.pos.y)||!std::isfinite(light.pos.z))return;
    light.a=Clamp(light.a,0,255);light.intensity=Clamp(light.intensity,0,2);light.size=Clamp(light.size,0,2);
    if(light.a<=0||light.intensity<=0)return;
    if(DistanceSq(light.pos,TheCamera.GetPosition())>s_farClip*s_farClip)return;
    auto key=Key(light.vehicle,light.id);auto it=s_current.find(key);
    if(it!=s_current.end()){s_lights[it->second]=light;return;}
    if(s_lights.size()>=2048)return;
    s_current.emplace(key,s_lights.size());s_lights.push_back(light);
}
inline void DrawSphereLight(CVehicle* v,unsigned id,float x,float y,float z,float r,float g,float b,float a,float intensity,float size,float =1) {
    const bool indicator=id>=58000 && id<62000;
    float range=(!indicator && (id>=5300 || id<5000))?s_sirenRange:s_pointRange;
    Submit({v,id,CVector(x,y,z),CVector(0,0,0),r,g,b,a,intensity,size,range,false,180});
}
// A plate mesh is an illuminated surface, not a visible light bulb.
inline void DrawPlateLight(CVehicle* v,unsigned id,float x,float y,float z,float r,float g,float b,float intensity) {
    Submit({v,id,CVector(x,y,z),CVector(0,0,0),r,g,b,255,intensity,0,2.0f,false,180});
}
// Stock VC taxi values, with independently owned corona IDs and authored position.
inline void DrawTaxiLight(CVehicle* v,unsigned id,const CVector& pos){
    Submit({v,id,pos,CVector(0,0,0),255.f,255.f,127.5f,255.f,1.f,0.8f,10.f,false,180.f,true});
}
inline void DrawDiscLight(CVehicle* v,unsigned id,float x,float y,float z,float dx,float dy,float dz,
 float,float,float,float r,float g,float b,float a,float intensity,float sx,float sy,float cone,float,float,float =1) {
    CVector dir(dx,dy,dz);float len=sqrtf(dx*dx+dy*dy+dz*dz);
    if(!std::isfinite(len)||len<0.0001f)dir=v->GetForward();else dir/=len;
    Submit({v,id,CVector(x,y,z),dir,r,g,b,a,intensity,(std::max)(sx,sy),s_headRange,true,cone});
}
static void HideCoronaId(unsigned coronaId) {
    // Use the game's patched lookup: limit adjusters can relocate/expand the pool.
    // VC returns without allocating if an absent ID is registered with alpha=0.
    CVector position(0.f,0.f,0.f);
    CCoronas::RegisterCorona(coronaId,0,0,0,0,position,0,s_farClip,
        (unsigned char)0,0,0,0,0,0,false,1.5f);
}
static void HideOwnCorona(const Light& l) {auto it=s_ids.find(Key(l.vehicle,l.id));if(it!=s_ids.end())HideCoronaId(it->second.id);}
static bool IsRearFacingLight(unsigned id) {
    return id==5110 || id==5111 || (id>=5120 && id<=5127) || id==5130 || id==5131;
}
static bool CoronaSightClear(const Light& l,const CVector& camera) {
    CColPoint hit{};CEntity* entity=nullptr;
    auto savedIgnore=CWorld::pIgnoreEntity;CWorld::pIgnoreEntity=nullptr;
    bool blocked=CWorld::ProcessLineOfSight(camera,l.pos,hit,entity,true,true,true,true,true,false,false,false);
    CWorld::pIgnoreEntity=savedIgnore;
    if(!blocked)return true;
    // Lamp nodes may sit slightly inside their own coarse collision mesh.
    // Tolerance applies ONLY to the emitting vehicle, never another blocker.
    return entity==(CEntity*)l.vehicle && DistanceSq(hit.m_vecPoint,l.pos)<=0.35f*0.35f;
}
static void EndFrame() {
    CVector camera=TheCamera.GetPosition();
    std::stable_sort(s_lights.begin(),s_lights.end(),[&](const Light& a,const Light& b){return DistanceSq(a.pos,camera)<DistanceSq(b.pos,camera);});
    // Choose stable lamp IDs, independent of camera-distance sorting. Only
    // merge halos; every original Light still reaches the point-light branch.
    std::vector<headlightmerge::Candidate> candidates;
    for(const auto& l:s_lights){
        auto found=s_lightPoses.find(l.vehicle);
        auto pose=found==s_lightPoses.end()?LightPose{l.vehicle->GetPosition(),l.vehicle->GetForward(),false,0}:found->second;
        auto view=camera-pose.origin,toCam=camera-l.pos,offset=l.pos-pose.origin;
        auto right=l.vehicle->GetRight();
        float length=std::sqrt(DistanceSq(camera,pose.origin));
        float facing=length>0.001f?(view.x*pose.forward.x+view.y*pose.forward.y+view.z*pose.forward.z)/length:0;
        bool eligible=l.directional && l.a>0.1f && l.size>0 && l.intensity>0 &&
            (l.r>0||l.g>0||l.b>0) && facing>0.97f && length<30.f &&
            toCam.x*pose.forward.x+toCam.y*pose.forward.y+toCam.z*pose.forward.z>0;
        if(eligible && s_losCheck)eligible=CoronaSightClear(l,camera);
        candidates.push_back({uint64_t(uintptr_t(l.vehicle)),l.id,
            offset.x*right.x+offset.y*right.y+offset.z*right.z>0,eligible,l.pos.x,l.pos.y,l.pos.z});
    }
    const auto keepHeadlight=headlightmerge::Select(candidates,s_headlightMergeDistance);
    size_t lightIndex=0;
    unsigned coronaCount=0,pointCount=0;
    for(const auto& l:s_lights) {
        const size_t currentIndex=lightIndex++;
        if(l.r==0 && l.g==0 && l.b==0) {
            auto it=s_ids.find(Key(l.vehicle,l.id));
            if(it!=s_ids.end())it->second.lastSeen=s_frame;
            HideOwnCorona(l);continue; // No corona/pointlight budget spent on an off lamp.
        }
        float alpha=l.a;
        auto poseIt=s_lightPoses.find(l.vehicle);
        const LightPose pose=poseIt==s_lightPoses.end()?LightPose{l.vehicle->GetPosition(),l.vehicle->GetForward(),false,0}:poseIt->second;
        CVector fromVehicle=camera-pose.origin;
        float coronaAngle=0,coronaRange=s_farClip;
        float red=l.r,green=l.g,blue=l.b;
        if(l.taxiRoof){red=128;green=128;blue=0;coronaRange=(std::min)(s_farClip,50.f);}
        if(IsRearFacingLight(l.id)) {
            if(fromVehicle.x*pose.forward.x+fromVehicle.y*pose.forward.y+fromVehicle.z*pose.forward.z>=0)alpha=0;
        }
        if(l.directional) {
            auto groups=s_headlightGroups.find(l.vehicle);
            if(groups!=s_headlightGroups.end() && groups->second>1)alpha*=0.5f;
            // Original VC headlight-line rules; ownership and H switching remain ours.
            float length=std::sqrt(DistanceSq(camera,pose.origin));
            float facing=length>0.001f?(fromVehicle.x*pose.forward.x+fromVehicle.y*pose.forward.y+fromVehicle.z*pose.forward.z)/length:0;
            CVector toCam=camera-l.pos;
            if(facing<=0.97f||length>=30.0f||toCam.x*pose.forward.x+toCam.y*pose.forward.y+toCam.z*pose.forward.z<=0)alpha=0;
            float behindness=Clamp(-facing,-1,1);
            coronaAngle=std::acos(pose.bike?std::abs(behindness):behindness);
            coronaRange=(std::min)(s_farClip,45.0f*TheCamera.m_fLODDistMultiplier);
            if(pose.handlingFlags&0x8000u){red=150;green=150;blue=195;}
            else {red=160;green=160;blue=140;}
        }
        if(l.directional && !keepHeadlight[currentIndex])alpha=0;
        if(!l.directional && s_coronas && s_losCheck && alpha>0.1f && l.size>0 && coronaCount<s_maxCoronas && !CoronaSightClear(l,camera))alpha=0;
        // Remove an existing halo immediately when occluded or on its hidden side.
        if(alpha<=0.1f)HideOwnCorona(l);
        if(s_coronas && coronaCount<s_maxCoronas && alpha>0.1f && l.size>0) {
            CCoronas::RegisterCorona(CoronaId(l),(unsigned char)Clamp(red,0,255),(unsigned char)Clamp(green,0,255),(unsigned char)Clamp(blue,0,255),
              (unsigned char)Clamp(alpha*(std::min)(l.intensity,1.0f),0,255),l.pos,l.size,coronaRange,(unsigned char)(l.taxiRoof?1:(l.directional?4:0)),0,
              (unsigned char)s_reflections,(unsigned char)(l.directional?0:s_losCheck),0,coronaAngle,false,1.5f);
            ++coronaCount;
        }
        if(s_points && pointCount<s_maxPoints && CPointLights::NumLights<32 && (l.r>0 || l.g>0 || l.b>0) && DistanceSq(l.pos,camera)<22*22) {
            unsigned before=CPointLights::NumLights;float scale=l.intensity*l.a/(255.0f*255.0f);
            CPointLights::AddLight(l.directional?1:0,l.pos,l.dir,l.range,Clamp(l.r,0,255)*scale,Clamp(l.g,0,255)*scale,Clamp(l.b,0,255)*scale,0,l.taxiRoof);
            if(CPointLights::NumLights>before)++pointCount;
        }
    }
    // Preserve the source siren blink: an unsubmitted step must not leave a fading halo.
    for(const auto& id:s_ids)if(((unsigned)id.first>=5200 || ((unsigned)id.first>=5100 && (unsigned)id.first<=5105) || ((unsigned)id.first>=5120 && (unsigned)id.first<=5123) || (unsigned)id.first==5130 || (unsigned)id.first==5131) && s_current.find(id.first)==s_current.end())HideCoronaId(id.second.id);
    for(auto it=s_ids.begin();it!=s_ids.end();) {if(s_frame-it->second.lastSeen>120)it=s_ids.erase(it);else ++it;}
    if(s_log && (s_frame==1 || s_frame%600==0)){fprintf(s_log,"frame=%u candidates=%u coronasSubmitted=%u pointLightsAdded=%u nativeTotal=%u\n",s_frame,(unsigned)s_lights.size(),coronaCount,pointCount,CPointLights::NumLights);fflush(s_log);}
}
}

#ifndef VEHLIGHTS_NATIVE_TEST
#include "corona_headlight_filter.h"
#endif
