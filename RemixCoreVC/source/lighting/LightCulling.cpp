#include "CoreIni.h"
#include "CoreBisection.h"
#include "GameLogPath.h"
#include "ModuleLogSwitch.h"
#include "LightPerformance.h"
#include "LightCulling.h"
#include "LightRayOcclusion.h"
#include "CCamera.h"
#include "COcclusion.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace {
citycull::Settings settings;
citycull::Camera camera{};
citycull::PreparedCamera preparedCamera{};
std::unordered_map<uint64_t, citycull::State> states;
bool valid = false;
const char* decisionReason="unavailable";
const char* cameraSource="unavailable";
bool decision(bool allow,const char* reason) { decisionReason=reason; return allow; }
citycull::Camera lastGood{};
bool haveLastGood=false,haveFallbackPosition=false;
uint32_t poseFallbacks=0,rwFallbacks=0,nearFallbacks=0;
float invalidCameraRadius=600.f;
uint32_t now = 0, lastLog = 0;
uint64_t nearCount=0, frontCount=0, graceCount=0, rejectedCount=0, bypassCount=0;
uint64_t submittedCount=0;
uint32_t invalidFrames=0, frames=0;
unsigned cameraFailure=0;
uint32_t failureCounts[7]{};
bool occlusionEnabled=true;
uint32_t occlusionHoldMs=250;
uint64_t occlusionTests=0, occludedCount=0, occlusionErrors=0;
int activeOccluders=0;

bool nativeOccluded(float x,float y,float z,float radius) {
    __try {
        const int count=COcclusion::NumActiveOccluders;
        if (count<0 || count>48) { ++occlusionErrors; return false; }
        activeOccluders=count;
        if (!count) return false;
        ++occlusionTests;
        return COcclusion::IsPositionOccluded(CVector(x,y,z),2.f*radius);
    } __except (EXCEPTION_EXECUTE_HANDLER) { ++occlusionErrors; return false; }
}
float readFloat(const char* path, const char* key, float fallback, float lo, float hi) {
    char text[64], def[32];
    sprintf_s(def, "%g", fallback);
    coreini::readStringA("LightCulling", key, def, text, sizeof(text), path);
    char* end=nullptr;
    const float n = strtof(text, &end);
    if (end==text || !std::isfinite(n)) return fallback;
    return n < lo ? lo : (n > hi ? hi : n);
}

