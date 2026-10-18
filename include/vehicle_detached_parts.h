#include "GameLogPath.h"
#pragma once
#include "CObject.h"
#include "CVisibilityPlugins.h"
#include <string>
#include <vector>

namespace vehdetached {
using SpawnFn=CObject*(__thiscall*)(CAutomobile*,int,unsigned int);
static SpawnFn original=nullptr;
static bool installed=false;
static void Log(const char* text,int part=0,int count=0){FILE*f=nullptr;PluginLogFopenS(&f,GameLogPath("VehLights_DetachedParts.log"),"a");if(f){fprintf(f,"%s part=%d meshes=%d\n",text,part,count);fclose(f);}}
static bool Ends(const char* n,const char* suffix){if(!n)return false;size_t a=strlen(n),b=strlen(suffix);return a>=b&&_stricmp(n+a-b,suffix)==0;}
// Only inspect the selected part subtree. MVL tuning swaps physically replace
// its atomics, so unloaded variants are not introduced into the detached object.
static bool Damaged(RpAtomic* a,RwFrame* part){
    const char* name=mvlclient::OriginalName(a);
    if(Ends(name,"_ok"))return false;
    bool damaged=Ends(name,"_dam");
    auto f=RpAtomicGetFrame(a);
    for(int depth=0;f&&depth<64;++depth,f=RwFrameGetParent(f)){
        if(f==part)return damaged;
        auto n=GetFrameNodeName(f);if(Ends(n,"_ok"))return false;
        damaged=damaged||Ends(n,"_dam");
    }
    return false;
}
struct Collect {RwFrame* part;std::vector<RpAtomic*> atoms;bool attached=false;};
static RpAtomic* CollectCB(RpAtomic*a,void* data){
    auto& c=*static_cast<Collect*>(data);
    // Keep the stock requirement: there must still be visible geometry on the
    // car before a temporary anchor may enable grouped detachment.
    if(RpAtomicGetFlags(a)&rpATOMICRENDER)
        for(auto f=RpAtomicGetFrame(a);f;f=RwFrameGetParent(f))
            if(f==c.part){c.attached=true;break;}
    if(Damaged(a,c.part))c.atoms.push_back(a);
    return a;
}
static RpAtomic* HidePartCB(RpAtomic*a,void* data){
    auto part=static_cast<RwFrame*>(data);
    for(auto f=RpAtomicGetFrame(a);f;f=RwFrameGetParent(f))if(f==part){RpAtomicSetFlags(a,RpAtomicGetFlags(a)&~rpATOMICRENDER);break;}
    return a;
}
static RpClump* Build(const Collect& c){
    auto clump=RpClumpCreate();if(!clump)return nullptr;
    auto root=RwFrameCreate();if(!root){RpClumpDestroy(clump);return nullptr;}
    RpClumpSetFrame(clump,root);RwMatrixSetIdentity(RwFrameGetMatrix(root));
    RwMatrix inverse;RwMatrixInvert(&inverse,RwFrameGetLTM(c.part));
    for(auto source:c.atoms){
        auto a=RpAtomicClone(source);auto frame=RwFrameCreate();
        if(!a||!frame){if(a)RpAtomicDestroy(a);if(frame)RwFrameDestroy(frame);RpClumpDestroy(clump);return nullptr;}
        // RW uses row-vector composition: mesh world * inverse(part world).
        RwMatrix relative;RwMatrixMultiply(&relative,RwFrameGetLTM(RpAtomicGetFrame(source)),&inverse);
        RwMatrixCopy(RwFrameGetMatrix(frame),&relative);RwFrameAddChild(root,frame);
        RpAtomicSetFrame(a,frame);RpAtomicSetFlags(a,RpAtomicGetFlags(a)|rpATOMICRENDER);
        CVisibilityPlugins::SetAtomicRenderCallback(a,nullptr);RpClumpAddAtomic(clump,a);
    }
    RwFrameUpdateObjects(root);return clump;
}
static CObject* __fastcall Spawn(CAutomobile* car,void*,int part,unsigned int type){
    if(!car||part<0||part>=20||!car->m_aCarNodes[part]||!car->m_pRwClump)return original(car,part,type);
    Collect c{car->m_aCarNodes[part],{}};
    RpClumpForAllAtomics(car->m_pRwClump,CollectCB,&c);
    if(!c.attached)return nullptr; // Already detached: never fabricate another visible anchor.
    if(c.atoms.empty())return original(car,part,type);
    auto combined=Build(c);if(!combined)return original(car,part,type);
    // Original VC only searches objects directly attached to the part dummy.
    // A temporary anchor lets that unchanged physics path run for nested meshes.
    auto anchor=RpAtomicClone(c.atoms.front());
    if(!anchor){RpClumpDestroy(combined);return original(car,part,type);}
    RpAtomicSetFlags(anchor,RpAtomicGetFlags(anchor)|rpATOMICRENDER);
    RpAtomicSetFrame(anchor,c.part);
    auto object=original(car,part,type);
    RpAtomicSetFrame(anchor,nullptr);RpAtomicDestroy(anchor);
    if(!object){RpClumpDestroy(combined);return nullptr;}
    auto root=RpClumpGetFrame(combined);
    object->GetMatrix().CopyToRwMatrix(RwFrameGetMatrix(root));
    object->DeleteRwObject();object->AttachToRwObject(reinterpret_cast<RwObject*>(combined));
    RwFrameUpdateObjects(root);
    // Vanilla hides only objects on the dummy; nested originals must leave too.
    RpClumpForAllAtomics(car->m_pRwClump,HidePartCB,c.part);
    Log("Grouped damaged meshes detached",part,int(c.atoms.size()));
    return object;
}
static void Install(){
    if(installed)return;
    static bool attempted=false;if(attempted)return;attempted=true;
    auto mh=GetModuleHandleA("MinHook.x86.dll");if(!mh)mh=LoadLibraryA("MinHook.x86.dll");
    if(!mh){Log("Not installed: MinHook unavailable");return;}
    using Init=int(WINAPI*)();using Create=int(WINAPI*)(void*,void*,void**);using Enable=int(WINAPI*)(void*);
    auto init=reinterpret_cast<Init>(GetProcAddress(mh,"MH_Initialize"));
    auto create=reinterpret_cast<Create>(GetProcAddress(mh,"MH_CreateHook"));
    auto enable=reinterpret_cast<Enable>(GetProcAddress(mh,"MH_EnableHook"));
    if(!init||!create||!enable){Log("Not installed: MinHook exports unavailable");return;}
    int status=init();if(status!=0&&status!=1){Log("Not installed: MinHook initialization failed");return;}
    void* trampoline=nullptr;void* target=reinterpret_cast<void*>(0x59AAA0);
    status=create(target,reinterpret_cast<void*>(&Spawn),&trampoline);
    if(status!=0){Log("Not installed: SpawnFlyingComponent hook unavailable",status);return;}
    original=reinterpret_cast<SpawnFn>(trampoline);
    if(enable(target)!=0){Log("Not installed: hook enable failed");return;}
    installed=true;Log("SpawnFlyingComponent grouped-damage hook installed");
}
}
