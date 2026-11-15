#include "NativeIplResources.h"
#include "NativeIplResourceMvl.h"
#include <cstdio>
#include <cstdlib>
using namespace nativeipl::resources::detail;
static unsigned checks=0;
static void require(bool pass) {++checks;if(!pass){std::fprintf(stderr,"resource adapter failed case %u\n",checks);std::exit(1);}}
static void expect(const Snapshot& s,Decision wanted) {
    ++checks;if(decide(s)!=wanted) {std::fprintf(stderr,"resource policy failed case %u\n",checks);std::exit(1);}
}
int main() {
    Snapshot ready;ready.exclusive=true;ready.known=true;ready.nativeSimple=true;ready.streamable=true;
    ready.modelState=ready.txdState=1;ready.txdRefs=1;ready.txdLoaded=true;
    expect(ready,Decision::Release);
    auto s=ready;s.exclusive=false;expect(s,Decision::Shared);
    s=ready;s.known=false;expect(s,Decision::Unknown);
    s=ready;s.nativeSimple=false;expect(s,Decision::Unknown);
    s=ready;s.streamable=false;expect(s,Decision::Unknown);
    for(unsigned state:{0u,2u,3u,4u,255u}) {s=ready;s.modelState=state;expect(s,Decision::Unloaded);}
    for(unsigned refs:{1u,12u,65535u}) {s=ready;s.modelRefs=refs;expect(s,Decision::Referenced);}
    // Every flag, including flags not named in our SDK, is a retention reason.
    for(unsigned bit=1;bit<=128;bit<<=1) {
        s=ready;s.modelFlags=bit;expect(s,Decision::Protected);
        s=ready;s.txdFlags=bit;expect(s,Decision::Protected);
    }
    s=ready;s.txdRequested=true;expect(s,Decision::Protected);
    for(unsigned state:{0u,2u,3u,4u,255u}) {s=ready;s.txdState=state;expect(s,Decision::Unknown);}
    for(int refs:{0,-1,-2147483647}) {s=ready;s.txdRefs=refs;expect(s,Decision::Unknown);}
    s=ready;s.txdLoaded=false;expect(s,Decision::Unknown);
    // Shared TXD with positive foreign refs remains protected by native refs;
    // the exclusive model can be discarded without decrementing foreign refs.
    s=ready;s.txdRefs=200000;expect(s,Decision::Release);
    require(validResourceCapacities(6500,1385,138500,138500));
    require(validResourceCapacities(9000,2000,10000,10000));
    require(!validResourceCapacities(6500,138500,1385,1385));
    require(!validResourceCapacities(6500,1385,138500,138501));
    require(!validResourceCapacities(6500,0,138500,138500));
    require(!validResourceCapacities(-1,1385,138500,138500));
    require(nativeTxdSlot(1384,138500,1385));
    require(!nativeTxdSlot(1385,138500,1385));
    require(!nativeTxdSlot(900,900,1385));
    require(!nativeTxdSlot(-1,138500,1385));
    require(loadedResourceReleased(1,0));
    require(!loadedResourceReleased(1,1)); // MVL-owned ID: wrapper returns without native removal.
    require(!loadedResourceReleased(1,2));
    require(!loadedResourceReleased(0,0)); // Already absent is not a newly released resource.
    for(const auto& signature:mvlCode)for(uint32_t base:{0x10000000u,0x6ad90000u}) {
        auto bytes=relocatedMvlCode(signature,base);
        require(mvlCodeMatches(signature,base,bytes.data(),bytes.size()));
        require(!mvlCodeMatches(signature,base,bytes.data(),bytes.size()-1));
        // Every code/operand byte is mandatory, not a first-opcode whitelist.
        for(size_t i=0;i<bytes.size();++i){bytes[i]^=1;require(!mvlCodeMatches(signature,base,bytes.data(),bytes.size()));bytes[i]^=1;}
        require(!mvlCodeMatches(signature,base+0x10000,bytes.data(),bytes.size()));
    }
    std::printf("NativeIplResources policy and adapter: %u checks passed\n",checks);
}
