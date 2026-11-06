#pragma once
#include "CPed.h"
#include "CWorld.h"
#include "wheel_splash_policy.h"

namespace contactfx {
// Submit actual contacts in world space. The runtime projects them onto the
// user-classified Water Texture mesh or rendered wetness puddle on the GPU.
inline void FootSplash(CPed* ped,const CVector& position){
    const CVector direction(-ped->m_vecMoveSpeed.x,-ped->m_vecMoveSpeed.y,.08f);
    engineparticles::Observe(92,&position,&direction);
}

inline CPed* footPed = nullptr;
inline unsigned stepMask=0;
inline bool wetStep=false, audioInstalled=false;
inline void (__thiscall* originalAudio)(void*,int,unsigned short,float)=nullptr;
struct WetSole { CPed* ped{}; uint32_t time{}; };
inline std::array<WetSole,64> wetSoles;
inline unsigned nextWetSole=0;
inline void __fastcall Audio(void* audio,void*,int entity,unsigned short sound,float volume) {
    if(footPed && (sound==0x21 || sound==0x22)) stepMask |= sound==0x21?1u:2u;
    originalAudio(audio,entity,sound,volume);
}
inline void (__thiscall* originalFeet)(CPed*) = nullptr;
inline bool (__thiscall* originalWheel)(CAutomobile*, CColPoint&, unsigned) = nullptr;
using ShadowFn = void (__cdecl*)(unsigned char,RwTexture*,CVector*,float,float,float,float,short,unsigned char,unsigned char,unsigned char,float,unsigned,float);
inline ShadowFn originalShadow = nullptr;
struct Footprint { CVector pos{}, right{}, forward{}, normal{}; uint32_t time{}; int kind{-1}; float mirror{1}; };
inline std::array<Footprint,64> footprints;
inline unsigned nextFootprint = 0;
inline remixapi_MeshHandle footMeshes[3][32]{};
inline void Stamp(const CVector& position, CVector forward, int kind, float mirror) {
    if (!engineparticles::enabled || !engineparticles::ready || !Scene.m_pCamera) return;
    const auto* camera = RwFrameGetLTM(RwCameraGetFrame(Scene.m_pCamera));
    CVector delta = position - CVector(camera->pos.x,camera->pos.y,camera->pos.z);
    if (delta.Magnitude() > 25.f) return;
    const uint32_t now = CTimer::m_snTimeInMilliseconds;
    for (const auto& old : footprints) if (old.kind == kind && uint32_t(now-old.time)<80 && (old.pos-position).Magnitude()<.18f) return;
    CColPoint contact; CEntity* entity = nullptr;
    if (!CWorld::ProcessVerticalLine(position+CVector(0,0,.45f),position.z-.65f,contact,entity,true,false,false,true,false,false,nullptr)) return;
    if (contact.m_vNormal.z < .7f) return;
    const CVector n = contact.m_vNormal;
    const float dot = forward.x*n.x+forward.y*n.y+forward.z*n.z;
    forward -= n*dot;
    if (forward.Magnitude() < .01f) return;
    forward = forward * (1.f/forward.Magnitude());
    CVector right(forward.y*n.z-forward.z*n.y,forward.z*n.x-forward.x*n.z,forward.x*n.y-forward.y*n.x);
    footprints[nextFootprint++ % footprints.size()] = {contact.m_vecPoint+n*.012f,right,forward,n,now,kind,mirror};
}
inline void __fastcall Feet(CPed* ped,void*) {
    auto* previous=footPed; const unsigned previousMask=stepMask;const bool previousWet=wetStep;
    footPed=ped;stepMask=0;wetStep=false;
    __try {
        originalFeet(ped);
        const uint32_t now=CTimer::m_snTimeInMilliseconds;
        bool wet=wetStep;
        for(auto& sole:wetSoles) if(sole.ped==ped && uint32_t(now-sole.time)<900) {wet=true;break;}
        if(wetStep) wetSoles[nextWetSole++%wetSoles.size()]={ped,now};
        // Retail CPhysical+0x11c is reVC's m_nSurfaceTouched (SDK: m_nLastCollType).
        const bool inWater=ped->m_nLastCollType==19;
        if(stepMask && audioInstalled && ped->m_pRwClump) {
            auto* hierarchy=reinterpret_cast<RpHAnimHierarchy*(__cdecl*)(RpClump*)>(0x57f250)(ped->m_pRwClump);
            if(hierarchy) {
                auto* matrices=RpHAnimHierarchyGetMatrixArray(hierarchy);
                for(int side=0;side<2;++side) if((stepMask&(1u<<side)) && ped->m_apFrames[9+side] && matrices) {
                    const int index=RpHAnimIDGetIndex(hierarchy,ped->m_apFrames[9+side]->m_nNodeId);
                    if(index>=0 && index<hierarchy->numNodes) {
                        const auto& pos=matrices[index].pos;
                        FootSplash(ped,CVector(pos.x,pos.y,pos.z));
                        if(wet && !inWater) Stamp(CVector(pos.x,pos.y,pos.z),ped->up,1,side?-1.f:1.f);
                    }
                }
            }
        }
    } __finally { footPed=previous;stepMask=previousMask;wetStep=previousWet; }
}
inline void __cdecl Shadow(unsigned char type,RwTexture* texture,CVector* pos,float fx,float fy,float sx,float sy,
    short intensity,unsigned char red,unsigned char green,unsigned char blue,float distance,unsigned lifetime,float scale) {
    if (footPed && pos && (lifetime==3000 || lifetime==5000) && fx*fx+fy*fy < .12f) {
        const bool blood=red>200 && green==0 && blue==0;
        const CVector forward(footPed->up.x,footPed->up.y,0);
        Stamp(*pos,forward,blood?2:0,sx*sx+sy*sy>.014f?-1.f:1.f);
    }
    originalShadow(type,texture,pos,fx,fy,sx,sy,intensity,red,green,blue,distance,lifetime,scale);
}
inline bool __fastcall Wheel(CAutomobile* car,void*,CColPoint& point,unsigned arg) {
    const bool previous=engineparticles::wheelContext;
    const CVector previousPos=engineparticles::wheelPosition, previousDir=engineparticles::wheelDirection;
    const float side=(point.m_vecPoint.x-car->pos.x)*car->right.x+(point.m_vecPoint.y-car->pos.y)*car->right.y >= 0 ? 1.f:-1.f;
    const CVector direction = car->right*(side*.7f)-car->up*.65f+CVector(0,0,.7f);
    engineparticles::wheelContext=true;engineparticles::wheelPosition=point.m_vecPoint;engineparticles::wheelDirection=direction;
    bool result=false;
    const bool extendWater=engineparticles::enabled && engineparticles::ready && continueWheelWaterAtSpeed(arg,point.m_nSurfaceTypeB,car->m_vecMoveSpeed.Magnitude());
    __try {
        result=originalWheel(car,point,extendWater?1u:arg);
        // The original high-speed path returned zero before doing any work.
        // Keep that return value: callers use it to decide whether to emit smoke.
        if(extendWater)result=false;
    }
    __finally { engineparticles::wheelContext=previous;engineparticles::wheelPosition=previousPos;engineparticles::wheelDirection=previousDir; }
    if (engineparticles::enabled && engineparticles::ready && car->m_vecMoveSpeed.Magnitude()>=.035f)
        engineparticles::Observe(90,&point.m_vecPoint,&direction);
    return result;
}
inline void ObserveNative(int type,const CVector* pos) {
    if (footPed && pos && (type==46 || type==52)) {
        wetStep=true;
        FootSplash(footPed,*pos);
        if(audioInstalled)return;
        const CVector forward(footPed->up.x,footPed->up.y,0);
        const float side=(pos->x-footPed->pos.x)*footPed->right.x+(pos->y-footPed->pos.y)*footPed->right.y;
        Stamp(*pos,forward,1,side<0?-1.f:1.f);
    }
}
// Explicit NativeProbe only: exercise submission on real collision ground,
// without changing weather, health, or vehicle state. A dry ground query must
// produce no puddle layer even though its GPU emitter is submitted.
inline void Probe(const RwMatrix& camera) {
    CVector position(camera.pos.x+camera.at.x*4.f,camera.pos.y+camera.at.y*4.f,camera.pos.z);
    CColPoint contact; CEntity* entity=nullptr;
    if(!CWorld::ProcessVerticalLine(position+CVector(0,0,2),position.z-8,contact,entity,true,false,false,true,false,false,nullptr))return;
    const CVector direction(camera.right.x,camera.right.y,.8f);
    engineparticles::Observe(90,&contact.m_vecPoint,&direction);
    engineparticles::Observe(92,&contact.m_vecPoint,&direction);
    static uint32_t lastStamp=0;
    const uint32_t now=CTimer::m_snTimeInMilliseconds;
    if(uint32_t(now-lastStamp)>3000) {
        lastStamp=now;
        engineparticles::QueueExplosion(contact.m_vecPoint);
        const CVector forward(camera.at.x,camera.at.y,0);
        for(int kind=0;kind<3;++kind)
            Stamp(contact.m_vecPoint+CVector(camera.right.x,camera.right.y,0)*float(kind-1),forward,kind,1);
        engineparticles::Log("NativeProbe: contact emitters and three footprint kinds submitted (synthetic test).");
    }
}
inline bool BuildFeet() {
    // Small code-authored sole outline; no added footprint texture dependency.
    const float outline[][2]={{-.04f,-.14f},{.035f,-.14f},{.045f,-.10f},{.025f,-.025f},{.055f,.045f},{.06f,.11f},{.025f,.155f},{-.035f,.15f},{-.06f,.10f},{-.055f,.035f},{-.035f,-.035f},{-.05f,-.10f}};
    for(int kind=0;kind<3;++kind) for(int fade=0;fade<32;++fade) {
        if(footMeshes[kind][fade]) continue;
        remixapi_MaterialInfoOpaqueEXT opaque{}; opaque.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
        opaque.albedoConstant=kind==2?remixapi_Float3D{.3f,.005f,.003f}:kind==1?remixapi_Float3D{.08f,.09f,.1f}:remixapi_Float3D{.22f,.16f,.08f};
        opaque.opacityConstant=.45f*float((32-fade)*(32-fade))/1024.f; opaque.roughnessConstant=1;
        opaque.useDrawCallAlphaState=false; opaque.blendType_hasvalue=true; opaque.blendType_value=0; opaque.alphaTestType=7;
        remixapi_MaterialInfo material{}; material.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO; material.pNext=&opaque; material.hash=0x5643464F4F540000ULL+kind*32+fade;
        auto mat=vehremix::CreateMaterial(&material); if(!mat) return false;
        remixapi_HardcodedVertex vertices[13]{}; uint32_t indices[36]{};
        for(int i=0;i<13;++i) { vertices[i].normal[2]=1; vertices[i].color=0xffffffff; if(i) {vertices[i].position[0]=outline[i-1][0];vertices[i].position[1]=outline[i-1][1];} }
        for(int i=0;i<12;++i) {indices[i*3]=0;indices[i*3+1]=i+1;indices[i*3+2]=(i+1)%12+1;}
        remixapi_MeshInfoSurfaceTriangles surface{}; surface.vertices_values=vertices;surface.vertices_count=13;surface.indices_values=indices;surface.indices_count=36;surface.material=mat;
        remixapi_MeshInfo mesh{};mesh.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO;mesh.hash=0x5643464F4F550000ULL+kind*32+fade;mesh.surfaces_values=&surface;mesh.surfaces_count=1;
        footMeshes[kind][fade]=vehremix::CreateMesh(&mesh); if(!footMeshes[kind][fade])return false;
    }
    return true;
}
inline void Render() {
    const uint32_t now=CTimer::m_snTimeInMilliseconds;
    bool active=false;for(auto& f:footprints) {if(f.kind>=0 && uint32_t(now-f.time)>6000) f.kind=-1;active|=f.kind>=0;}
    if(!active || !BuildFeet())return;
    const auto& cam=RwFrameGetLTM(RwCameraGetFrame(Scene.m_pCamera))->pos;
    for(const auto& f:footprints) {
        if(f.kind<0 || (f.pos-CVector(cam.x,cam.y,cam.z)).Magnitude()>25.f)continue;
        const unsigned fade=(std::min)(31u,uint32_t(now-f.time)*32/6000);
        remixapi_InstanceInfo inst{};inst.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;inst.mesh=footMeshes[f.kind][fade];inst.doubleSided=true;
        inst.categoryFlags=REMIXAPI_INSTANCE_CATEGORY_BIT_DECAL_STATIC;
        const CVector right=f.right*f.mirror;
        inst.transform.matrix[0][0]=right.x;inst.transform.matrix[1][0]=right.y;inst.transform.matrix[2][0]=right.z;
        inst.transform.matrix[0][1]=f.forward.x;inst.transform.matrix[1][1]=f.forward.y;inst.transform.matrix[2][1]=f.forward.z;
        inst.transform.matrix[0][2]=f.normal.x;inst.transform.matrix[1][2]=f.normal.y;inst.transform.matrix[2][2]=f.normal.z;
        inst.transform.matrix[0][3]=f.pos.x;inst.transform.matrix[1][3]=f.pos.y;inst.transform.matrix[2][3]=f.pos.z;
        vehremix::DrawInstance(&inst);
    }
}
inline void Install(HMODULE module) {
    auto create=reinterpret_cast<int(WINAPI*)(void*,void*,void**)>(GetProcAddress(module,"MH_CreateHook"));
    auto enable=reinterpret_cast<int(WINAPI*)(void*)>(GetProcAddress(module,"MH_EnableHook"));
    if(!create || !enable)return;
    auto hook=[&](uintptr_t address,const unsigned char* signature,size_t count,void* target,void** original) {
        return !memcmp((void*)address,signature,count) && create((void*)address,target,original)==0 && enable((void*)address)==0;
    };
    const unsigned char wheel[]={0x53,0x56,0x57,0x55,0x81,0xec,0xa8,0,0,0};
    const unsigned char feet[]={0x53,0x56,0x57,0x55,0x89,0xcd,0x81,0xec,0x60,1,0,0};
    const unsigned char shadow[]={0x31,0xc0,0x31,0xc9,0x53,0x8b,0x5c,0x24,0x10};
    const unsigned char audio[]={0x83,0xec,0x08,0x8b,0x54,0x24,0x10};
    const unsigned char hierarchy[]={0x83,0xec,0x08,0xc7,0x44,0x24,0x04,0,0,0,0};
    if(!memcmp((void*)0x57f250,hierarchy,sizeof(hierarchy)))
        audioInstalled=hook(0x5f9da0,audio,sizeof(audio),(void*)&Audio,(void**)&originalAudio);
    const bool a=hook(0x591b90,wheel,sizeof(wheel),(void*)&Wheel,(void**)&originalWheel);
    const bool b=hook(0x503680,feet,sizeof(feet),(void*)&Feet,(void**)&originalFeet);
    const bool c=hook(0x56ec50,shadow,sizeof(shadow),(void*)&Shadow,(void**)&originalShadow);
    char text[100];sprintf_s(text,"Contact hooks: wheel=%d footsteps=%d footprint-shadow=%d wet-step-audio=%d",a,b,c,audioInstalled);engineparticles::Log(text);
}
}
