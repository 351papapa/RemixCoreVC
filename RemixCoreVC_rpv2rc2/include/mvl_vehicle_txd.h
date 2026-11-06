#include "GameLogPath.h"
#pragma once
#include <windows.h>
#include <cstring>
#include <cstdio>

namespace vehlight {
// MVL 0.98e: CMvlVehicle::LoadTextureFile stores its dictionary at +1E8.
// Resolve afresh: archive unload/reload can invalidate cached dictionary pointers.
inline RwTexDictionary* MvlArchiveDictionary(int modelId, bool& isMvl) {
    isMvl=false;
    auto base=reinterpret_cast<unsigned char*>(GetModuleHandleA("vehmod_retail.dll"));
    if(!base)return nullptr;
    __try {
        const unsigned char lookup[]={0x85,0xC9,0x78,0x10};
        const unsigned char store[]={0x89,0x86,0xE8,0x01,0,0};
        if(memcmp(base+0x901C0,lookup,sizeof(lookup)) || memcmp(base+0x80ED9,store,sizeof(store)))return nullptr;
        int first=*reinterpret_cast<int*>(base+0x130A34);
        int count=*reinterpret_cast<int*>(base+0x130A30);
        if(count<0||count>65536||modelId<first||modelId-first>=count)return nullptr;
        isMvl=true;
        auto record=reinterpret_cast<unsigned char**>(base+0x154770)[modelId-first];
        if(!record||*reinterpret_cast<int*>(record)==0)return nullptr;
        return *reinterpret_cast<RwTexDictionary**>(record+0x1E8);
    } __except(EXCEPTION_EXECUTE_HANDLER) {return nullptr;}
}
inline RwTexDictionary* VehicleLightDictionary(int modelId, int* ordinarySlot=nullptr) {
    if(ordinarySlot)*ordinarySlot=-1;
    bool isMvl=false;RwTexDictionary* dict=MvlArchiveDictionary(modelId,isMvl);
    if(isMvl)return dict; // Never substitute an external or another vehicle's TXD.
    if(modelId<0||modelId>=*reinterpret_cast<int*>(0x40B818))return nullptr;
    CBaseModelInfo* mi=CModelInfo::GetModelInfo(modelId);
    if(!mi||!CTxdStore::ms_pTxdPool)return nullptr;
    int slot=mi->m_nTxdIndex;
    if(slot<0||slot>=CTxdStore::ms_pTxdPool->m_nSize)return nullptr;
    TxdDef* def=CTxdStore::ms_pTxdPool->GetAt(slot);
    if(!def)return nullptr;
    if(ordinarySlot)*ordinarySlot=slot;
    return def->m_pRwDictionary;
}
inline bool HasVehicleLightsTextures(int modelId) {
    auto dict=VehicleLightDictionary(modelId);
    return dict && RwTexDictionaryFindNamedTexture(dict,"lights") && RwTexDictionaryFindNamedTexture(dict,"lightson");
}
inline void LogMvlDictionary(int modelId,RwTexDictionary* dict) {
    FILE* f=nullptr;
    if(PluginLogFopenS(&f,GameLogPath("VehLights_MVLNativeTxd.log"),"a")!=0 || !f)return;
    auto off=dict?RwTexDictionaryFindNamedTexture(dict,"lights"):nullptr;
    auto on=dict?RwTexDictionaryFindNamedTexture(dict,"lightson"):nullptr;
    fprintf(f,"tick=%lu model=%d archiveDict=%p lights=%p lightson=%p refs=%d/%d\n",
        GetTickCount(),modelId,dict,off,on,off?off->refCount:-1,on?on->refCount:-1);
    fclose(f);
}
// Dictionary lookup returns a borrowed pointer. Acquire precisely one reference;
// existing callers destroy that reference after RpMaterialSetTexture adds its own.
inline RwTexture* AcquireVehicleLightTexture(int modelId,const char* name,int externalSlot=-1) {
    bool isMvl=false;
    auto dict=MvlArchiveDictionary(modelId,isMvl);
    if(!isMvl) {
        if(externalSlot>=0 && CTxdStore::ms_pTxdPool && externalSlot<CTxdStore::ms_pTxdPool->m_nSize) {
            auto def=CTxdStore::ms_pTxdPool->GetAt(externalSlot);
            dict=def?def->m_pRwDictionary:nullptr;
        } else dict=VehicleLightDictionary(modelId);
    }
    if(!dict||!name)return nullptr;
    RwTexture* tex=RwTexDictionaryFindNamedTexture(dict,name);
    if(tex)RwTextureAddRef(tex);
    return tex;
}
}
