#pragma once
// VC 1.0 EN. Called only from the existing renderer wrappers on the game thread.
// Scoped distance changes are restored before returning. No global draw-distance
// constant, camera field, streaming entry, or MVL function entry is overwritten.
static float ringNormalThreshold=300.0f,ringBigThreshold=300.0f;
static unsigned ringInnerCount,ringOuterHidden,ringBigCount,ringVegetationPairs;
static void* ringPairs[8192];
static unsigned ringPairCount;
static DWORD ringLastMap;
static bool ringMapBuilt=false;
static void** ringTable=nullptr;
static int ringTableCount=0;
static int (__cdecl* ringNativeNormal)(void*)=(int(__cdecl*)(void*))0x4C7E70;
static int (__cdecl* ringNativeBig)(void*)=(int(__cdecl*)(void*))0x4C7920;
static int __cdecl ringComparePointers(const void* a,const void* b) {
    UINT_PTR x=(UINT_PTR)*(void*const*)a,y=(UINT_PTR)*(void*const*)b;
    return x<y?-1:x>y?1:0;
}
static bool ringSimple(void* mi) {
    if(!mi)return false;
    unsigned type=*((unsigned char*)mi+0x19);
    return type==1 || type==3; // simple/time only, not vehicles, peds, weapons
}
#ifdef REMIXCORE_EMBEDDED
namespace vegetation_ipl { bool owns_model(const void* info); }
#endif
static bool ringVegetationModel(void* mi) {
    if (!ringSimple(mi)) return false;
#ifdef REMIXCORE_EMBEDDED
    if (vegetation_ipl::owns_model(mi)) return true;
    static const bool externalVegetation = GetModuleHandleW(L"VegetationIPL.asi") != nullptr;
    if (!externalVegetation) return false;
#endif
    return ((*(unsigned short*)((char*)mi+0x42) & 0x08) != 0);
}
static void ringUpdateMap() {
    DWORD now=GetTickCount();
    void** table=*(void***)0x40B824;
    int count=*(int*)0x40B818;
    if(ringMapBuilt && table==ringTable && count==ringTableCount && now-ringLastMap<1000)return;
    ringPairCount=0;ringVegetationPairs=0;ringLastMap=now;ringMapBuilt=true;ringTable=table;ringTableCount=count;
    if(!table || count<=0 || count>65536)return;
    for(int i=0;i<count;++i) {
        unsigned char* mi=(unsigned char*)table[i];
        if(!ringSimple(mi) || !(*(unsigned short*)(mi+0x42)&0x10))continue;
        void* related=*(void**)(mi+0x30);
        if(!ringSimple(related) || (*(unsigned short*)((char*)related+0x42)&0x10))continue;
        if(ringVegetationModel(mi) || ringVegetationModel(related)){++ringVegetationPairs;continue;}
        if(ringPairCount==sizeof(ringPairs)/sizeof(ringPairs[0])) {
            // Fail closed: partial pairing could show both HD and LOD.
            ringPairCount=0;ringEnabled=false;
            logText("RING disabled: model-pair capacity exceeded.\r\n");return;
        }
        ringPairs[ringPairCount++]=related;
    }
    qsort(ringPairs,ringPairCount,sizeof(void*),ringComparePointers);
}
static bool ringHasLod(void* mi) {
    return bsearch(&mi,ringPairs,ringPairCount,sizeof(void*),ringComparePointers)!=nullptr;
}
static unsigned char* ringEntityModel(void* ent) {
    unsigned type=*((unsigned char*)ent+0x50)&7;
    if(type!=1 && type!=4 && type!=5)return nullptr;
    unsigned id=*(unsigned short*)((char*)ent+0x5C);
    if(!ringTable || id>=(unsigned)ringTableCount)return nullptr;
    unsigned char* mi=(unsigned char*)ringTable[id];
    return ringSimple(mi)?mi:nullptr;
}
static float ringNativeDistance(void* ent) {
    const float* p=(float*)((char*)ent+0x34);
    const float* c=(float*)0x975398;
    float x=p[0]-c[0],y=p[1]-c[1],z=p[2]-c[2];
    return sqrtf(x*x+y*y+z*z);
}
static bool ringVegetationEntity(void* ent) {
    if(!ringEnabled)return false;
    ringUpdateMap();
    return ringVegetationModel(ringEntityModel(ent));
}
// Ownership query for scoped occlusion, also valid when DistanceRing is disabled. Keep
// this query free of ringUpdateMap(): it runs on every renderer visibility call.
static bool ringMarkedVegetationEntity(void* ent) {
    if(!ent)return false;
    unsigned type=*((unsigned char*)ent+0x50)&7;
    if(type!=1 && type!=4 && type!=5)return false;
    unsigned id=*(unsigned short*)((char*)ent+0x5C);
    void** table=*(void***)0x40B824;
    int count=*(int*)0x40B818;
    if(!table || count<=0 || count>65536 || id>=(unsigned)count)return false;
    return ringVegetationModel(table[id]);
}

