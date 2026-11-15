#pragma once
#include "CBoat.h"
#include "boat_splash_direction.h"
#include <cstring>
#include <initializer_list>
namespace boatparticles {
inline thread_local CBoat* activeBoat=nullptr;
inline void (__thiscall* originalProcessControl)(CBoat*)=nullptr;
inline bool installed=false;
inline void __fastcall ProcessControl(CBoat* boat,void*) {
    CBoat* previous=activeBoat;
    activeBoat=boat;
    __try { originalProcessControl(boat); }
    __finally { activeBoat=previous; }
}
// Only valid synchronously inside a verified native CBoat::ProcessControl call.
// Consumers must copy scalar values; this pointer is never retained by emitters.
inline CBoat* currentBoat() {return installed?activeBoat:nullptr;}
inline bool redirect(int type,uintptr_t caller,const CVector* native,CVector& result) {
    const int side=hullSide(type,caller);
    CBoat* boat=currentBoat();
    if (!side || !boat || !native) return false;
    const auto& f=boat->GetForward();const auto& r=boat->GetRight();
    Direction out;
    if (!redirectHullJet({f.x,f.y,f.z},{r.x,r.y,r.z},
                        {native->x,native->y,native->z},side,out)) return false;
    result=CVector(out.x,out.y,out.z);return true;
}
inline bool Install(HMODULE mh) {
    if (installed) return true;
    const unsigned char prologue[]={0x53,0x56,0x57,0x55,0x89,0xcd,0x81,0xec,0xf0,0x08,0,0};
    if (std::memcmp(reinterpret_cast<void*>(0x59fe90),prologue,sizeof(prologue))) return false;
    for (const uintptr_t ret:{uintptr_t(0x5a376c),uintptr_t(0x5a42fc)}) {
        const auto* bytes=reinterpret_cast<const unsigned char*>(ret-7);
        int32_t displacement;std::memcpy(&displacement,bytes+3,sizeof(displacement));
        if (bytes[0]!=0x6a || bytes[1]!=47 || bytes[2]!=0xe8 ||
            uintptr_t(ret+displacement)!=0x563cc0) return false;
    }
    auto create=reinterpret_cast<int(WINAPI*)(void*,void*,void**)>(GetProcAddress(mh,"MH_CreateHook"));
    auto enable=reinterpret_cast<int(WINAPI*)(void*)>(GetProcAddress(mh,"MH_EnableHook"));
    if (!create || !enable || create(reinterpret_cast<void*>(0x59fe90),
        reinterpret_cast<void*>(&ProcessControl),reinterpret_cast<void**>(&originalProcessControl))!=0) return false;
    installed=enable(reinterpret_cast<void*>(0x59fe90))==0;
    return installed;
}
}
