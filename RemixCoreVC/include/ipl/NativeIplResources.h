#pragma once
#include <cstdint>
#include <vector>

namespace nativeipl::resources {
struct Candidate {
    int modelId=-1;
    // Caller must inspect every captured origin AND native entity pool. An
    // allowed/untracked entity, incomplete scan or unknown origin means false.
    bool exclusivelySuppressed=false;
};
struct Result {
    std::uint32_t considered=0, modelsReleased=0, txdsReleased=0;
    std::uint32_t retainedReferenced=0, retainedShared=0, retainedProtected=0;
    std::uint32_t retainedUnloaded=0, retainedUnknown=0;
    // Native streaming accounting (CD sectors), NOT heap/working-set/VRAM bytes.
    std::uint64_t streamingBytesReleased=0;
    bool layoutKnown=false;
};
// Game thread only, after the entire detach batch has finished DeleteRwObject,
// outside rendering/stream conversion. Requires verified retail NoIPL hooks.
// Never edits flags/refcounts, evicts global LRU resources, or deletes TXD slots.
Result reclaim(const std::vector<Candidate>& candidates);
// Queues this native model with flags=0; true means accepted, not RW readiness.
bool requestForRestore(int modelId);

namespace detail {
inline bool loadedResourceReleased(unsigned before,unsigned after) { return before==1&&after==0; }
enum class Decision { Release, Shared, Unknown, Unloaded, Referenced, Protected };
struct Snapshot {
    bool exclusive=false, known=false, nativeSimple=false, streamable=false;
    unsigned modelState=0, modelFlags=0, modelRefs=0;
    unsigned txdState=0, txdFlags=0;
    int txdRefs=0;
    bool txdLoaded=false, txdRequested=false;
};
inline Decision decide(const Snapshot& s) {
    if(!s.exclusive) return Decision::Shared;
    if(!s.known || !s.nativeSimple || !s.streamable) return Decision::Unknown;
    if(s.modelState!=1) return Decision::Unloaded;
    if(s.modelRefs) return Decision::Referenced;
    // Zero flags deliberately avoids SDK enum differences and unknown pins.
    if(s.modelFlags || s.txdFlags || s.txdRequested) return Decision::Protected;
    if(s.txdState!=1 || !s.txdLoaded || s.txdRefs<=0) return Decision::Unknown;
    return Decision::Release;
}
}
}