static int ringSetupNormal(void* ent) {
    // Vegetation uses the unmodified native distance path even when NativeFront is active.
    if(ringVegetationEntity(ent))return ringNativeNormal(ent);
    // Keep native draw ranges unless the cutscene HD selection applies.
    const bool cutsceneHd=cutsceneHdEntity(ent);
    if(!cutsceneHd && nativeFrontEntity(ent)) {
        float saved=ringNormalThreshold;int value=0;
        ringNormalThreshold=*(float*)0x69022C;
        __try {value=callNativeFront(ringNativeNormal,ent);}
        __finally {ringNormalThreshold=saved;}
        return value;
    }
    float previousThreshold=ringNormalThreshold;
    ringNormalThreshold=*(float*)0x69022C;
    unsigned char* mi=nullptr;
    float saved[3]={};bool changed=false;
    int result=0;
    __try {
        if(ringEnabled) {
            ringUpdateMap();
            mi=ringEntityModel(ent);
            if(mi && !ringVegetationModel(mi) && !(*(unsigned short*)(mi+0x42)&0x10)) {
                const bool inside=ringDistanceSq(ent)<=ringRadiusSq || cutsceneHd;
                // Do not hide the outer normal entity by distance alone. The
                // native normal/LOD transition must remain available for every
                // unoccluded object; only the paired outer LOD may be rejected
                // later by the scoped building-occlusion gate.
                if(inside) {
                    float multiplier=*(float*)0x7E4778;
                    float distance=ringNativeDistance(ent);
                    if(_finite(multiplier) && multiplier>0.0001f && _finite(distance)) {
                        // Avoid native >300 remapping, including vertical offsets.
                        float threshold=distance+64.0f;
                        if(ringNormalThreshold<threshold)ringNormalThreshold=threshold;
                        float minimum=threshold/multiplier;
                        float* lod=(float*)(mi+0x34);
                        memcpy(saved,lod,sizeof(saved));changed=true;
                        for(int i=0;i<3;++i)if(lod[i]<minimum)lod[i]=minimum;
                        ++ringInnerCount;
                    }
                }
            }
        }
        result=ringNativeNormal(ent);
    } __finally {
        if(changed)memcpy(mi+0x34,saved,sizeof(saved));
        ringNormalThreshold=previousThreshold;
    }
    return result;
}

static bool ringPairedLodEntity(void* ent) {
    if(!ringEnabled)return false;
    ringUpdateMap();
    unsigned char* mi=ringEntityModel(ent);
    if(!mi || ringVegetationModel(mi) || !(*(unsigned short*)(mi+0x42)&0x10))return false;
    void* related=*(void**)(mi+0x30);
    return related && ringHasLod(related);
}

