#pragma once
#include "mvl_fixes_api.h"
namespace mvlclient {
static const MVLFixesApiV1* api=nullptr;
static void (__cdecl* changed)(CVehicle*)=nullptr;
static void (__cdecl* registered)(CVehicle*)=nullptr;
static bool Connect(){
    if(!api){auto module=GetModuleHandleW(L"MVLFixes.asi");if(!module)return false;
        auto get=reinterpret_cast<MVLFixesGetApi>(GetProcAddress(module,"MVLFixes_GetApi"));
        auto candidate=get?get(1):nullptr;
        if(!candidate||candidate->size<sizeof(MVLFixesApiV1)||candidate->version!=1)return false;
        api=candidate;
    }
    if(changed&&registered!=changed){if(!api->subscribe(changed))return false;registered=changed;}
    return true;
}
static void Prepare(CVehicle* vehicle){if(Connect())api->prepareVehicle(vehicle);}
static bool AllowMaterialChange(RpAtomic* atomic){return !Connect()||api->allowMaterialChange(atomic);}
static void Visibility(CVehicle* vehicle){if(Connect())api->applyVisibility(vehicle);}
static const char* OriginalName(RpAtomic* atomic){return Connect()?api->originalName(atomic):GetFrameNodeName(RpAtomicGetFrame(atomic));}
static void LogStatus(FILE* file){static bool reported=false;if(!file||reported||!Connect()||!api->ready())return;fprintf(file,"MVLFixes API v1 connected; shared name/tuning/paint hooks active\n");fflush(file);reported=true;}
}
