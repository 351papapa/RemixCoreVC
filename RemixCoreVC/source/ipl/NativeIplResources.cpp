#include "NativeIplResources.h"
#include "NativeIplResourceMvl.h"
#include "NativeIplPatch.h"
#include <algorithm>
#include <bcrypt.h>
#pragma comment(lib,"bcrypt.lib")

namespace nativeipl::resources {
namespace {
// Read the live operands on every batch. FLA relocates the arrays and changes
// file-ID boundaries; none of the vanilla 6500/1385 limits is used here.
struct Layout {
    uintptr_t models=0, streaming=0, txdObjects=0, txdFlags=0;
    int modelCount=0, txdStreamEnd=0, txdStreamCapacity=0, txdPoolCapacity=0, txdPoolSize=0;
};
template<class T> bool read(uintptr_t address,T& out) {
    if(!patch::readable(reinterpret_cast<const void*>(address),sizeof(T))) return false;
    std::memcpy(&out,reinterpret_cast<const void*>(address),sizeof(T)); return true;
}
template<size_t N> bool code(uintptr_t address,const unsigned char (&expected)[N]) {
    return patch::readable(reinterpret_cast<const void*>(address),N) &&
        !std::memcmp(reinterpret_cast<const void*>(address),expected,N);
}
bool equalOperand(uintptr_t address,uintptr_t value) {
    uint32_t actual=0;return read(address,actual) && actual==value;
}
bool knownMvl(HMODULE module) {
    // Hash once per loaded module; all relevant live code is checked every use.
    static HMODULE checked=nullptr;static std::wstring checkedPath;static bool known=false;
    wchar_t path[32768]{};if(!GetModuleFileNameW(module,path,32768))return false;
    if(module==checked&&checkedPath==path)return known;checked=module;checkedPath=path;known=false;
    HANDLE file=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,0,nullptr);
    if(file==INVALID_HANDLE_VALUE)return false;
    BCRYPT_ALG_HANDLE alg=nullptr;BCRYPT_HASH_HANDLE hash=nullptr;unsigned char result[32]{};
    bool ok=BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,0)>=0;
    if(ok)ok=BCryptCreateHash(alg,&hash,nullptr,0,nullptr,0,0)>=0;
    unsigned char data[16384];DWORD got=0;
    while(ok){if(!ReadFile(file,data,sizeof(data),&got,nullptr)){ok=false;break;}if(!got)break;ok=BCryptHashData(hash,data,got,0)>=0;}
    if(ok)ok=BCryptFinishHash(hash,result,32,0)>=0;
    if(hash)BCryptDestroyHash(hash);if(alg)BCryptCloseAlgorithmProvider(alg,0);CloseHandle(file);
    constexpr char hex[]="0123456789abcdef";
    for(size_t i=0;i<32&&ok;++i)ok=hex[result[i]>>4]==detail::mvlSha256[i*2]&&hex[result[i]&15]==detail::mvlSha256[i*2+1];
    known=ok;return known;
}
bool mvlEntries() {
    auto module=GetModuleHandleW(L"vehmod_retail.dll");if(!module||!knownMvl(module))return false;
    const uintptr_t base=reinterpret_cast<uintptr_t>(module);
    for(const auto& s:detail::mvlCode){const size_t size=std::strlen(s.hex)/2;
        if(!patch::readable(reinterpret_cast<void*>(base+s.rva),size)||
           !detail::mvlCodeMatches(s,uint32_t(base),reinterpret_cast<unsigned char*>(base+s.rva),size))return false;}
    const auto request=patch::branch(0x40E310,base+0x934A0,5,0xE9);
    const auto remove=patch::branch(0x40D6E0,base+0x934E0,5,0xE9);
    constexpr unsigned char requestTail[]={0x56,0x57,0x55};
    constexpr unsigned char removeTail[]={0x56,0x55,0x89,0xdd,0x8d,0x6c,0xad,0x00,0x8d,0x2c,0xad,0,0,0,0,0x8a,0x85};
    return patch::readable(reinterpret_cast<void*>(0x40E310),5)&&patch::readable(reinterpret_cast<void*>(0x40D6E0),5)&&
        !std::memcmp(reinterpret_cast<void*>(0x40E310),request.data(),5)&&!std::memcmp(reinterpret_cast<void*>(0x40D6E0),remove.data(),5)&&
        code(0x40E315,requestTail)&&code(0x40D6E5,removeTail);
}
bool layout(Layout& l) {
    static_assert(sizeof(void*)==4,"VC resource layout requires Win32");
    constexpr unsigned char stackCompare[]={0x81,0x3c,0x24}, ecxCompare[]={0x81,0xf9};
    constexpr unsigned char loadTable[]={0x8b,0x04,0x85}, instTable[]={0x8b,0x3c,0x85};
    constexpr unsigned char streamBase[]={0xbb}, txdAdd[]={0x8d,0x83}, cmpEbx[]={0x81,0xfb};
    constexpr unsigned char removeHead[]={0x53,0x8b,0x5c,0x24,0x08,0x56,0x55,0x89,0xdd,0x8d,0x6c,0xad,0x00,0x8d,0x2c,0xad,0,0,0,0,0x8a,0x85};
    constexpr unsigned char removeLookup[]={0x8b,0x0c,0x9d};
    constexpr unsigned char removeVirtual[]={0x8b,0x31,0xff,0x56,0x08};
    constexpr unsigned char requestHead[]={0x8b,0x4c,0x24,0x04,0x53,0x56,0x57,0x55};
    constexpr unsigned char usedHead[]={0x53,0x8b,0x1d};
    constexpr unsigned char usedTableA[]={0x8b,0x14,0xad},usedTableB[]={0x8b,0x14,0x9d};
    constexpr unsigned char usedBase[]={0x81,0xea},usedLimit[]={0x81,0xfd};
    constexpr unsigned char txdRefHead[]={0x53,0x56,0x8b,0x35,0x4c,0x6a,0x9b,0x00};
    // TXD retail refs are a 32-bit int at +4. The bundled SDK's ushort/name
    // layout is unsuitable here. Native pool element stride is 0x1c.
    constexpr unsigned char txdRefDecrement[]={0xff,0x4a,0x04,0x83,0x7a,0x04,0x00,0x7f,0x0d};
    if(!code(0x40B815,stackCompare)||!code(0x40B821,loadTable)||!code(0x48AC94,instTable)||
       !code(0x40B6E2,streamBase)||!code(0x40E37C,ecxCompare)||!code(0x580A45,txdAdd)||
       !code(0x41065D,cmpEbx)||!code(0x580FD4,cmpEbx)||
       !code(0x40D706,cmpEbx)||!code(0x40D70E,removeLookup)||!code(0x40D728,cmpEbx)||!code(0x40D740,cmpEbx)||
       !code(0x40D715,removeVirtual)||!code(0x40CA90,usedHead)||
       !code(0x40CAAB,usedBase)||!code(0x40CABD,usedLimit)||!code(0x40CAC5,usedTableA)||
       !code(0x40CAFC,usedLimit)||!code(0x40CB04,usedTableA)||!code(0x40CB24,cmpEbx)||
       !code(0x40CB2C,usedTableB)||!code(0x580A10,txdRefHead)||!code(0x580A3C,txdRefDecrement)) return false;
    if(!(code(0x40D6E0,removeHead)&&code(0x40E310,requestHead))&&!mvlEntries())return false;
    if(!read(0x40B818,l.modelCount)||!read(0x40B824,l.models)||!read(0x40B6E3,l.streaming)||
       !read(0x41065F,l.txdPoolCapacity)||!read(0x40D72A,l.txdStreamEnd)||l.modelCount<=0||
       l.modelCount>1000000||l.txdStreamEnd<=l.modelCount||l.txdStreamEnd>1000000)return false;
    l.txdStreamCapacity=l.txdStreamEnd-l.modelCount;
    for(auto a:{0x40E37Eu,0x580A47u,0x40D708u,0x40D722u,0x40CABFu,0x40CAFEu,0x40CB26u})
        if(!equalOperand(a,l.modelCount)) return false;
    for(auto a:{0x48AC97u,0x40D711u,0x40CAC8u,0x40CB07u,0x40CB2Fu,0x40E387u})
        if(!equalOperand(a,l.models)) return false;
    if(!equalOperand(0x580FD6,l.txdPoolCapacity)||!equalOperand(0x58102D,l.txdPoolCapacity)||
       !equalOperand(0x40D742,l.txdStreamEnd)||
       !equalOperand(0x40D732,uint32_t(-l.modelCount))||
       !equalOperand(0x40CAAD,l.streaming)||!equalOperand(0x40D6F6,l.streaming+8)||
       !equalOperand(0x40E32B,l.streaming+8)||!equalOperand(0x40D777,l.streaming+16)||
       !equalOperand(0x40D887,l.streaming+8)) return false;
    uintptr_t pool=0;
    if(!read(0x9B6A4C,pool)||!pool||!read(pool,l.txdObjects)||!read(pool+4,l.txdFlags)||
       !read(pool+8,l.txdPoolSize)||!detail::validResourceCapacities(l.modelCount,l.txdStreamCapacity,l.txdPoolCapacity,l.txdPoolSize)) return false;
    return patch::readable(reinterpret_cast<void*>(l.models),size_t(l.modelCount)*4) &&
        patch::readable(reinterpret_cast<void*>(l.streaming),size_t(l.txdStreamEnd)*20) &&
        patch::readable(reinterpret_cast<void*>(l.txdObjects),size_t(l.txdPoolSize)*28) &&
        patch::readable(reinterpret_cast<void*>(l.txdFlags),size_t(l.txdPoolSize));
}
struct Entry { unsigned char state=0,flags=0; uint32_t sectors=0; };
bool entry(const Layout& l,int id,Entry& e) {
    if(id<0||id>=l.txdStreamEnd) return false;
    const uintptr_t p=l.streaming+uintptr_t(id)*20;
    return read(p+8,e.state)&&read(p+9,e.flags)&&read(p+16,e.sectors)&&e.state<=4;
}
struct Model {uintptr_t info=0;unsigned char type=0;unsigned short refs=0;short txd=-1;};
bool model(const Layout& l,int id,Model& m) {
    return id>=0&&id<l.modelCount&&read(l.models+uintptr_t(id)*4,m.info)&&m.info&&
        read(m.info+0x19,m.type)&&read(m.info+0x24,m.refs)&&read(m.info+0x26,m.txd);
}
bool txd(const Layout& l,int slot,uintptr_t& dictionary,int& refs,unsigned char& generation) {
    if(!detail::nativeTxdSlot(slot,l.txdPoolSize,l.txdStreamCapacity)||!read(l.txdFlags+slot,generation)||(generation&0x80)) return false;
    return read(l.txdObjects+uintptr_t(slot)*28,dictionary)&&read(l.txdObjects+uintptr_t(slot)*28+4,refs);
}
using Used=bool(__cdecl*)(int);
using Remove=void(__cdecl*)(int);
using Request=void(__cdecl*)(int,int);
}

