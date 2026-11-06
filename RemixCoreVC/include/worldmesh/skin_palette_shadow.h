#pragma once
#include "skin_pose.h"
#include "native_read_batch.h"
#include <algorithm>
#include <array>

namespace vcskin {
// A compare-and-write batch over game CPU memory. Contract: all ranges are
// validated writable and their bytes equal expected BEFORE any mutation. The
// callback either applies every span or leaves all bytes unchanged. It must not
// allocate/call game code after starting mutation. Render-thread lifetime is
// required; this is not a cross-thread synchronization primitive.
struct WriteSpan {Ptr address;const void* expected;const void* replacement;size_t bytes;};
struct WriteBatch {void* context=nullptr;bool (*apply)(void*,const WriteSpan*,size_t)=nullptr;};
enum class Publish { Clean, Published, ExternalChange, StaleFrame, Unavailable };
class PaletteShadow {
  struct Stamp {
    Ptr palette=0,hierarchy=0,engine=0;
    uint32_t frame=0;uint16_t currentFrame=0;
    bool sameNativeCache(const Stamp& other) const {
      return palette==other.palette && hierarchy==other.hierarchy && engine==other.engine &&
        frame==other.frame;
    }
  };
  struct State {
    Ptr hierarchy=0,engine=0;uint32_t frame=0,count=0;
    std::array<Matrix,256> palette{};
    bool valid=false;
  } logical{},pending{};
  Stamp observed{},pendingObserved{};
  std::array<uint8_t,256*sizeof(Matrix)> observedBytes{},pendingObservedBytes{};
  size_t observedSize=0,pendingObservedSize=0;
  bool observedValid=false,dirty=false;

  static bool stamp(const Memory& memory,Stamp& out) {
    vcreadbatch::Scope readBatch;
    Stamp value;
    if(!memory.read(0x78A0BC,value.palette) || !memory.read(0x78A0E4,value.hierarchy) ||
        !memory.read(0x78A0E8,value.frame) || !memory.read(0x7870C0,value.engine) ||
        !field(memory,value.engine,8,value.currentFrame))return false;
    out=value;return true;
  }
  bool unchanged(const Memory& memory,const Stamp& current) const {
    if(!observedValid || !observed.sameNativeCache(current))return false;
    if(!observedSize)return true;
    std::array<uint8_t,256*sizeof(Matrix)> now{};
    return memory.bytes(current.palette,now.data(),observedSize) &&
      std::memcmp(now.data(),observedBytes.data(),observedSize)==0;
  }
public:
  // Called instead of BuildPose. A pending result never changes the logical or
  // actual native cache until the single API draw has been accepted.
  Failure prepare(const Memory& memory,const MatrixOps& ops,const SkinView& view,Pose& result) {
    pending={};result={};
    if(!view.boneCount || view.boneCount>256 || !ops.frameLtm)return Failure::BoneCount;
    Stamp actual;
    if(!stamp(memory,actual) || !actual.palette)return Failure::Read;
    if(logical.valid && !unchanged(memory,actual)) {logical={};dirty=false;observedValid=false;}
    const size_t size=size_t(view.boneCount)*sizeof(Matrix);
    if(!memory.bytes(actual.palette,pendingObservedBytes.data(),size))return Failure::Read;
    pendingObserved=actual;pendingObservedSize=size;
    const bool shadowHit=logical.valid && logical.hierarchy==view.hierarchy &&
      logical.engine==actual.engine && logical.frame==actual.currentFrame && logical.count==view.boneCount;
    // Once direct has accepted a draw, its virtual last entry supersedes the
    // physical cache even on a MISS. Otherwise native B -> direct A -> direct B
    // could reuse stale B, whereas native execution would have recomputed it.
    // Keep the virtual entry across frame changes, including 16-bit wraparound.
    const bool nativeHit=!logical.valid && actual.hierarchy==view.hierarchy && actual.frame==actual.currentFrame;
    Pose pose;
    if(shadowHit || nativeHit) {
      Matrix world{};
      if(!ops.frameLtm(ops.context,view.atomicFrame,world) || !finite(world))return Failure::Matrix;
      pose.objectToWorld=Transpose(world);
      try {pose.nativeSsePalette.resize(view.boneCount);pose.bones.resize(view.boneCount);}
      catch(const std::bad_alloc&){return Failure::Allocation;}
      if(shadowHit)std::copy_n(logical.palette.begin(),view.boneCount,pose.nativeSsePalette.begin());
      else std::memcpy(pose.nativeSsePalette.data(),pendingObservedBytes.data(),size);
      for(uint32_t i=0;i<view.boneCount;++i) {
        if(!finite(pose.nativeSsePalette[i]))return Failure::Matrix;
        pose.bones[i]=Transpose(pose.nativeSsePalette[i]);
      }
    }else {
      const auto status=BuildPose(memory,ops,view,pose,true);
      if(status!=Failure::None)return status;
    }
    pending.hierarchy=view.hierarchy;pending.engine=actual.engine;pending.frame=actual.currentFrame;
    pending.count=view.boneCount;std::copy(pose.nativeSsePalette.begin(),pose.nativeSsePalette.end(),pending.palette.begin());
    pending.valid=true;result=std::move(pose);return Failure::None;
  }
  // No allocation and no game memory mutation after DrawInstance succeeded.
  void submitted() noexcept {
    if(!pending.valid)return;
    logical=pending;observed=pendingObserved;observedSize=pendingObservedSize;
    std::memcpy(observedBytes.data(),pendingObservedBytes.data(),observedSize);observedValid=true;
    dirty=observed.hierarchy!=logical.hierarchy || observed.frame!=logical.frame ||
      std::memcmp(observedBytes.data(),logical.palette.data(),observedSize)!=0;
    pending={};
  }
  void cancel() noexcept {pending={};}

  // Run on EVERY original-default fallback, including predicate rejection, just
  // before its trampoline. Publishes only an already-accepted direct draw's
  // CPU palette/cache key; no vertex/index buffer or GPU command is involved.
  Publish beforeOriginal(const Memory& memory,const WriteBatch& writer) {
    cancel();
    if(!dirty || !logical.valid)return Publish::Clean;
    Stamp current;
    if(!stamp(memory,current))return Publish::Unavailable;
    if(current.engine!=logical.engine) {clear();return Publish::StaleFrame;}
    if(!unchanged(memory,current)) {clear();return Publish::ExternalChange;}
    if(!writer.apply)return Publish::Unavailable;
    const uint32_t nativeFrame=logical.frame;
    const WriteSpan writes[]={
      {current.palette,observedBytes.data(),logical.palette.data(),size_t(logical.count)*sizeof(Matrix)},
      {0x78A0E4,&current.hierarchy,&logical.hierarchy,sizeof(uint32_t)},
      {0x78A0E8,&current.frame,&nativeFrame,sizeof(uint32_t)}
    };
    if(!writer.apply(writer.context,writes,3))return Publish::Unavailable;
    observed.hierarchy=logical.hierarchy;observed.frame=logical.frame;
    observedSize=size_t(logical.count)*sizeof(Matrix);
    std::memcpy(observedBytes.data(),logical.palette.data(),observedSize);
    dirty=false;return Publish::Published;
  }
  // Run after the original default callback returns, preserving its full x86
  // observable state (return EAX, volatile registers/flags and x87/SSE state).
  // The next prepare reads the current native cache for its own bone count.
  void afterOriginal() noexcept {clear();}
  void clear() noexcept {logical={};pending={};observedValid=false;observedSize=0;dirty=false;}
  bool needsPublication()const noexcept{return dirty;}
};
} // namespace vcskin
