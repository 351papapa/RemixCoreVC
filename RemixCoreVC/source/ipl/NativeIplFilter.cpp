#include "NativeIplFilter.h"
#include "NativeIplLive.h"
#include "NativeIplPatch.h"
#include "NoIplCatalog.h"
#include "NoIplConfig.h"
#include "ModuleLogSwitch.h"
#include <bcrypt.h>
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#pragma comment(lib, "bcrypt.lib")

namespace nativeipl {
namespace {
using SceneLoader=void(__cdecl*)(const char*);
using InstanceLoader=int(__cdecl*)(const char*);
using WorldAdd=void(__cdecl*)(void*);
SceneLoader originalScene=nullptr;
InstanceLoader originalInstance=nullptr;
WorldAdd nextWorldAdd=reinterpret_cast<WorldAdd>(0x4DB3F0);
noipl::Policy policy;
std::filesystem::path root;
std::string rootUtf8;
bool attempted=false, active=false;
std::string state="Not initialized";
std::mutex stateMutex, logMutex;
std::atomic<uint64_t> generation{0};
struct Scene {
    Scene* parent=nullptr;
    std::string key;
    uint64_t generation=0, ordinal=0, added=0, blocked=0, skippedDummy=0;
    bool identified=false, deny=false;
};
struct Placement { Placement* parent=nullptr; Scene* scene=nullptr; uint64_t ordinal=0,record=0; int model=-1; bool dummy=false; };
thread_local Scene* currentScene=nullptr;
thread_local Placement* currentPlacement=nullptr;
void log(const char* format, ...) {
    std::lock_guard<std::mutex> guard(logMutex);
    FILE* file=modulelog::open<modulelog::NoIpl>("NativeIPL.log","a");
    if(!file) return;
    va_list args; va_start(args,format); vfprintf(file,format,args); va_end(args);
    fputc('\n',file); fclose(file);
}
void setState(const std::string& s) {std::lock_guard<std::mutex> guard(stateMutex); state=s; log("status=%s",s.c_str());}
bool knownExecutable(const std::filesystem::path& path,const unsigned char* expectedDigest=nullptr) {
    // Identity of the retail EXE actually audited, plus live signatures below.
    // No size-only or guessed-version acceptance.
    constexpr unsigned char expected[32]={0x80,0xf9,0xe0,0xd9,0xc0,0xe4,0x92,0x5d,0x63,0xf2,0x5f,0xe0,0x73,0x82,0xa2,0xaa,0xc5,0x08,0xe8,0x04,0xe0,0xc9,0x6f,0x90,0x51,0x45,0x9b,0x21,0x03,0xcc,0xd2,0x7a};
    HANDLE file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,0,nullptr);
    if(file==INVALID_HANDLE_VALUE) return false;
    BCRYPT_ALG_HANDLE alg=nullptr; BCRYPT_HASH_HANDLE hash=nullptr;
    unsigned char digest[32]{}; bool ok=BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,0)>=0;
    if(ok) ok=BCryptCreateHash(alg,&hash,nullptr,0,nullptr,0,0)>=0;
    unsigned char buffer[16384]; DWORD read=0;
    while(ok) {if(!ReadFile(file,buffer,sizeof(buffer),&read,nullptr)) {ok=false;break;} if(!read) break; ok=BCryptHashData(hash,buffer,read,0)>=0;}
    if(ok) ok=BCryptFinishHash(hash,digest,sizeof(digest),0)>=0 && std::memcmp(digest,expectedDigest?expectedDigest:expected,32)==0;
    if(hash) BCryptDestroyHash(hash); if(alg) BCryptCloseAlgorithmProvider(alg,0); CloseHandle(file); return ok;
}
std::string hexBytes(const unsigned char* data,size_t size) {
    constexpr char digits[]="0123456789abcdef"; std::string text;
    for(size_t i=0;i<size;++i){text+=digits[data[i]>>4];text+=digits[data[i]&15];} return text;
}
void logConflict(const patch::Edit& edit) {
    uintptr_t target=0;
    if(edit.address[0]==0xe8 || edit.address[0]==0xe9) {
        int32_t rel;std::memcpy(&rel,edit.address+1,4);target=reinterpret_cast<uintptr_t>(edit.address)+5+rel;
    }
    HMODULE module=nullptr;char path[32768]{};
    if(target && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,reinterpret_cast<LPCSTR>(target),&module)) GetModuleFileNameA(module,path,sizeof(path));
    log("hook-conflict address=%p expected=%s actual=%s target=%p module=%s",edit.address,hexBytes(edit.expected.data(),edit.expected.size()).c_str(),hexBytes(edit.address,edit.expected.size()).c_str(),reinterpret_cast<void*>(target),path[0]?path:"<none>");
}
bool prepareVclodAdapter(std::vector<patch::Edit>& edits) {
    // Explicit compatibility with the shipped VCLodLights audited in this task.
    // Its cdecl wrapper appends the entity to its own vector then calls native
    // WorldAdd synchronously. Allowed rows preserve both operations; denied
    // rows intentionally do not register a hidden instance as a LOD light source.
    auto module=GetModuleHandleW(L"VCLodLights.asi"); if(!module) return false;
    wchar_t path[32768]{};if(!GetModuleFileNameW(module,path,32768)) return false;
    constexpr unsigned char digest[32]={0x40,0x94,0x99,0x71,0x1d,0xf6,0x4d,0x81,0x24,0x0f,0x6f,0xcb,0x29,0xd3,0x92,0x28,0x85,0x35,0x7f,0x48,0x9b,0x23,0x69,0x6e,0xe6,0x62,0x73,0xff,0xbe,0xaf,0x6b,0xa8};
    if(!knownExecutable(path,digest)) {log("VCLodLights adapter refused: unsupported disk SHA256");return false;}
    const uintptr_t base=reinterpret_cast<uintptr_t>(module),target=base+0xF8E0;
    const auto first=patch::branch(0x48AD9C,target,5,0xe8),second=patch::branch(0x48AF52,target,5,0xe8);
    if(std::memcmp(edits[2].address,first.data(),5) || std::memcmp(edits[3].address,second.data(),5)) return false;
    // Entire 70-byte wrapper with the six PE HIGHLOW relocations applied.
    std::vector<unsigned char> expected={0x55,0x8b,0xec,0xa1,0xe8,0x60,0x10,0x10,0x56,0x8b,0x75,0x08,0x3b,0x05,0xec,0x60,0x10,0x10,0x74,0x16,0x89,0x30,0x83,0x05,0xe8,0x60,0x10,0x10,0x04,0x56,0xff,0x15,0xe4,0x5f,0x10,0x10,0x83,0xc4,0x04,0x5e,0x5d,0xc3,0x8d,0x4d,0x08,0x51,0x50,0xb9,0xe4,0x60,0x10,0x10,0xe8,0xb7,0x20,0xff,0xff,0x56,0xff,0x15,0xe4,0x5f,0x10,0x10,0x83,0xc4,0x04,0x5e,0x5d,0xc3};
    for(size_t offset:{4,14,24,32,48,60}) {uint32_t value;std::memcpy(&value,expected.data()+offset,4);value+=uint32_t(base-0x10000000);std::memcpy(expected.data()+offset,&value,4);}
    if(!patch::readable(reinterpret_cast<void*>(target),expected.size()) || std::memcmp(reinterpret_cast<void*>(target),expected.data(),expected.size()) ||
       !patch::readable(reinterpret_cast<void*>(base+0x105FE4),4) || *reinterpret_cast<const uint32_t*>(base+0x105FE4)!=0x4DB3F0) {
        log("VCLodLights adapter refused: live wrapper or original Add pointer changed");return false;
    }
    edits[2].expected=first;edits[3].expected=second;
    nextWorldAdd=reinterpret_cast<WorldAdd>(target);
    log("VCLodLights adapter verified target=%p original=004db3f0 sha256=409499711df64d81240f6fcb29d3922885357f489b23696ee66273ffbeaf6ba8; initial provider registration retained once, suppressed sources gated during supported light emission, restore uses native Add",reinterpret_cast<void*>(target));
    return true;
}
bool modelKind(const char* line,int& id,bool& dummy) {
    // Native LoadLine has already replaced commas. Only inspect the first int;
    // rejected dummy lines need no transform/name parsing or allocation.
    if(!line) return false;
    char* end=nullptr; errno=0; long value=strtol(line,&end,10);
    if(end==line || errno==ERANGE || value<0) return false;
    // Read the *same live table operand* the native instruction reads. Do not
    // assume 6500/7951 slots or use another streaming loop's limit: adjusters
    // can relocate/resize those independently. scanf %d also permits a name
    // immediately after the integer, so no extra delimiter rule is imposed.
    const uintptr_t table=*reinterpret_cast<const uintptr_t*>(0x48AC97);
    const uint64_t slot=uint64_t(table)+uint64_t(value)*sizeof(void*);
    if(slot>UINTPTR_MAX || !patch::readable(reinterpret_cast<const void*>(uintptr_t(slot)),sizeof(void*))) return false;
    auto info=*reinterpret_cast<unsigned char**>(uintptr_t(slot));
    if(!patch::readable(info,0x24)) return false;
    id=int(value); dummy=*reinterpret_cast<const short*>(info+0x22)!=-1; return true;
}
struct PlacementGuard {
    Placement value;
    PlacementGuard(Scene* scene,int model,bool dummy) {
        value.parent=currentPlacement; value.scene=scene; value.model=model; value.dummy=dummy;
        value.ordinal=scene?++scene->ordinal:0; currentPlacement=&value;
    }
    ~PlacementGuard(){currentPlacement=value.parent;}
};
void filteredAdd(void* entity,bool dummyBranch) {
    const auto placement=currentPlacement;
    auto scene=placement?placement->scene:nullptr;
    // Direct native inst calls without an identified file scope retain behavior.
    const bool reject=scene && scene->identified && scene->deny;
    if(scene && scene->identified) {
        noipl::recordPlacement(scene->key,dummyBranch,reject);
        if(reject) ++scene->blocked; else ++scene->added;
        if(scene->added+scene->blocked<=8) log("placement generation=%llu ordinal=%llu record=%llu key=%s model=%d entity=%p kind=%s decision=%s",scene->generation,placement->ordinal,placement->record,scene->key.c_str(),placement->model,entity,dummyBranch?"dummy":"building/treadable",reject?"suppress-after-create":"allow");
    }
    if(placement&&placement->record)live::bindPlacement(placement->record,entity);
    else if(scene&&scene->identified)live::noteUntrackedPlacement(scene->key,entity);
    // Preserve the provider's one-time registration even when initially hidden.
    // Removal waits until native area/collision/path initialization has returned.
    nextWorldAdd(entity);
}
void __cdecl filteredDummyAdd(void* entity){filteredAdd(entity,true);}
void __cdecl filteredBuildingAdd(void* entity){filteredAdd(entity,false);}
int __cdecl wrappedInstance(const char* line) {
    auto scene=currentScene; int model=-1; bool dummy=false;
    const bool identifiedModel=modelKind(line,model,dummy);
    PlacementGuard placement(scene,model,dummy);
    if(scene&&scene->identified&&identifiedModel)placement.value.record=live::beginPlacement(scene->key,line,model);
    const int result=originalInstance(line);
    live::finishPlacement(placement.value.record);
    return result;
}
std::string sceneInputPath(const char* filename) {
    std::string path=filename?filename:"";
    // Retail LoadLine converts CR/LF and controls to spaces, then LoadLevel
    // forwards line+4 without trimming its tail. Windows file opening accepts
    // that padding, but persistent canonical keys intentionally reject it.
    // Normalize only this parser boundary; leave inner components/dots intact.
    while(!path.empty() && (path.back()==' ' || path.back()=='\t' || path.back()=='\r' || path.back()=='\n')) path.pop_back();
    return path;
}
void __cdecl wrappedScene(const char* filename) {
    Scene scene; scene.parent=currentScene; scene.generation=++generation;
    std::string error;
    const auto logicalPath=sceneInputPath(filename);
    scene.identified=filename && noipl::canonicalKey(logicalPath,rootUtf8,scene.key,error);
    if(filename && logicalPath!=filename) log("scene-path raw-hex=%s logical=%s",hexBytes(reinterpret_cast<const unsigned char*>(filename),std::strlen(filename)).c_str(),logicalPath.c_str());
    // Even an exceptional OS rollback failure must leave any surviving wrapper
    // pass-through. Only a fully committed installation owns filtering.
    scene.deny=active&&scene.identified&&live::isSourceSuppressed(scene.key);
    if(scene.identified) noipl::observeScene(scene.key,filename);
    else log("uncovered-scene path=%s reason=%s",filename?filename:"<null>",error.c_str());
    struct Guard {Scene* old; Guard(Scene* p):old(currentScene){currentScene=p;} ~Guard(){currentScene=old;}} guard(&scene);
    log("scene-begin generation=%llu key=%s policy=%s",scene.generation,scene.key.c_str(),scene.deny?"deny":"allow");
    originalScene(filename);
    if(scene.identified) noipl::recordSceneReturn(scene.key);
    log("scene-return generation=%llu key=%s allowedPlacements=%llu suppressedAfterCreate=%llu parse-success=unconfirmed",scene.generation,scene.key.c_str(),scene.added,scene.blocked);
}
void* trampoline(uintptr_t address,const std::vector<unsigned char>& bytes) {
    auto memory=static_cast<unsigned char*>(VirtualAlloc(nullptr,bytes.size()+5,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    if(!memory) return nullptr;
    std::memcpy(memory,bytes.data(),bytes.size());
    const auto jump=patch::branch(reinterpret_cast<uintptr_t>(memory)+bytes.size(),address+bytes.size(),5,0xE9);
    std::memcpy(memory+bytes.size(),jump.data(),5);
    DWORD old; if(!VirtualProtect(memory,bytes.size()+5,PAGE_EXECUTE_READ,&old) || !FlushInstructionCache(GetCurrentProcess(),memory,bytes.size()+5)) {VirtualFree(memory,0,MEM_RELEASE);return nullptr;}
    return memory;
}
}
const noipl::Policy& startupPolicy(){return policy;}
std::string status(){std::lock_guard<std::mutex> guard(stateMutex);return state;}
bool installed(){return active;}
void install() {
    if(attempted) return; attempted=true;
    wchar_t exe[32768]{}; auto length=GetModuleFileNameW(nullptr,exe,32768);
    if(!length || length>=32768) {setState("Cannot resolve game executable; native behavior retained");return;}
    root=std::filesystem::path(exe).parent_path(); auto utf8=root.u8string(); rootUtf8.assign(utf8.begin(),utf8.end());
    noipl::seedCatalog(root);
    policy=noipl::loadPolicy(root/L"VCRTXRemix"/L"NoIPL.ini");
    if(!policy.valid) {setState("Invalid policy; native behavior retained: "+policy.error);return;}
    if(GetModuleHandleW(L"noipl.asi")) {setState("Standalone noipl.asi is loaded; integrated hooks refused. Retire it and restart.");return;}
    if(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))!=0x400000 || !knownExecutable(exe)) {setState("Unsupported EXE identity; native behavior retained");return;}
    // Exact whole-instruction prologues: push ebx/esi/edi/ebp; sub esp, imm32.
    // Neither prologue contains a relative instruction requiring relocation.
    const std::vector<unsigned char> sceneBytes={0x53,0x56,0x57,0x55,0x81,0xec,0xb8,0x01,0,0};
    const std::vector<unsigned char> instanceBytes={0x53,0x56,0x57,0x55,0x81,0xec,0x00,0x01,0,0};
    const unsigned char branchBytes[]={0x66,0x83,0x7f,0x22,0xff};
    const unsigned char modelInstruction[]={0x8b,0x3c,0x85};
    if(std::memcmp(reinterpret_cast<void*>(0x48AD4A),branchBytes,sizeof(branchBytes)) ||
       std::memcmp(reinterpret_cast<void*>(0x48AC94),modelInstruction,sizeof(modelInstruction))) {setState("Model allocation signature conflict; native behavior retained");return;}
    std::vector<patch::Edit> edits={
        {reinterpret_cast<unsigned char*>(0x48B050),sceneBytes,patch::branch(0x48B050,reinterpret_cast<uintptr_t>(&wrappedScene),10,0xE9)},
        {reinterpret_cast<unsigned char*>(0x48ABB0),instanceBytes,patch::branch(0x48ABB0,reinterpret_cast<uintptr_t>(&wrappedInstance),10,0xE9)},
        {reinterpret_cast<unsigned char*>(0x48AD9C),{0xe8,0x4f,0x06,0x05,0},patch::branch(0x48AD9C,reinterpret_cast<uintptr_t>(&filteredDummyAdd),5,0xE8)},
        {reinterpret_cast<unsigned char*>(0x48AF52),{0xe8,0x99,0x04,0x05,0},patch::branch(0x48AF52,reinterpret_cast<uintptr_t>(&filteredBuildingAdd),5,0xE8)}
    };
    // Also refuse someone redirecting the DAT caller around our LoadScene entry.
    const unsigned char caller[]={0xe8,0xee,0xd2,0xff,0xff};
    if(std::memcmp(reinterpret_cast<void*>(0x48DD5D),caller,sizeof(caller))) {setState("LoadScene DAT caller is owned by another hook; no patches applied");return;}
    if(std::memcmp(edits[2].address,edits[2].expected.data(),5) || std::memcmp(edits[3].address,edits[3].expected.data(),5)) prepareVclodAdapter(edits);
    for(const auto& e:edits) if(std::memcmp(e.address,e.expected.data(),e.expected.size())) {
        logConflict(e);
        char address[32]{};std::snprintf(address,sizeof(address),"%p",e.address);
        setState(std::string("Native IPL hook conflict at ")+address+"; no patches applied (see NativeIPL.log)");return;
    }
    std::string error;
    if(!live::prepareHooks(edits,error)){setState(error+"; no native IPL hooks applied");return;}
    originalScene=reinterpret_cast<SceneLoader>(trampoline(0x48B050,sceneBytes));
    originalInstance=reinterpret_cast<InstanceLoader>(trampoline(0x48ABB0,instanceBytes));
    if(!originalScene || !originalInstance) {
        if(originalScene) VirtualFree(reinterpret_cast<void*>(originalScene),0,MEM_RELEASE);
        if(originalInstance) VirtualFree(reinterpret_cast<void*>(originalInstance),0,MEM_RELEASE);
        originalScene=nullptr; originalInstance=nullptr; setState("Could not prepare trampolines; no patches applied");return;
    }
    if(!patch::transaction(edits,error)) {
        // Keep executable trampolines alive even on an OS rollback error.
        setState(error);return;
    }
    active=true;
    live::activate(policy);
    setState(policy.enabled?"Live filtering ON (world removal with conservative resource release)":"Live filtering OFF (source tracking active)");
    log("startup schema=2 lifecycle=live enabled=%d allowed=%zu executable-sha256=80f9e0d9c0e4925d63f25fe07382a2aac508e804e0c96f9051459b2103ccd27a",policy.enabled,policy.allowed.size());
}
}