Result reclaim(const std::vector<Candidate>& candidates) {
    Result r; Layout l;r.layoutKnown=layout(l);
    auto unique=candidates;
    std::sort(unique.begin(),unique.end(),[](const Candidate& a,const Candidate& b){return a.modelId<b.modelId;});
    for(size_t n=0;n<unique.size();) {
        Candidate c=unique[n++];
        while(n<unique.size()&&unique[n].modelId==c.modelId) c.exclusivelySuppressed&=unique[n++].exclusivelySuppressed;
        ++r.considered; detail::Snapshot s;s.exclusive=c.exclusivelySuppressed;
        Model m;Entry me,te;uintptr_t dictionary=0;int refs=0;unsigned char generation=0;
        if(r.layoutKnown&&model(l,c.modelId,m)&&entry(l,c.modelId,me)&&
           txd(l,m.txd,dictionary,refs,generation)&&entry(l,l.modelCount+m.txd,te)) {
            s.known=true;s.nativeSimple=m.type==1||m.type==3;s.streamable=me.sectors!=0;
            s.modelState=me.state;s.modelFlags=me.flags;s.modelRefs=m.refs;
            s.txdState=te.state;s.txdFlags=te.flags;s.txdRefs=refs;s.txdLoaded=dictionary!=0;
            if(s.exclusive&&s.nativeSimple&&s.streamable&&me.state==1&&!me.flags&&!m.refs&&te.state==1&&!te.flags&&refs>0&&dictionary)
                s.txdRequested=reinterpret_cast<Used>(0x40CA90)(m.txd);
        }
        switch(detail::decide(s)) {
        case detail::Decision::Shared: ++r.retainedShared;continue;
        case detail::Decision::Unknown: ++r.retainedUnknown;continue;
        case detail::Decision::Unloaded: ++r.retainedUnloaded;continue;
        case detail::Decision::Referenced: ++r.retainedReferenced;continue;
        case detail::Decision::Protected: ++r.retainedProtected;continue;
        case detail::Decision::Release: break;
        }
        // No UI or worker runs here; the game thread owns model/streaming state.
        // Delete the template through native RemoveModel, which balances TXD
        // references and may unload the last dictionary itself. Never fake refs.
        reinterpret_cast<Remove>(0x40D6E0)(c.modelId);
        Entry after;
        if(entry(l,c.modelId,after)&&detail::loadedResourceReleased(me.state,after.state)) {
            ++r.modelsReleased;r.streamingBytesReleased+=uint64_t(me.sectors)*2048;
        } else ++r.retainedUnknown;
        uintptr_t afterDictionary=0;int afterRefs=0;unsigned char afterGeneration=0;
        if(txd(l,m.txd,afterDictionary,afterRefs,afterGeneration)&&afterGeneration==generation&&
           !afterDictionary&&entry(l,l.modelCount+m.txd,after)&&detail::loadedResourceReleased(te.state,after.state)) {
            ++r.txdsReleased;r.streamingBytesReleased+=uint64_t(te.sectors)*2048;
        }
    }
    return r;
}
bool requestForRestore(int id) {
    Layout l;Model m;Entry e;
    if(!layout(l)||!model(l,id,m)||(m.type!=1&&m.type!=3)||!entry(l,id,e)||!e.sectors) return false;
    // No priority, DONT_REMOVE or SCRIPTOWNED flags; no synchronous global load.
    reinterpret_cast<Request>(0x40E310)(id,0);
    Entry after;return entry(l,id,after)&&after.state!=0;
}
}
