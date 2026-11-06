#pragma once
#include "CoreIni.h"
#include "tire_spark_sources.h"
namespace tiresparks {
using NativeAdd=CParticle*(__cdecl*)(int,const CVector*,const CVector*,CEntity*,float,int,int,int,int);
inline CParticle* __cdecl Add(int type,const CVector* pos,const CVector* dir,CEntity* entity,float size,int rs,int rotation,int frame,int life){
    // These eight call sites have already passed VC's burst-wheel, suspension,
    // movement and surface tests. Keep the native allocator and its return value.
    if(type==1) engineparticles::Observe(106,pos,dir);
    return reinterpret_cast<NativeAdd>(0x5648f0)(type,pos,dir,entity,size,rs,rotation,frame,life);
}
inline CParticle* __cdecl RotorAdd(int type,const CVector* pos,const CVector* dir,CEntity* entity,float size,int rs,int rotation,int frame,int life){
    // BladeColSectorList has verified an eligible non-pedestrian contact.
    if(type==1) engineparticles::Observe(107,pos,dir);
    return reinterpret_cast<NativeAdd>(0x5648f0)(type,pos,dir,entity,size,rs,rotation,frame,life);
}
template<size_t N>
inline bool InstallGroup(const engineparticles::TireSparkCall (&calls)[N],NativeAdd replacement){
    for(const auto& s:calls){
        const auto* code=reinterpret_cast<const unsigned char*>(s.address);
        int offset=0;memcpy(&offset,code+1,4);
        if(memcmp(code-16,s.prefix,16)!=0 || code[0]!=0xe8 || s.address+5+offset!=0x5648f0){engineparticles::Log("Spark source: call-site signature mismatch; native retained.");return false;}
    }
    // Acquire each distinct code page before any write, then restore each once.
    SYSTEM_INFO system{};GetSystemInfo(&system);
    struct Page {void* address=nullptr;DWORD protection=0;};
    std::array<Page,N*2> pages{};unsigned count=0;
    for(const auto& s:calls)for(uintptr_t edge : {s.address,s.address+4}){
        const auto address=reinterpret_cast<void*>(edge & ~(uintptr_t(system.dwPageSize)-1));
        bool found=false;for(unsigned i=0;i<count;++i)if(pages[i].address==address)found=true;
        if(found)continue;
        DWORD old=0;
        if(!VirtualProtect(address,system.dwPageSize,PAGE_EXECUTE_READWRITE,&old)){
            for(unsigned i=0;i<count;++i){DWORD ignored;VirtualProtect(pages[i].address,system.dwPageSize,pages[i].protection,&ignored);}
            engineparticles::Log("Spark source: cannot protect code pages; no calls changed.");return false;
        }
        pages[count++]={address,old};
    }
    for(const auto& s:calls){const int offset=int(reinterpret_cast<uintptr_t>(replacement)-(s.address+5));memcpy(reinterpret_cast<void*>(s.address+1),&offset,4);}
    for(unsigned i=0;i<count;++i){DWORD ignored;VirtualProtect(pages[i].address,system.dwPageSize,pages[i].protection,&ignored);FlushInstructionCache(GetCurrentProcess(),pages[i].address,system.dwPageSize);}
    return true;
}
inline void Install(){
    static bool attempted=false;
    if(attempted || !engineparticles::installed)return;attempted=true;
    const auto ini=engineparticles::Path(L"VCRTXRemix\\ParticleAnchors.ini");
    if(coreini::readIntW(L"EngineParticles",L"BurstTyreSparks",1,ini.c_str())!=0 && InstallGroup(engineparticles::tireSparkCalls,&Add))
        engineparticles::Log("Burst tyre sparks: eight automobile/bike source calls verified and installed; native gates retained; GPU type=106.");
    if(coreini::readIntW(L"EngineParticles",L"RotorCollisionSparks",1,ini.c_str())!=0 && InstallGroup(engineparticles::rotorSparkCalls,&RotorAdd))
        engineparticles::Log("Rotor collision sparks: BladeColSectorList source verified and installed; native collision/damage retained; GPU type=107.");
}
}
