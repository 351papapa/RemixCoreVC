#pragma once
#include <cstdint>

namespace vcdirect {
// D3D8/9 enum values, independent of SDK headers. The caller must prove that
// vertex, material and sampled texture alpha are all 255. Do not use the
// current ALPHABLENDENABLE bit: RW texture setup can enable blending later.
inline bool OpaqueAtFullAlpha(uint32_t src,uint32_t dst,uint32_t op) {
  if(op!=1)return false; // D3DBLENDOP_ADD
  // Match this runtime's d3d9_util.h FixupBlendState: BOTH_* rewrites the
  // destination only when used in the source slot.
  if(src==12){src=5;dst=6;}       // BOTHSRCALPHA -> SRCALPHA / INVSRCALPHA
  else if(src==13){src=6;dst=5;} // BOTHINVSRCALPHA -> INVSRCALPHA / SRCALPHA
  return (src==2 || src==5) && (dst==1 || dst==6);
}
}
