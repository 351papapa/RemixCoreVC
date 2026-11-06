#pragma once
#include "mesh_conversion.h"
#ifndef XXH_INLINE_ALL
#define XXH_INLINE_ALL
#endif
#include "vendor/xxhash.h"
#include <algorithm>
#include <cstring>
#include <vector>

namespace vcdirect {
// Authored-asset identity is separate from the API upload's triangulation.
// The caller must establish that these indices have the native draw's ordering.
inline bool IndexedIdentity(const vcmesh::Vertex* vertices,size_t vertexCount,
    const uint16_t* indices,size_t indexCount,uint32_t topology,uint64_t rule,uint64_t& output) {
  output=0;
  constexpr uint32_t supportedRule=0x51; // positions, indices, geometrydescriptor
  if(uint32_t(rule)!=supportedRule || (uint32_t(rule>>32)&supportedRule)!=supportedRule ||
      !vertices || !indices || vertexCount==0 || vertexCount>65536 ||
      indexCount<3 || indexCount>192000 || (topology!=3 && topology!=4) ||
      (topology==3 && indexCount%3))return false;
  std::vector<uint16_t> normalized(indices,indices+indexCount);
  const auto range=std::minmax_element(normalized.begin(),normalized.end());
  const uint32_t low=*range.first,high=*range.second;
  if(high>=vertexCount || low==high)return false;
  for(auto& i:normalized)i=uint16_t(i-low);
  const uint64_t indexHash=XXH3_64bits(normalized.data(),normalized.size()*sizeof(uint16_t));
  std::sort(normalized.begin(),normalized.end());
  normalized.erase(std::unique(normalized.begin(),normalized.end()),normalized.end());
  uint64_t positions=0;
  for(const auto i:normalized) {
    const auto& vertex=vertices[size_t(low)+i];
    for(float value:vertex.position)if(!std::isfinite(value))return false;
    positions=XXH3_64bits_withSeed(vertex.position,sizeof(vertex.position),positions);
  }
  const uint32_t count=uint32_t(indexCount),span=high-low+1,indexType=0; // VK_INDEX_TYPE_UINT16
  uint64_t descriptor=XXH3_64bits_withSeed(&count,sizeof(count),0);
  descriptor=XXH3_64bits_withSeed(&span,sizeof(span),descriptor);
  descriptor=XXH3_64bits_withSeed(&topology,sizeof(topology),descriptor);
  descriptor=XXH3_64bits_withSeed(&indexType,sizeof(indexType),descriptor);
  uint64_t hash=positions;
  hash=hash?XXH64(&indexHash,sizeof(indexHash),hash):indexHash;
  hash=hash?XXH64(&descriptor,sizeof(descriptor),hash):descriptor;
  output=hash;return output!=0;
}
inline vcmesh::Result ConvertNativeStrip(const vcmesh::Vertex* vertices,size_t vertexCount,
    const uint16_t* indices,size_t indexCount,bool normals,const vcmesh::Limits& limits,
    uint64_t rule,uint64_t& identity) {
  identity=0;
  if(!indices || indexCount<3 || indexCount>192000)return vcmesh::detail::Fail(vcmesh::Error::InvalidIndex);
  const auto range=std::minmax_element(indices,indices+indexCount);
  // Original 0x67BAE0 can compact sparse ranges. That path is not represented here.
  if(indexCount<=uint32_t(*range.second)-uint32_t(*range.first)+1 ||
      !IndexedIdentity(vertices,vertexCount,indices,indexCount,4,rule,identity))
    return vcmesh::detail::Fail(vcmesh::Error::InvalidIndex);
  std::vector<vcmesh::Triangle> triangles(indexCount-2);
  for(size_t i=0;i<triangles.size();++i) {
    auto& triangle=triangles[i];
    triangle.indices[0]=indices[i];triangle.indices[1]=indices[i+1];triangle.indices[2]=indices[i+2];
    if(i&1)std::swap(triangle.indices[0],triangle.indices[1]);
  }
  vcmesh::Input input;input.vertices=vertices;input.vertexCount=vertexCount;
  input.triangles=triangles.data();input.triangleCount=triangles.size();input.materialCount=1;
  input.hasNormals=normals;input.missingNormals=vcmesh::MissingNormals::FlatWhenMissing;
  return vcmesh::Convert(input,limits);
}
// Negotiated V2 upload only. The caller establishes the authored layout and
// supplies NORMAL_ABSENT metadata separately; this function does not infer FVF.
// Keep the authored strip identity independent of the API triangle upload.
inline vcmesh::Result ConvertNativeStripExactAttributes(const vcmesh::Vertex* vertices,size_t vertexCount,
    const uint16_t* indices,size_t indexCount,bool normals,bool textured,const vcmesh::Limits& limits,
    uint64_t rule,uint64_t& identity) {
  identity=0;
  if(!indices || indexCount<3 || indexCount>192000)return vcmesh::detail::Fail(vcmesh::Error::InvalidIndex);
  const auto range=std::minmax_element(indices,indices+indexCount);
  // Same eligibility as V1: do not claim identity for the native remap path.
  if(indexCount<=uint32_t(*range.second)-uint32_t(*range.first)+1)
    return vcmesh::detail::Fail(vcmesh::Error::InvalidIndex);
  try {
    if(!IndexedIdentity(vertices,vertexCount,indices,indexCount,4,rule,identity))
      return vcmesh::detail::Fail(vcmesh::Error::InvalidIndex);
    if(vertexCount>limits.maxInputVertices || indexCount-2>limits.maxInputTriangles)
      return vcmesh::detail::Fail(vcmesh::Error::BudgetExceeded);
    std::vector<vcmesh::Triangle> triangles(indexCount-2);
    for(size_t i=0;i<triangles.size();++i) {
      auto& triangle=triangles[i];
      triangle.indices[0]=indices[i];triangle.indices[1]=indices[i+1];triangle.indices[2]=indices[i+2];
      if(i&1)std::swap(triangle.indices[0],triangle.indices[1]);
    }
    std::vector<vcmesh::Vertex> canonical;
    if(!normals || !textured) {
      canonical.resize(vertexCount);
      std::memcpy(canonical.data(),vertices,vertexCount*sizeof(*vertices));
      for(auto& vertex:canonical) {
        if(!normals)std::memset(vertex.normal,0,sizeof(vertex.normal));
        if(!textured)std::memset(vertex.uv,0,sizeof(vertex.uv));
      }
    }
    vcmesh::Input input;input.vertices=canonical.empty()?vertices:canonical.data();input.vertexCount=vertexCount;
    input.triangles=triangles.data();input.triangleCount=triangles.size();input.materialCount=1;
    input.hasNormals=normals;input.preserveSourceAttributes=true;
    return vcmesh::Convert(input,limits);
  } catch(const std::bad_alloc&) {
    return vcmesh::detail::Fail(vcmesh::Error::AllocationFailure);
  } catch(const std::length_error&) {
    return vcmesh::detail::Fail(vcmesh::Error::AllocationFailure);
  }
}
}
