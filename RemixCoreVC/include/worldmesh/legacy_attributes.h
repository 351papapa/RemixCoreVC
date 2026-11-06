#pragma once
#include "worldmesh/remix_legacy_surface_v2.h"
#include <cstddef>
#include <cstdint>
namespace vcattributes {
constexpr const char* ClientCapability="vc.client.legacyVertexAttributesVersion";
constexpr uint32_t FvfNormal=0x10u;
inline bool AcceptCapability(bool requested,bool success,uint32_t actual,
                             const char* value,size_t capacity){
  return requested && success && actual==2 && value && capacity>=2 &&
    value[0]=='2' && value[1]=='\0';
}
struct Mode {
  bool active=false;
  template<class Clear> bool apply(bool next,Clear clear){
    if(next==active)return false;
    clear();active=next;return true;
  }
};
inline bool CaptureCompatible(bool active,bool capturedOriginalAttributes){
  // Never reinterpret compact V2 captures as generated-flat-normal V1 data.
  return active==capturedOriginalAttributes;
}
inline remixapi_LegacySurfaceIdentityV2 MakeIdentity(
    remixapi_LegacySurfaceIdentity identity,uint32_t sourceFvf){
  return {identity,(sourceFvf&FvfNormal)?0u:REMIXAPI_LEGACY_VERTEX_ATTRIBUTE_NORMAL_ABSENT,0u};
}
}
