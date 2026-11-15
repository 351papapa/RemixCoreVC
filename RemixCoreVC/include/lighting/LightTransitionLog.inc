// LightSourceLog.h supplies the diagnostic-build switch and native-input stub.
#if REMIX_LIGHT_TRANSITION_TRACE
// Included once by RemixLights.cpp. Diagnostic state never changes submission.
#include "ModuleLogSwitch.h"
#include "LightRayOcclusion.h"
#include "CGame.h"
#include "CClock.h"
struct LightTraceRecord {
    LightSourceContext context;
    float x=0,y=0,z=0;
    int seen=-1,draw=-1,snapshot=-1,drawResult=-1,nativeSeen=-1;
    bool allowed=false,known=false,missing=false,nativeKnown=false,nativeOn=false;
    const char* reason="unobserved";
};
static std::unordered_map<uint64_t,LightTraceRecord> s_lightTrace;
static FILE* s_transitionLog=nullptr;
static size_t s_transitionBytes=0;
static unsigned s_transitionCount=0,s_transitionDropped=0;
static int s_transitionFrame=-1;
static bool s_transitionConfigured=false,s_transitionEnabled=false;
static char s_transitionPath[MAX_PATH]{};
static bool LightTraceEnabled() {
    if(!modulelog::enabled<modulelog::RtxLights>())return false;
    if(!s_transitionConfigured) {
        s_transitionConfigured=true;
        s_transitionEnabled=coreini::readIntA("LightCulling","Diagnostics",1,".\\VCRTXRemix\\RTXLights.ini")!=0;
        if(s_transitionEnabled) {
            strcpy_s(s_transitionPath,GameLogPath("LightTransitions.log"));
            fopen_s(&s_transitionLog,s_transitionPath,"w");
            if(s_transitionLog) fprintf(s_transitionLog,"# LightTransitions v2; bounded diagnostics; build %s %s; frame counter advances between city and native submission. tick is authoritative.\n",__DATE__,__TIME__);
        }
    }
    return s_transitionEnabled && s_transitionLog;
}
static LightTraceRecord* LightTraceFind(uint64_t hash) {
    auto it=s_lightTrace.find(hash);
    if(it!=s_lightTrace.end())return &it->second;
    if(s_lightTrace.size()>=8192)return nullptr;
    return &s_lightTrace[hash];
}
static void LightTraceWrite(const char* event,uint64_t hash,const LightTraceRecord& t,const char* detail,int result=-1) {
    if(!LightTraceEnabled())return;
    if(s_transitionFrame!=g_frameCounter) {
        s_transitionFrame=g_frameCounter;s_transitionCount=0;
        if(s_transitionDropped) {
            fprintf(s_transitionLog,"frame=%d tick=%llu event=RATE_LIMIT dropped=%u\n",g_frameCounter,GetTickCount64(),s_transitionDropped);
            s_transitionDropped=0;
        }
    }
    if(s_transitionCount++>=64){++s_transitionDropped;return;}
    if(s_transitionBytes>=8u*1024u*1024u) {
        fclose(s_transitionLog);s_transitionLog=nullptr;
        MoveFileExA(s_transitionPath,GameLogPath("LightTransitions.previous.log"),MOVEFILE_REPLACE_EXISTING);
        fopen_s(&s_transitionLog,s_transitionPath,"w");s_transitionBytes=0;
        if(!s_transitionLog)return;
    }
    float cx=0,cy=0,cz=0;LightCulling_CameraPosition(cx,cy,cz);
    const auto ray=LightRay_DebugState(hash);
    int n=fprintf(s_transitionLog,"frame=%d tick=%llu event=%s source=%s detail=%s hash=0x%016llX object=0x%016llX pos=%.3f,%.3f,%.3f allowed=%d reason=%s note=%s seen=%d draw=%d result=%d cam=%.2f,%.2f,%.2f camera=%s area=%d clock=%02u:%02u ray=%d,%d,%d,%d ageMs=%u step=%u motion=%d,%d native=%d,%d,%d\n",
        g_frameCounter,GetTickCount64(),event,t.context.source,t.context.detail,(unsigned long long)hash,(unsigned long long)t.context.object,
        t.x,t.y,t.z,t.allowed,t.reason,detail,t.seen,t.draw,result,cx,cy,cz,LightCulling_CameraSource(),int(CGame::currArea),
        unsigned(CClock::ms_nGameClockHours),unsigned(CClock::ms_nGameClockMinutes),ray.exists,ray.hasResult,ray.blocked,ray.pending,ray.age,ray.probeStep,ray.moving,ray.autoMoving,
        t.nativeKnown,t.nativeOn,t.nativeSeen);
    if(n>0)s_transitionBytes+=size_t(n);
}
static void LightTraceDecision(uint64_t hash,float x,float y,float z,bool allowed,const char* reason) {
    if(!LightTraceEnabled())return;
    auto* t=LightTraceFind(hash);if(!t)return;
    const bool changed=!t->known || t->allowed!=allowed || t->missing || strcmp(t->reason,reason);
    t->context=s_lightSource;t->x=x;t->y=y;t->z=z;t->seen=g_frameCounter;
    t->allowed=allowed;t->reason=reason;t->known=true;t->missing=false;
    if(changed)LightTraceWrite("DECISION",hash,*t,allowed ? "allow" : "reject");
}
static void LightTraceDraw(uint64_t hash,int result) {
    if(!LightTraceEnabled())return;
    auto* t=LightTraceFind(hash);if(!t)return;
    const bool gap=t->draw<g_frameCounter-2;
    t->draw=g_frameCounter;
    if(gap || t->drawResult!=result || g_frameCounter-t->snapshot>=300) {
        t->drawResult=result;t->snapshot=g_frameCounter;
        LightTraceWrite("DRAW",hash,*t,gap ? "resume" : "heartbeat",result);
    }
}
static void LightTraceDestroy(uint64_t hash,const char* reason) {
    if(!LightTraceEnabled())return;
    const auto it=s_lightTrace.find(hash);
    if(it!=s_lightTrace.end())LightTraceWrite("DESTROY",hash,it->second,reason);
}
static void LightTraceEndFrame() {
    if(!LightTraceEnabled())return;
    for(auto it=s_lightTrace.begin();it!=s_lightTrace.end();) {
        auto& t=it->second;
        // City submission precedes SubmitAll's frame increment by one.
        if(t.known && !t.missing && t.seen<g_frameCounter-1) {
            t.missing=true;LightTraceWrite("SOURCE_MISSING",it->first,t,"not-submitted");
        }
        if(g_frameCounter-std::max(t.seen,t.nativeSeen)>600)it=s_lightTrace.erase(it);else ++it;
    }
    if((g_frameCounter%30)==0)fflush(s_transitionLog);
}
void LightTraceNativeInput(uint32_t id,float x,float y,float z,unsigned r,unsigned g,unsigned b,unsigned alpha) {
    if(id<=2 || !LightTraceEnabled())return;
    const uint64_t hash=HashCorona(id);auto* t=LightTraceFind(hash);if(!t)return;
    const bool on=alpha && (r || g || b);
    const bool changed=!t->nativeKnown || t->nativeOn!=on;
    t->nativeKnown=true;t->nativeOn=on;t->nativeSeen=g_frameCounter;
    if(!t->known){t->context={"1_NATIVE","corona_input",id,-1,-1};t->x=x;t->y=y;t->z=z;}
    if(changed) {
        char note[64];sprintf_s(note,"rgba=%u,%u,%u,%u",r,g,b,alpha);
        LightTraceWrite("NATIVE_INPUT",hash,*t,note);
    }
}

#else
static inline void LightTraceDecision(uint64_t,float,float,float,bool,const char*) {}
static inline void LightTraceDraw(uint64_t,int) {}
static inline void LightTraceDestroy(uint64_t,const char*) {}
static inline void LightTraceEndFrame() {}
#endif
