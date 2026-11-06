#pragma once
#include "mesh_conversion.h"
#include <filesystem>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
namespace vclegacy {
// Exactly the twenty InstanceInfoBlendEXT fields, in declaration order, stored
// as uint32_t for the normalized trace ABI (not a pointer-bearing API struct).
struct BlendState {
  uint32_t alphaTestEnabled=0,alphaTestReferenceValue=0,alphaTestCompareOp=0,alphaBlendEnabled=0;
  uint32_t srcColorBlendFactor=0,dstColorBlendFactor=0,colorBlendOp=0;
  uint32_t textureColorArg1Source=0,textureColorArg2Source=0,textureColorOperation=0;
  uint32_t textureAlphaArg1Source=0,textureAlphaArg2Source=0,textureAlphaOperation=0;
  uint32_t tFactor=0,isTextureFactorBlend=0;
  uint32_t srcAlphaBlendFactor=0,dstAlphaBlendFactor=0,alphaBlendOp=0,writeMask=0,isVertexColorBakedLighting=0;
  bool operator==(const BlendState& other)const{return std::memcmp(this,&other,sizeof(*this))==0;}
  bool operator!=(const BlendState& other)const{return !(*this==other);}
};
static_assert(sizeof(BlendState)==20*sizeof(uint32_t),"normalized state must have no padding");
inline bool IsOpaqueBlend(const BlendState& state) {
  if(!state.alphaBlendEnabled)return true;
  // Normalized Vulkan ADD/ONE/ZERO is an opaque overwrite in both channels.
  return state.alphaBlendEnabled==1 && state.colorBlendOp==0 &&
    state.srcColorBlendFactor==1 && state.dstColorBlendFactor==0 &&
    state.alphaBlendOp==0 && state.srcAlphaBlendFactor==1 && state.dstAlphaBlendFactor==0;
}
// Standard over compositing must be submitted at the original draw position.
// It is never eligible for the end-of-frame retained-opaque batch.
inline bool IsOrderedOverBlend(const BlendState& s) {
  return s.alphaBlendEnabled==1 && s.colorBlendOp==0 && s.alphaBlendOp==0 &&
    (s.srcColorBlendFactor==6 || s.srcColorBlendFactor==1) && s.dstColorBlendFactor==7 &&
    (s.srcAlphaBlendFactor==6 || s.srcAlphaBlendFactor==1) && s.dstAlphaBlendFactor==7;
}
inline bool IsSupportedBlend(const BlendState& s) { return IsOpaqueBlend(s) || IsOrderedOverBlend(s); }
struct ResourceMesh {
  uint32_t vertexBuffer=0,indexBuffer=0;
  int32_t baseVertex=0;
  uint32_t stride=0,fvf=0,numVertices=0,numIndices=0,primitiveType=0,materialSlot=0;
};
struct DrawCapture {
  uint32_t materialSlot=0,resourceMesh=0,ordinal=0,primitiveType=0;
  uint32_t session=0,token=0;
  uint32_t sourceKind=0,sourceStart=0,sourceCount=0;
  uint32_t sourceFvf=0,sourceVertexRange=0;
  bool originalVertexAttributes=false; // Immutable capture mode, never infer from normal bytes.
  uint32_t cullMode=0; // Actual observed D3DCULL: NONE=1, CW=2, CCW=3.
  BlendState blend;
  uint64_t legacyDrawHash=0,legacyGeometryHash=0,textureHash=0;
  std::vector<vcmesh::Vertex> vertices;
  std::vector<uint32_t> indices;
};
struct Completed {
  uintptr_t geometry=0;
  uint64_t generation=0;
  bool success=false;
  std::string error;
  std::vector<DrawCapture> draws;
};
// All methods must run on the rendering thread. No game pointers are retained
// beyond BeginAtomic/EndAtomic: resources are copied and buffers locked only
// synchronously inside the observed original draw. Geometry is an opaque key.
class Capture {
public:
  Capture(); ~Capture();
  Capture(const Capture&)=delete; Capture& operator=(const Capture&)=delete;
  bool Initialize(const std::filesystem::path& hashCsv);
  // False means busy/duplicate/unavailable/budget; still draw original normally.
  bool BeginAtomic(uintptr_t geometry,uint64_t generation,const std::vector<ResourceMesh>& resources,bool originalVertexAttributes=false);
  void EndAtomic();
  // Marks the whole warmup failed and detaches its scope (e.g. nested render).
  void AbortAtomic();
  std::vector<Completed> PollCompleted();
  void Invalidate(uintptr_t geometry,uint64_t generation);
  void Reset();
private:
  struct Impl; std::unique_ptr<Impl> impl;
};
}
