#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <utility>
namespace vcgroup {
enum class Failure {
  None, WaitingCapture, BuildBudget, ReadyBudget, ResourceOrAdmission,
  RawDrawState, FvfOrTopology, Geometry, BufferOrRange, TraceTimeout,
  TraceConflict, NormalizedState, IncompleteResource, Nested, CaptureBudget,
  OtherCapture, Build, Mode2MultipleGroups, RetainedPublish, ImmediateDraw,
  SplitDisabled
};
inline const char* Name(Failure f) {
  switch(f) {
    case Failure::None:return "retry_unspecified";
    case Failure::WaitingCapture:return "waiting_capture";
    case Failure::BuildBudget:return "frame_build_budget";
    case Failure::ReadyBudget:return "ready_cpu_budget";
    case Failure::ResourceOrAdmission:return "resource_or_capture_admission";
    case Failure::RawDrawState:return "raw_alpha_blend_zwrite_or_kind";
    case Failure::FvfOrTopology:return "fvf_shader_uv_or_topology";
    case Failure::Geometry:return "geometry_conversion";
    case Failure::BufferOrRange:return "buffer_lock_or_range";
    case Failure::TraceTimeout:return "trace_timeout";
    case Failure::TraceConflict:return "trace_identity_or_state_conflict";
    case Failure::NormalizedState:return "normalized_state";
    case Failure::IncompleteResource:return "incomplete_duplicate_resource";
    case Failure::Nested:return "nested_capture";
    case Failure::CaptureBudget:return "capture_budget";
    case Failure::OtherCapture:return "other_capture_failure";
    case Failure::Build:return "group_build_or_material";
    case Failure::Mode2MultipleGroups:return "mode2_multiple_groups_original";
    case Failure::RetainedPublish:return "retained_atomic_publish";
    case Failure::ImmediateDraw:return "immediate_draw";
    case Failure::SplitDisabled:return "mixed_opaque_splitting_disabled";
  }
  return "unknown";
}
inline Failure Classify(const std::string& error) {
  if(error.find("timeout")!=std::string::npos)return Failure::TraceTimeout;
  if(error.find("unsupported draw state")!=std::string::npos)return Failure::RawDrawState;
  if(error.find("normalized")!=std::string::npos)return Failure::NormalizedState;
  if(error.find("FVF")!=std::string::npos || error.find("shader")!=std::string::npos)return Failure::FvfOrTopology;
  if(error.find("geometry conversion")!=std::string::npos)return Failure::Geometry;
  if(error.find("ambiguous runtime")!=std::string::npos || error.find("disagrees")!=std::string::npos || error.find("trace identity")!=std::string::npos)return Failure::TraceConflict;
  if(error.find("resource mesh")!=std::string::npos)return Failure::IncompleteResource;
  if(error.find("nested")!=std::string::npos)return Failure::Nested;
  if(error.find("budget")!=std::string::npos || error.find("allocation")!=std::string::npos)return Failure::CaptureBudget;
  if(error.find("buffer")!=std::string::npos || error.find("lock")!=std::string::npos || error.find("range")!=std::string::npos)return Failure::BufferOrRange;
  return Failure::OtherCapture;
}
class FallbackStats {
  struct Count {uint64_t hits=0,reported=0;};
  std::map<std::pair<int,Failure>,Count> counts;
public:
  void hit(int model,Failure failure){++counts[{model,failure}].hits;}
  template<class Emit> void report(Emit emit) {
    for(auto& pair:counts)if(pair.second.hits!=pair.second.reported) {
      emit(pair.first.first,pair.first.second,pair.second.hits-pair.second.reported);
      pair.second.reported=pair.second.hits;
    }
  }
};
}
