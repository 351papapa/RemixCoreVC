#pragma once
#include "skin_pose.h"
#ifndef XXH_INLINE_ALL
#define XXH_INLINE_ALL
#endif
#include "asset_xxhash.h"
#include <algorithm>
#include <cstring>
#include <vector>

namespace vcskin {
struct Joint {
  int32_t parent=-1, tag=0;
  remixapi_Transform inverseBind{};
  char name[64]{};
};
static_assert(sizeof(Joint)==120, "Captured skeleton identity layout");
struct Surface {
  std::vector<remixapi_HardcodedVertex> vertices;
  std::vector<uint32_t> indices, bones;
  std::vector<float> weights;
  uint64_t key=0;
};
inline uint64_t StableKey(const Surface& surface, uint64_t material, const std::vector<Joint>& joints) {
  uint64_t hash=0x534b494e41535331ull;
  const auto append=[&](const void* data,size_t bytes) { hash=XXH64(data,bytes,hash); };
  const uint64_t vertices=surface.vertices.size(), indices=surface.indices.size();
  const uint32_t jointCount=uint32_t(joints.size()), bonesPerVertex=5;
  if(!vertices || !indices || !jointCount || jointCount>255 ||
      surface.weights.size()!=vertices*bonesPerVertex || surface.bones.size()!=surface.weights.size()) { return 0; }
  append(&material,8); append(&vertices,8); append(&indices,8);
  append(&jointCount,4); append(&bonesPerVertex,4);
  for(const auto& vertex:surface.vertices) {
    append(vertex.position,12); append(vertex.texcoord,8);
  }
  append(surface.indices.data(),surface.indices.size()*4);
  append(surface.weights.data(),surface.weights.size()*4);
  for(size_t i=0;i<surface.weights.size();++i) {
    const uint32_t bone=surface.weights[i]!=0.f?surface.bones[i]:0;
    append(&bone,4);
  }
  for(const auto& joint:joints) {
    const auto* end=static_cast<const char*>(std::memchr(joint.name,0,sizeof(joint.name)));
    if(!end) { return 0; }
    append(&joint.parent,4); append(&joint.tag,4); append(&joint.inverseBind,48);
    append(joint.name,size_t(end-joint.name)+1);
  }
  return hash;
}

// Copy bind vertices once. Animation changes only the GPU bone palette.
inline bool PrepareSurface(const std::vector<remixapi_HardcodedVertex>& vertices,
    const uint16_t* indices,size_t count,uint32_t topology,uint32_t cull,
    const Influences& influences,uint64_t material,const std::vector<Joint>& joints,Surface& out) {
  if(!indices || count<3 || count>192000 || topology>1 || (!topology && count%3) ||
      cull<1 || cull>3 || vertices.empty() || vertices.size()>65536 ||
      influences.weights.size()!=vertices.size()*4 || influences.indices.size()!=vertices.size()*4 ||
      influences.boneCount!=joints.size() || joints.empty() || joints.size()>255) { return false; }
  const auto range=std::minmax_element(indices,indices+count);
  const uint32_t first=*range.first,last=*range.second;
  if(last>=vertices.size() || first==last) { return false; }
  Surface surface;
  surface.vertices.assign(vertices.begin()+first,vertices.begin()+last+1);
  surface.weights.reserve(surface.vertices.size()*5); surface.bones.reserve(surface.vertices.size()*5);
  for(uint32_t v=first;v<=last;++v) {
    const size_t start=size_t(v)*4;
    const bool single=influences.maxWeights==1 || influences.weights[start]>=1.f;
    for(unsigned lane=0;lane<4;++lane) {
      const bool active=lane<2 || (influences.maxWeights>2 && influences.weights[start+2]>0);
      surface.weights.push_back(single?(lane==0?1.f:0.f):active?influences.weights[start+lane]:0.f);
      surface.bones.push_back(influences.maxWeights==1 && influences.usedBoneCount==1?
        influences.singleUsedBone:influences.indices[start+lane]);
    }
    surface.weights.push_back(0.f); surface.bones.push_back(influences.boneCount);
  }
  const size_t triangles=topology?count-2:count/3;
  if(triangles>64000) { return false; }
  surface.indices.reserve(triangles*3);
  for(size_t tri=0;tri<triangles;++tri) {
    const size_t offset=topology?tri:tri*3;
    uint32_t a=indices[offset]-first,b=indices[offset+1]-first,c=indices[offset+2]-first;
    if(topology && (tri&1)) { std::swap(a,b); }
    if(cull==2) { std::swap(b,c); }
    surface.indices.insert(surface.indices.end(),{a,b,c});
  }
  surface.key=StableKey(surface,material,joints);
  if(!surface.key) { return false; }
  out=std::move(surface); return true;
}
}
