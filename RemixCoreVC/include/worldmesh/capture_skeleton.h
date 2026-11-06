#pragma once
#include "skin_pose.h"
#include "skin_asset.h"
#include <cstdio>

namespace vcskin {
inline const char* CaptureTagName(int tag) {
  switch(tag) {
  case 0:return "Root";case 1:return "Pelvis";case 2:return "Spine";
  case 3:return "Spine1";case 4:return "Neck";case 5:return "Head";
  case 21:return "Bip01 R Clavicle";case 22:return "R UpperArm";
  case 23:return "R Forearm";case 24:return "R Hand";case 25:return "R Fingers";
  case 31:return "Bip01 L Clavicle";case 32:return "L UpperArm";
  case 33:return "L Forearm";case 34:return "L Hand";case 35:return "L Fingers";
  case 41:return "L Thigh";case 42:return "L Calf";case 43:return "L Foot";
  case 51:return "R Thigh";case 52:return "R Calf";case 53:return "R Foot";
  case 2000:return "L Toe0";case 2001:return "R Toe0";default:return nullptr;
  }
}

inline Failure CopyCaptureSkeleton(const Memory& memory,const SkinView& view,
    std::vector<vcskin::Joint>& output) {
  output.clear();
  if(!view.nodeInfo || !view.inverseBind || !view.boneCount || view.boneCount>255)return Failure::BoneCount;
  struct Node {int32_t id,index;uint32_t flags;Ptr frame;};
  static_assert(sizeof(Node)==16,"VC HAnim node ABI");
  std::vector<Node> nodes(view.boneCount);
  std::vector<Matrix> matrices(view.boneCount);
  if(!memory.bytes(view.nodeInfo,nodes.data(),nodes.size()*sizeof(Node)) ||
      !memory.bytes(view.inverseBind,matrices.data(),matrices.size()*sizeof(Matrix)))return Failure::Read;
  int32_t nameOffset=-1;
  memory.read(0x77F470,nameOffset);
  std::vector<vcskin::Joint> joints(view.boneCount);
  std::vector<int32_t> stack(1,-1);
  int32_t parent=-1;
  for(uint32_t i=0;i<view.boneCount;++i) {
    const auto& node=nodes[i];auto& joint=joints[i];
    if(node.index!=int32_t(i) || (node.flags&~3u) || !finite(matrices[i]))return Failure::BoneIndex;
    joint.parent=parent;joint.tag=node.id;joint.inverseBind=Transpose(matrices[i]);
    if(node.frame && nameOffset>=0xa4 && nameOffset<=4096) {
      char name[24]{};
      if(field(memory,node.frame,uint32_t(nameOffset),name)) {
        std::memcpy(joint.name,name,sizeof(name));joint.name[sizeof(name)]=0;
      }
    }
    if(!joint.name[0]) {
      const char* name=CaptureTagName(node.id);
      if(name)std::snprintf(joint.name,sizeof(joint.name),"%s",name);
      else std::snprintf(joint.name,sizeof(joint.name),"BoneTag_%d",node.id);
    }
    if(node.flags&2u)stack.push_back(parent);
    parent=int32_t(i);
    if(node.flags&1u) {
      if(stack.empty())return Failure::BoneIndex;
      parent=stack.back();stack.pop_back();
    }
  }
  for (size_t i=0;i<joints.size();++i) {
    if (joints[i].parent < -1 || joints[i].parent >= int32_t(i) || !finite(joints[i].inverseBind) || !joints[i].name[0]) { return Failure::Matrix; }
  }
  output=std::move(joints);return Failure::None;
}
}
