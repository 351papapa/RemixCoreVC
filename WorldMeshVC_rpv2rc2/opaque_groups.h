#pragma once
#include "legacy_capture.h"
#include <utility>

namespace vcgroup {
class StatePolicy {
  bool split=true;
public:
  bool enabled()const{return split;}
  bool accepts(size_t groups)const{return groups && (split || groups==1);}
  // Clear old meshes, captures and retained state before the new policy can
  // admit anything. Repeating the same setting must not churn stable handles.
  template<class Clear> bool apply(bool next,Clear clear) {
    if(next==split)return false;
    clear();split=next;return true;
  }
};
struct Plan {
  size_t first=0,count=0;
  vclegacy::BlendState blend;
  uint32_t cull=0;
};
// Contiguous runs, not a map keyed by state: A/B/A must remain A/B/A.
// Observed draw order and each original surface's local coordinate space remain
// unchanged. Capture requires depth writes and normalized opaque-equivalent blending.
inline bool PlanObserved(const std::vector<vclegacy::DrawCapture>& draws,
    std::vector<Plan>& out,bool allowOrderedAlpha,bool orderedBatch=false) {
  if(draws.empty() || draws.size()>64)return false;
  std::vector<Plan> next;next.reserve(draws.size());
  for(size_t i=0;i<draws.size();++i) {
    const auto& d=draws[i];const auto& b=d.blend;
    if(d.ordinal!=i || !d.legacyDrawHash || !d.legacyGeometryHash ||
        !(vclegacy::IsOpaqueBlend(b) || (allowOrderedAlpha && vclegacy::IsOrderedOverBlend(b))) || b.writeMask!=15 || b.alphaTestEnabled>1 ||
        b.alphaTestReferenceValue>255 || b.alphaTestCompareOp>7 ||
        d.cullMode<1 || d.cullMode>3)return false;
    if(next.empty() || next.back().blend!=b || next.back().cull!=d.cullMode)
      next.push_back({i,1,b,d.cullMode});
    else ++next.back().count;
  }
  // Multiple calls have no rollback; do not emit a transparent prefix and then
  // fall back to the whole atomic. A mixed atomic stays entirely native.
  bool ordered=false;for(const auto& p:next)ordered|=!vclegacy::IsOpaqueBlend(p.blend);
  if(ordered && next.size()!=1 && !orderedBatch)return false;
  out.swap(next);return true;
}

inline bool PlanOpaque(const std::vector<vclegacy::DrawCapture>& draws,std::vector<Plan>& out) {
  return PlanObserved(draws,out,false);
}

// Destination is unpublished and empty. Each staged object is registered BEFORE
// create(), so handles acquired by a partially failing create are rolled back.
// Destroy must not throw. No allocation or API call follows the publishing swap.
template<class Group,class Create,class Destroy>
bool BuildAll(const std::vector<Plan>& plans,std::vector<Group>& output,
    Create create,Destroy destroy) {
  if(!output.empty() || plans.empty())return false;
  std::vector<Group> staged;
  try {
    staged.reserve(plans.size());
    for(const auto& plan:plans) {
      staged.emplace_back();
      if(!create(plan,staged.back())) {
        for(auto it=staged.rbegin();it!=staged.rend();++it)destroy(*it);
        return false;
      }
    }
  }catch(...) {
    for(auto it=staged.rbegin();it!=staged.rend();++it)destroy(*it);
    return false;
  }
  output.swap(staged);return true;
}
inline bool CanSubmitImmediately(size_t groupCount){return groupCount==1;}
}
