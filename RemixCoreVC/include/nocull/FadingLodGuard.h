#pragma once
#include "FlaggedFadeAlpha.h"
// VC 1.0: delayed fading render must not dereference a missing LOD atomic.
static void* (__thiscall* fadeLookup)(void*,float)=(void*(__thiscall*)(void*,float))0x56F690;
static void (__cdecl* fadeRender)(void*,float)=(void(__cdecl*)(void*,float))0x582560;
static const int* fadePluginOffset=(const int*)0x69A1C8;
static const float* fadeDistance=(const float*)0x69A1D4;
static const float* fadeMultiplier=(const float*)0x7E4778;
static unsigned fadeRecovered=0,fadeSkipped=0;
static void fadeReport(bool recovered) {
    unsigned n=recovered?++fadeRecovered:++fadeSkipped;
    if(n<=8 || (n%256)==0) {
        char s[160];sprintf_s(s,"FADE guard: recovered=%u skipped=%u\r\n",fadeRecovered,fadeSkipped);logText(s);
    }
}
static void __cdecl guardedFade(void* atomic,float distance) {
    if(!masterEnabled) {fadeRender(atomic,distance);return;}
    if(!atomic || !_finite(distance)) {fadeReport(false);return;}
    const int offset=*fadePluginOffset; // registered visibility-plugin offset
    unsigned char* mi=*(unsigned char**)((char*)atomic+offset);
    if(!ringSimple(mi)) {fadeReport(false);return;}
    float saved[3];bool changed=false;
    __try {
        void* lod=fadeLookup(mi,distance-*fadeDistance);
        // Leave every valid native fade (including its alpha curve) untouched.
        // Recover only the missing-LOD path exposed by the temporary ring range.
        if(!lod && ringEnabled && !ringVegetationModel(mi) && !(*(unsigned short*)(mi+0x42)&0x10)) {
            float multiplier=*fadeMultiplier;
            float minimum=(distance+64.0f)/multiplier;
            if(_finite(multiplier) && multiplier>0.0001f && _finite(minimum)) {
                float* ranges=(float*)(mi+0x34);
                memcpy(saved,ranges,sizeof(saved));changed=true;
                for(int i=0;i<3;++i)if(ranges[i]<minimum)ranges[i]=minimum;
                lod=fadeLookup(mi,distance-*fadeDistance);
                if(lod)fadeReport(true);
            }
        }
        if(!lod || !*(void**)((char*)lod+0x18) || !*(void**)((char*)atomic+0x18)) {
            fadeReport(false);__leave;
        }
        fadeRender(atomic,distance);
    } __finally {
        if(changed)memcpy(mi+0x34,saved,sizeof(saved));
    }
}
static bool installFadeGuard() {
    if(!expectedCall(0x5813BD,0x582560)) {
        logText("FADE guard unavailable: fading CALL modified; distance ring disabled.\r\n");return false;
    }
    if(!makeBranch(0x5813BD,(void*)guardedFade,0xE8))return false;
    installFlaggedFadeAlpha();
    logText("FADE guard installed at 0x5813BD.\r\n");return true;
}
