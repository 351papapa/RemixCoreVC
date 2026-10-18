#include <windows.h>
#pragma once
#include "CTheScripts.h"
#include "CPools.h"
#include "CTimer.h"
#include <cstring>
namespace vehtaxi {
// Remove only VC's stock taxi-roof corona and pointlight call sites.
// Both are cdecl calls; the caller still removes their stack arguments.
inline void InstallStockCoronaPatch(){
    struct Site{uintptr_t address;unsigned char expected[5];};
    auto mvl=reinterpret_cast<uintptr_t>(GetModuleHandleA("vehmod_retail.dll"));
    const Site sites[]={
        {0x58C871,{0xE8,0x2A,0x5F,0xFB,0xFF}},
        {0x58C8E2,{0xE8,0x19,0xAE,0xFD,0xFF}},
        // MVL 0.99D duplicates the taxi roof light in its own render function.
        {mvl?mvl+0x93DFC:0,{0xE8,0x9F,0xA9,0xFD,0xFF}},
        {mvl?mvl+0x93E51:0,{0xE8,0xFA,0xA9,0xFD,0xFF}}
    };
    const unsigned char disabled[]={0x90,0x90,0x90,0x90,0x90};
    for(const auto& entry:sites){
        if(!entry.address)continue;
        auto site=reinterpret_cast<unsigned char*>(entry.address);
        if(!memcmp(site,disabled,5))continue;
        if(memcmp(site,entry.expected,5))continue;
        DWORD old=0;if(!VirtualProtect(site,5,PAGE_EXECUTE_READWRITE,&old))continue;
        memcpy(site,disabled,5);FlushInstructionCache(GetCurrentProcess(),site,5);
        DWORD unused;VirtualProtect(site,5,old,&unused);
    }
}
inline bool IsMissionName(const char* name){return name && !_strnicmp(name,"TAXI",4) && name[4]==0;}
inline bool ActiveFor(CVehicle* vehicle){
    static unsigned frame=~0u;static int vehicleRef=-1;
    unsigned current=CTimer::m_FrameCounter;
    if(frame!=current){
        frame=current;bool active=false;unsigned guard=0;
        for(auto script=CTheScripts::pActiveScripts;script && guard++<1024;script=script->m_pNext)
            if(IsMissionName(script->m_szName)){active=true;break;}
        if(!active)vehicleRef=-1;
        else if(auto playerVehicle=FindPlayerVehicle())vehicleRef=CPools::GetVehicleRef(playerVehicle);
    }
    return vehicle && vehicleRef!=-1 && CPools::GetVehicle(vehicleRef)==vehicle;
}
inline bool StockRoofCorona(CVehicle* v,unsigned id,unsigned r,unsigned g,unsigned b){
    return v && v->m_nVehicleClass==0 && id==(unsigned)(uintptr_t)v+17 &&
        r==128 && g==128 && b==0 && (reinterpret_cast<const unsigned char*>(v)[0x501]&1);
}
}
