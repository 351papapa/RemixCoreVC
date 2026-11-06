#pragma once
#include "legacy_capture.h"
#include <cstdint>

namespace vcdirectmaterial {
// VC 1.0 0x67C091..0x67C13D and the remapped counterpart 0x67C3EE:
// RenderWare uses an 8-bit shift, not rounded division by 255.
inline uint32_t NativeColor(uint32_t vertex, uint32_t material, bool modulate) {
  if (!modulate || material == 0xffffffffu) return vertex;
  uint32_t result = 0;
  for (unsigned shift = 0; shift < 32; shift += 8)
    result |= ((((vertex >> shift) & 255u) * (((material >> shift) & 255u) + 1u)) >> 8) << shift;
  return result;
}

// The original D3D8 resource's vertexAlpha tests source alpha, even when
// MODULATEMATERIALCOLOR subsequently changes the packed vertex color.
inline bool HasVertexAlpha(const vcmesh::Vertex* vertices, size_t count) {
  for (size_t i = 0; i < count; ++i)
    if ((vertices[i].color >> 24) != 255) return true;
  return false;
}

inline bool BlendFactor(uint32_t value, bool alpha, uint32_t& out) {
  // Match this runtime's d3d9_util.cpp DecodeBlendFactor, including its
  // unchanged SRC/DST_COLOR enums for the alpha channel.
  (void)alpha;
  switch (value) {
  case 1: out = 0; break;
  case 2: out = 1; break;
  case 3: out = 2; break;
  case 4: out = 3; break;
  case 5: out = 6; break;
  case 6: out = 7; break;
  case 7: out = 8; break;
  case 8: out = 9; break;
  case 9: out = 4; break;
  case 10: out = 5; break;
  case 11: out = 10; break;
  default: return false;
  }
  return true;
}

// D3D8 fixed-function state observed after each original surface setup.
// Do NOT derive alpha enable from texture/source alpha: RW only changes those
// states on transitions of its private alpha booleans (0x787f20/0x787f24).
struct Observed {
  uint32_t alphaTest=0,alphaFunction=8,alphaReference=0,alphaBlend=0;
  uint32_t sourceBlend=2,destinationBlend=1,blendOperation=1;
  uint32_t separateAlpha=0,sourceAlpha=2,destinationAlpha=1,alphaOperation=1;
  uint32_t textureFactor=0xffffffffu,writeMask=15;
  uint32_t lighting=0,colorVertex=1,diffuseSource=1,specularSource=0;
  uint32_t colorOp=1,colorArg1=2,colorArg2=0;
  uint32_t alphaOp=1,alphaArg1=2,alphaArg2=0;
};
inline uint32_t TextureOperation(uint32_t op) {
  // Match current runtime convertTextureOp, including its default MODULATE.
  return op>=1 && op<=7 ? op-1 : 3;
}
inline uint32_t TextureArgument(uint32_t arg,uint32_t diffuse,uint32_t specular) {
  switch(arg) {
  case 0: case 1:return diffuse;
  case 2:return 1;
  case 3:return 3;
  case 4:return specular;
  default:return 0; // Runtime currently maps argument modifiers to None.
  }
}
inline bool DecodeFactors(uint32_t src,uint32_t dst,uint32_t op,
    uint32_t& source,uint32_t& destination,uint32_t& operation) {
  if(op<1 || op>5)return false;
  // d3d9_state.h FixupBlendState applies BOTH_* only in the source slot.
  if(src==12){src=5;dst=6;} else if(src==13){src=6;dst=5;}
  if(!BlendFactor(src,false,source) || !BlendFactor(dst,false,destination))return false;
  operation=op-1;return true;
}
inline bool Decode(const Observed& state,bool prelit,vclegacy::BlendState& out) {
  if(state.alphaFunction<1 || state.alphaFunction>8 || state.writeMask>15)return false;
  out={};out.alphaTestEnabled=state.alphaTest!=0;
  out.alphaTestReferenceValue=state.alphaReference&255u;
  out.alphaTestCompareOp=out.alphaTestEnabled?state.alphaFunction-1:7;
  out.alphaBlendEnabled=state.alphaBlend!=0;
  if(!DecodeFactors(state.sourceBlend,state.destinationBlend,state.blendOperation,
      out.srcColorBlendFactor,out.dstColorBlendFactor,out.colorBlendOp))return false;
  if(state.separateAlpha) {
    if(!DecodeFactors(state.sourceAlpha,state.destinationAlpha,state.alphaOperation,
        out.srcAlphaBlendFactor,out.dstAlphaBlendFactor,out.alphaBlendOp))return false;
  } else {
    out.srcAlphaBlendFactor=out.srcColorBlendFactor;
    out.dstAlphaBlendFactor=out.dstColorBlendFactor;out.alphaBlendOp=out.colorBlendOp;
  }
  // Native default FVF has COLOR0 for PRELIT, no COLOR1 and no POSITIONT.
  const uint32_t mask=prelit && state.colorVertex?1u:0u;
  const uint32_t diffuse=state.lighting?(state.diffuseSource&mask):(prelit?1u:0u);
  const uint32_t specular=state.lighting?(state.specularSource&mask):0u;
  const uint32_t color0=diffuse==1?2u:0u,color1=specular==1?2u:0u;
  out.textureColorOperation=TextureOperation(state.colorOp);
  out.textureColorArg1Source=TextureArgument(state.colorArg1,color0,color1);
  out.textureColorArg2Source=TextureArgument(state.colorArg2,color0,color1);
  out.textureAlphaOperation=TextureOperation(state.alphaOp);
  out.textureAlphaArg1Source=TextureArgument(state.alphaArg1,color0,color1);
  out.textureAlphaArg2Source=TextureArgument(state.alphaArg2,color0,color1);
  out.tFactor=state.textureFactor;out.writeMask=state.writeMask;
  out.isVertexColorBakedLighting=1;return true;
}

// Matches RemixCoreVC's existing colorfix draw override. The caller obtains
// factor/override from that module; it must not duplicate configurable scorch.
inline void ApplyCoreColor(uint32_t factor, vclegacy::BlendState& state) {
  state.tFactor = factor;
  state.textureColorOperation = state.textureAlphaOperation = 3;
  state.textureColorArg1Source = state.textureAlphaArg1Source = 1;
  state.textureColorArg2Source = state.textureAlphaArg2Source = 3;
}
} // namespace vcdirectmaterial
