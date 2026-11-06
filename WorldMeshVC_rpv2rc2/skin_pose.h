#pragma once
#include "native_read_batch.h"
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>
#include <remix/remix_c.h>

// VC 1.0 original EXE SHA256 80f9e0d9c0e4925d63f25fe07382a2aac508e804e0c96f9051459b2103ccd27a.
// These are the observed 32-bit layouts, NOT plugin-sdk's incompatible HAnim
// hierarchy layout. Call only after validating the executable/native functions.
// Source of palette formula: native 0x66C510 (REA ev_3b46cb210211634c944bfd0d037a92d5e724c8bdda36d42b8542b9bdf87ff16d).
namespace vcskin {
using Ptr = uint32_t;
struct alignas(16) Matrix {
  float right[3]; uint32_t flags;
  float up[3]; uint32_t pad1;
  float at[3]; uint32_t pad2;
  float pos[3]; uint32_t pad3;
};
static_assert(sizeof(Matrix)==64,"RW matrix ABI");
static_assert(sizeof(remixapi_Transform)==48,"API bone transform ABI");
struct Memory {
  void* context = nullptr;
  bool (*copy)(void*,Ptr,void*,size_t) = nullptr;
  bool bytes(Ptr address,void* output,size_t size) const {
    return copy && address && size && uint64_t(address)+size<=uint64_t(UINT32_MAX)+1 &&
      copy(context,address,output,size);
  }
  template<class T> bool read(Ptr address,T& value) const { return bytes(address,&value,sizeof(value)); }
};
inline bool at(Ptr address,uint32_t offset,Ptr& result) {
  if(!address || address>UINT32_MAX-offset)return false;
  result=address+offset;return true;
}
template<class T> inline bool field(const Memory& memory,Ptr address,uint32_t offset,T& value) {
  Ptr source=0;return at(address,offset,source) && memory.read(source,value);
}
struct SkinView {
  Ptr atomic=0,geometry=0,atomicFrame=0,skin=0,hierarchy=0;
  Ptr inverseBind=0,indices=0,weights=0,matrices=0,nodeInfo=0,usedBones=0;
  uint32_t boneCount=0,maxWeights=0,hierarchyFlags=0,usedBoneCount=0;
};
enum class Failure { None, Read, PluginOffset, BoneCount, WeightCount, Weight,
                     BoneIndex, Matrix, NativeUtility, Allocation };

inline Failure ReadView(const Memory& memory,Ptr atomic,int32_t atomicPluginOffset,
    int32_t geometryPluginOffset,SkinView& result) {
    vcreadbatch::Scope readBatch;
  result={};
  // RpAtomic base is 0x70; geometry base is 0x60 in this EXE. Plugin offsets are
  // runtime allocations; never hardcode offsets taken from a particular launch.
  if(atomicPluginOffset<0x70 || atomicPluginOffset>4096 ||
      geometryPluginOffset<0x60 || geometryPluginOffset>4096)return Failure::PluginOffset;
  SkinView view;view.atomic=atomic;
  if(!field(memory,atomic,4,view.atomicFrame) || !field(memory,atomic,0x18,view.geometry) ||
      !field(memory,atomic,uint32_t(atomicPluginOffset),view.hierarchy) ||
      !field(memory,view.geometry,uint32_t(geometryPluginOffset),view.skin) ||
      !view.atomicFrame || !view.hierarchy || !view.skin)return Failure::Read;
  uint32_t nodes=0;
  if(!field(memory,view.skin,0,view.boneCount) || !field(memory,view.skin,4,view.usedBoneCount) ||
      !field(memory,view.skin,8,view.usedBones) || !field(memory,view.skin,0x0c,view.inverseBind) ||
      !field(memory,view.skin,0x10,view.maxWeights) || !field(memory,view.skin,0x14,view.indices) ||
      !field(memory,view.skin,0x18,view.weights) || !field(memory,view.hierarchy,0,view.hierarchyFlags) ||
      !field(memory,view.hierarchy,4,nodes) || !field(memory,view.hierarchy,8,view.matrices) ||
      !field(memory,view.hierarchy,0x10,view.nodeInfo))return Failure::Read;
  if(!view.boneCount || view.boneCount>256 || nodes!=view.boneCount ||
      !view.usedBoneCount || view.usedBoneCount>view.boneCount || !view.usedBones)return Failure::BoneCount;
  if(!view.maxWeights || view.maxWeights>4)return Failure::WeightCount;
  if(!view.inverseBind || !view.indices || !view.weights ||
      ((view.hierarchyFlags&2)?!view.nodeInfo:!view.matrices))return Failure::Read;
  result=view;return Failure::None;
}

struct Influences {
  uint32_t bonesPerVertex=4,boneCount=0;
  uint32_t maxWeights=4,usedBoneCount=0;
  uint8_t singleUsedBone=0;
  std::vector<float> weights;
  std::vector<uint32_t> indices;
  // Existing runtime reconstructs the last weight as 1-sum(first N-1). A
  // nonzero count is a real mismatch, not permission to normalize game weights.
  uint32_t remainderMismatchVertices=0;
};
inline Failure CopyInfluences(const Memory& memory,const SkinView& view,uint32_t vertices,
    Influences& result) {
  result={};
  if(!vertices || vertices>65536 || !view.boneCount || view.boneCount>256 ||
      !view.maxWeights || view.maxWeights>4)return Failure::WeightCount;
  try {
    Influences copied;copied.boneCount=view.boneCount;
    copied.maxWeights=view.maxWeights;copied.usedBoneCount=view.usedBoneCount;
    if(view.usedBoneCount==1 && (!memory.read(view.usedBones,copied.singleUsedBone) ||
        copied.singleUsedBone>=view.boneCount))return Failure::BoneIndex;
    copied.weights.resize(size_t(vertices)*4);copied.indices.resize(size_t(vertices)*4);
    std::vector<uint32_t> packed(vertices);
    if(!memory.bytes(view.weights,copied.weights.data(),copied.weights.size()*sizeof(float)) ||
        !memory.bytes(view.indices,packed.data(),packed.size()*sizeof(uint32_t)))return Failure::Read;
    for(uint32_t v=0;v<vertices;++v) {
      const size_t start=size_t(v)*4;
      for(uint32_t i=0;i<4;++i) {
        const float w=copied.weights[start+i];
        if(!std::isfinite(w) || w<0 || w>1)return Failure::Weight;
        const uint32_t index=(packed[v]>>(8*i))&255;
        // Require valid palette indices even in zero-weight lanes; this keeps
        // the uploaded data valid if the runtime changes its zero-lane branch.
        if(index>=view.boneCount)return Failure::BoneIndex;
        copied.indices[start+i]=index;
      }
      float remainder=1.f;
      for(uint32_t i=0;i<3;++i)remainder-=copied.weights[start+i];
      if(remainder!=copied.weights[start+3])++copied.remainderMismatchVertices;
    }
    result=std::move(copied);return Failure::None;
  }catch(const std::bad_alloc&){return Failure::Allocation;}
}

inline bool finite(const Matrix& matrix) {
  for(unsigned i=0;i<3;++i)if(!std::isfinite(matrix.right[i]) || !std::isfinite(matrix.up[i]) ||
      !std::isfinite(matrix.at[i]) || !std::isfinite(matrix.pos[i]))return false;
  return true;
}
inline bool finite(const remixapi_Transform& matrix) {
  for(const auto& row:matrix.matrix)for(float v:row)if(!std::isfinite(v))return false;
  return true;
}
inline remixapi_Transform Transpose(const Matrix& matrix) {
  remixapi_Transform result{};
  for(unsigned i=0;i<3;++i) {
    result.matrix[i][0]=matrix.right[i];result.matrix[i][1]=matrix.up[i];
    result.matrix[i][2]=matrix.at[i];result.matrix[i][3]=matrix.pos[i];
  }
  return result;
}
struct MatrixOps {
  void* context=nullptr;
  // frameLtm copies the current result of RwFrameGetLTM. It may synchronize
  // RenderWare dirty-frame state, as the original skin node also does.
  bool (*frameLtm)(void*,Ptr,Matrix&)=nullptr;
  bool (*invert)(void*,const Matrix&,Matrix&)=nullptr;
  bool (*multiply)(void*,const Matrix&,const Matrix&,Matrix&)=nullptr;
  bool (*multiplyTranspose)(void*,const Matrix&,const Matrix&,remixapi_Transform&)=nullptr;
};
struct Pose {
  remixapi_Transform objectToWorld{};
  std::vector<remixapi_Transform> bones;
  std::vector<Matrix> nativeSsePalette;
};
inline Failure BuildPose(const Memory& memory,const MatrixOps& ops,const SkinView& view,Pose& result,bool nativeSse=true) {
  result={};
  if(!ops.frameLtm || !ops.invert || !ops.multiply || !ops.multiplyTranspose)return Failure::NativeUtility;
  if(!view.boneCount || view.boneCount>256)return Failure::BoneCount;
  try {
    Pose pose;pose.bones.resize(view.boneCount);if(nativeSse)pose.nativeSsePalette.resize(view.boneCount);
    Matrix atomicWorld{},inverseAtomic{};
    if(!ops.frameLtm(ops.context,view.atomicFrame,atomicWorld) || !finite(atomicWorld))return Failure::Matrix;
    pose.objectToWorld=Transpose(atomicWorld);
    const bool nodeFrames=(view.hierarchyFlags&2)!=0;
    const bool local=!nodeFrames && (view.hierarchyFlags&0x4000)!=0;
    if(!local && (!ops.invert(ops.context,atomicWorld,inverseAtomic) || !finite(inverseAtomic)))return Failure::Matrix;
    for(uint32_t bone=0;bone<view.boneCount;++bone) {
      Matrix bind{},current{},temporary{};Ptr source=0;
      if(!at(view.inverseBind,bone*64,source) || !memory.read(source,bind) || !finite(bind))return Failure::Read;
      if(nodeFrames) {
        Ptr node=0,frame=0;
        if(!at(view.nodeInfo,bone*16,node) || !field(memory,node,12,frame) || !frame ||
            !ops.frameLtm(ops.context,frame,current))return Failure::Read;
      }else if(!at(view.matrices,bone*64,source) || !memory.read(source,current))return Failure::Read;
      if(!finite(current))return Failure::Matrix;
      if(nativeSse) {
        // Original 679500 uses RwMatrixMultiply for its final stage. The x87
        // 66BB10 path has a different expression order and is for non-SSE CPUs.
        auto& native=pose.nativeSsePalette[bone];
        if(local) {
          if(!ops.multiply(ops.context,bind,current,native))return Failure::NativeUtility;
        }else if(!ops.multiply(ops.context,bind,current,temporary) || !finite(temporary) ||
            !ops.multiply(ops.context,temporary,inverseAtomic,native))return Failure::NativeUtility;
        if(!finite(native))return Failure::Matrix;
        // Native 66C6FD zeros all four padding lanes before calling movaps skin
        // kernels. Keep that representation only in our private palette.
        native.flags=native.pad1=native.pad2=native.pad3=0;
        pose.bones[bone]=Transpose(native);
      }else if(local) {
        if(!ops.multiplyTranspose(ops.context,bind,current,pose.bones[bone]))return Failure::NativeUtility;
      }else {
        if(!ops.multiply(ops.context,bind,current,temporary) || !finite(temporary) ||
            !ops.multiplyTranspose(ops.context,temporary,inverseAtomic,pose.bones[bone]))return Failure::NativeUtility;
      }
      if(!finite(pose.bones[bone]))return Failure::Matrix;
    }
    result=std::move(pose);return Failure::None;
  }catch(const std::bad_alloc&){return Failure::Allocation;}
}

#if defined(_M_IX86)
// Binding helper only. Caller verifies original utility prologues/EXE, excludes
// third-party hooks and catches guarded memory failures before enabling it.
// No call to native skin node 66C510, no native vertex-buffer lock, no global
// skin palette/cache writes. 66BB10 is the pure x87 3x4 matrix multiply helper.
inline MatrixOps NativeMatrixOps() {
  MatrixOps ops;
  ops.frameLtm=[](void*,Ptr frame,Matrix& output) {
    const auto matrix=reinterpret_cast<const Matrix*(__cdecl*)(Ptr)>(0x644D80)(frame);
    if(!matrix)return false;output=*matrix;return true;
  };
  ops.invert=[](void*,const Matrix& input,Matrix& output) {
    return reinterpret_cast<Matrix*(__cdecl*)(Matrix*,const Matrix*)>(0x643F40)(&output,&input)!=nullptr;
  };
  ops.multiply=[](void*,const Matrix& a,const Matrix& b,Matrix& output) {
    return reinterpret_cast<Matrix*(__cdecl*)(Matrix*,const Matrix*,const Matrix*)>(0x6437C0)(&output,&a,&b)!=nullptr;
  };
  ops.multiplyTranspose=[](void*,const Matrix& a,const Matrix& b,remixapi_Transform& output) {
    reinterpret_cast<void(__cdecl*)(remixapi_Transform*,const Matrix*,const Matrix*)>(0x66BB10)(&output,&a,&b);
    return true;
  };
  return ops;
}
#endif
} // namespace vcskin
