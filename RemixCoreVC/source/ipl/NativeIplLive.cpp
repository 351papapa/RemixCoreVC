#include "NativeIplLive.h"
#include "NativeIplResources.h"
#include "ModuleLogSwitch.h"
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdarg>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>
#pragma comment(lib,"bcrypt.lib")

namespace nativeipl::live {
namespace {
using WorldFn=void(__cdecl*)(void*);
using ConvertFn=void(__cdecl*)(void*);
using DtorFn=void*(__thiscall*)(void*);
using ShutdownFn=void(__cdecl*)();
WorldFn originalAdd=nullptr,originalRemove=nullptr;
ConvertFn originalReal=nullptr,originalDummy=nullptr;
DtorFn originalDtor=nullptr;
ShutdownFn originalShutdown=nullptr;
std::recursive_mutex mutex;
Snapshot view;
noipl::Policy wanted;
noipl::Policy effective;
bool queued=false,ready=false;
std::string coverageFault;
bool transitionFault=false;
uint64_t nextRecord=0,nextRequest=0;
struct PoolDesc {uintptr_t global;uint32_t stride;uint8_t type;uintptr_t accessor,tail;const char* tailHex;};
constexpr PoolDesc pools[]={
    {0x97F25C,0x68,5,0x4877B0,0x48791E,"6bc0680301"},
    {0x94DBE0,0x1A0,4,0x4E4070,0x4E442E,"69c0a00100000301"},
    {0x97F240,0x64,1,0x407E10,0x407FDE,"8d0452c1e0058d04900301"},
    {0x978834,0x64,1,0x407FF0,0x40812E,"8d0452c1e0058d04900301"}
};
struct Pool {uintptr_t header=0,objects=0,flags=0;uint32_t count=0;};
struct Token {unsigned pool=0;Pool layout;uint32_t slot=0;uint8_t flag=0;};
struct Record {
    uint64_t id=0;
    std::string source,line;
    int model=-1,initialModel=-1;
    void* entity=nullptr;
    Token token;
    bool alive=false,inWorld=false,suppressed=false,removedByUs=false,creating=true,transitioning=false;
    uintptr_t initialPointer=0;
    Token initialToken;
    std::array<float,12> initialMatrix{}; // right, forward, up, position
    bool initialValid=false;
    uint8_t saved51=0,saved52=0;
    bool savedFlags=false;
};
std::map<uint64_t,Record> records;
std::unordered_map<const void*,uint64_t> entities;
std::unordered_map<uintptr_t,std::vector<uint64_t>> initialPointers;
std::set<int> pendingReclaim;
struct Transfer {Transfer* parent=nullptr;uint64_t id=0;void* old=nullptr;};
thread_local Transfer* transfer=nullptr;

void log(const char* fmt,...) {
    FILE* f=modulelog::open<modulelog::NoIpl>("NativeIPL.log","a");if(!f)return;
    fputs("live ",f);va_list a;va_start(a,fmt);vfprintf(f,fmt,a);va_end(a);fputc('\n',f);fclose(f);
}
void fault(const std::string& message,bool sticky) {
    transitionFault=true;
    if(sticky&&coverageFault.empty())coverageFault=message;
    view.error=coverageFault.empty()?message:coverageFault;
}
std::vector<unsigned char> unhex(const char* s) {
    std::vector<unsigned char> b;unsigned v;
    for(;s[0]&&s[1];s+=2){if(sscanf_s(s,"%2x",&v)!=1)return {};b.push_back(static_cast<unsigned char>(v));}return b;
}
bool sameBytes(uintptr_t p,const std::vector<unsigned char>& b) {
    return patch::readable(reinterpret_cast<void*>(p),b.size())&&!std::memcmp(reinterpret_cast<void*>(p),b.data(),b.size());
}
bool pool(unsigned k,Pool& p) {
    if(k>=std::size(pools)||!patch::readable(reinterpret_cast<void*>(pools[k].global),4))return false;
    p.header=*reinterpret_cast<uint32_t*>(pools[k].global);
    if(!patch::readable(reinterpret_cast<void*>(p.header),16))return false;
    const auto h=reinterpret_cast<const uint32_t*>(p.header);
    p.objects=h[0];p.flags=h[1];p.count=h[2];
    return p.objects&&p.flags&&p.count&&p.count<=4000000&&uint64_t(p.objects)+uint64_t(p.count)*pools[k].stride<=0x100000000ULL;
}
bool identify(void* ptr,Token& token,int model) {
    const auto address=reinterpret_cast<uintptr_t>(ptr);
    for(unsigned k=0;k<std::size(pools);++k) {
        Pool p;if(!pool(k,p)||address<p.objects)continue;
        const auto offset=address-p.objects;
        if(offset%pools[k].stride||offset/pools[k].stride>=p.count)continue;
        const auto slot=uint32_t(offset/pools[k].stride);
        if(!patch::readable(reinterpret_cast<void*>(p.flags+slot),1)||!patch::readable(ptr,0x64))return false;
        const auto flag=*reinterpret_cast<const uint8_t*>(p.flags+slot);
        if(flag&0x80)return false;
        if((*reinterpret_cast<const uint8_t*>(address+0x50)&7)!=pools[k].type||*reinterpret_cast<const int16_t*>(address+0x5C)!=model)return false;
        token={k,p,slot,flag};return true;
    }
    return false;
}
bool valid(const Record& r) {
    if(!r.alive||!r.entity)return false;
    Pool p;if(!pool(r.token.pool,p))return false;
    const auto& t=r.token;
    return p.header==t.layout.header&&p.objects==t.layout.objects&&p.flags==t.layout.flags&&t.slot<p.count&&
        patch::readable(reinterpret_cast<void*>(p.flags+t.slot),1)&&*reinterpret_cast<const uint8_t*>(p.flags+t.slot)==t.flag&&
        patch::readable(r.entity,0x64)&&
        (*reinterpret_cast<const uint8_t*>(reinterpret_cast<uintptr_t>(r.entity)+0x50)&7)==pools[t.pool].type;
}
void refreshModel(Record& r) {
    // Retail CBuilding::ReplaceWithNewModel (407DB0) changes +5C in place,
    // including save restoration. Model selection is not the pool identity.
    const int model=*reinterpret_cast<const int16_t*>(reinterpret_cast<uintptr_t>(r.entity)+0x5C);
    if(model==r.model)return;
    log("model-change record=%llu key=%s entity=%p old=%d new=%d suppressed=%d",r.id,r.source.c_str(),r.entity,r.model,model,r.suppressed);
    if(r.suppressed){pendingReclaim.insert(r.model);pendingReclaim.insert(model);}
    r.model=model;
}
void identityFailure(const Record& r,const char* where) {
    Pool p;const bool known=pool(r.token.pool,p);
    int flag=-1,type=-1,model=-1;
    if(known&&r.token.slot<p.count&&patch::readable(reinterpret_cast<void*>(p.flags+r.token.slot),1))flag=*reinterpret_cast<const uint8_t*>(p.flags+r.token.slot);
    if(r.entity&&patch::readable(r.entity,0x64)){const auto a=reinterpret_cast<uintptr_t>(r.entity);type=*reinterpret_cast<const uint8_t*>(a+0x50)&7;model=*reinterpret_cast<const int16_t*>(a+0x5C);}
    log("coverage-error identity where=%s record=%llu key=%s entity=%p pool=%u slot=%u expectedFlag=%u actualFlag=%d expectedType=%u actualType=%d storedModel=%d actualModel=%d expectedHeader=%08X actualHeader=%08X expectedObjects=%08X actualObjects=%08X expectedFlags=%08X actualFlags=%08X",
        where,r.id,r.source.c_str(),r.entity,r.token.pool,r.token.slot,r.token.flag,flag,pools[r.token.pool].type,type,r.model,model,unsigned(r.token.layout.header),unsigned(p.header),unsigned(r.token.layout.objects),unsigned(p.objects),unsigned(r.token.layout.flags),unsigned(p.flags));
}
void invalidate(Record& r) {
    if(r.entity)entities.erase(r.entity);
    if(r.alive)++view.invalidated;
    r.alive=false;r.inWorld=false;r.entity=nullptr;r.removedByUs=false;
}
Record* current(const void* entity) {
    const auto i=entities.find(entity);if(i==entities.end())return nullptr;
    auto& r=records.at(i->second);if(valid(r)){refreshModel(r);return &r;}
    identityFailure(r,"current");
    fault("Tracked pool identity changed without an observed destructor",true);
    invalidate(r);return nullptr;
}
bool denied(const noipl::Policy& p,const Record& r) {return p.valid&&p.enabled&&!p.allows(r.source);}
void recount() {
    view.tracked=records.size();view.worldPresent=view.worldRemoved=0;
    for(const auto& [id,r]:records)if(r.alive){if(r.inWorld)++view.worldPresent;else if(r.suppressed)++view.worldRemoved;}
}
bool bind(Record& r,void* entity) {
    Token t;if(!identify(entity,t,r.model)) {
        fault("Entity could not be assigned a verified native pool identity",true);
        log("coverage-error record=%llu model=%d entity=%p bind-failed",r.id,r.model,entity);return false;
    }
    if(r.entity)entities.erase(r.entity);
    r.entity=entity;r.token=t;r.alive=true;r.inWorld=false;r.transitioning=false;
    entities[entity]=r.id;return true;
}
void captureInitial(Record& r) {
    if(r.initialValid||!valid(r))return;
    const auto a=reinterpret_cast<uintptr_t>(r.entity);
    size_t n=0;for(size_t offset:{size_t(4),size_t(0x14),size_t(0x24),size_t(0x34)})
        for(size_t j=0;j<3;++j)r.initialMatrix[n++]=*reinterpret_cast<const float*>(a+offset+j*4);
    r.initialValid=std::all_of(r.initialMatrix.begin(),r.initialMatrix.end(),[](float x){return std::isfinite(x);});
    r.initialPointer=a;
    r.initialToken=r.token;
    if(r.initialValid)initialPointers[a].push_back(r.id);
}
bool deleteRw(Record& r) {
    if(!valid(r))return false;
    const auto a=reinterpret_cast<uintptr_t>(r.entity);
    if(!*reinterpret_cast<uint32_t*>(a+0x4C))return false;
    const auto vtable=*reinterpret_cast<uintptr_t*>(a);
    if(!patch::readable(reinterpret_cast<void*>(vtable),7*sizeof(void*))) {fault("Unreadable entity vtable while releasing RW instance",false);return false;}
    const auto fn=reinterpret_cast<void(__thiscall*)(void*)>(*reinterpret_cast<uintptr_t*>(vtable+6*sizeof(void*)));
    fn(r.entity);
    const bool released=valid(r)&&!*reinterpret_cast<uint32_t*>(a+0x4C);
    if(!released)fault("Native RW instance release did not complete",false);
    return released;
}
void detach(Record& r) {
    if(!valid(r)){invalidate(r);return;}
    r.suppressed=true;
    if(r.inWorld){originalRemove(r.entity);r.inWorld=false;r.removedByUs=true;++view.removed;}
    const auto a=reinterpret_cast<uintptr_t>(r.entity);
    // Audited retail bits, deliberately not the incompatible SDK bitfield.
    // Remove must see original BigBuilding membership before this changes.
    if(!r.savedFlags){r.saved51=*reinterpret_cast<uint8_t*>(a+0x51)&0x01;r.saved52=*reinterpret_cast<uint8_t*>(a+0x52)&0x44;r.savedFlags=true;}
    *reinterpret_cast<uint8_t*>(a+0x51)&=uint8_t(~0x01);
    *reinterpret_cast<uint8_t*>(a+0x52)&=uint8_t(~0x44);
    if(deleteRw(r))++view.rwReleased;
    pendingReclaim.insert(r.model);
}
void restoreBits(Record& r) {
    if(!valid(r)||!r.savedFlags)return;
    const auto a=reinterpret_cast<uintptr_t>(r.entity);
    *reinterpret_cast<uint8_t*>(a+0x51)=(*reinterpret_cast<uint8_t*>(a+0x51)&uint8_t(~0x01))|r.saved51;
    *reinterpret_cast<uint8_t*>(a+0x52)=(*reinterpret_cast<uint8_t*>(a+0x52)&uint8_t(~0x44))|r.saved52;
    r.savedFlags=false;
}
void attach(Record& r) {
    if(!valid(r)){invalidate(r);return;}
    r.suppressed=false;
    restoreBits(r);
    if(r.removedByUs&&!r.inWorld) {
        if(!resources::requestForRestore(r.model)){++view.resourcesProtected;log("restore-request-unconfirmed record=%llu model=%d; native world insertion continues, RW readiness unknown",r.id,r.model);}
        originalAdd(r.entity);r.inWorld=true;r.removedByUs=false;++view.restored;
    }
}
void __cdecl worldAdd(void* entity) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if(ready)if(auto r=current(entity)) {
        if(r->suppressed&&!r->creating){r->removedByUs=true;return;}
        if(r->inWorld)return; // sector/big-building insertion is not idempotent.
        originalAdd(entity);r->inWorld=true;return;
    }
    originalAdd(entity);
}
void __cdecl worldRemove(void* entity) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if(ready)if(auto r=current(entity)) {
        r->removedByUs=false; // A different owner explicitly removed this object.
        if(!r->inWorld)return;
        originalRemove(entity);r->inWorld=false;return;
    }
    originalRemove(entity);
}
void* __fastcall entityDtor(void* entity,void*) {
    {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        if(ready)if(auto r=current(entity)) {
            if(transfer&&transfer->id==r->id&&transfer->old==entity) {
                entities.erase(entity);r->entity=nullptr;r->alive=false;r->inWorld=false;r->transitioning=true;
            } else invalidate(*r);
        }
    }
    return originalDtor(entity);
}
void convert(void* entity,ConvertFn original,bool toReal) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    Record* r=ready?current(entity):nullptr;
    if(r&&r->suppressed&&toReal)return; // Pool traversal bypasses CWorld membership.
    const bool hiddenConversion=r&&r->suppressed&&!toReal;
    if(hiddenConversion)restoreBits(*r); // New type must inherit native, not hidden, flags.
    Transfer t;t.parent=transfer;t.old=entity;t.id=r?r->id:0;
    struct Guard {Transfer* old;Guard(Transfer* t):old(transfer){transfer=t;}~Guard(){transfer=old;}} guard(&t);
    original(entity);
    if(r&&r->transitioning){r->transitioning=false;invalidate(*r);fault("Native conversion ended without an observed destination",true);log("coverage-error record=%llu conversion-destination-missing",r->id);}
    if(hiddenConversion&&r&&r->alive&&r->entity==entity)detach(*r);
}
void __cdecl convertReal(void* entity){convert(entity,originalReal,true);}
void __cdecl convertDummy(void* entity){convert(entity,originalDummy,false);}
void __cdecl convertedAdd(void* entity) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if(ready&&transfer&&transfer->id) {
        const auto i=records.find(transfer->id);
        if(i!=records.end()) {i->second.savedFlags=false;bind(i->second,entity);}
    }
    worldAdd(entity);
    if(ready&&transfer&&transfer->id){auto i=records.find(transfer->id);if(i!=records.end()&&i->second.suppressed&&i->second.entity==entity)detach(i->second);}
}
void __cdecl worldShutdown() {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    uint64_t rejoined=0;
    if(ready)for(auto& [id,r]:records)if(r.alive&&valid(r)&&r.removedByUs&&!r.inWorld) {
        restoreBits(r);originalAdd(r.entity);r.inWorld=true;r.removedByUs=false;++rejoined;
    }
    // Native teardown now sees the shells we removed and runs their destructors.
    // Do not request RW/model data merely to destroy the world.
    originalShutdown();
    records.clear();entities.clear();initialPointers.clear();pendingReclaim.clear();
    transfer=nullptr;queued=false;view.pending=view.busy=false;coverageFault.clear();transitionFault=false;
    view.invalidated=0;view.error.clear();view.status="Native world shut down; source epoch cleared";recount();
    log("world-shutdown rejoinedForNativeDestruction=%llu nextRecord=%llu",rejoined,nextRecord);
}
void reclaim() {
    if(pendingReclaim.empty())return;
    std::map<int,bool> exclusive;
    // Synchronize models before collecting the batch: a hidden building swap
    // contributes both old and current models; an allowed swap may now share it.
    for(auto& [id,r]:records)if(valid(r))refreshModel(r);
    for(int model:pendingReclaim)exclusive[model]=true;
    for(const auto& [id,r]:records)if(exclusive.count(r.model)&&(!r.suppressed||r.source.empty()))exclusive[r.model]=false;
    bool complete=true;
    for(unsigned k=0;k<std::size(pools)&&complete;++k) {
        Pool p;if(!pool(k,p)||!patch::readable(reinterpret_cast<void*>(p.flags),p.count)){complete=false;break;}
        for(uint32_t index=0;index<p.count;++index) {
            if(*reinterpret_cast<const uint8_t*>(p.flags+index)&0x80)continue;
            const auto a=p.objects+index*pools[k].stride;
            if(!patch::readable(reinterpret_cast<void*>(a),0x64)){complete=false;break;}
            int model=*reinterpret_cast<const int16_t*>(a+0x5C);auto candidate=exclusive.find(model);if(candidate==exclusive.end())continue;
            auto r=current(reinterpret_cast<void*>(a));if(!r||!r->suppressed)candidate->second=false;
        }
    }
    std::vector<resources::Candidate> candidates;
    for(const auto& [model,only]:exclusive)candidates.push_back({model,complete&&only});
    auto result=resources::reclaim(candidates);
    view.resourceCountsKnown=result.layoutKnown;view.modelsReleased+=result.modelsReleased;view.txdsReleased+=result.txdsReleased;
    view.resourcesShared+=result.retainedShared+result.retainedReferenced;
    view.resourcesProtected+=result.retainedProtected+result.retainedUnknown;
    log("resources considered=%u modelsReleased=%u txdsReleased=%u shared=%u referenced=%u protected=%u unknown=%u unloaded=%u layoutKnown=%d streamingAccountingBytes=%llu",
        result.considered,result.modelsReleased,result.txdsReleased,result.retainedShared,result.retainedReferenced,result.retainedProtected,result.retainedUnknown,result.retainedUnloaded,result.layoutKnown,result.streamingBytesReleased);
    pendingReclaim.clear();
}
void* trampoline(uintptr_t address,const std::vector<unsigned char>& bytes) {
    auto memory=static_cast<unsigned char*>(VirtualAlloc(nullptr,bytes.size()+5,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE));if(!memory)return nullptr;
    std::memcpy(memory,bytes.data(),bytes.size());auto j=patch::branch(reinterpret_cast<uintptr_t>(memory)+bytes.size(),address+bytes.size(),5,0xE9);
    std::memcpy(memory+bytes.size(),j.data(),j.size());DWORD old;
    if(!VirtualProtect(memory,bytes.size()+5,PAGE_EXECUTE_READ,&old)||!FlushInstructionCache(GetCurrentProcess(),memory,bytes.size()+5)){VirtualFree(memory,0,MEM_RELEASE);return nullptr;}
    return memory;
}
bool digest(HMODULE module,const char* expected) {
    wchar_t path[32768]{};if(!GetModuleFileNameW(module,path,32768))return false;
    HANDLE file=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,0,nullptr);if(file==INVALID_HANDLE_VALUE)return false;
    BCRYPT_ALG_HANDLE alg=nullptr;BCRYPT_HASH_HANDLE hash=nullptr;unsigned char result[32]{};bool ok=BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,0)>=0;
    if(ok)ok=BCryptCreateHash(alg,&hash,nullptr,0,nullptr,0,0)>=0;
    unsigned char data[16384];DWORD got;
    while(ok){if(!ReadFile(file,data,sizeof(data),&got,nullptr)){ok=false;break;}if(!got)break;ok=BCryptHashData(hash,data,got,0)>=0;}
    if(ok)ok=BCryptFinishHash(hash,result,32,0)>=0;
    if(hash)BCryptDestroyHash(hash);if(alg)BCryptCloseAlgorithmProvider(alg,0);CloseHandle(file);
    const auto wanted=unhex(expected);return ok&&wanted.size()==32&&!std::memcmp(wanted.data(),result,32);
}
bool auditPools(std::string& error) {
    const uintptr_t wrappers[]={0x6A340,0x6A310,0x6A2B0,0x6A2E0};
    const uintptr_t news[]={0x6A7E0,0x36640,0x6A840,0x6A840};
    const char* wrapperHex[]={
        "8b0d5cf2970056e8940400008bf085f675178b0dfcab1b106810e90f1068e0e90f10e8590600008bc65ec3",
        "8b0de0db940056e824c3fcff8bf085f675178b0dfcab1b106868e90f1068dce80f10e88922fdff8bc65ec3",
        "8b0d40f2970056e8840500008bf085f675178b0dfcab1b1068b8e80f106824e80f10e8290700008bc65ec3",
        "8b0d3488970056e8540500008bf085f675178b0dfcab1b10685ce80f106830e90f10e8d90600008bc65ec3"};
    const char* newHex[]={
        "538b590832c05657ff410c39590c750d84c0753ac7410c00000000b0018b710c8b79048a143784d279de80e27f88143e8b710403710c5f8a068d500132d080e27f32d088166b410c685e5b0301c35f5ec7410cffffffff33c05bc3",
        "538b590832c05657ff410c39590c750d84c0753dc7410c00000000b0018b710c8b79048a143784d279de80e27f88143e8b710403710c5f8a068d500132d080e27f32d0881669410ca00100005e5b0301c35f5ec7410cffffffff33c05bc3",
        "538b590832c05657ff410c39590c750d84c0753ac7410c00000000b0018b710c8b79048a143784d279de80e27f88143e8b710403710c5f8a068d500132d080e27f32d088166b410c645e5b0301c35f5ec7410cffffffff33c05bc3"};
    auto module=GetModuleHandleW(L"vehmod_retail.dll");bool checked=false;
    for(unsigned k=0;k<std::size(pools);++k) {
        const auto& p=pools[k];if(!sameBytes(p.tail,unhex(p.tailHex))){error="Native pool stride signature changed";return false;}
        std::vector<unsigned char> retail={0x8b,0x0d,0,0,0,0};uint32_t global=uint32_t(p.global);std::memcpy(retail.data()+2,&global,4);
        if(sameBytes(p.accessor,retail))continue;
        if(!module){error="Unrecognized native pool allocator owner";return false;}
        if(!checked){if(!digest(module,"e77c85ccfd0b713f1829733ef17fc2ec8ce65ec1fc7de03c6bfbfe7d60210b7f")){error="Unsupported MVL pool DLL identity";return false;}checked=true;}
        uintptr_t base=reinterpret_cast<uintptr_t>(module);auto jump=patch::branch(p.accessor,base+wrappers[k],5,0xE9);
        if(!sameBytes(p.accessor,jump)){error="Unknown MVL allocator jump";return false;}
        auto body=unhex(wrapperHex[k]);for(size_t offset:{size_t(20),size_t(25),size_t(30)}){uint32_t v;std::memcpy(&v,body.data()+offset,4);v+=uint32_t(base-0x10000000);std::memcpy(body.data()+offset,&v,4);}
        if(!sameBytes(base+wrappers[k],body)||!sameBytes(base+news[k],unhex(newHex[std::min(k,2u)]))){error="MVL allocator implementation changed";return false;}
    }
    return true;
}
} // namespace

