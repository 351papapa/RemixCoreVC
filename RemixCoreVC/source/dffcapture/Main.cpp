#include "../../include/dffcapture/LogSwitch.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "../../include/dffcapture/ConfigIni.h"
#include <commctrl.h>
#pragma comment(lib, "comctl32.lib")
#include "plugin.h"
#include "CModelInfo.h"
#include "CStreaming.h"
#include "CTxdStore.h"
#include "CPlayerPed.h"
#include "CFont.h"
#include "NodeName.h"
#include "common.h"
#include "../../include/dffcapture/DrawObserver.h"
#include "../../include/dffcapture/MaterialMatch.h"
#include "../../include/dffcapture/ExistingCapture.h"
#include "../../include/dffcapture/CaptureSelection.h"
#include "../../include/dffcapture/StableSkinCapture.h"
#ifdef DFF_CAPTURE_EMBEDDED
#include "../../include/dffcapture/DffCaptureModule.h"
#endif
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <map>
#include <set>
#include <vector>
#include <mutex>
#include <optional>

namespace {
#ifdef DFF_CAPTURE_EMBEDDED
struct LookupRequest { std::uint64_t serial; bool byName; int id; std::string name; };
struct ModuleControls {
  std::mutex mutex;
  vc_dff_capture::Snapshot view;
  std::optional<LookupRequest> lookup;
  std::optional<vc_dff_capture::Request> start;
  bool stop = false;
  std::uint64_t serial = 0;
};
ModuleControls& moduleControls() { static ModuleControls value; return value; }
#endif
bool readable(const void* pointer, size_t bytes) {
  auto current = reinterpret_cast<uintptr_t>(pointer);
  if (!current || !bytes || current + bytes < current) return false;
  const auto end = current + bytes;
  while (current < end) {
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(reinterpret_cast<void*>(current), &info, sizeof(info)) ||
        info.State != MEM_COMMIT || (info.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
    const auto next = reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize;
    if (next <= current) return false;
    current = next;
  }
  return true;
}
bool modelTable(CBaseModelInfo*** result, int* count) {
  if (!readable(reinterpret_cast<void*>(0x40B818), sizeof(int)) ||
      !readable(reinterpret_cast<void*>(0x40B824), sizeof(void*))) return false;
  *count = *reinterpret_cast<int*>(0x40B818);
  *result = *reinterpret_cast<CBaseModelInfo***>(0x40B824);
  return *count > 0 && *count <= 1000000 && readable(*result, sizeof(void*) * *count);
}
bool supported(CBaseModelInfo* model, bool skipVehicles) {
  if (!readable(model, sizeof(CBaseModelInfo))) return false;
  const auto type = model->m_nType;
  return type == MODEL_INFO_SIMPLE || type == MODEL_INFO_TIME || type == MODEL_INFO_WEAPON ||
         type == MODEL_INFO_CLUMP || type == MODEL_INFO_PED ||
         (!skipVehicles && type == MODEL_INFO_VEHICLE);
}
std::string quoted(const std::string& s) {
  std::string r = "\"";
  for (unsigned char c : s) {
    if (c == '\\' || c == '"') { r += '\\'; r += c; }
    else if (c < 32 || c >= 127) {
      char b[7]; sprintf_s(b, "\\u%04x", unsigned(c)); r += b;
    } else r += c;
  }
  return r + '"';
}
std::string safeName(std::string s) {
  for (char& c : s) if (!(isalnum((unsigned char)c) || c=='_' || c=='-')) c='_';
  return s.empty() ? "unnamed" : s;
}
std::string bounded(const char* s, size_t n) { return s ? std::string(s, strnlen_s(s,n)) : ""; }
struct Draw { uint32_t token; int material; std::string parameters; std::set<std::string> hashes; };
struct StableSkin {
  std::string status="not_applicable", error;
  std::vector<dff_stable_skin::Surface> surfaces;
  unsigned attempts=0;
  ULONGLONG retryAt=0;
};
struct Mesh { std::string name, nameSource; int sourceIndex, vertices, triangles; std::vector<std::string> materials; std::vector<Draw> draws; std::string status = "not_drawn"; StableSkin stableSkin; };
struct Model { int id, txd; std::string name, txdName, status; bool ped=false; std::vector<Mesh> meshes; bool dirty=true; };
class Capture {
public:
  std::recursive_mutex engineMutex;
  bool callbacksInstalled=false;
  std::string feedback="Ready. Choose a model or range, then click Start capture.";
  unsigned hashRecords=0, skinHashRecords=0, writeFailures=0;
  bool running=false, paused=false, drawing=false, skipVehicles=true, skipExisting=true;
  std::multimap<std::string,std::filesystem::path> existingFiles;
  int id=-1, meshIndex=0, count=0, duration=2000, startId=0, endId=1000000;
  uint32_t session=0, nextToken=1, drawOrdinal=0;
  int toggleKey=VK_OEM_4, pauseKey=VK_OEM_6, nextKey=VK_OEM_5;
  ULONGLONG since=0, lastTick=0, shown=0, lastPoll=0;
  std::filesystem::path root, folder;
  std::map<int, Model> models;
  std::map<uint32_t, std::pair<int,int>> tokens;
  CBaseModelInfo* held=nullptr;
  std::vector<RpAtomic*> atomics;
  RpAtomic* preview=nullptr;
  RwFrame* frame=nullptr;
  DffSetDrawObserver observer=nullptr;
  std::streamoff hashOffset=0;
  uint64_t hashScanBytes=0, hashScanCalls=0, hashScanMs=0;
  remixapi_Interface stableSkinApi{};
  bool stableSkinApiChecked=false, stableSkinApiReady=false;
  float distance=6.0f;
  bool keys[256]{};
  HWND inputWindow=nullptr;
  bool inputFailureLogged=false;
  struct SavedName { RpAtomic* atomic; std::string name; };
  std::map<std::pair<CSimpleModelInfo*,int>,SavedName> loadedNames;
  using SetAtomicFn=void(__thiscall*)(CSimpleModelInfo*,int,RpAtomic*);
  SetAtomicFn originalSetAtomic=nullptr;
  bool nameHookReady=false;
  Capture() {
#ifndef DFF_CAPTURE_EMBEDDED
    installCallbacks();
#endif
  }
  template<class Function> void guarded(Function action) {
    std::lock_guard<std::recursive_mutex> guard(engineMutex);
    try { action(); }
    catch (const std::exception& error) {
      feedback=std::string("Capture failed: ")+error.what();
      try { stop("exception"); } catch (...) { running=false; drawing=false; }
    }
#ifdef DFF_CAPTURE_EMBEDDED
    publishModule();
#endif
  }
  void installCallbacks() {
    if(callbacksInstalled)return;
    callbacksInstalled=true;
    installNameHook();
    plugin::Events::gameProcessEvent += [] { auto& c=instance();c.guarded([&]{c.tick();}); };
    plugin::Events::renderSceneEvent += [] { auto& c=instance();c.guarded([&]{c.render();}); };
    plugin::Events::drawHudEvent += [] { auto& c=instance();c.guarded([&]{c.hud();}); };
    plugin::Events::restartGameEvent.before += [] { auto& c=instance();c.guarded([&]{c.stop("game_restart");c.loadedNames.clear();}); };
    plugin::Events::shutdownRwEvent += [] { auto& c=instance();c.guarded([&]{c.stop("shutdown");c.loadedNames.clear();}); };
  }
  static Capture& instance();
  static void __fastcall setAtomicHook(CSimpleModelInfo* model,void*,int slot,RpAtomic* atomic) {
    auto& self=instance();
    std::lock_guard<std::recursive_mutex> guard(self.engineMutex);
    auto f=atomic?RpAtomicGetFrame(atomic):nullptr;
    self.loadedNames[{model,slot}]={atomic,f?bounded(GetFrameNodeName(f),24):""};
    self.originalSetAtomic(model,slot,atomic);
  }
  void installNameHook() {
    auto dll=GetModuleHandleW(L"MinHook.x86.dll");if(!dll)dll=LoadLibraryW(L"MinHook.x86.dll");
    if(!dll)return;
    auto initialize=reinterpret_cast<int(WINAPI*)()>(GetProcAddress(dll,"MH_Initialize"));
    auto create=reinterpret_cast<int(WINAPI*)(void*,void*,void**)>(GetProcAddress(dll,"MH_CreateHook"));
    auto enable=reinterpret_cast<int(WINAPI*)(void*)>(GetProcAddress(dll,"MH_EnableHook"));
    if(!initialize||!create||!enable)return;
    int status=initialize();if(status!=0&&status!=1)return;
    if(create(reinterpret_cast<void*>(0x56F790),reinterpret_cast<void*>(&setAtomicHook),reinterpret_cast<void**>(&originalSetAtomic))!=0)return;
    nameHookReady=enable(reinterpret_cast<void*>(0x56F790))==0;
  }
  void clearKeys() { std::fill(std::begin(keys),std::end(keys),false); }
  static LRESULT CALLBACK inputWindowProc(HWND window, UINT message, WPARAM key, LPARAM flags,
                                          UINT_PTR subclassId, DWORD_PTR reference) {
    auto* self=reinterpret_cast<Capture*>(reference);
    if(message==WM_NCDESTROY) {
      RemoveWindowSubclass(window,inputWindowProc,subclassId);
      self->inputWindow=nullptr;
      self->clearKeys();
    } else if(message==WM_KILLFOCUS || (message==WM_ACTIVATEAPP && !key)) {
      self->clearKeys();
    } else if(message==WM_KEYDOWN && !(flags&(LPARAM(1)<<30)) && key<256
              && (key==self->toggleKey || key==self->pauseKey || key==self->nextKey)) {
      DWORD foreground=0;
      GetWindowThreadProcessId(GetForegroundWindow(),&foreground);
      if(foreground==GetCurrentProcessId()) self->keys[key]=true;
    }
    return DefSubclassProc(window,message,key,flags);
  }
  void registerInput() {
    HWND window=RsGlobal.ps?RsGlobal.ps->window:nullptr;
    if(!window || window==inputWindow) return;
    DWORD process=0;
    DWORD thread=GetWindowThreadProcessId(window,&process);
    if(process!=GetCurrentProcessId() || thread!=GetCurrentThreadId()) return;
    if(inputWindow) RemoveWindowSubclass(inputWindow,inputWindowProc,reinterpret_cast<UINT_PTR>(this));
    inputWindow=nullptr;
    clearKeys();
    if(!SetWindowSubclass(window,inputWindowProc,reinterpret_cast<UINT_PTR>(this),reinterpret_cast<DWORD_PTR>(this))) {
      if(!inputFailureLogged) log("Input window registration failed");
      inputFailureLogged=true;
      return;
    }
    inputWindow=window;
    inputFailureLogged=false;
    log("Input window registered; short presses queued, autorepeat ignored");
  }
  bool pressed(int k) { bool value=keys[k]; keys[k]=false; return value; }
  void initPaths() {
    if (!root.empty()) return;
    wchar_t exe[32768]{}; GetModuleFileNameW(nullptr,exe,32768); root=std::filesystem::path(exe).parent_path();
    auto ini=vcconfig::path(root,L"DffCapture.ini");
    toggleKey=std::clamp((int)dff_capture_ini::readIntW(L"Capture",L"ToggleKey",VK_OEM_4,ini.c_str()),1,255);
    pauseKey=std::clamp((int)dff_capture_ini::readIntW(L"Capture",L"PauseKey",VK_OEM_6,ini.c_str()),1,255);
    nextKey=std::clamp((int)dff_capture_ini::readIntW(L"Capture",L"NextKey",VK_OEM_5,ini.c_str()),1,255);
  }
  void log(const std::string& s) { if(!dff_capture_log::PluginLogEnabled())return; std::ofstream(root/"logs"/"DffCapture.log",std::ios::app) << s << '\n'; }
  void destroyPreview() {
    if (preview) { RpAtomicDestroy(preview); preview=nullptr; }
    if (frame) { RwFrameDestroy(frame); frame=nullptr; }
  }
  void release() {
    destroyPreview(); atomics.clear();
    if (held) { held->RemoveRef(); held=nullptr; }
  }
  bool ensureStableSkinApi() {
    if(stableSkinApiChecked) return stableSkinApiReady;
    stableSkinApiChecked=true;
    stableSkinApi={};
    const auto status=remixapi::bridge_initRemixApi(&stableSkinApi);
    stableSkinApiReady=status==REMIXAPI_ERROR_CODE_SUCCESS &&
        stableSkinApi.dxvk_GetTextureHash!=nullptr;
    if(!stableSkinApiReady)
      log("Stable skin API unavailable status="+std::to_string(int(status)));
    else
      log("Stable skin API ready");
    return stableSkinApiReady;
  }
  void captureStableSkin(RpAtomic* atomic,Mesh& mesh) {
    ++mesh.stableSkin.attempts;
    mesh.stableSkin.status="attempted";
    mesh.stableSkin.error.clear();
    if(!ensureStableSkinApi()) {
      mesh.stableSkin.status=mesh.stableSkin.attempts<3?"pending":"unavailable";
      mesh.stableSkin.retryAt=GetTickCount64()+500;
      mesh.stableSkin.error="The Remix texture-hash API is unavailable.";
      models[id].dirty=true;
      return;
    }
    auto result=dff_stable_skin::Capture(stableSkinApi,atomic);
    mesh.stableSkin.error=result.error;
    if(result.surfaces.empty()) {
      mesh.stableSkin.status=mesh.stableSkin.attempts<3?"pending":"failed";
      mesh.stableSkin.retryAt=GetTickCount64()+500;
      if(mesh.stableSkin.error.empty())mesh.stableSkin.error="No stable skin surface was produced.";
      models[id].dirty=true;
      log("Stable skin failed ID="+std::to_string(id)+" mesh="+std::to_string(mesh.sourceIndex)+
          " attempt="+std::to_string(mesh.stableSkin.attempts)+" reason="+mesh.stableSkin.error);
      return;
    }
    mesh.stableSkin.status=result.error.empty()?"captured":"partial";
    mesh.stableSkin.surfaces=std::move(result.surfaces);
    skinHashRecords+=unsigned(mesh.stableSkin.surfaces.size());
    for(const auto& surface:mesh.stableSkin.surfaces) {
      char message[256]{};
      sprintf_s(message,"Stable skin ID=%d mesh=%d surface=%d material=%d hash=%016llX material_hash=%016llX vertices=%u indices=%u",
          id,mesh.sourceIndex,surface.surface,surface.material,
          static_cast<unsigned long long>(surface.meshHash),
          static_cast<unsigned long long>(surface.materialHash),
          surface.vertices,surface.indices);
      log(message);
    }
    models[id].dirty=true;
  }
  void stop(const char* reason) {
    if (!running) return;
    if (observer) observer(nullptr,0);
    pollHashes();
    if (models.count(id)) { models[id].status=reason; models[id].dirty=true; }
    saveDirty(); release(); running=false; drawing=false;
    unsigned completed=0;
    for(const auto& entry:models)if(entry.second.status=="completed")++completed;
    if(std::string(reason)!="exception")feedback=std::string("Capture ")+reason+
        ". Models completed: "+std::to_string(completed)+" / "+std::to_string(models.size())+
        ", runtime hash records: "+std::to_string(hashRecords)+
        ", stable skin hashes: "+std::to_string(skinHashRecords)+
        (completed<models.size()?". See JSON status for models that could not be captured.":"")+
        (writeFailures?". Some output files could not be written.":"");
    log(std::string("Stopped: ")+reason);
    log("Hash scan session="+std::to_string(session)+" calls="+std::to_string(hashScanCalls)+
        " bytes="+std::to_string(hashScanBytes)+" elapsed_ms="+std::to_string(hashScanMs));
  }
  void start(int selectedFirst=-1, int selectedLast=-1) {
    initPaths(); std::error_code ec; std::filesystem::create_directories(root/"logs",ec);
    if(ec) { feedback="Cannot create the capture log directory: "+ec.message();return; }
    auto ini=vcconfig::path(root,L"DffCapture.ini");
    duration=std::clamp((int)dff_capture_ini::readIntW(L"Capture",L"DisplayMilliseconds",2000,ini.c_str()),100,600000);
    startId=dff_capture_ini::readIntW(L"Capture",L"StartId",0,ini.c_str());
    endId=dff_capture_ini::readIntW(L"Capture",L"EndId",1000000,ini.c_str());
    skipVehicles=dff_capture_ini::readIntW(L"Capture",L"SkipVehicles",1,ini.c_str())!=0;
    skipExisting=dff_capture_ini::readIntW(L"Capture",L"SkipExisting",1,ini.c_str())!=0;
    // A panel click explicitly requests a new capture of these IDs, including
    // vehicles. Legacy skip/reuse settings apply only to standalone traversal.
    if(selectedFirst>=0) {startId=selectedFirst;endId=selectedLast;skipVehicles=false;skipExisting=false;}
    existingFiles.clear();
    if(skipExisting) {
      auto base=root/"logs"/"DffDrawCalls";
      std::filesystem::recursive_directory_iterator it(base,std::filesystem::directory_options::skip_permission_denied,ec),end;
      for(;!ec && it!=end;it.increment(ec)) {
        if(it->is_regular_file(ec) && it->path().extension()==L".json")existingFiles.emplace(it->path().filename().string(),it->path());
      }
      ec.clear();
    }
    // Re-read the patched operands after limit adjusters have initialized.
    CBaseModelInfo** table=nullptr;
    if(!modelTable(&table,&count)) {feedback="The game model table is not ready.";log(feedback);return;}
    if(!dff_selection::validRange(startId,std::min(endId,count-1),count)) {feedback="Invalid capture ID range.";return;}
    endId=std::min(endId,count-1);
    session=GetTickCount() ^ (GetCurrentProcessId()<<16); if (!session) session=1;
    const auto base=root/"logs"/"DffDrawCalls";
    std::filesystem::create_directories(base,ec);
    if(ec) {feedback="Cannot create the capture output directory: "+ec.message();return;}
    // An immediate second request must never overwrite an earlier session.
    for(unsigned attempt=0;attempt<1024;++attempt) {
      folder=base/std::to_string(session);
      if(std::filesystem::create_directory(folder,ec))break;
      if(ec || attempt==1023) {feedback="Cannot create a unique capture output directory.";return;}
      if(!++session)++session;
    }
    if(ec) { log("Cannot create output directory"); return; }
    observer=reinterpret_cast<DffSetDrawObserver>(GetProcAddress(GetModuleHandleW(L"d3d8.dll"),"D3D8to9_SetDrawObserver"));
    models.clear(); tokens.clear(); nextToken=1;hashRecords=0;skinHashRecords=0;writeFailures=0;
    hashOffset=0;hashScanBytes=hashScanCalls=hashScanMs=0;
    {
      std::ifstream hashFile(root/"logs"/"dff_remix_hashes.csv",std::ios::binary|std::ios::ate);
      if(hashFile)hashOffset=std::max<std::streamoff>(0,hashFile.tellg());
    }
    running=true; paused=false; id=std::max(0,startId)-1; lastTick=GetTickCount64();lastPoll=lastTick;
    feedback=observer?"Capturing. Runtime hashes will appear as they arrive.":
        "Capturing inventory only: the D3D8 draw observer is unavailable.";
    log("Start session="+std::to_string(session)+" count="+std::to_string(count)+(observer?" observer=ready":" observer=missing (inventory only)"));
    log(std::string("Frame-name load hook=")+(nameHookReady?"ready":"unavailable"));
    log("Hash scan starts at EOF offset="+std::to_string(hashOffset));
    nextModel();
  }
  void nextModel() {
    release(); meshIndex=0;
    CBaseModelInfo** table=nullptr;int currentCount=0;
    if(!modelTable(&table,&currentCount)) {stop("model_table_unavailable");return;}
    count=std::min(count,currentCount);
    while (++id<count && id<=endId) {
      auto mi=table[id]; if(!supported(mi,skipVehicles))continue;
      Model m{}; m.id=id; m.name=bounded(mi->m_szName,21); m.txd=mi->m_nTxdIndex; m.status="loading";
      if(skipExisting && alreadyCaptured(id,m.name)) {log("Skip completed ID="+std::to_string(id)+" dff="+m.name);continue;}
      auto pool=CTxdStore::ms_pTxdPool;
      if(pool && m.txd>=0 && m.txd<pool->m_nSize) { auto t=pool->GetAt(m.txd); if(t) m.txdName=bounded(reinterpret_cast<const char*>(CTxdStore::GetTxdName(m.txd)),20); }
      models.emplace(id,std::move(m)); since=GetTickCount64(); shown=0;
      if(!mi->GetRwObject()) {
        if(!CStreaming::IsObjectInCdImage(id)) { models[id].status="no_streamable_dff"; continue; }
        // Ordinary requests can be removed by CStreaming::Update before completion.
        CStreaming::RequestModel(id,PRIORITY_REQUEST);
      }
      return;
    }
    stop("completed");
  }
  static RpAtomic* collect(RpAtomic* a,void* p) {
    if(a && a->geometry && a->geometry->numVertices>0 && a->geometry->numTriangles>0) static_cast<Capture*>(p)->atomics.push_back(a);
    return a;
  }
  bool alreadyCaptured(int modelId,const std::string& name) {
    auto range=existingFiles.equal_range(std::to_string(modelId)+"_"+safeName(name)+".json");
    for(auto it=range.first;it!=range.second;++it) {
      std::ifstream file(it->second,std::ios::binary|std::ios::ate);if(!file)continue;
      auto size=file.tellg();if(size<=0 || size>64*1024*1024)continue;
      std::string text((size_t)size,'\0');file.seekg(0);if(!file.read(text.data(),size))continue;
      if(CaptureJsonCheck(text).completed(modelId,quoted(name+".dff")))return true;
    }
    return false;
  }
  void loaded(CBaseModelInfo* mi) {
    held=mi; held->AddRef();
    auto object=mi->GetRwObject();
    if(mi->m_nType==MODEL_INFO_SIMPLE || mi->m_nType==MODEL_INFO_TIME || mi->m_nType==MODEL_INFO_WEAPON) {
      auto s=static_cast<CSimpleModelInfo*>(mi);
      // Slot 2 aliases the related LOD pointer when numAtomics < 3.
      auto slots=reinterpret_cast<RpAtomic**>(reinterpret_cast<char*>(mi)+0x28);
      for(int n=0;n<std::min(3,(int)s->m_nNumAtomics);++n) collect(slots[n],this);
    } else if(object && RwObjectGetType(object)==rpCLUMP) RpClumpForAllAtomics(reinterpret_cast<RpClump*>(object),collect,this);
    Model& m=models[id];
    m.ped=mi->m_nType==MODEL_INFO_PED;
    for(size_t n=0;n<atomics.size();++n) {
      auto a=atomics[n]; auto g=a->geometry; auto f=RpAtomicGetFrame(a);
      Mesh mesh{}; mesh.name=f?bounded(GetFrameNodeName(f),24):"";
      mesh.nameSource=mesh.name.empty()?"missing":"live_frame";
      if(mesh.name.empty() && (mi->m_nType==MODEL_INFO_SIMPLE || mi->m_nType==MODEL_INFO_TIME || mi->m_nType==MODEL_INFO_WEAPON)) {
        for(int slot=0;slot<3;++slot) {
          auto saved=loadedNames.find({static_cast<CSimpleModelInfo*>(mi),slot});
          if(saved!=loadedNames.end() && saved->second.atomic==a && !saved->second.name.empty()) {
            mesh.name=saved->second.name;mesh.nameSource="dff_frame_before_replacement";break;
          }
        }
      }
      if(mesh.name.empty()) mesh.name="unnamed_atomic_"+std::to_string(n);
      mesh.sourceIndex=(int)n; mesh.vertices=g->numVertices; mesh.triangles=g->numTriangles;
      for(int j=0;j<g->matList.numMaterials;++j) {
        auto mat=g->matList.materials[j]; std::ostringstream out;
        out<<"{\"index\":"<<j<<",\"texture\":"<<quoted(mat&&mat->texture?bounded(mat->texture->name,32):"")
           <<",\"texture_txd\":"<<quoted(textureTxd(mat?mat->texture:nullptr))
           <<",\"rgba\":["<<(mat?int(mat->color.red):0)<<','<<(mat?int(mat->color.green):0)<<','<<(mat?int(mat->color.blue):0)<<','<<(mat?int(mat->color.alpha):0)<<"]}";
        mesh.materials.push_back(out.str());
      }
      if(m.ped)mesh.stableSkin.status="pending";
      m.meshes.push_back(std::move(mesh));
    }
    m.status=atomics.empty()?"no_vertex_meshes":"previewing"; m.dirty=true;
    if(atomics.empty()) { nextModel(); return; }
    makePreview();
  }
  void makePreview() {
    destroyPreview(); shown=0;
    preview=RpAtomicClone(atomics[meshIndex]); frame=RwFrameCreate();
    if(!preview || !frame) { models[id].meshes[meshIndex].status="clone_failed"; nextMesh(); return; }
    RpAtomicSetFrame(preview,frame);
    // Entity/vehicle callbacks can suppress detached atomics; execute its RW pipeline directly.
    auto blank=RpAtomicCreate();
    if(!blank) { models[id].meshes[meshIndex].status="callback_setup_failed"; nextMesh(); return; }
    preview->renderCallBack=blank->renderCallBack; RpAtomicDestroy(blank);
    RpAtomicSetFlags(preview,rpATOMICRENDER);
  }
  void nextMesh() {
    if(!held) return;
    models[id].dirty=true;
    if(++meshIndex<(int)atomics.size()) makePreview();
    else { models[id].status="completed"; nextModel(); }
  }
  void tick() {
    initPaths();
#ifdef DFF_CAPTURE_EMBEDDED
    serviceModule();
    const bool pause=false,next=false;
#else
    registerInput();
    DWORD foregroundPid=0; GetWindowThreadProcessId(GetForegroundWindow(),&foregroundPid);
    bool focused=foregroundPid==GetCurrentProcessId();
    bool toggle=pressed(toggleKey)&&focused, pause=pressed(pauseKey)&&focused, next=pressed(nextKey)&&focused;
    if(toggle) { if(running) stop("stopped_by_user"); else if(FindPlayerPed()) start(); }
#endif
    if(!running) { if(!models.empty() && GetTickCount64()-lastPoll>1000) {lastPoll=GetTickCount64();pollHashes();saveDirty();} return; }
    auto now=GetTickCount64(); auto dt=now-lastTick; lastTick=now;
    if(pause) paused=!paused;
    if(next && held) nextMesh();
    if(!running) return;
    if(!FindPlayerPed()) { stop("player_unavailable"); return; }
    if(!held) {
      CBaseModelInfo** table=nullptr;int currentCount=0;
      if(!modelTable(&table,&currentCount) || id<0 || id>=currentCount) {stop("model_table_changed");return;}
      auto mi=table[id];if(!supported(mi,skipVehicles)) {stop("model_unavailable");return;}
      if(mi && !mi->GetRwObject()) {
        auto loadStarted=GetTickCount64();
        CStreaming::RequestModel(id,PRIORITY_REQUEST);
        CStreaming::LoadAllRequestedModels(true);
        log("Load ID="+std::to_string(id)+" elapsed_ms="+std::to_string(GetTickCount64()-loadStarted)+(mi->GetRwObject()?" ready":" failed"));
      }
      if(mi && mi->GetRwObject()) loaded(mi);
      else { models[id].status="load_failed"; models[id].dirty=true; nextModel(); }
    } else if(!paused && shown>0) {
      shown+=dt;
      if(shown>=(ULONGLONG)duration) nextMesh();
    }
    if(running && held && shown>0 && models.count(id) && meshIndex<(int)models[id].meshes.size()) {
      auto& mesh=models[id].meshes[meshIndex];
      if(models[id].ped && mesh.stableSkin.status=="pending" && now>=mesh.stableSkin.retryAt)
        captureStableSkin(atomics[meshIndex],mesh);
    }
    if(now-lastPoll>1000) { lastPoll=now; pollHashes(); saveDirty(); }
  }
  void render() {
    if(!running || !preview || !FindPlayerPed()) return;
    auto player=FindPlayerPed(); auto a=atomics[meshIndex]; auto f=RpAtomicGetFrame(a);
    RwMatrix mat{}; if(f) mat=*RwFrameGetLTM(f); else {mat.right.x=1;mat.up.y=1;mat.at.z=1;}
    auto s=a->boundingSphere;
    float dist=std::max(distance,s.radius*2.8f);
    auto p=FindPlayerCoors(); auto fw=player->GetMatrix().up;
    float len=std::sqrt(fw.x*fw.x+fw.y*fw.y); if(len<0.01f) len=1;
    RwV3d target{p.x+fw.x/len*dist,p.y+fw.y/len*dist,p.z+1.0f};
    mat.pos={target.x-mat.right.x*s.center.x-mat.up.x*s.center.y-mat.at.x*s.center.z,
             target.y-mat.right.y*s.center.x-mat.up.y*s.center.y-mat.at.y*s.center.z,
             target.z-mat.right.z*s.center.x-mat.up.z*s.center.y-mat.at.z*s.center.z};
    RwMatrixUpdate(&mat); RwFrameTransform(frame,&mat,rwCOMBINEREPLACE);
    drawing=true; drawOrdinal=0; if(observer) observer(&observe,session);
    RpAtomicRender(preview);
    if(observer) observer(nullptr,0); drawing=false;
    if(shown==0) shown=1;
    auto& mesh=models[id].meshes[meshIndex]; if(mesh.status=="not_drawn") {mesh.status="render_called";models[id].dirty=true;}
  }
  static uint32_t __cdecl observe(const DffDrawInfo* info) {
    auto& self=instance();std::lock_guard<std::recursive_mutex> guard(self.engineMutex);return self.draw(info);
  }
  uint32_t draw(const DffDrawInfo* d) {
    if(!drawing || !preview || !d || d->size!=sizeof(*d)) return 0;
    auto& mesh=models[id].meshes[meshIndex];
    auto g=preview->geometry; auto re=preview->repEntry?preview->repEntry:VcGeometryEntry(g);
    int material=MatchDrawMaterial(g,re,*d);
    std::ostringstream p;
    p<<"{\"draw_ordinal\":"<<drawOrdinal++<<",\"kind\":"<<d->kind<<",\"primitive_type\":"<<d->primitiveType<<",\"base_vertex\":"<<d->baseVertex
     <<",\"min_vertex\":"<<d->minVertex<<",\"vertex_count\":"<<d->numVertices<<",\"start\":"<<d->start<<",\"primitive_count\":"<<d->primitiveCount
     <<",\"stride\":"<<d->stride<<",\"vertex_shader_or_fvf\":"<<d->vertexShader<<",\"vertex_buffer\":"<<d->vertexBuffer<<",\"index_buffer\":"<<d->indexBuffer
     <<",\"texture_pointer\":"<<d->texture<<",\"alpha_blend\":"<<d->alphaBlend<<",\"src_blend\":"<<d->srcBlend<<",\"dst_blend\":"<<d->dstBlend
     <<",\"alpha_test\":"<<d->alphaTest<<",\"z_write\":"<<d->zWrite<<",\"cull_mode\":"<<d->cullMode<<"}";
    auto params=p.str();
    for(auto& old:mesh.draws) if(old.material==material && old.parameters==params) return old.token;
    uint32_t token=nextToken++; if(!token) return 0;
    mesh.draws.push_back({token,material,params,{}}); tokens[token]={id,meshIndex}; models[id].dirty=true;
    return token;
  }
  void pollHashes() {
    const auto path=root/"logs"/"dff_remix_hashes.csv";
    std::error_code sizeError;
    const auto fileBytes=std::filesystem::file_size(path,sizeError);
    if(sizeError)return;
    const auto currentOffset=static_cast<std::streamoff>(fileBytes);
    // A rotated/truncated log restarts at zero. The per-poll budget prevents a
    // newly recreated large log from monopolizing the game thread again.
    if(currentOffset<hashOffset)hashOffset=0;
    if(currentOffset<=hashOffset)return;
    std::ifstream f(path,std::ios::binary);
    if(!f)return;
    f.seekg(hashOffset);
    if(!f)return;
    constexpr std::streamoff scanBudget=4ll*1024*1024;
    const auto scanStart=hashOffset;
    const auto started=GetTickCount64();
    std::string line;
    while(hashOffset-scanStart<scanBudget && std::getline(f,line)) {
      // Retry an incomplete trailing line after the runtime finishes appending.
      if(f.eof())break;
      const auto next=f.tellg();
      if(next<std::streamoff(0))break;
      hashOffset=static_cast<std::streamoff>(next);
      ++hashScanCalls;
      unsigned s=0,t=0; char mesh[32]{},texture[32]{},geometry[32]{};
      if(sscanf_s(line.c_str(),"%u,%u,%31[^,],%31[^,],%31s",&s,&t,mesh,32u,texture,32u,geometry,32u)!=5 || s!=session || !tokens.count(t)) continue;
      auto [mid,mi]=tokens[t]; auto& model=models[mid];
      // Character replacement uses the stable skin key, not the detached
      // preview atomic's runtime draw/geometry hashes.
      if(model.ped)continue;
      for(auto& d:model.meshes[mi].draws) if(d.token==t) {
        std::string h="{\"remix_mesh_hash\":"+quoted(mesh)+",\"texture0_hash\":"+quoted(texture)+",\"geometry_hash\":"+quoted(geometry)+"}";
        if(d.hashes.insert(h).second) {model.dirty=true;++hashRecords;}
      }
    }
    const auto scanned=hashOffset-scanStart;
    if(scanned>0) {
      hashScanBytes+=uint64_t(scanned);
      hashScanMs+=GetTickCount64()-started;
    }
  }
  void saveDirty() {
    for(auto& [mid,m]:models) if(m.dirty) {
      auto path=folder/(std::to_string(mid)+"_"+safeName(m.name)+".json"); auto tmp=path; tmp+=".tmp";
      std::ofstream out(tmp); if(!out) {++writeFailures;feedback="Cannot write a capture output file.";continue;}
      out<<"{\"schema\":1,\"session\":"<<session<<",\"model_id\":"<<mid<<",\"dff\":"<<quoted(m.name+".dff")
         <<",\"dff_name_source\":\"model_info_name\",\"txd_slot\":"<<m.txd<<",\"txd\":"<<quoted(m.txdName.empty()?"":m.txdName+".txd")
         <<",\"status\":"<<quoted(m.status)<<",\"render_mode\":\"detached_atomic_default_callback_original_pipeline\""
         <<",\"identity_mode\":"<<quoted(m.ped?"worldmesh_stable_skin_v1":"runtime_draw_observer")<<",\"meshes\":[\n";
      bool first=true;
      for(auto& mesh:m.meshes) {
        if(!first) out<<",\n"; first=false;
        out<<"{\"index\":"<<mesh.sourceIndex<<",\"name\":"<<quoted(mesh.name)<<",\"name_source\":"<<quoted(mesh.nameSource)<<",\"vertices\":"<<mesh.vertices<<",\"triangles\":"<<mesh.triangles
           <<",\"status\":"<<quoted(mesh.status)
           <<",\"stable_skin\":{\"status\":"<<quoted(mesh.stableSkin.status)
           <<",\"hash_semantics\":\"WorldMeshVC.StableKey.v1\",\"usage\":\"characters_replacements.usda\""
           <<",\"error\":"<<quoted(mesh.stableSkin.error)<<",\"surfaces\":[";
        for(size_t stableIndex=0;stableIndex<mesh.stableSkin.surfaces.size();++stableIndex) {
          if(stableIndex)out<<',';
          const auto& stable=mesh.stableSkin.surfaces[stableIndex];
          char meshHash[17]{},materialHash[17]{};
          sprintf_s(meshHash,"%016llX",static_cast<unsigned long long>(stable.meshHash));
          sprintf_s(materialHash,"%016llX",static_cast<unsigned long long>(stable.materialHash));
          out<<"{\"surface\":"<<stable.surface<<",\"material\":"<<stable.material
             <<",\"mesh_hash\":"<<quoted(meshHash)<<",\"texture_hash\":"<<quoted(materialHash)
             <<",\"vertices\":"<<stable.vertices<<",\"indices\":"<<stable.indices<<'}';
        }
        out<<"]},\"materials\":[";
        for(size_t i=0;i<mesh.materials.size();++i) {
          if(i) out<<',';
          auto mat=mesh.materials[i]; mat.pop_back(); out<<mat<<",\"draw_calls\":[";
          writeDraws(out,mesh,(int)i,!m.ped); out<<"]}";
        }
        out<<"],\"unmatched_draw_calls\":["; writeDraws(out,mesh,-1,!m.ped); out<<"]}";
      }
      out<<"]}\n"; out.close();
      if(out && MoveFileExW(tmp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) m.dirty=false;
      else {++writeFailures;feedback="Cannot finish writing a capture output file.";}
    }
  }
  void writeDraws(std::ostream& out,const Mesh& mesh,int material,bool includeRuntimeHashes) {
    bool first=true;
    for(auto& d:mesh.draws) if(d.material==material) {
      if(!first) out<<',';first=false;
      out<<"{\"token\":"<<d.token<<",\"parameters\":"<<d.parameters;
      if(includeRuntimeHashes) {
        out<<",\"hash_status\":"<<quoted(d.hashes.empty()?"not_observed_from_runtime":"observed")<<",\"hashes\":[";
        bool hfirst=true; for(auto& h:d.hashes){if(!hfirst)out<<',';hfirst=false;out<<h;} out<<']';
      }
      out<<'}';
    }
  }
  void hud() {
    if(!running) return;
    std::string text="DFF Capture | loading ID "+std::to_string(id);
    if(held && models.count(id) && meshIndex<(int)models[id].meshes.size()) text="ID "+std::to_string(id)+" | "+models[id].name+".dff | "+models[id].meshes[meshIndex].name+" | "+std::to_string(meshIndex+1)+"/"+std::to_string(atomics.size());
#ifdef DFF_CAPTURE_EMBEDDED
    text+="~n~RemixCore settings > DFF Capture";
#else
    text+="~n~"+keyName(toggleKey)+" Stop | "+keyName(pauseKey)+" Pause/Resume | "+keyName(nextKey)+" Next"; if(paused) text+=" | PAUSED";
#endif
    auto saved=CFont::Details;
    CFont::SetFontStyle(FONT_STANDARD); CFont::SetScale(0.42f,0.8f); CFont::SetColor(CRGBA(255,255,255,255));
    CFont::SetCentreOn(); CFont::SetCentreSize((float)RsGlobal.maximumWidth-30); CFont::SetBackgroundOff();
    CFont::SetDropShadowPosition(1); CFont::SetDropColor(CRGBA(0,0,0,255));
    CFont::PrintString(RsGlobal.maximumWidth*0.5f,RsGlobal.maximumHeight-76.0f,text.c_str()); CFont::Details=saved;
  }
  static std::string keyName(int key) {
    if(key==VK_OEM_4) return "[";
    if(key==VK_OEM_6) return "]";
    if(key==VK_OEM_5) return "\\";
    if(key>=VK_NUMPAD0 && key<=VK_NUMPAD9) return "Num"+std::to_string(key-VK_NUMPAD0);
    if(key>=VK_F1 && key<=VK_F24) return "F"+std::to_string(key-VK_F1+1);
    return "Key "+std::to_string(key);
  }
  static std::string textureTxd(RwTexture* texture) {
    auto pool=CTxdStore::ms_pTxdPool;
    if(texture && texture->dict && pool) for(int i=0;i<pool->m_nSize;++i) {
      auto t=pool->GetAt(i); if(t && t->m_pRwDictionary==texture->dict) { auto name=bounded(reinterpret_cast<const char*>(CTxdStore::GetTxdName(i)),20);return name.empty()?"":name+".txd"; }
    }
    return "";
  }
#ifdef DFF_CAPTURE_EMBEDDED
  void serviceModule();
  void publishModule();
#endif
};
Capture capture;
Capture& Capture::instance(){return capture;}
#ifdef DFF_CAPTURE_EMBEDDED
struct LookupResult { bool valid=false; int id=-1; std::string name,error; };
LookupResult resolveModel(CBaseModelInfo** table,int count,const LookupRequest& request) {
  LookupResult result;
  int found=request.id;
  if(request.byName) {
    const auto name=dff_selection::normalizedName(request.name);
    if(!dff_selection::validName(name)) {
      result.error="Enter a registered DFF name (1-21 characters), without a directory path.";return result;
    }
    found=-1;
    for(int index=0;index<count;++index) {
      auto model=table[index];
      if(!readable(model,sizeof(CBaseModelInfo)) || model->m_nType==MODEL_INFO_NONE)continue;
      if(dff_selection::normalizedName(bounded(model->m_szName,21))!=name)continue;
      if(found>=0) {result.error="This DFF name matches more than one model ID. Select an ID instead.";return result;}
      found=index;
    }
    if(found<0) {result.error="No registered model matches this DFF name.";return result;}
  }
  if(found<0 || found>=count) {result.error="Model ID is outside the registered model-table range.";return result;}
  auto model=table[found];
  if(!readable(model,sizeof(CBaseModelInfo)) || model->m_nType==MODEL_INFO_NONE) {
    result.error="No model is registered at this ID.";return result;
  }
  result.id=found;result.name=bounded(model->m_szName,21);
  if(!supported(model,false)) {
    result.error="This model type has no supported DFF capture path.";return result;
  }
  if(result.name.empty()) {result.error="The registered model has no DFF name.";return result;}
  result.valid=true;return result;
}
void Capture::serviceModule() {
  auto& controls=moduleControls();
  std::optional<LookupRequest> lookup;
  std::optional<vc_dff_capture::Request> request;
  bool stopRequested=false;
  {
    std::lock_guard<std::mutex> lock(controls.mutex);
    lookup=std::move(controls.lookup);controls.lookup.reset();
    request=std::move(controls.start);controls.start.reset();
    stopRequested=controls.stop;controls.stop=false;
  }
  if(stopRequested) {request.reset();if(running)stop("stopped_by_user");else feedback="Capture request cancelled.";}
  CBaseModelInfo** table=nullptr;int tableCount=0;
  const bool available=modelTable(&table,&tableCount);
  if(lookup) {
    LookupResult result;
    if(available)result=resolveModel(table,tableCount,*lookup);
    else result.error="The game model table is not ready. Load a game and edit the selection again.";
    std::lock_guard<std::mutex> lock(controls.mutex);
    controls.view.lookupSerial=lookup->serial;
    controls.view.lookupValid=result.valid;
    controls.view.lookupId=result.id;
    controls.view.lookupName=result.name;
    controls.view.lookupError=result.error;
  }
  if(!request)return;
  if(running) {feedback="A capture is already running.";return;}
  if(!available || !FindPlayerPed()) {feedback="Load a game before starting capture.";return;}
  if(request->mode==vc_dff_capture::Mode::Single) {
    auto result=resolveModel(table,tableCount,{0,false,request->modelId,{}});
    if(!result.valid) {feedback=result.error;return;}
    const auto requestedName=dff_selection::normalizedName(request->modelName);
    if(!dff_selection::validName(requestedName) || requestedName!=dff_selection::normalizedName(result.name)) {
      feedback="The model ID and DFF name no longer match. Edit the selection and try again.";return;
    }
    start(result.id,result.id);
  } else if(request->mode==vc_dff_capture::Mode::Range) {
    if(!dff_selection::validRange(request->firstId,request->lastId,tableCount)) {
      feedback="Invalid range. Use 0 <= Start ID <= End ID < the model-table limit.";return;
    }
    bool any=false;
    for(int index=request->firstId;index<=request->lastId;++index)
      if(supported(table[index],false)) {any=true;break;}
    if(!any) {feedback="The selected range contains no supported registered models.";return;}
    start(request->firstId,request->lastId);
  } else feedback="Unknown capture selection mode.";
}
void Capture::publishModule() {
  auto& controls=moduleControls();
  CBaseModelInfo** table=nullptr;int tableCount=0;
  const bool available=modelTable(&table,&tableCount);
  std::lock_guard<std::mutex> lock(controls.mutex);
  auto& view=controls.view;
  view.ready=view.installed && available && FindPlayerPed()!=nullptr;
  view.modelCount=available?tableCount:0;
  view.running=running;view.queued=controls.start.has_value();
  view.observerAvailable=observer!=nullptr;
  view.currentId=running?id:-1;
  view.meshIndex=running&&!atomics.empty()?meshIndex+1:0;
  view.meshCount=running?int(atomics.size()):0;
  view.currentName=models.count(id)?models.at(id).name:"";
  view.modelsInSession=unsigned(models.size());view.drawCalls=unsigned(tokens.size());view.observedHashes=hashRecords;
  view.stableSkinHashes=skinHashRecords;
  view.status=feedback;
  const auto path=folder.u8string();view.outputDirectory.assign(path.begin(),path.end());
}
#endif
}

#ifdef DFF_CAPTURE_EMBEDDED
namespace vc_dff_capture {
void install() {
  auto& engine=Capture::instance();
  std::lock_guard<std::recursive_mutex> guard(engine.engineMutex);
  if(engine.callbacksInstalled)return;
  if(GetModuleHandleW(L"DffCapture.asi")) {
    auto& controls=moduleControls();std::lock_guard<std::mutex> lock(controls.mutex);
    controls.view.status="The standalone DffCapture.asi is still loaded. Use only the integrated capture module.";
    return;
  }
  engine.installCallbacks();
  {
    auto& controls=moduleControls();std::lock_guard<std::mutex> lock(controls.mutex);
    controls.view.installed=true;
  }
  engine.publishModule();
}
Snapshot snapshot() {
  auto& controls=moduleControls();std::lock_guard<std::mutex> lock(controls.mutex);return controls.view;
}
std::uint64_t lookupById(int id) {
  auto& controls=moduleControls();std::lock_guard<std::mutex> lock(controls.mutex);
  const auto serial=++controls.serial;controls.lookup=LookupRequest{serial,false,id,{}};return serial;
}
std::uint64_t lookupByName(const std::string& name) {
  auto& controls=moduleControls();std::lock_guard<std::mutex> lock(controls.mutex);
  const auto serial=++controls.serial;controls.lookup=LookupRequest{serial,true,-1,name};return serial;
}
bool requestStart(const Request& request) {
  auto& controls=moduleControls();std::lock_guard<std::mutex> lock(controls.mutex);
  if(!controls.view.installed || !controls.view.ready || controls.view.running || controls.view.queued) return false;
  controls.start=request;controls.view.queued=true;controls.view.status="Capture queued for the next game update.";return true;
}
void requestStop() {
  auto& controls=moduleControls();std::lock_guard<std::mutex> lock(controls.mutex);controls.stop=true;
}
} // namespace vc_dff_capture
#endif
