#include "GameLogPath.h"
// Included once by RemixLights.cpp. All access follows the existing render path.
#include "ModuleLogSwitch.h"
#include <cstring>

static thread_local LightSourceContext s_lightSource;
struct SourceLogRecord {
    LightSourceContext context;
    const char* shape = "UNKNOWN";
    float x=0,y=0,z=0,r=0,g=0,b=0,size=0;
    int frame=-1;
};
static std::unordered_map<uint64_t, SourceLogRecord> s_lightSources;
static FILE* s_sourceLog=nullptr;
static bool s_sourceLogConfigured=false, s_sourceLogEnabled=true;
static int s_sourceLogSnapshot=300;
static unsigned long long s_sourceLogFlush=0;
static size_t s_sourceLogBytes=0;
static char kSourceLogPath[MAX_PATH]{};

static bool SourceLogEnabled() {
    if(!modulelog::enabled<modulelog::RtxLights>())return false;
    if(!s_sourceLogConfigured){
        s_sourceLogConfigured=true;
        strcpy_s(kSourceLogPath, GameLogPath("LightSources.log"));
        const char* ini=".\\VCRTXRemix\\RTXLights.ini";
        s_sourceLogEnabled=coreini::readIntA("LightSourceLog","Enabled",1,ini)!=0;
        s_sourceLogSnapshot=std::max(1, int(coreini::readIntA("LightSourceLog","SnapshotFrames",300,ini)));
        if(s_sourceLogEnabled){
            fopen_s(&s_sourceLog,kSourceLogPath,"w");
            if(s_sourceLog){
                fprintf(s_sourceLog,"# LightSources v1; diagnostic build %s %s\n# source: 1_NATIVE=corona/pointlight; 2_REMIXLOD=DAT/model fallback; 3_PROJECT2DFX=bridge; OTHER=other features\n# REQUEST=passed culling, requested parameters (not proof of API success); API_UPSERT=CreateLight; API_UPDATE=UpdateLightDefinition and draw; CACHE_DIM/CACHE_DESTROY=lifecycle\n# size=Sphere radius, Disk xRadius, Rect xSize; full 64-bit hash; object=entity/native ID/DAT row index according to detail\n",__DATE__,__TIME__);
            }else OutputDebugStringA("[LightSourceLog] Cannot open logs\\LightSources.log");
        }
    }
    return s_sourceLogEnabled && s_sourceLog;
}
static void SourceLogWrite(const char* event,uint64_t hash,const SourceLogRecord& a,int result=-1) {
    if(!SourceLogEnabled())return;
    // Bound disk use during long diagnostic sessions; keep one previous segment.
    if(s_sourceLogBytes>64u*1024u*1024u){
        fclose(s_sourceLog);s_sourceLog=nullptr;
        MoveFileExA(kSourceLogPath,GameLogPath("LightSources.previous.log"),MOVEFILE_REPLACE_EXISTING);
        fopen_s(&s_sourceLog,kSourceLogPath,"w");s_sourceLogBytes=0;
        if(!s_sourceLog)return;
        fprintf(s_sourceLog,"# continued LightSources v1; previous segment: LightSources.previous.log\n");
    }
    int n=fprintf(s_sourceLog,"frame=%d tick=%llu event=%s source=%s detail=%s hash=0x%016llX object=0x%016llX model=%d effect=%d shape=%s pos=%.6f,%.6f,%.6f radiance=%.6g,%.6g,%.6g size=%.6g result=%d\n",
        g_frameCounter,GetTickCount64(),event,a.context.source,a.context.detail,
        (unsigned long long)hash,(unsigned long long)a.context.object,a.context.model,a.context.effect,
        a.shape,a.x,a.y,a.z,a.r,a.g,a.b,a.size,result);
    if(n>0)s_sourceLogBytes+=size_t(n);
}
static void SourceLogFlush(){
    if(s_sourceLog && GetTickCount64()-s_sourceLogFlush>=1000){fflush(s_sourceLog);s_sourceLogFlush=GetTickCount64();}
}
LightSourceScope::LightSourceScope(const char* source,const char* detail,uint64_t object,int model,int effect):previous(s_lightSource){
    s_lightSource={source,detail,object,model,effect};
}
LightSourceScope::LightSourceScope(uint64_t hash):previous(s_lightSource){
    auto it=s_lightSources.find(hash);if(it!=s_lightSources.end())s_lightSource=it->second.context;
}
LightSourceScope::~LightSourceScope(){s_lightSource=previous;}

static void SourceLogRequest(uint64_t hash,const char* shape,float x,float y,float z,float r,float g,float b,float size){
    if(!SourceLogEnabled())return;
    SourceLogRecord a{s_lightSource,shape,x,y,z,r,g,b,size,g_frameCounter};
    auto it=s_lightSources.find(hash);
    bool write=it==s_lightSources.end();
    if(!write){auto& p=it->second;
        write=strcmp(p.context.source,a.context.source)||strcmp(p.context.detail,a.context.detail)||
            p.context.object!=a.context.object||p.context.model!=a.context.model||p.context.effect!=a.context.effect||
            strcmp(p.shape,a.shape)||p.x!=x||p.y!=y||p.z!=z||p.r!=r||p.g!=g||p.b!=b||p.size!=size||
            g_frameCounter-p.frame>=s_sourceLogSnapshot;
    }
    if(write){SourceLogWrite("REQUEST",hash,a);s_lightSources[hash]=a;}
}
static void SourceLogApi(uint64_t hash,const char* shape,float x,float y,float z,float r,float g,float b,float size,int result,bool updatedAndDrawn=false){
    if(!SourceLogEnabled())return;
    SourceLogRecord a{s_lightSource,shape,x,y,z,r,g,b,size,g_frameCounter};
    SourceLogWrite(updatedAndDrawn ? "API_UPDATE" : "API_UPSERT",hash,a,result);
    // API calls also cover searchlights and cache dimming without a normal request.
    s_lightSources[hash]=a;
}
static void SourceLogLifecycle(const char* event,uint64_t hash){
    if(!SourceLogEnabled())return;
    auto it=s_lightSources.find(hash);
    if(it!=s_lightSources.end())SourceLogWrite(event,hash,it->second);
    if(!strcmp(event,"CACHE_DESTROY"))s_lightSources.erase(hash);
}
