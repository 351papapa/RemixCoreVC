#pragma once
#ifndef VEHLIGHTS_NATIVE_TEST
#include "CPools.h"
#endif
namespace vehnative {
static void* s_typeOriginal=nullptr;
static void* s_textureOriginal=nullptr;
static unsigned s_blockedStock=0;
// Ported from VehLightsRemixPlus/source/Main.cpp, HookedRegisterCoronaType.
// Exact live vehicle IDs, not texture names, determine vanilla lights.
static bool __cdecl IsStockVehicleCorona(unsigned id) {
    if(!CPools::ms_pVehiclePool)return false;
    for(auto v:CPools::ms_pVehiclePool) {
        if(!v)continue;uintptr_t a=(uintptr_t)v;
        if(id>=a && id<=a+15){++s_blockedStock;return true;}
    }
    return false;
}
struct CapturedSiren {CVehicle* vehicle;CVector pos;unsigned r,g,b,a;unsigned offset;};
static std::unordered_map<unsigned,CapturedSiren> s_capturedSirens;
static unsigned s_sirenCaptured=0,s_haloBlocked=0;
static bool EmergencyActive(CVehicle* v){
    if(!v || !v->m_nSirenOrAlarm)return false;
#ifndef VEHLIGHTS_NATIVE_TEST
    if(gData.Get(v).hasSiren)return true;
#endif
    return v->UsesSiren();
}
static bool __cdecl FilterCoronaArgs(const unsigned* args) {
    if(IsStockVehicleCorona(args[0]))return true;
    if(CPools::ms_pVehiclePool)for(auto v:CPools::ms_pVehiclePool)
        if(vehtaxi::StockRoofCorona(v,args[0],args[1]&255,args[2]&255,args[3]&255))return true;
    if(!s_sirenEnable || !CPools::ms_pVehiclePool)return false;
    for(auto v:CPools::ms_pVehiclePool){
        if(!EmergencyActive(v))continue;unsigned base=(unsigned)(uintptr_t)v;
        if(args[0]<base+21 || args[0]>base+26)continue;
        auto pos=(const CVector*)(uintptr_t)args[5];
        if(pos && (args[4]&255) && ((args[1]|args[2]|args[3])&255)){
            s_capturedSirens[args[0]]={v,*pos,args[1]&255,args[2]&255,args[3]&255,args[4]&255,args[0]-base};++s_sirenCaptured;
        }else s_capturedSirens.erase(args[0]);
        return true;
    }
    return false;
}
static void FlushCapturedSirens() {
    for(auto& entry:s_capturedSirens){auto& c=entry.second;bool live=false;
        if(CPools::ms_pVehiclePool)for(auto v:CPools::ms_pVehiclePool)if(v==c.vehicle){live=true;break;}
        if(!live || !EmergencyActive(c.vehicle) || !s_sirenEnable || !s_sirenLightEnable)continue;
#ifndef VEHLIGHTS_NATIVE_TEST
        if(gData.Get(c.vehicle).hasSiren || vehflags::IsVehicleBlownUp(c.vehicle))continue;
#endif
        Submit({c.vehicle,7000+c.offset,c.pos,CVector(),(float)c.r,(float)c.g,(float)c.b,(float)c.a,
            s_sirenIntensity,s_sirenCoronaSize,s_sirenRange,false,180});
    }
    s_capturedSirens.clear();
}
static void* s_pointOriginal=nullptr;
static bool __cdecl FilterHaloArgs(const unsigned* args) {
    if(!s_sirenEnable || (args[0]&255)!=0 || !CPools::ms_pVehiclePool)return false;
    float radius;memcpy(&radius,args+7,4);if(radius!=12.0f)return false;
    CVector pos;memcpy(&pos,args+1,12);
    for(auto v:CPools::ms_pVehiclePool)if(EmergencyActive(v) && DistanceSq(pos,v->GetPosition())<=3.5f*3.5f){++s_haloBlocked;return true;}
    return false;
}
static __declspec(naked) void FilterType() {
    __asm {
        pushad
        sub esp,108
        fnsave [esp]
        lea eax,[esp+144]
        push eax
        call FilterCoronaArgs
        add esp,4
        test al,al
        frstor [esp]
        lea esp,[esp+108]
        popad
        jnz blocked
        jmp dword ptr [s_typeOriginal]
    blocked: ret
    }
}
static __declspec(naked) void FilterTexture() {
    __asm {
        pushad
        sub esp,108
        fnsave [esp]
        lea eax,[esp+144]
        push eax
        call FilterCoronaArgs
        add esp,4
        test al,al
        frstor [esp]
        lea esp,[esp+108]
        popad
        jnz blocked
        jmp dword ptr [s_textureOriginal]
    blocked: ret
    }
}
static __declspec(naked) void FilterPoint() {
    __asm {
        pushad
        sub esp,108
        fnsave [esp]
        lea eax,[esp+144]
        push eax
        call FilterHaloArgs
        add esp,4
        test al,al
        frstor [esp]
        lea esp,[esp+108]
        popad
        jnz blocked
        jmp dword ptr [s_pointOriginal]
    blocked: ret
    }
}
static bool CoronaWriteBytes(void* dst,const void* src,size_t size) {
    DWORD old=0,unused=0;if(!VirtualProtect(dst,size,PAGE_EXECUTE_READWRITE,&old))return false;
    memcpy(dst,src,size);FlushInstructionCache(GetCurrentProcess(),dst,size);
    return VirtualProtect(dst,size,old,&unused)!=FALSE;
}
static void InstallSirenHaloFilter() {
    static bool attempted=false;if(attempted)return;attempted=true;
    const unsigned char expected[7]={0xD9,0xEE,0xD9,0xEE,0x83,0xEC,0x18};auto site=(unsigned char*)0x567700;
    if(memcmp(site,expected,7)){if(s_log){fprintf(s_log,"Siren halo filter skipped: point entry already modified.\n");fflush(s_log);}return;}
    auto t=(unsigned char*)VirtualAlloc(nullptr,32,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);if(!t)return;
    memcpy(t,expected,7);t[7]=0xE9;int32_t rel=(int32_t)((uintptr_t)site+7-(uintptr_t)(t+12));memcpy(t+8,&rel,4);
    DWORD old;if(!VirtualProtect(t,32,PAGE_EXECUTE_READ,&old)){VirtualFree(t,0,MEM_RELEASE);return;}
    FlushInstructionCache(GetCurrentProcess(),t,32);s_pointOriginal=t;
    unsigned char patch[7]={0xE9,0,0,0,0,0x90,0x90};rel=(int32_t)((uintptr_t)FilterPoint-(uintptr_t)site-5);memcpy(patch+1,&rel,4);
    if(!CoronaWriteBytes(site,patch,7)){CoronaWriteBytes(site,expected,7);return;}
    if(s_log){fprintf(s_log,"Siren halo filter installed: RTX project radius-12 near active emergency vehicle policy.\n");fflush(s_log);}
}
static void InstallHeadlightLineFilter() {
    InstallSirenHaloFilter();
    static bool attempted=false;
    static unsigned nextLog=0;
    if(s_log && GetTickCount()>=nextLog){fprintf(s_log,"Vehicle-ID filter blocked=%u sirensCaptured=%u haloBlocked=%u\n",s_blockedStock,s_sirenCaptured,s_haloBlocked);fflush(s_log);nextLog=GetTickCount()+5000;}
    if(attempted)return;attempted=true;
    struct Hook {uintptr_t site;unsigned char bytes[8];void* detour;void** original;};
    Hook hs[]={
        {0x5427A0,{0x8B,0x54,0x24,0x34,0x8B,0x44,0x24,0x3C},(void*)FilterType,&s_typeOriginal},
        {0x542490,{0x53,0x56,0x55,0xBB,0xB8,0x46,0x7E,0x00},(void*)FilterTexture,&s_textureOriginal}};
    for(auto& h:hs)if(memcmp((void*)h.site,h.bytes,8)) {
        if(s_log){fprintf(s_log,"Vehicle-ID filter skipped: incompatible entry %08X\n",(unsigned)h.site);fflush(s_log);}return;
    }
    auto mem=(unsigned char*)VirtualAlloc(nullptr,64,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);if(!mem)return;
    for(unsigned i=0;i<2;++i){auto& h=hs[i];auto t=mem+32*i;memcpy(t,h.bytes,8);t[8]=0xE9;int32_t rel=(int32_t)(h.site+8-(uintptr_t)(t+13));memcpy(t+9,&rel,4);*h.original=t;}
    DWORD old=0;if(!VirtualProtect(mem,64,PAGE_EXECUTE_READ,&old)){VirtualFree(mem,0,MEM_RELEASE);return;}
    FlushInstructionCache(GetCurrentProcess(),mem,64);
    for(unsigned i=0;i<2;++i){auto& h=hs[i];unsigned char patch[8]={0xE9,0,0,0,0,0x90,0x90,0x90};int32_t rel=(int32_t)((uintptr_t)h.detour-h.site-5);memcpy(patch+1,&rel,4);
        if(!CoronaWriteBytes((void*)h.site,patch,8)){for(unsigned j=0;j<=i;++j)CoronaWriteBytes((void*)hs[j].site,hs[j].bytes,8);if(s_log){fprintf(s_log,"Vehicle-ID filter write failed\n");fflush(s_log);}return;}
    }
    if(s_log){fprintf(s_log,"Vehicle-ID filter installed: original VehLightsRemixPlus vehicle+0..15 policy; own IDs independent; no stock call-site patches.\n");fflush(s_log);}
}
}
