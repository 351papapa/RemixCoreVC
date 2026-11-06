#pragma once
#include "remix_retained.h"
#include <cstdint>
#include <cstring>
#include <map>
#include <vector>
#include <tuple>
#include <array>

namespace vcmesh_reference {
// CPU mirror of the renderer catalog. A record is acknowledged only after the
// entire delta has entered the ordered bridge queue.
class RetainedCatalog {
public:
  struct ChangeStats { uint64_t missing=0, transform=0, category=0, wet=0; };
private:
  ChangeStats changeStats;

  struct Key {
    uintptr_t entity=0;uint64_t generation=0;uint32_t group=0;
    bool operator<(const Key& rhs)const {
      return std::tie(entity,generation,group)<std::tie(rhs.entity,rhs.generation,rhs.group);
    }
  };
  struct Node {
    remixapi_RetainedInstance value{};
    remixapi_RetainedInstance sent{};
    uint64_t seen = 0;
    bool published = false;
    bool dirty = true;
  };
  std::map<Key,Node> nodes;
  uint64_t serial = 0, frame = 0;
  std::vector<uint64_t> retired;
public:
  struct Delta {
    std::vector<remixapi_RetainedInstance> upserts;
    std::vector<uint64_t> removals;
  };
  void begin() { ++frame; }
  void observe(uintptr_t key,remixapi_RetainedInstance value) {
    auto& node=nodes[Key{key,0,0}];
    if(!node.value.id)node.value.id=++serial;
    value.id=node.value.id;
    node.value=value; node.seen=frame;
    node.dirty=!node.published || std::memcmp(&node.value,&node.sent,sizeof(node.value))!=0;
  }
  // Allocate all new keys before touching any existing node. A failed group
  // must not mark only part of an atomic visible in this frame.
  bool observeGroups(uintptr_t entity,uint64_t generation,
      const std::vector<remixapi_RetainedInstance>& records) {
    return observeGroups(entity,generation,records.data(),records.size());
  }
  bool observeGroups(uintptr_t entity,uint64_t generation,
      const remixapi_RetainedInstance* records,size_t count) {
    if(!entity || !generation || !records || !count || count>64)return false;
    for(size_t i=0;i<count;++i)if(!records[i].mesh)return false;
    std::array<Key,64> inserted{};std::array<Node*,64> prepared{};size_t added=0;
    try {
      for(size_t i=0;i<count;++i) {
        Key key{entity,generation,uint32_t(i)};
        auto result=nodes.try_emplace(key);
        if(result.second)inserted[added++]=key;
        prepared[i]=&result.first->second;
      }
    }catch(...) {
      for(size_t i=0;i<added;++i)nodes.erase(inserted[i]);
      return false;
    }
    for(size_t i=0;i<count;++i) {
      auto& node=*prepared[i];
      if(!node.value.id)node.value.id=++serial;
      const auto id=node.value.id;
      node.value=records[i];node.value.id=id;
      node.seen=frame;
      node.dirty=!node.published || std::memcmp(&node.value,&node.sent,sizeof(node.value))!=0;
    }
    return true;
  }
  // Geometry generation owns the immutable mesh/blend/picking fields. Only
  // touch visibility after every group matches, so a miss cannot publish half an atomic.
  bool touchGroups(uintptr_t entity,uint64_t generation,size_t count,
      const remixapi_Transform& transform,uint32_t categoryFlags,uint32_t wetTag,int doubleSided=-1) {
    if(!entity || !generation || !count || count>64)return false;
    auto first=nodes.find(Key{entity,generation,0});
    auto it=first;
    for(size_t i=0;i<count;++i,++it) {
      if(it==nodes.end() || it->first.entity!=entity || it->first.generation!=generation ||
          it->first.group!=i){++changeStats.missing;return false;}
      const auto& value=it->second.value;
      if(std::memcmp(&value.transform,&transform,sizeof(transform))!=0){++changeStats.transform;return false;}
      if(value.categoryFlags!=categoryFlags){++changeStats.category;return false;}
      if(value.wetTag!=wetTag){++changeStats.wet;return false;}
      if(doubleSided>=0 && value.doubleSided!=uint32_t(doubleSided))return false;
    }
    if(it!=nodes.end() && it->first.entity==entity && it->first.generation==generation)return false;
    for(size_t i=0;i<count;++i,++first)first->second.seen=frame;
    return true;
  }
  bool submitOrdered(uintptr_t entity,uint64_t generation,size_t count,
      const remixapi_RetainedInterface& api,uint64_t epoch,uint64_t& upserts) {
    if(!count || count>64 || !api.BatchUpsert || !api.DrawOrdered)return false;
    std::array<Node*,64> selected{};
    std::array<uint64_t,64> ids{};
    std::array<remixapi_RetainedInstance,64> changed{};uint32_t changes=0;
    auto it=nodes.find(Key{entity,generation,0});
    for(size_t i=0;i<count;++i,++it) {
      if(it==nodes.end() || it->first.entity!=entity || it->first.generation!=generation ||
          it->first.group!=i || it->second.seen!=frame || !(it->second.value.flags&REMIXAPI_RETAINED_ORDERED))return false;
      auto& node=it->second;selected[i]=&node;ids[i]=node.value.id;
      if(!node.published || node.dirty)changed[changes++]=node.value;
    }
    if(it!=nodes.end() && it->first.entity==entity && it->first.generation==generation)return false;
    if(changes && api.BatchUpsert(epoch,changes,changed.data())!=REMIXAPI_ERROR_CODE_SUCCESS)return false;
    if(api.DrawOrdered(epoch,uint32_t(count),ids.data())!=REMIXAPI_ERROR_CODE_SUCCESS)return false;
    for(size_t i=0;i<count;++i) {
      auto& node=*selected[i];node.sent=node.value;node.published=true;node.dirty=false;
    }
    upserts+=changes;return true;
  }
  void forgetMesh(uint64_t mesh) {
    for(auto it=nodes.begin();it!=nodes.end();) {
      if(it->second.value.mesh==mesh) {
        if(it->second.published)retired.push_back(it->second.value.id);
        it=nodes.erase(it);
      } else ++it;
    }
  }
  Delta prepare() {
    Delta result;
    for(auto it=nodes.begin();it!=nodes.end();) {
      auto& node=it->second;
      if(node.seen!=frame) {
        if(node.published)retired.push_back(node.value.id);
        it=nodes.erase(it); continue;
      }
      if(!node.published || node.dirty)
        result.upserts.push_back(node.value);
      ++it;
    }
    result.removals=retired;
    return result;
  }
  void acknowledge() {
    for(auto& pair:nodes) {
      auto& node=pair.second;
      if(!node.published || node.dirty) {
        node.sent=node.value;node.published=true;node.dirty=false;
      }
    }
    retired.clear();
  }
  void resynchronize() {
    for(auto& pair:nodes)pair.second.published=false;
    retired.clear();
  }
  void clear() { nodes.clear();retired.clear(); }
  const ChangeStats& changes() const { return changeStats; }
  size_t size() const { return nodes.size(); }
};
}
