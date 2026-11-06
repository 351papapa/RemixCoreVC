#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace vcretry {
enum class Failure {
  None, EntryState, MaterialArray, OpaquePlan, SplitDisabled, MaterialSlot,
  SurfaceShape, AtomicBudget, GlobalBudget, MaterialUnreadable, MaterialUnsupported,
  TextureBinding, TextureUnreadable, RasterExtension, TextureObject,
  TextureInterface, TextureHash, TextureChanged, CreateMaterial, CreateMesh, Exception,
  UnsupportedZeroLegacyMaterial, ProtocolProbe
};
inline const char* Name(Failure f) {
  switch(f) {
#define VC_RETRY_NAME(x) case Failure::x:return #x;
    VC_RETRY_NAME(None) VC_RETRY_NAME(EntryState) VC_RETRY_NAME(MaterialArray)
    VC_RETRY_NAME(OpaquePlan) VC_RETRY_NAME(SplitDisabled) VC_RETRY_NAME(MaterialSlot)
    VC_RETRY_NAME(SurfaceShape) VC_RETRY_NAME(AtomicBudget) VC_RETRY_NAME(GlobalBudget)
    VC_RETRY_NAME(MaterialUnreadable) VC_RETRY_NAME(MaterialUnsupported)
    VC_RETRY_NAME(TextureBinding) VC_RETRY_NAME(TextureUnreadable)
    VC_RETRY_NAME(RasterExtension) VC_RETRY_NAME(TextureObject)
    VC_RETRY_NAME(TextureInterface) VC_RETRY_NAME(TextureHash)
    VC_RETRY_NAME(TextureChanged) VC_RETRY_NAME(CreateMaterial)
    VC_RETRY_NAME(CreateMesh) VC_RETRY_NAME(Exception)
    VC_RETRY_NAME(UnsupportedZeroLegacyMaterial)
    VC_RETRY_NAME(ProtocolProbe)
#undef VC_RETRY_NAME
  }
  return "Unknown";
}
struct Result {
  Failure failure=Failure::None;
  uint32_t slot=UINT32_MAX;
  int64_t status=0;
  uint64_t expected=0,actual=0;
  uint32_t group=UINT32_MAX,zeroMaterialSurfaces=0;
  uint64_t zeroMaterialDraw=0;
  explicit operator bool()const{return failure==Failure::None;}
};
// Valid original legacy identity, currently unsupported by the advertised
// runtime extension. Do not manufacture a nonzero identity or call CreateMesh.
// Caller has already validated PlanOpaque and its contiguous run bounds.
template<class Draw> Result CheckLegacyGroup(const std::vector<Draw>& draws,size_t first,size_t count,uint32_t group,bool zeroMaterialSupported=false) {
  if(!count || first>draws.size() || count>draws.size()-first)return {Failure::SurfaceShape};
  Result result;
  for(size_t i=first;i<first+count;++i)if(draws[i].legacyDrawHash==draws[i].legacyGeometryHash) {
    if(zeroMaterialSupported && draws[i].legacyDrawHash && !draws[i].textureHash)continue;
    if(!result.zeroMaterialSurfaces) {
      result.failure=Failure::UnsupportedZeroLegacyMaterial;result.slot=draws[i].materialSlot;
      result.expected=draws[i].legacyDrawHash;result.actual=draws[i].legacyGeometryHash;
      result.group=group;result.zeroMaterialDraw=draws[i].legacyDrawHash;
    }
    ++result.zeroMaterialSurfaces;
  }
  return result;
}
inline bool CanAdmit(size_t used,size_t requested,size_t budget) {
  return used<=budget && requested<=budget-used;
}
inline Failure AddSurfaceBytes(size_t vertices,size_t indices,size_t vertexSize,size_t budget,size_t& total) {
  if(!vertices || !indices || indices%3 || !vertexSize)return Failure::SurfaceShape;
  if(total>budget || vertices>(budget-total)/vertexSize)return Failure::AtomicBudget;
  const auto afterVertices=total+vertices*vertexSize;
  if(indices>(budget-afterVertices)/sizeof(uint32_t))return Failure::AtomicBudget;
  total=afterVertices+indices*sizeof(uint32_t);return Failure::None;
}
template<class Draw> size_t CapturedBytes(const std::vector<Draw>& draws) {
  if(draws.capacity()>SIZE_MAX/sizeof(Draw))return SIZE_MAX;
  size_t bytes=draws.capacity()*sizeof(Draw);
  for(const auto& d:draws) {
    const size_t vertexSize=sizeof(typename decltype(d.vertices)::value_type);
    if(d.vertices.capacity()>(SIZE_MAX-bytes)/vertexSize)return SIZE_MAX;
    bytes+=d.vertices.capacity()*vertexSize;
    if(d.indices.capacity()>(SIZE_MAX-bytes)/sizeof(uint32_t))return SIZE_MAX;
    bytes+=d.indices.capacity()*sizeof(uint32_t);
  }
  return bytes;
}
template<class Draw> void DropCaptured(std::vector<Draw>& draws,size_t& entryBytes,size_t& totalBytes) noexcept {
  totalBytes-=entryBytes;entryBytes=0;
  std::vector<Draw>().swap(draws);
}
enum class Action { KeepCapture, Recapture, UntilInvalidated };
// Only immutable captured properties and the known zero-identity runtime
// contract are cached indefinitely (retired by existing mode/policy/lifetime reset).
// GPU failures and unsupported material observations are NOT permanent: a
// raster extension or COM resource can change without changing its RW pointer.
inline Action Classify(Failure failure) {
  switch(failure) {
  case Failure::OpaquePlan:case Failure::SplitDisabled:case Failure::MaterialSlot:
  case Failure::SurfaceShape:case Failure::AtomicBudget:
  case Failure::UnsupportedZeroLegacyMaterial:case Failure::ProtocolProbe:return Action::UntilInvalidated;
  case Failure::TextureChanged:case Failure::TextureBinding:return Action::Recapture;
  default:return Action::KeepCapture;
  }
}
constexpr uint64_t CaptureLifetime=1800;
struct Decision {Action action;uint64_t retry;};
inline Decision Decide(Failure f,uint32_t attempt,uint64_t capturedAt,uint64_t now) {
  auto action=Classify(f);
  if(action==Action::UntilInvalidated)return {action,UINT64_MAX};
  // Bounded exponential backoff, no more than 1200 frames. Expiry bounds ready
  // CPU residency even for visible objects that would never reach LRU eviction.
  const auto shift=std::min<uint32_t>(attempt?attempt-1:0,2);
  const uint64_t delay=uint64_t(300)<<shift;
  if(action==Action::KeepCapture && now-capturedAt>=CaptureLifetime)action=Action::Recapture;
  return {action,now+delay};
}
// Shared admission barrier: no caller-owned output is changed until EVERY
// material resolves. Creation must happen only after this returns success.
template<class Input,class Prepared,class Resolve>
Result PreflightAll(const std::vector<Input>& inputs,std::vector<Prepared>& output,Resolve resolve) {
  std::vector<Prepared> next;next.reserve(inputs.size());
  for(const auto& input:inputs) {
    next.emplace_back();auto result=resolve(input,next.back());
    if(!result)return result;
  }
  output.swap(next);return {};
}
}