bool validateCamera() {
    const float* m=camera.matrix;
    for (int row=0;row<4;++row)
        for (int col=0;col<3;++col)
            if (!std::isfinite(m[row*4+col])) { cameraFailure=3; return false; }
    if (!citycull::resolveOrigin(camera)) { cameraFailure=4; return false; }
    for (const auto& n:camera.normals) {
        const float len2=citycull::dot(n,n);
        if (!std::isfinite(len2) || len2<.0001f || len2>100.f || n.y>=0.f) {
            cameraFailure=5; return false;
        }
    }
    if (fabsf(camera.origin.x)>=1000000.f || fabsf(camera.origin.y)>=1000000.f
        || fabsf(camera.origin.z)>=1000000.f) { cameraFailure=6; return false; }
    return true;
}
bool copyPrimary() {
    __try {
        if (*(const unsigned char*)0x4885FA!=0x68 || *(const uint32_t*)0x4885FB!=0x7E4EA8
            || *(const uint16_t*)0x488682!=0x0DD8 || *(const uint32_t*)0x488684!=0x7E4F44) {
            cameraFailure=1; return false;
        }
        memcpy(camera.matrix,(const void*)0x7E4EA8,sizeof(camera.matrix));
        memcpy(camera.normals,(const void*)0x7E4F40,sizeof(camera.normals));
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { cameraFailure=2; return false; }
}
bool copyPose() {
    float pose[16];
    __try {
        memcpy(pose,(const void*)0x7E4688,sizeof(pose));
        memcpy(camera.normals,(const void*)0x7E4F40,sizeof(camera.normals));
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
    return citycull::invertAffine(pose,camera.matrix);
}
bool copyRenderWareCamera() {
    __try {
        const RwCamera* rw=TheCamera.m_pRwCamera;
        if (!rw) return false;
        const float wx=rw->viewWindow.x,wy=rw->viewWindow.y;
        if (!std::isfinite(wx) || !std::isfinite(wy) || wx<.01f || wy<.01f || wx>20.f || wy>20.f
            || fabsf(rw->viewOffset.x)>.001f || fabsf(rw->viewOffset.y)>.001f) return false;
        float rasterView[16];
        memcpy(rasterView,&rw->viewMatrix,sizeof(rasterView));
        citycull::decodeRenderWareView(rasterView,wx,wy,camera.matrix);
        camera.normals[0]={1,-wx,0}; camera.normals[1]={-1,-wx,0};
        camera.normals[2]={0,-wy,1}; camera.normals[3]={0,-wy,-1};
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool readCamera() {
    cameraFailure=0;
    if (copyPrimary() && validateCamera()) { cameraSource="primary"; return true; }
    const unsigned primaryFailure=cameraFailure;
    ++failureCounts[primaryFailure];
    if (primaryFailure!=1) {
        // The render camera owns the view and FOV used for the current image.
        // During camera transitions the inherited CCamera pose can still be stale.
        if (copyRenderWareCamera() && validateCamera()) { ++rwFallbacks; cameraSource="renderware"; return true; }
        if (copyPose() && validateCamera()) { ++poseFallbacks; cameraSource="pose"; return true; }
    }
    cameraSource="invalid";
    cameraFailure=primaryFailure;
    return false;
}
void selectFallbackPosition() {
    haveFallbackPosition=false;
    citycull::Vec p{};
    __try { memcpy(&p,(const void*)0x975398,sizeof(p)); }
    __except(EXCEPTION_EXECUTE_HANDLER) { p={NAN,NAN,NAN}; }
    if (std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z)
        && fabsf(p.x)<1000000.f && fabsf(p.y)<1000000.f && fabsf(p.z)<1000000.f) {
        camera.origin=p; haveFallbackPosition=true;
    } else if (haveLastGood) { camera=lastGood; haveFallbackPosition=true; }
}
}

void LightCulling_LoadConfig(const char* path) {
    settings.enabled=coreini::readIntA("LightCulling","Enabled",1,path)!=0;
    settings.diagnostics=coreini::readIntA("LightCulling","Diagnostics",1,path)!=0;
    settings.nearRadius=readFloat(path,"NearKeepRadius",300.f,0.f,20000.f);
    settings.exitRadius=readFloat(path,"NearExitRadius",350.f,settings.nearRadius,20000.f);
    settings.marginDegrees=readFloat(path,"FrustumMarginDegrees",12.f,0.f,45.f);
    settings.exitMargin=readFloat(path,"ExitMarginMeters",20.f,0.f,1000.f);
    settings.sphereInfluence=readFloat(path,"SphereInfluenceRadius",60.f,0.f,5000.f);
    settings.diskInfluence=readFloat(path,"DiskInfluenceRadius",100.f,0.f,5000.f);
    settings.rectInfluence=readFloat(path,"RectInfluenceRadius",150.f,0.f,5000.f);
    settings.graceMs=(uint32_t)readFloat(path,"ExitGraceMs",250.f,0.f,5000.f);
    occlusionEnabled=coreini::readIntA("LightCulling","OcclusionEnabled",1,path)!=0;
    occlusionHoldMs=(uint32_t)readFloat(path,"OcclusionHoldMs",250.f,0.f,5000.f);
    invalidCameraRadius=readFloat(path,"InvalidCameraRadius",600.f,settings.exitRadius,10000.f);
    LightRay_LoadConfig(path);
    states.clear();
    states.reserve(4096);
    if (settings.diagnostics) {
        if (FILE* f = modulelog::open<modulelog::RtxLights>("LightCulling.log", "a")) {
            fprintf(f,"[v3 config] enabled=%d near=%.1f exit=%.1f marginDeg=%.1f exitMargin=%.1f influence=%.1f/%.1f/%.1f graceMs=%u\n",
                settings.enabled,settings.nearRadius,settings.exitRadius,settings.marginDegrees,
                settings.exitMargin,settings.sphereInfluence,settings.diskInfluence,settings.rectInfluence,settings.graceMs);
            fclose(f);
        }
    }
}

void LightCulling_BeginFrame() {
    now=GetTickCount();
    valid=settings.enabled && readCamera();
    ++frames;
    if (settings.enabled && !valid) { ++invalidFrames; selectFallbackPosition(); }
    if (valid) { lastGood=camera; haveLastGood=true; preparedCamera=citycull::prepare(camera, settings); }
    if (corebench::enabled(corebench::Culling)) LightRay_BeginFrame(now);
}

bool LightCulling_CameraPosition(float& x,float& y,float& z) {
    if (!valid && !haveFallbackPosition) return false;
    x=camera.origin.x; y=camera.origin.y; z=camera.origin.z;
    return true;
}

bool LightCulling_Allow(uint64_t hash,float x,float y,float z,CityLightKind kind,bool moving) {
    if (!corebench::enabled(corebench::Culling) || !CityLightParticipatesInCulling(kind)) return decision(true,"bypass-kind");
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return decision(false,"invalid-light");
    if (!settings.enabled) { ++bypassCount; return decision(true,"disabled"); }
    if (!valid) {
        // Invalid matrices must not reactivate every city light.
        if (haveFallbackPosition) {
            const float dx=x-camera.origin.x,dy=y-camera.origin.y;
            if (dx*dx+dy*dy<=invalidCameraRadius*invalidCameraRadius) { ++nearFallbacks; return decision(true,"invalid-camera-near"); }
            ++rejectedCount; return decision(false,"invalid-camera-far");
        }
        const auto it=states.find(hash);
        return decision(it!=states.end() && it->second.active,"invalid-camera-last-state");
    }
    const float radius=kind==CityLightKind::Rect ? settings.rectInfluence
        : (kind==CityLightKind::Disk ? settings.diskInfluence : settings.sphereInfluence);
    const auto it=states.find(hash);
    citycull::State scratch{};
    citycull::State* statePtr = (it != states.end()) ? &it->second : &scratch;
    const auto dec = citycull::selectPrepared(camera, preparedCamera, {x,y,z}, radius, settings, now, *statePtr);
    if (dec == citycull::Decision::Rejected) {
        ++rejectedCount; return decision(false,"frustum-out");
    }
    citycull::State& state = (it != states.end()) ? it->second : states.emplace(hash, scratch).first->second;
    switch (dec) {
    case citycull::Decision::Near:
        state.occlusionPending=false; ++nearCount; return decision(true,"near");
    case citycull::Decision::Frustum: {
        ++frontCount;
        const bool nativeBlocked=occlusionEnabled && nativeOccluded(x,y,z,radius);
        const bool rayBlocked=!nativeBlocked && LightRay_Blocked(hash,camera.origin,{x,y,z},radius,moving);
        if (!nativeBlocked && LightRay_DeferUnverified(hash)) { ++rejectedCount; return decision(false,"ray-pending"); }
        // Five blocked collision probes are already confirmation; don't illuminate during another hold.
        if (rayBlocked) { state.occlusionPending=true; state.firstBlocked=now-occlusionHoldMs; ++occludedCount; return decision(false,"ray-blocked"); }
        if (citycull::heldOcclusion(state,nativeBlocked,now,occlusionHoldMs)) {
            ++occludedCount; return decision(false,"native-occluded");
        }
        return decision(true,"frustum");
    }
    case citycull::Decision::Grace:
        ++graceCount;
        // Frustum exit grace must not resurrect a confirmed occluded light.
        if (LightRay_DeferUnverified(hash)) { ++rejectedCount; return decision(false,"grace-ray-pending"); }
        if (citycull::confirmedOcclusion(state,now,occlusionHoldMs)) { ++occludedCount; return decision(false,"grace-occluded"); }
        return decision(true,"exit-grace");
    default: ++rejectedCount; return decision(false,"frustum-out");
    }
}

static uint64_t nativeTested[3]={}, nativeAllowed[3]={};
void LightCulling_RecordNative(int source,bool allowed) {
    if (source<0 || source>=3) return;
    ++nativeTested[source]; if (allowed) ++nativeAllowed[source];
}

void LightCulling_EndFrame() {
    if (!corebench::enabled(corebench::Culling)) return;
    LIGHT_PERF(Rays, LightRay_EndFrame());
    if (uint32_t(now-lastLog)<5000) return;
    lastLog=now;
    for (auto it=states.begin();it!=states.end();) {
        if (uint32_t(now-it->second.lastSeen)>10000) it=states.erase(it); else ++it;
    }
    if (settings.diagnostics && frames) {
        if (FILE* f = modulelog::open<modulelog::RtxLights>("LightCulling.log", "a")) {
            fprintf(f,"[v3] frames=%u invalidCamera=%u perFrame near=%.1f front=%.1f grace=%.1f rejected=%.1f bypass=%.1f submitted=%.1f states=%zu cam=%.1f,%.1f,%.1f\n",
                frames,invalidFrames,double(nearCount)/frames,double(frontCount)/frames,double(graceCount)/frames,
                double(rejectedCount)/frames,double(bypassCount)/frames,double(submittedCount)/frames,
                states.size(),camera.origin.x,camera.origin.y,camera.origin.z);
            fprintf(f,"[v3 detail] occlusionEnabled=%d activeOccluders=%d occlusionTestsPerFrame=%.1f occludedPerFrame=%.1f occlusionErrors=%llu cameraFailures(signature/read/nonfinite/singular/normal/origin)=%u/%u/%u/%u/%u/%u\n",
                occlusionEnabled,activeOccluders,double(occlusionTests)/frames,double(occludedCount)/frames,
                (unsigned long long)occlusionErrors,failureCounts[1],failureCounts[2],failureCounts[3],failureCounts[4],failureCounts[5],failureCounts[6]);
            fprintf(f,"[v3 camera] poseFallbackFrames=%u rwFallbackFrames=%u distanceFallbackPerFrame=%.1f invalidRadius=%.1f\n",
                poseFallbacks,rwFallbacks,double(nearFallbacks)/frames,invalidCameraRadius);
            for (int i=0;i<3;++i) {
                const char* names[]={"pointlight","corona","sprite2dfx"};
                fprintf(f,"[v9 native] source=%s testedPerFrame=%.1f allowedPerFrame=%.1f rejectedPerFrame=%.1f\n",
                    names[i],double(nativeTested[i])/frames,double(nativeAllowed[i])/frames,
                    double(nativeTested[i]-nativeAllowed[i])/frames);
            }
            fclose(f);
        }
    }
    poseFallbacks=rwFallbacks=nearFallbacks=0;
    memset(failureCounts,0,sizeof(failureCounts));
    occlusionTests=occludedCount=occlusionErrors=0;
    frames=invalidFrames=0;
    nearCount=frontCount=graceCount=rejectedCount=bypassCount=0;
    submittedCount=0;
    memset(nativeTested,0,sizeof(nativeTested)); memset(nativeAllowed,0,sizeof(nativeAllowed));
}

void LightCulling_Submitted() { ++submittedCount; }

const char* LightCulling_LastReason() { return decisionReason; }
const char* LightCulling_CameraSource() { return cameraSource; }