bool prepareHooks(std::vector<patch::Edit>& edits,std::string& error) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if(!auditPools(error))return false;
    struct Hook {uintptr_t address;const char* bytes;void* replacement;void** original;};
    const Hook hooks[]={
        {0x4DB3F0,"538b5c2408",reinterpret_cast<void*>(&worldAdd),reinterpret_cast<void**>(&originalAdd)},
        {0x4DB310,"538b5c2408",reinterpret_cast<void*>(&worldRemove),reinterpret_cast<void**>(&originalRemove)},
        {0x4898E0,"535689cec706dcb56800",reinterpret_cast<void*>(&entityDtor),reinterpret_cast<void**>(&originalDtor)},
        {0x53D340,"53558b6c240c",reinterpret_cast<void*>(&convertReal),reinterpret_cast<void**>(&originalReal)},
        {0x53D290,"5356558b6c2410",reinterpret_cast<void*>(&convertDummy),reinterpret_cast<void**>(&originalDummy)}
        ,{0x4DB590,"53565755be302d7900",reinterpret_cast<void*>(&worldShutdown),reinterpret_cast<void**>(&originalShutdown)}
    };
    for(const auto& h:hooks)if(!sameBytes(h.address,unhex(h.bytes))){char text[128];sprintf_s(text,"Live IPL lifecycle hook conflict at %08X",unsigned(h.address));error=text;return false;}
    for(uintptr_t site:{uintptr_t(0x53D38C),uintptr_t(0x53D336)})if(!sameBytes(site,patch::branch(site,0x4DB3F0,5,0xE8))){error="Native conversion destination Add is already owned";return false;}
    for(const auto& h:hooks){auto bytes=unhex(h.bytes);*h.original=trampoline(h.address,bytes);if(!*h.original){error="Could not allocate live lifecycle trampoline";return false;}
        edits.push_back({reinterpret_cast<unsigned char*>(h.address),bytes,patch::branch(h.address,reinterpret_cast<uintptr_t>(h.replacement),bytes.size(),0xE9)});}
    for(uintptr_t site:{uintptr_t(0x53D38C),uintptr_t(0x53D336)})edits.push_back({reinterpret_cast<unsigned char*>(site),patch::branch(site,0x4DB3F0,5,0xE8),patch::branch(site,reinterpret_cast<uintptr_t>(&convertedAdd),5,0xE8)});
    return true;
}
void activate(const noipl::Policy& policy) {std::lock_guard<std::recursive_mutex> lock(mutex);effective=policy;view.applied=policy;view.available=true;view.status="Live native IPL lifecycle ready";ready=true;}
RequestResult queuePolicy(const noipl::Policy& p) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if(!ready)return {false,0,"Native IPL live lifecycle is not installed; restart with a supported configuration"};
    if(!p.valid)return {false,0,"Invalid IPL policy: "+p.error};
    wanted=p;queued=true;view.pending=true;view.requestedId=++nextRequest;return {true,view.requestedId,{}};
}
Snapshot snapshot(){std::lock_guard<std::recursive_mutex> lock(mutex);recount();return view;}
uint64_t recordId(const void* p){std::lock_guard<std::recursive_mutex> lock(mutex);if(!ready)return 0;auto r=current(p);return r?r->id:0;}
bool isSuppressed(const void* p){std::lock_guard<std::recursive_mutex> lock(mutex);if(!ready)return false;auto r=current(p);return r&&r->suppressed;}
bool isRecordSuppressed(uint64_t id){std::lock_guard<std::recursive_mutex> lock(mutex);auto i=records.find(id);return ready&&i!=records.end()&&i->second.suppressed;}
bool isSourceSuppressed(const std::string& source){std::lock_guard<std::recursive_mutex> lock(mutex);return ready&&effective.valid&&effective.enabled&&!effective.allows(source);}
uint64_t stableSourceRecordId(uintptr_t initialPtr,int model,float lx,float ly,float lz,float wx,float wy,float wz) {
    std::lock_guard<std::recursive_mutex> lock(mutex);if(!ready||!initialPtr)return 0;
    const float local[]={lx,ly,lz},world[]={wx,wy,wz};
    for(float v:local)if(!std::isfinite(v))return 0;for(float v:world)if(!std::isfinite(v))return 0;
    uint64_t result=0;
    const auto candidates=initialPointers.find(initialPtr);if(candidates==initialPointers.end())return 0;
    for(uint64_t id:candidates->second){const auto& r=records.at(id);if(!r.initialValid||r.initialModel!=model)continue;
        bool match=true;
        for(size_t j=0;j<3;++j){const auto& m=r.initialMatrix;float x=m[9+j]+local[0]*m[j]+local[1]*m[3+j]+local[2]*m[6+j];if(std::fabs(x-world[j])>0.01f)match=false;}
        if(match){if(result)return 0;result=id;}
    }
    if(!result)return 0;
    const auto& r=records.at(result);if(!valid(r))return 0;
    const auto& initial=r.initialToken;Pool p;
    if(!pool(initial.pool,p)||p.header!=initial.layout.header||p.objects!=initial.layout.objects||p.flags!=initial.layout.flags||initial.slot>=p.count||!patch::readable(reinterpret_cast<void*>(p.flags+initial.slot),1))return 0;
    const auto flag=*reinterpret_cast<const uint8_t*>(p.flags+initial.slot);
    if(!(flag&0x80)) {
        const auto currentOwner=entities.find(reinterpret_cast<void*>(initialPtr));
        if(currentOwner==entities.end()||currentOwner->second!=result||r.entity!=reinterpret_cast<void*>(initialPtr))return 0;
    }
    return result;
}
uint64_t beginPlacement(const std::string& source,const char* line,int model) {
    std::lock_guard<std::recursive_mutex> lock(mutex);if(!ready||source.empty()||model<0)return 0;
    Record r;r.id=++nextRecord;r.source=source;r.line=line?line:"";r.model=r.initialModel=model;const auto id=r.id;records.emplace(id,std::move(r));return id;
}
void bindPlacement(uint64_t id,void* p){std::lock_guard<std::recursive_mutex> lock(mutex);auto i=records.find(id);if(id&&i!=records.end())bind(i->second,p);}
void finishPlacement(uint64_t id) {
    std::lock_guard<std::recursive_mutex> lock(mutex);auto i=records.find(id);if(!id||i==records.end())return;auto& r=i->second;r.creating=false;
    if(!valid(r)){if(r.alive)invalidate(r);return;}
    captureInitial(r);if(denied(effective,r))detach(r);
}
void noteUntrackedPlacement(const std::string& source,void* entity) {
    std::lock_guard<std::recursive_mutex> lock(mutex);if(!ready)return;
    if(coverageFault.empty())log("coverage-error unidentified-placement key=%s entity=%p",source.c_str(),entity);
    fault("Identified IPL created an entity without a source record: "+source,true);
}
void pump() {
    std::lock_guard<std::recursive_mutex> lock(mutex);if(!ready)return;
    if(!queued){reclaim();return;}
    const auto target=wanted;const auto request=view.requestedId;queued=false;view.pending=false;view.busy=true;
    view.removed=view.restored=view.rwReleased=view.modelsReleased=view.txdsReleased=view.resourcesShared=view.resourcesProtected=0;
    view.resourceCountsKnown=false;view.error=coverageFault;transitionFault=false;effective=target;
    std::map<std::string,std::pair<uint64_t,uint64_t>> changes;
    for(auto& [id,r]:records) {
        const bool hide=denied(target,r);
        if(!r.alive){r.suppressed=hide;continue;}
        if(!valid(r)){identityFailure(r,"pump");fault("Tracked pool identity changed without an observed destructor",true);invalidate(r);r.suppressed=hide;continue;}
        refreshModel(r);
        if(hide&&(!r.suppressed||*reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(r.entity)+0x4C))){auto old=view.removed;detach(r);changes[r.source].first+=view.removed-old;}
        else if(!hide&&r.suppressed){auto old=view.restored;attach(r);changes[r.source].second+=view.restored-old;}
    }
    const bool complete=coverageFault.empty()&&!transitionFault;
    if(complete){view.applied=target;view.appliedId=request;}
    reclaim();view.busy=false;view.status=complete?"Live native IPL policy applied; resource reclamation is conservative":"Partial lifecycle transition; last complete policy retained in status";recount();
    log("request-%s id=%llu enabled=%d allowed=%zu tracked=%llu present=%llu worldRemoved=%llu invalidated=%llu removed=%llu restored=%llu rwReleased=%llu modelsReleased=%llu txdsReleased=%llu resourcesShared=%llu resourcesProtected=%llu layoutKnown=%d error=%s",
        complete?"complete":"partial",request,target.enabled,target.allowed.size(),view.tracked,view.worldPresent,view.worldRemoved,view.invalidated,view.removed,view.restored,view.rwReleased,view.modelsReleased,view.txdsReleased,view.resourcesShared,view.resourcesProtected,view.resourceCountsKnown,view.error.c_str());
    for(const auto& [source,n]:changes)if(n.first||n.second)log("request-source id=%llu key=%s removed=%llu restored=%llu",request,source.c_str(),n.first,n.second);
}
} // namespace nativeipl::live
