#define NOMINMAX
#include "TextureHashModule.h"
#include "../../include/texturehash/texture_hash_policy.h"
#include "plugin.h"
#include "CTxdStore.h"
#include "CStreaming.h"
#include <remixapi/bridge_remix_api.h>
#include <windows.h>
#include <d3d9.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <share.h>
#include <string>
#include <unordered_set>

namespace texturehash {
namespace {
using namespace texturehash_detail;
constexpr unsigned MaxJobs=2048, MaxDictionaryTextures=16384, QueriesPerTick=4;
constexpr std::uint64_t RetryMs=100, HashTimeoutMs=10000, LoadTimeoutMs=30000;
// VC 1.0 native D3D texture pool (CTexturePool). The reuse return hands an existing
// managed D3D texture to a new raster; the paired Runtime must drop the old hash.
constexpr unsigned NativeTexturePoolEntry=0x627840;
constexpr unsigned NativeTexturePoolReuseReturn=0x62798d;
std::uintptr_t nativeTexturePoolEpilog=0x627992;
// Marker accepted by the paired Runtime's D3D9Texture2D::AddDirtyRect.
constexpr RECT PoolOwnershipMarker{-548430928,-271247816,-548430928,-271247816};
struct PoolView { TxdDef* objects=nullptr; tPoolObjectFlags* flags=nullptr; int size=0; };
struct SlotView { RwTexDictionary* dictionary=nullptr; unsigned short refs=0; unsigned char generation=0; char name[21]{}; };
struct TextureView {
  RwTexture* texture=nullptr; RwRaster* raster=nullptr; RwTexDictionary* dictionary=nullptr;
  IUnknown* resource=nullptr; int width=0,height=0; char name[33]{},mask[33]{};
};
struct Job {
  TextureView identity;
  std::uint64_t due=0,deadline=0;
};
using CreateTexture=RwTexture*(__cdecl*)(RwRaster*);
using AddTexture=RwTexture*(__cdecl*)(RwTexDictionary*,RwTexture*);
CreateTexture originalCreate=nullptr;
AddTexture originalAdd=nullptr;
std::recursive_mutex mutex;
std::atomic<bool> captureEnabled{false};
Snapshot state;
bool registered=false,installAttempted=false,supportedGame=false;
remixapi_Interface api{};
std::uint64_t nextApiRetry=0;
BoundedQueue<Job,MaxJobs> automatic,manual;
std::unordered_set<RwTexture*> automaticQueued;
int seedSlot=-1,manualSlot=-1;
int requestedModel=-1;
RwTexDictionary* seedDictionary=nullptr;
RwTexDictionary* manualDictionary=nullptr;
RwLLLink* seedLink=nullptr;
unsigned seedWalked=0,manualWalked=0;
SlotView heldSlot;
bool ownsRef=false,manualEnumerated=false;
RwLLLink* manualLink=nullptr;
std::uint64_t manualDeadline=0;
std::uint64_t nextLoadRequest=0;
FILE* output=nullptr;
std::filesystem::path logPath;
std::unordered_set<std::uint64_t> knownHashes;
bool historyLoaded=false;

// These small SEH helpers own no C++ objects. Work is done on the game thread;
// queue entries never retain a texture, COM resource, or dictionary reference.
bool readPool(PoolView* out) {
  __try {
    auto* p=CTxdStore::ms_pTxdPool;
    if(!p || !p->m_pObjects || !p->m_byteMap || p->m_nSize<=0 || p->m_nSize>65536)return false;
    *out={p->m_pObjects,p->m_byteMap,p->m_nSize};return true;
  } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool readSlot(const PoolView& pool,int slot,SlotView* out) {
  __try {
    if(slot<0 || slot>=pool.size || pool.flags[slot].bEmpty)return false;
    const auto& source=pool.objects[slot];
    out->dictionary=source.m_pRwDictionary;out->refs=source.m_nRefCount;
    out->generation=pool.flags[slot].IntValue();
    std::memcpy(out->name,source.m_szName,20);out->name[20]=0;return true;
  } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool readTexture(RwTexture* texture,TextureView* out) {
  __try {
    if(!texture || texture->refCount<=0 || !texture->raster)return false;
    auto* raster=texture->raster;
    const int offset=*reinterpret_cast<const int*>(0xA0D8B0);
    if(offset<int(sizeof(RwRaster)) || offset>4096 || raster->width<1 || raster->height<1)return false;
    out->texture=texture;out->raster=raster;out->dictionary=texture->dict;
    out->resource=*reinterpret_cast<IUnknown**>(reinterpret_cast<unsigned char*>(raster)+offset);
    out->width=raster->width;out->height=raster->height;
    std::memcpy(out->name,texture->name,32);out->name[32]=0;
    std::memcpy(out->mask,texture->mask,32);out->mask[32]=0;
    return true;
  } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool nextTexture(RwTexDictionary* dictionary,RwLLLink** cursor,RwTexture** texture,bool* done) {
  __try {
    if(!dictionary || dictionary->object.type!=rwTEXDICTIONARY)return false;
    auto* sentinel=&dictionary->texturesInDict.link;
    if(!*cursor)*cursor=sentinel->next;
    if(*cursor==sentinel) {*done=true;return true;}
    if(!*cursor || (*cursor)->next==*cursor)return false;
    *texture=reinterpret_cast<RwTexture*>(reinterpret_cast<unsigned char*>(*cursor)-offsetof(RwTexture,lInDictionary));
    *cursor=(*cursor)->next;return true;
  } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool queryHash(const TextureView& texture,std::uint64_t* hash,int* result) {
  IDirect3DTexture9* tex9=nullptr;
  bool success=false;
  __try {
    __try {
      if(texture.resource && SUCCEEDED(texture.resource->QueryInterface(__uuidof(IDirect3DTexture9),reinterpret_cast<void**>(&tex9))) && tex9) {
        *result=int(api.dxvk_GetTextureHash(tex9,hash));
        success=*result==REMIXAPI_ERROR_CODE_SUCCESS && *hash!=0;
      }
    } __finally { if(tex9)tex9->Release(); }
  } __except(EXCEPTION_EXECUTE_HANDLER) { *result=-2; }
  return success;
}
bool sameHeldSlot(SlotView* current) {
  PoolView pool;
  return readPool(&pool) && readSlot(pool,manualSlot,current) && current->generation==heldSlot.generation &&
    std::memcmp(current->name,heldSlot.name,20)==0;
}
void releaseReference() {
  if(!ownsRef)return;
  SlotView current;
  if(sameHeldSlot(&current) && current.refs)CTxdStore::RemoveRefWithoutDelete(manualSlot);
  // No RemoveModel/RemoveTxd/flags edits: release only this request's reference.
  ownsRef=false;
}
void finish(RequestState result) {
  manual.clear();releaseReference();manualSlot=-1;manualLink=nullptr;
  manualDictionary=nullptr;
  requestedModel=-1;
  state.busy=false;state.requestState=result;
}
std::string csv(const char* text) {
  std::string out="\"";
  for(;*text;++text) {
    if(*text=='"')out+='"';
    out+=static_cast<unsigned char>(*text)<32?' ':*text;
  }
  out+='"';return out;
}
bool readHashHistory(const std::filesystem::path& path,bool legacy) {
  std::error_code error;
  if(!std::filesystem::exists(path,error))return !error;
  std::ifstream input(path,std::ios::binary);
  if(!input)return false;
  std::string line;
  while(std::getline(input,line)) {
    const auto hash=recordedHash(line,legacy);
    if(hash)knownHashes.insert(hash);
  }
  return input.eof() && !input.bad();
}
bool loadHistory() {
  if(historyLoaded)return true;
  wchar_t exe[32768]{};
  const DWORD length=GetModuleFileNameW(nullptr,exe,32768);
  if(!length || length>=32768)return false;
  const auto root=std::filesystem::path(exe).parent_path();
  logPath=root/L"logs"/L"TextureHashVC.csv";
  knownHashes.clear();
  // The retired recorder put its map in the launch directory.
  for(const auto* relative:{L"texture_map.txt",L"backup/texture_map.txt",L"data/texture_map.txt",
                            L"txd/texture_map.txt",L"mvl/scripts/texture_map.txt"})
    if(!readHashHistory(root/relative,true))return false;
  historyLoaded=readHashHistory(logPath.parent_path()/L"TextureHashVC.previous.csv",false) &&
    readHashHistory(logPath,false);
  return historyLoaded;
}
bool openLog() {
  if(output)return true;
  std::error_code error;
  std::filesystem::create_directories(logPath.parent_path(),error);
  if(error)return false;
  output=_wfsopen(logPath.c_str(),L"a+b",_SH_DENYWR);
  if(!output)return false;
  // Recheck the live file while other writers are excluded. A prior instance
  // may have appended to it since the initial history read.
  const auto size=std::filesystem::file_size(logPath,error);
  bool okay=!error && readHashHistory(logPath,false);
  if(okay && size==0) {
    const char* header="local_time,mode,request,txd,texture,mask,hash,width,height,status,api_result\n";
    const auto length=std::strlen(header);
    okay=std::fwrite(header,1,length,output)==length && std::fflush(output)==0;
  } else if(okay) {
    // Isolate a partial final record left by an interrupted append.
    okay=_fseeki64(output,-1,SEEK_END)==0;
    if(okay) {
      const int last=std::fgetc(output);
      okay=last!=EOF && _fseeki64(output,0,SEEK_END)==0 &&
        (last=='\n' || (std::fputc('\n',output)!=EOF && std::fflush(output)==0));
    }
  }
  if(!okay){std::fclose(output);output=nullptr;}
  return okay;
}
std::string dictionaryName(RwTexDictionary* dictionary);
enum class RecordResult { Written, Known, Error };
RecordResult recordHash(const TextureView& texture,std::uint64_t hash,bool explicitRequest) {
  if(!loadHistory())return RecordResult::Error;
  if(knownHashes.count(hash))return RecordResult::Known;
  if(!openLog())return RecordResult::Error;
  if(knownHashes.count(hash))return RecordResult::Known;
  const auto txd=explicitRequest?std::string(state.txd):dictionaryName(texture.dictionary);
  SYSTEMTIME time{};GetLocalTime(&time);
  char prefix[128]{},suffix[160]{},hex[17]{};
  std::snprintf(hex,sizeof(hex),"%016llX",static_cast<unsigned long long>(hash));
  std::snprintf(prefix,sizeof(prefix),"%04u-%02u-%02u %02u:%02u:%02u.%03u,%s,%llu,",
    time.wYear,time.wMonth,time.wDay,time.wHour,time.wMinute,time.wSecond,time.wMilliseconds,
    explicitRequest?"txd":"realtime",static_cast<unsigned long long>(explicitRequest?state.requestId:0));
  std::snprintf(suffix,sizeof(suffix),",%s,%d,%d,ok,0\n",hex,texture.width,texture.height);
  const auto row=std::string(prefix)+csv(txd.c_str())+","+csv(texture.name)+","+csv(texture.mask)+suffix;
  const bool okay=std::fwrite(row.data(),1,row.size(),output)==row.size() && std::fflush(output)==0;
  if(!okay) {
    std::fclose(output);output=nullptr;
    return RecordResult::Error;
  }
  knownHashes.insert(hash);
  return RecordResult::Written;
}
std::string dictionaryName(RwTexDictionary* dictionary) {
  if(!dictionary)return "unassigned";
  PoolView pool;if(!readPool(&pool))return "unassigned";
  // Only for a newly observed texture, never a recurring whole-world hash scan.
  for(int i=0;i<pool.size;++i){SlotView slot;if(readSlot(pool,i,&slot) && slot.dictionary==dictionary)return slot.name;}
  return "unassigned";
}
void enqueueAutomatic(RwTexture* texture) {
  if(!captureEnabled.load())return;
  std::lock_guard<std::recursive_mutex> guard(mutex);
  if(!captureEnabled.load() || automaticQueued.count(texture))return;
  Job job;job.identity.texture=texture;
  // Creation can precede naming/dictionary insertion. Capture what exists now;
  // the game-thread consumer rechecks identity and queries the current resource.
  readTexture(texture,&job.identity);
  const auto now=GetTickCount64();job.due=now+RetryMs;job.deadline=now+HashTimeoutMs;
  if(automatic.push(job))automaticQueued.insert(texture);else ++state.realtimeDropped;
}
RwTexture* __cdecl created(RwRaster* raster) {
  auto* texture=originalCreate(raster);if(texture)enqueueAutomatic(texture);return texture;
}
RwTexture* __cdecl added(RwTexDictionary* dictionary,RwTexture* texture) {
  auto* result=originalAdd(dictionary,texture);if(result)enqueueAutomatic(result);return result;
}
void __cdecl notifyTexturePoolReuse(IUnknown* nativeTexture) {
  IDirect3DTexture9* texture=nullptr;
  __try {
    __try {
      if(nativeTexture && SUCCEEDED(nativeTexture->QueryInterface(__uuidof(IDirect3DTexture9),
          reinterpret_cast<void**>(&texture))) && texture)texture->AddDirtyRect(&PoolOwnershipMarker);
    } __finally { if(texture)texture->Release(); }
  } __except(EXCEPTION_EXECUTE_HANDLER) {
    // Let the original pool acquisition finish if the transport is unavailable.
  }
}
__declspec(naked) void texturePoolReuseReturn() {
  __asm {
    pushfd
    pushad
    push dword ptr [eax]
    call notifyTexturePoolReuse
    add esp, 4
    popad
    popfd
    xor eax, eax
    add esp, 30h
    jmp dword ptr [nativeTexturePoolEpilog]
  }
}
bool matchNativeTexturePool() {
  // Exact VC 1.0 image. The common epilogue is reached only after a pooled object was
  // returned; fresh creations take the adjacent path at 0x627997.
  constexpr unsigned char entry[]={0x53,0x56,0x57,0x55,0x83,0xec,0x30,0x8b,0x44,0x24,0x44};
  constexpr unsigned char returned[]={0x8b,0x44,0x24,0x54,0x83,0x38,0x00,0x74,0x0a,0x31,0xc0,
    0x83,0xc4,0x30,0x5d,0x5f,0x5e,0x5b,0xc3};
  __try {
    return !std::memcmp(reinterpret_cast<const void*>(NativeTexturePoolEntry),entry,sizeof(entry)) &&
      !std::memcmp(reinterpret_cast<const void*>(NativeTexturePoolReuseReturn-9),returned,sizeof(returned));
  } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void installTexturePoolOwnership() {
  static bool installed=false;
  if(installed || plugin::GetGameVersion()!=GAME_10EN || !matchNativeTexturePool())return;
  FILETIME creation{},exit{},kernel{},user{};
  if(!GetProcessTimes(GetCurrentProcess(),&creation,&exit,&kernel,&user))return;
  wchar_t name[96]{};
  if(std::swprintf(name,96,L"Local\\RemixVCTexturePoolV1_%lu_%08lx%08lx",
      GetCurrentProcessId(),creation.dwHighDateTime,creation.dwLowDateTime)<0)return;
  // Only patch when the paired Runtime has published the capability.
  const HANDLE ready=OpenEventW(SYNCHRONIZE,FALSE,name);
  if(!ready)return;
  const bool supported=WaitForSingleObject(ready,0)==WAIT_OBJECT_0;
  CloseHandle(ready);
  if(!supported)return;
  plugin::patch::RedirectJump(NativeTexturePoolReuseReturn,texturePoolReuseReturn);
  installed=true;
}
void install() {
  std::lock_guard<std::recursive_mutex> guard(mutex);
  installTexturePoolOwnership();
  if(installAttempted)return;installAttempted=true;
  if(plugin::GetGameVersion()!=GAME_10EN)return;
  supportedGame=true;
  auto module=GetModuleHandleW(L"MinHook.x86.dll");if(!module)module=LoadLibraryW(L"MinHook.x86.dll");
  if(!module)return;
  const auto init=reinterpret_cast<int(WINAPI*)()>(GetProcAddress(module,"MH_Initialize"));
  const auto create=reinterpret_cast<int(WINAPI*)(void*,void*,void**)>(GetProcAddress(module,"MH_CreateHook"));
  const auto enable=reinterpret_cast<int(WINAPI*)(void*)>(GetProcAddress(module,"MH_EnableHook"));
  const auto disable=reinterpret_cast<int(WINAPI*)(void*)>(GetProcAddress(module,"MH_DisableHook"));
  const auto remove=reinterpret_cast<int(WINAPI*)(void*)>(GetProcAddress(module,"MH_RemoveHook"));
  if(!init || !create || !enable || !disable || !remove)return;
  const int initialized=init();if(initialized!=0 && initialized!=1)return;
  // Addresses are the VC 1.0 SDK RenderWare.cpp entries. Never enable all hooks.
  auto* createAt=reinterpret_cast<void*>(0x64DE60);auto* addAt=reinterpret_cast<void*>(0x64E020);
  if(create(createAt,reinterpret_cast<void*>(&created),reinterpret_cast<void**>(&originalCreate)))return;
  if(create(addAt,reinterpret_cast<void*>(&added),reinterpret_cast<void**>(&originalAdd))) {remove(createAt);return;}
  if(enable(createAt) || enable(addAt)) {disable(createAt);disable(addAt);remove(createAt);remove(addAt);return;}
  state.hooksReady=true;
}
bool ensureApi(std::uint64_t now) {
  if(state.apiReady)return true;
  if(now<nextApiRetry)return false;
  nextApiRetry=now+1000;api={};
  state.apiReady=remixapi::bridge_initRemixApi(&api)==REMIXAPI_ERROR_CODE_SUCCESS && api.dxvk_GetTextureHash;
  return state.apiReady;
}

// Populated from verified live VC/limit-adjuster operands below. Returning false
// leaves the explicit request visible as unsupported, never guesses a TXD base.
bool streamingModel(const PoolView& pool,int slot,int* model,bool* layoutKnown) {
  __try {
    // FLA VC 1.0 FileIDlimit.cpp patches these three operands to GetBaseID(TXD),
    // and the three limits below to GetFileIDlimit(TXD). Refuse patched control
    // flow we do not understand rather than applying vanilla file-ID constants.
    const unsigned char compareStack[]={0x81,0x3c,0x24},compareEcx[]={0x81,0xf9},leaEax[]={0x8d,0x83};
    if(std::memcmp(reinterpret_cast<void*>(0x40B815),compareStack,3) ||
       std::memcmp(reinterpret_cast<void*>(0x40E37C),compareEcx,2) ||
       std::memcmp(reinterpret_cast<void*>(0x580A45),leaEax,2) ||
       *reinterpret_cast<const unsigned char*>(0x40B6E2)!=0xbb)return false;
    const int baseA=*reinterpret_cast<const int*>(0x40B818);
    const int baseB=*reinterpret_cast<const int*>(0x40E37E);
    const int baseC=*reinterpret_cast<const int*>(0x580A47);
    const int limitA=*reinterpret_cast<const int*>(0x41065F);
    const int limitB=*reinterpret_cast<const int*>(0x580FD6);
    const int limitC=*reinterpret_cast<const int*>(0x58102D);
    if(limitA<=0 || limitA>65536 || limitA!=limitB || limitA!=limitC || pool.size>limitA ||
       baseA<=0 || baseA>1000000-limitA ||
       !validStreamingRange(baseA,baseB,baseC,baseA+limitA,slot,pool.size))return false;
    auto* info=*reinterpret_cast<CStreamingInfo**>(0x40B6E3);
    if(!info)return false;
    const int id=baseA+slot;
    const auto& entry=info[id];
    if(entry.m_nLoadState>LOADSTATE_Finishing)return false;
    *layoutKnown=true;
    if(entry.m_nCdSize==0)return false;
    *model=id;return true;
  } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int streamingState(int model) {
  __try {
    auto* info=*reinterpret_cast<CStreamingInfo**>(0x40B6E3);
    return info && model>=0 && model<1000000 ? int(info[model].m_nLoadState) : -1;
  } __except(EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

void beginRequest(std::uint64_t now) {
  PoolView pool;if(!readPool(&pool)){finish(RequestState::UnsupportedLayout);return;}
  for(int i=0;i<pool.size;++i) {
    SlotView slot;if(!readSlot(pool,i,&slot) || normalizeTxd(slot.name)!=state.txd)continue;
    manualSlot=i;heldSlot=slot;
    if(slot.refs==0xffff){finish(RequestState::UnsupportedLayout);return;}
    int model=-1;
    bool layoutKnown=false;
    const bool streamable=streamingModel(pool,i,&model,&layoutKnown);
    if(!slot.dictionary && !streamable){
      finish(layoutKnown?RequestState::NotStreamable:RequestState::UnsupportedLayout);return;
    }
    // A dictionary already loaded directly from a file need not have a loaded
    // streaming entry. If the game is currently streaming it, wait for finish.
    if(slot.dictionary && (!streamable || streamingState(model)<=LOADSTATE_LOADED))model=-1;
    CTxdStore::AddRef(i);
    ownsRef=true;
    SlotView after;
    const bool same=sameHeldSlot(&after);
    if(!same || after.refs!=slot.refs+1) {
      // Failed validation must also unwind a successful AddRef. The release
      // rechecks slot identity; never decrement a replacement slot. If a same-
      // slot read proves no increment occurred, no loan can safely be claimed.
      if(same && after.refs<=slot.refs)ownsRef=false;
      finish(RequestState::UnsupportedLayout);return;
    }
    requestedModel=model;nextLoadRequest=now+1000;
    manualDeadline=now+LoadTimeoutMs;manualEnumerated=false;manualWalked=0;manualLink=nullptr;manualDictionary=nullptr;
    state.requestState=slot.dictionary && model<0?RequestState::Recording:RequestState::Loading;
    if(!slot.dictionary)CStreaming::RequestModel(model,0);
    return;
  }
  finish(RequestState::NotFound);
}
void advanceManual(std::uint64_t now) {
  if(!state.busy)return;
  if(state.requestState==RequestState::Queued)beginRequest(now);
  if(!state.busy)return;
  SlotView slot;
  if(!sameHeldSlot(&slot)){finish(RequestState::UnsupportedLayout);return;}
  // StartLoadTxd may publish a dictionary before FinishLoadTxd fills it. For
  // our asynchronous request, require the streaming completion state as well.
  if(!slot.dictionary || (requestedModel>=0 && streamingState(requestedModel)!=LOADSTATE_LOADED)) {
    if(now>=manualDeadline)finish(RequestState::TimedOut);
    else if(requestedModel>=0 && now>=nextLoadRequest) {
      // The game may defer/drop a normal-priority request. Retry only this ID,
      // without pinning flags or draining anyone else's streaming requests.
      CStreaming::RequestModel(requestedModel,0);nextLoadRequest=now+1000;
    }
    return;
  }
  if(manualDictionary && manualDictionary!=slot.dictionary){++state.unavailable;finish(RequestState::Partial);return;}
  manualDictionary=slot.dictionary;
  if(state.requestState==RequestState::Loading)state.requestState=RequestState::Recording;
  if(!manualEnumerated) {
    for(unsigned count=0;count<QueriesPerTick && !manualEnumerated;++count) {
      RwTexture* texture=nullptr;bool done=false;
      if(!nextTexture(slot.dictionary,&manualLink,&texture,&done)) {
        ++state.unavailable;manualEnumerated=true;break;
      }
      if(done){manualEnumerated=true;break;}
      if(++manualWalked>MaxDictionaryTextures){++state.unavailable;manualEnumerated=true;break;}
      ++state.found;
      Job job;job.identity.texture=texture;
      if(!readTexture(texture,&job.identity) || job.identity.dictionary!=slot.dictionary){++state.unavailable;continue;}
      job.due=now;job.deadline=now+HashTimeoutMs;
      if(!manual.push(job))++state.unavailable;
    }
  }
  if(manualEnumerated && manual.empty())finish(state.ioError?RequestState::IoError:state.unavailable?RequestState::Partial:RequestState::Complete);
}
void seedLoaded() {
  if(seedSlot<0 || !captureEnabled.load() || automatic.size()>MaxJobs-32)return;
  PoolView pool;if(!readPool(&pool))return;
  unsigned yielded=0;
  for(unsigned steps=0;steps<16 && seedSlot<pool.size && yielded<QueriesPerTick;++steps) {
    SlotView slot;
    if(!readSlot(pool,seedSlot,&slot) || !slot.dictionary) {++seedSlot;seedDictionary=nullptr;seedLink=nullptr;continue;}
    if(seedDictionary!=slot.dictionary){seedDictionary=slot.dictionary;seedLink=nullptr;seedWalked=0;}
    RwTexture* texture=nullptr;bool done=false;
    if(!nextTexture(seedDictionary,&seedLink,&texture,&done) || done || ++seedWalked>MaxDictionaryTextures) {
      ++seedSlot;seedDictionary=nullptr;seedLink=nullptr;continue;
    }
    TextureView view;
    if(readTexture(texture,&view) && view.dictionary==seedDictionary)enqueueAutomatic(texture);
    ++yielded;
  }
  if(seedSlot>=pool.size)seedSlot=-1;
}
bool processOne(bool explicitRequest,std::uint64_t now) {
  auto& queue=explicitRequest?manual:automatic;
  Job job;if(!queue.pop(job))return false;
  if(!explicitRequest)automaticQueued.erase(job.identity.texture);
  auto retry=[&] {
    if(queue.push(job) && !explicitRequest)automaticQueued.insert(job.identity.texture);
  };
  if(now<job.due){retry();return false;}
  TextureView current;
  const bool valid=readTexture(job.identity.texture,&current) &&
    (!job.identity.raster || current.raster==job.identity.raster) &&
    (!job.identity.name[0] || std::strcmp(current.name,job.identity.name)==0) &&
    (!explicitRequest || current.dictionary==manualDictionary);
  if(!valid) {
    if(explicitRequest)++state.unavailable;else ++state.realtimeDropped;
    return false;
  }
  std::uint64_t hash=0;int result=-1;
  const bool ready=ensureApi(now);
  const bool okay=ready && queryHash(current,&hash,&result);
  if(!okay && now<job.deadline){job.due=now+RetryMs;retry();return ready;}
  if(!okay) {
    if(explicitRequest)++state.unavailable;else ++state.realtimeDropped;
    return ready;
  }
  const auto recorded=recordHash(current,hash,explicitRequest);
  if(recorded==RecordResult::Error) {
    state.ioError=true;
    if(explicitRequest){++state.unavailable;finish(RequestState::IoError);}
    else {++state.realtimeDropped;captureEnabled=false;automatic.clear();automaticQueued.clear();seedSlot=-1;}
  } else if(recorded==RecordResult::Known) {
    if(explicitRequest)++state.known;else ++state.realtimeKnown;
  } else {
    if(explicitRequest)++state.written;else ++state.realtimeWritten;
  }
  return ready;
}
void tick() {
  std::lock_guard<std::recursive_mutex> guard(mutex);
  if(!state.busy && !captureEnabled.load())return;
  const auto now=GetTickCount64();
  advanceManual(now);seedLoaded();
  // Four runtime queries maximum; bounded queue inspections also prevent a
  // pending API from becoming a busy loop. All COM access stays on this thread.
  unsigned queried=0;
  for(unsigned steps=0;steps<QueriesPerTick*2 && queried<QueriesPerTick;++steps) {
    const bool useManual=state.busy && !manual.empty() && (steps%2==0 || automatic.empty());
    if(manual.empty() && automatic.empty())break;
    if(processOne(useManual,now))++queried;
    if(GetTickCount64()-now>=3)break;
  }
  if(state.busy && manualEnumerated && manual.empty())
    finish(state.ioError?RequestState::IoError:state.unavailable?RequestState::Partial:RequestState::Complete);
}
void resetResources() {
  std::lock_guard<std::recursive_mutex> guard(mutex);
  if(state.busy)finish(RequestState::Partial);
  automatic.clear();automaticQueued.clear();seedDictionary=nullptr;seedLink=nullptr;
  seedSlot=captureEnabled.load()?0:-1;state.apiReady=false;api={};nextApiRetry=0;
  if(output){std::fclose(output);output=nullptr;}
}
} // namespace
void registerEvents() {
  if(registered)return;registered=true;
  plugin::Events::initRwEvent += []{installTexturePoolOwnership();};
  plugin::Events::initGameEvent += []{install();};
  plugin::Events::gameProcessEvent.after += []{tick();};
  plugin::Events::restartGameEvent.before += []{resetResources();};
  plugin::Events::shutdownRwEvent.before += []{resetResources();};
  plugin::Events::d3dLostEvent.before += []{resetResources();};
}
void setRealtime(bool enabled) {
  std::lock_guard<std::recursive_mutex> guard(mutex);
  if(enabled && !state.hooksReady)return;
  if(enabled && captureEnabled.load())return;
  captureEnabled=enabled;automatic.clear();automaticQueued.clear();
  seedSlot=enabled?0:-1;seedDictionary=nullptr;seedLink=nullptr;state.ioError=false;
}
bool realtime() { return captureEnabled.load(); }
bool requestTxd(const char* name) {
  std::lock_guard<std::recursive_mutex> guard(mutex);
  if(state.busy)return false;
  if(!supportedGame){state.requestState=RequestState::UnsupportedLayout;return false;}
  const auto normalized=normalizeTxd(name);
  if(normalized.empty()){state.requestState=RequestState::InvalidName;return false;}
  state.found=state.written=state.known=state.unavailable=0;state.ioError=false;
  std::memset(state.txd,0,sizeof(state.txd));std::memcpy(state.txd,normalized.data(),normalized.size());
  ++state.requestId;state.busy=true;state.requestState=RequestState::Queued;return true;
}
Snapshot snapshot() {
  std::lock_guard<std::recursive_mutex> guard(mutex);
  auto result=state;result.realtime=captureEnabled.load();result.pending=unsigned(automatic.size()+manual.size());return result;
}
} // namespace texturehash