static int ringSetupBig(void* ent, bool cutsceneHd, bool substituteOffscreenLod) {
    // Vegetation LOD uses its own m_fLodModelDistance/far distance.
    if(ringVegetationEntity(ent))return ringNativeBig(ent);
    if(!cutsceneHd && nativeFrontEntity(ent) && !ringPairedLodEntity(ent)) {
        float saved=ringBigThreshold;int value=0;
        ringBigThreshold=*(float*)0x69022C;
        __try {value=callNativeFront(ringNativeBig,ent);}
        __finally {ringBigThreshold=saved;}
        return value;
    }
    float previousThreshold=ringBigThreshold;
    ringBigThreshold=*(float*)0x69022C;
    unsigned char* mi=nullptr;float savedNear=0;bool changed=false;
    int result=0;
    __try {
        if(ringEnabled) {
            ringUpdateMap();mi=ringEntityModel(ent);
            if(mi && !ringVegetationModel(mi) && (*(unsigned short*)(mi+0x42)&0x10)) {
                void* related=*(void**)(mi+0x30);
                if(related && ringHasLod(related)) {
                    float multiplier=*(float*)0x7E4778;
                    float distance=ringNativeDistance(ent);
                    if(_finite(multiplier) && multiplier>0.0001f && _finite(distance)) {
                        const bool inside=ringDistanceSq(ent)<=ringRadiusSq || cutsceneHd;
                        savedNear=*(float*)(mi+0x3C);changed=true;
                        // Only an inner-ring HD entity may extend the renderer threshold.
                        // An outer LOD must keep the native far boundary; using its
                        // current distance here made distant/occluded LODs survive
                        // indefinitely (maxLOD grew into the thousands of metres).
                        if (substituteOffscreenLod) {
                            // Skip the running HD model's near-range veto. All native
                            // far distance, visibility, fade and occlusion checks still run.
                            *(float*)(mi+0x3C)=0.0f;
                        } else if(inside) {
                            float threshold=distance+64.0f;
                            if(ringBigThreshold<threshold)ringBigThreshold=threshold;
                            *(float*)(mi+0x3C)=threshold/multiplier;
                        } else {
                            // Outer paired LODs must retain the native far distance,
                            // but must not raise the global threshold. Raising that
                            // threshold made native 300m..far LOD candidates skip
                            // the big/LOD setup entirely, including unoccluded ones.
                            // The model-info far distance remains unchanged here.
                        }
                        // Native time/area/occlusion checks and missing-HD fallback
                        // remain active; unpaired large scenery/seabed is untouched.
                        ++ringBigCount;
                    }
                }
            }
        }
        result=ringNativeBig(ent);
    } __finally {
        if(changed)*(float*)(mi+0x3C)=savedNear;
        ringBigThreshold=previousThreshold;
    }
    return result;
}
static void installRingPolicy() {
    const UINT_PTR operands[]={0x4C826C,0x4C82A2,0x4C7A7E};
    const unsigned char ops[]={0x1D,0x25,0x1D};
    const UINT_PTR nativeAddress=0x69022C;
    for(unsigned i=0;i<3;++i) {
        unsigned char expected[6]={0xD8,ops[i],0x2C,0x02,0x69,0};
        if(!matches(operands[i]-2,expected,sizeof(expected))) {
            logText("RING not installed: distance operand already modified.\r\n");return;
        }
    }
    for(unsigned i=0;i<3;++i) {
        UINT_PTR address=(UINT_PTR)(i==2?&ringBigThreshold:&ringNormalThreshold);
        if(!writeBytes(operands[i],&address,4)) {
            bool restored=true;
            for(unsigned j=0;j<=i;++j)if(!writeBytes(operands[j],&nativeAddress,4))restored=false;
            logText(restored?"RING install rolled back.\r\n":"FATAL: RING rollback failed.\r\n");return;
        }
    }
    ringInstallValid=true;
    ringEnabled=masterEnabled&&ringConfiguredEnabled;
    char b[220];sprintf_s(b,"RING policy installed: active=%d inner=%.1f, paired outer=LOD, unpaired outer=native, occlusion bypass=%d.\r\n",ringEnabled,ringRadius,skipOcclusion);
    logText(b);
}
