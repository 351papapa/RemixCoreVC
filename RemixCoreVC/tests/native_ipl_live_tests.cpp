// Actual live lifecycle callbacks, synthetic pools/native callbacks. No game process.
#include "../source/ipl/NativeIplLive.cpp"
#include <cstdlib>
#include <iostream>
namespace noipl { bool Policy::allows(std::string_view key) const{return allowed.count(std::string(key))!=0;} }
namespace nativeipl::resources {
std::vector<Candidate> lastCandidates;
std::vector<int> requestedModels;
Result reclaim(const std::vector<Candidate>& c){lastCandidates=c;Result r;r.layoutKnown=true;r.considered=unsigned(c.size());for(const auto& x:c)if(!x.exclusivelySuppressed)++r.retainedShared;return r;}
bool requestForRestore(int model){requestedModels.push_back(model);return true;}
}
namespace {
using namespace nativeipl::live;
struct Memory {uint32_t header[4]{};std::vector<unsigned char> data;std::array<unsigned char,4> flags;};
Memory memories[4];
uintptr_t vt[7]{};
int adds=0,removes=0,deletedRw=0,dtors=0,realCalls=0,dummyCalls=0,shutdownCalls=0,checks=0;
bool removedBigBeforeFlagClear=false,addedBigAfterFlagRestore=false;
void expect(bool b,const char* what){++checks;if(!b){std::cerr<<"FAIL "<<what<<'\n';std::exit(1);}std::cout<<"PASS "<<what<<'\n';}
void __cdecl add(void* p){++adds;if(*reinterpret_cast<unsigned char*>(reinterpret_cast<uintptr_t>(p)+0x52)&0x40)addedBigAfterFlagRestore=true;}
void __cdecl remove(void* p){++removes;if(*reinterpret_cast<unsigned char*>(reinterpret_cast<uintptr_t>(p)+0x52)&0x40)removedBigBeforeFlagClear=true;}
void __fastcall fakeDeleteRw(void* p,void*){++deletedRw;*reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(p)+0x4C)=0;}
void __fastcall failedDeleteRw(void*,void*){}
void freeSlot(void* ptr){for(unsigned k=0;k<4;++k){const auto a=reinterpret_cast<uintptr_t>(ptr),base=reinterpret_cast<uintptr_t>(memories[k].data.data());if(a>=base&&a<base+memories[k].data.size()){memories[k].flags[(a-base)/pools[k].stride]|=0x80;return;}}}
void* __fastcall dtor(void* p,void*){++dtors;freeSlot(p);return p;}
void* allocate(unsigned k,unsigned slot,int model,float x=10.f,uint8_t b51=1,uint8_t b52=4){
    auto& m=memories[k];m.flags[slot]=uint8_t(((m.flags[slot]&127)+1)&127);
    auto p=m.data.data()+slot*pools[k].stride;std::memset(p,0,pools[k].stride);
    *reinterpret_cast<uintptr_t*>(p)=reinterpret_cast<uintptr_t>(vt);
    *reinterpret_cast<int16_t*>(p+0x5C)=int16_t(model);p[0x50]=pools[k].type;p[0x51]=b51;p[0x52]=b52;
    *reinterpret_cast<float*>(p+4)=1;*reinterpret_cast<float*>(p+0x18)=1;*reinterpret_cast<float*>(p+0x2C)=1;
    *reinterpret_cast<float*>(p+0x34)=x;*reinterpret_cast<float*>(p+0x38)=20;*reinterpret_cast<float*>(p+0x3C)=30;
    return p;
}
uint64_t create(const char* source,void* p,int model){auto id=beginPlacement(source,"fixture",model);bindPlacement(id,p);worldAdd(p);finishPlacement(id);return id;}
void __cdecl toReal(void* old){++realCalls;const int model=*reinterpret_cast<int16_t*>(reinterpret_cast<uintptr_t>(old)+0x5C);void* target=allocate(1,0,model);worldRemove(old);entityDtor(old,nullptr);convertedAdd(target);}
void __cdecl toDummy(void* old){++dummyCalls;const int model=*reinterpret_cast<int16_t*>(reinterpret_cast<uintptr_t>(old)+0x5C);void* target=allocate(0,1,model,10.f,0,4);worldRemove(old);entityDtor(old,nullptr);convertedAdd(target);}
void __cdecl badConvert(void* old){worldRemove(old);entityDtor(old,nullptr);}
void __cdecl shutdown(){++shutdownCalls;std::vector<void*> ptrs;for(const auto& [id,r]:records)if(r.alive&&r.inWorld)ptrs.push_back(r.entity);for(void* p:ptrs){worldRemove(p);entityDtor(p,nullptr);}}
void apply(const noipl::Policy& p){expect(queuePolicy(p).accepted,"policy request accepted");pump();}
}
int main(){
    using namespace nativeipl::live;
    expect(!isSuppressed(reinterpret_cast<void*>(123))&&!isRecordSuppressed(0)&&!recordId(reinterpret_cast<void*>(123)),"inactive and zero identities pass through");
    for(uintptr_t base:{uintptr_t(0x940000),uintptr_t(0x970000)})expect(VirtualAlloc(reinterpret_cast<void*>(base),65536,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE)==reinterpret_cast<void*>(base),"synthetic global map allocated");
    for(unsigned k=0;k<4;++k){auto& m=memories[k];m.flags.fill(0x80);m.data.resize(pools[k].stride*4);m.header[0]=uint32_t(reinterpret_cast<uintptr_t>(m.data.data()));m.header[1]=uint32_t(reinterpret_cast<uintptr_t>(m.flags.data()));m.header[2]=4;m.header[3]=uint32_t(-1);*reinterpret_cast<uint32_t*>(pools[k].global)=uint32_t(reinterpret_cast<uintptr_t>(m.header));}
    vt[6]=reinterpret_cast<uintptr_t>(&fakeDeleteRw);
    originalAdd=&add;originalRemove=&remove;originalDtor=reinterpret_cast<DtorFn>(&dtor);originalReal=&toReal;originalDummy=&toDummy;originalShutdown=&shutdown;
    noipl::Policy off;off.valid=true;activate(off);noipl::Policy on=off;on.enabled=true;
    void* initial=allocate(0,0,345);*reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(initial)+0x4C)=1234;
    const auto id=create("native:a.ipl",initial,345);
    expect(recordId(initial)==id&&records.at(id).inWorld,"creation gets exact source/pool identity");
    const int initialAdds=adds;worldAdd(initial);expect(adds==initialAdds,"duplicate native world Add suppressed");
    expect(stableSourceRecordId(reinterpret_cast<uintptr_t>(initial),345,0,0,0,10,20,30)==id,"provider initial transform matches");
    expect(!stableSourceRecordId(reinterpret_cast<uintptr_t>(initial),345,0,0,0,11,20,30),"provider different transform rejected");
    apply(on);expect(isSuppressed(initial)&&!records.at(id).inWorld&&deletedRw==1,"hide actually removes world and destroys RW");
    const int beforeRepeat=removes;apply(on);expect(removes==beforeRepeat,"repeated hide does not remove twice");
    convertReal(initial);expect(realCalls==0,"hidden Dummy to Real conversion blocked before native allocation");
    apply(off);expect(!isSuppressed(initial)&&records.at(id).inWorld,"restore re-adds retained entity");
    const int beforeAddRepeat=adds;apply(off);expect(adds==beforeAddRepeat,"repeated restore does not add twice");
    convertReal(initial);void* object=records.at(id).entity;
    expect(realCalls==1&&recordId(object)==id&&object!=initial&&!recordId(initial),"Dummy to Object transfer retains stable record");
    expect(stableSourceRecordId(reinterpret_cast<uintptr_t>(initial),345,0,0,0,10,20,30)==id,"converted source may bind while initial slot is free");
    void* reused=allocate(0,0,999);
    expect(!recordId(reused)&&!isSuppressed(reused)&&!stableSourceRecordId(reinterpret_cast<uintptr_t>(initial),345,0,0,0,10,20,30),"unknown occupied reuse cannot inherit old source or historical binding");freeSlot(reused);
    apply(on);const int removedAtHidden=removes;convertDummy(object);void* dummy=records.at(id).entity;
    expect(dummyCalls==1&&recordId(dummy)==id&&isSuppressed(dummy)&&!recordId(object),"hidden Object to Dummy still frees old slot and transfers source");
    expect(removes==removedAtHidden&&!records.at(id).inWorld,"hidden conversion does not remove absent world entry or add destination");
    apply(off);expect((*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(dummy)+0x51)&1)==0,"restore uses new Dummy collision flags, not old Object flags");
    void* duplicate=allocate(0,0,345);const auto duplicateId=create("native:b.ipl",duplicate,345);
    expect(duplicateId!=id&&!stableSourceRecordId(reinterpret_cast<uintptr_t>(initial),345,0,0,0,10,20,30),"same historical pointer/model/transform across sources is ambiguous");
    void* big=allocate(2,0,474,40.f,1,0xC4);const auto bigId=create("native:big.ipl",big,474);
    removedBigBeforeFlagClear=false;apply(on);
    expect(removedBigBeforeFlagClear&&(*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(big)+0x52)==0x80),"big world removal precedes clearing retail bit6 and visibility; bit7 retained");
    addedBigAfterFlagRestore=false;apply(off);expect(addedBigAfterFlagRestore&&*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(big)+0x52)==0xC4,"restore flags before correct big-list Add");
    apply(on);const auto oldNext=nextRecord;const int oldDtors=dtors;worldShutdown();
    expect(shutdownCalls==1&&dtors>oldDtors&&records.empty()&&entities.empty()&&initialPointers.empty(),"full shutdown rejoins hidden shells for native destructors and clears epoch");
    expect(nextRecord==oldNext&&!isRecordSuppressed(bigId),"shutdown does not reuse record IDs or retain stale cached bindings");
    apply(off);void* bad=allocate(0,0,123);const auto badId=create("native:fault.ipl",bad,123);originalReal=&badConvert;
    convertReal(bad);expect(!coverageFault.empty()&&!recordId(bad)&&!records.at(badId).alive,"missing conversion destination is a sticky coverage fault");
    const auto completedId=snapshot().appliedId;apply(on);expect(snapshot().appliedId==completedId&&!snapshot().error.empty(),"failed transition cannot overwrite last complete policy");
    apply(off);expect(!snapshot().error.empty()&&snapshot().appliedId==completedId,"subsequent request does not erase coverage fault");
    worldShutdown();originalReal=&toReal;apply(off);
    noteUntrackedPlacement("native:untracked.ipl",reinterpret_cast<void*>(321));
    const auto beforeUntracked=snapshot().appliedId;apply(on);
    expect(!coverageFault.empty()&&snapshot().appliedId==beforeUntracked,"untracked produced placement is sticky and cannot claim full apply");
    worldShutdown();apply(off);
    void* rwFailure=allocate(0,0,234);const auto rwId=create("native:rw.ipl",rwFailure,234);
    *reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(rwFailure)+0x4C)=1234;vt[6]=reinterpret_cast<uintptr_t>(&failedDeleteRw);
    const auto beforeFailure=snapshot().appliedId;apply(on);
    expect(isSuppressed(rwFailure)&&snapshot().appliedId==beforeFailure&&!snapshot().error.empty(),"RW release failure is partial even after successful world removal");
    vt[6]=reinterpret_cast<uintptr_t>(&fakeDeleteRw);apply(on);
    expect(snapshot().appliedId>beforeFailure&&snapshot().error.empty()&&!*reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(rwFailure)+0x4C),"retry can finish a transient RW failure without duplicate world removal");
    worldRemove(rwFailure);const int beforeForeignRestore=adds;apply(off);
    expect(adds==beforeForeignRestore&&!records.at(rwId).inWorld&&!records.at(rwId).savedFlags,"restore does not override a foreign world removal but restores owned flags");
    entityDtor(rwFailure,nullptr);void* reusedAfterDeath=allocate(0,0,234);
    expect(!recordId(reusedAfterDeath)&&!isSuppressed(reusedAfterDeath)&&!stableSourceRecordId(reinterpret_cast<uintptr_t>(reusedAfterDeath),234,0,0,0,10,20,30),"destructor tombstone cannot bind or suppress a reused independent entity");
    worldShutdown();apply(off);
    void* swapped=allocate(2,0,6000);const auto swappedId=create("native:swap.ipl",swapped,6000);
    *reinterpret_cast<int16_t*>(reinterpret_cast<uintptr_t>(swapped)+0x5C)=6001;
    expect(recordId(swapped)==swappedId&&records.at(swappedId).model==6001&&coverageFault.empty(),"in-place native building model change retains exact source identity");
    expect(stableSourceRecordId(reinterpret_cast<uintptr_t>(swapped),6000,0,0,0,10,20,30)==swappedId&&!stableSourceRecordId(reinterpret_cast<uintptr_t>(swapped),6001,0,0,0,10,20,30),"provider binding preserves initial model instead of following replacement");
    noipl::Policy selective=on;selective.allowed.insert("native:share.ipl");apply(selective);
    expect(records.at(swappedId).suppressed&&snapshot().error.empty(),"source policy removes a building after its model replacement");
    *reinterpret_cast<int16_t*>(reinterpret_cast<uintptr_t>(swapped)+0x5C)=6002;
    expect(recordId(swapped)==swappedId&&pendingReclaim.count(6001)&&pendingReclaim.count(6002),"hidden replacement contributes both old and new models to reclaim");
    void* shared=allocate(2,1,6001);const auto sharedId=create("native:share.ipl",shared,6001);
    *reinterpret_cast<int16_t*>(reinterpret_cast<uintptr_t>(shared)+0x5C)=6002;
    reclaim();bool sawOld=false,sawNewShared=false;
    for(const auto& c:nativeipl::resources::lastCandidates){if(c.modelId==6001)sawOld=c.exclusivelySuppressed;if(c.modelId==6002)sawNewShared=!c.exclusivelySuppressed;}
    expect(sawOld&&sawNewShared&&records.at(sharedId).model==6002,"reclaim refreshes allowed model swaps before evaluating old/new sharing");
    nativeipl::resources::requestedModels.clear();apply(off);
    expect(nativeipl::resources::requestedModels.size()==1&&nativeipl::resources::requestedModels.front()==6002,"restore requests the current replacement model, never the initial model");
    expect(stableSourceRecordId(reinterpret_cast<uintptr_t>(swapped),6000,0,0,0,10,20,30)==swappedId,"initial provider binding stays stable through hide replacement and restore");
    ++memories[2].flags[0];
    expect(!recordId(swapped)&&!coverageFault.empty(),"generation change still invalidates despite mutable model support");
    worldShutdown();apply(off);void* wrongType=allocate(2,0,6010);create("native:type.ipl",wrongType,6010);
    *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(wrongType)+0x50)=4;
    expect(!recordId(wrongType)&&!coverageFault.empty(),"entity type change remains a strict identity failure");
    std::cout<<"PASS "<<checks<<" lifecycle assertions (synthetic x86 pools; not gameplay or GPU execution)\n";
}
