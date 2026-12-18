#pragma once
#include "remix_retained.h"
#include <cstdint>
#include <cstring>
#include <map>
#include <unordered_map>
#include <vector>
#include <tuple>
#include <array>
#include <algorithm>

namespace vcmesh {
// CPU mirror of the renderer catalog. A record is acknowledged only after the
// entire delta has entered the ordered bridge queue.
class RetainedCatalog {
public:
  struct ChangeStats { uint64_t missing=0, transform=0, category=0, wet=0; };
  struct VisibilityStats {
    uint64_t hide=0, show=0, reuse=0, prune=0, evict=0, sectorKept=0;
    uint64_t compactHides=0, compactShows=0, compactCalls=0;
  };
  static constexpr uint64_t VisibilityLifetime = 120;
  static constexpr size_t VisibilityRecordBudget = 32768;
private:
  ChangeStats changeStats;

  struct GroupKey {
    uintptr_t entity=0; uint64_t generation=0;
    bool operator==(const GroupKey& rhs) const noexcept {
      return entity==rhs.entity && generation==rhs.generation;
    }
    bool operator<(const GroupKey& rhs) const noexcept {
      return entity!=rhs.entity ? entity<rhs.entity : generation<rhs.generation;
    }
  };
  struct GroupKeyHash {
    size_t operator()(const GroupKey& k) const noexcept {
      uint64_t x = uint64_t(k.entity) * 0x9E3779B97F4A7C15ull ^ (k.generation * 0xBF58476D1CE4E5B9ull);
      x ^= x >> 30; x *= 0xBF58476D1CE4E5B9ull;
      x ^= x >> 27; x *= 0x94D049BB133111EBull;
      x ^= x >> 31;
      return size_t(x);
    }
  };
  struct Node {
    remixapi_RetainedInstance value{};
    remixapi_RetainedInstance sent{};
    uint64_t seen = 0, deferredScan = 0;
    bool present = false;
    bool published = false;
    bool dirty = true;
    bool stockBackfacePass = false;
    uint8_t persistentGroupSize = 0;
    bool invalidMesh = false, removeOnAck = false;
  };
  using GroupMap = std::unordered_map<GroupKey, std::vector<Node>, GroupKeyHash>;
  GroupMap groups;
  size_t nodeCount = 0;
  uint64_t serial = 0, frame = 0;
  std::vector<uint64_t> retired;
  bool persistent = false, prepared = false, hasDeferred = false;
  size_t recordBudget = VisibilityRecordBudget;
  VisibilityStats totals{}, next{};

  struct TaggedId {
    GroupKey key; size_t group; uint64_t id;
    bool operator<(const TaggedId& o) const noexcept {
      return key != o.key ? key < o.key : group < o.group;
    }
  };
  struct TaggedInst {
    GroupKey key; size_t group; const remixapi_RetainedInstance* ptr; uint32_t extraFlags;
    bool operator<(const TaggedInst& o) const noexcept {
      return key != o.key ? key < o.key : group < o.group;
    }
  };
  template<class T>
  static void flushTaggedIds(std::vector<TaggedId>& src, std::vector<T>& dst) {
    if (src.empty()) return;
    if (src.size() > 1) std::sort(src.begin(), src.end());
    dst.reserve(dst.size() + src.size());
    for (const auto& t : src) dst.push_back(t.id);
  }
  static void flushTaggedInsts(std::vector<TaggedInst>& src, std::vector<remixapi_RetainedInstance>& dst) {
    if (src.empty()) return;
    if (src.size() > 1) std::sort(src.begin(), src.end());
    dst.reserve(dst.size() + src.size());
    for (const auto& t : src) {
      dst.push_back(*t.ptr);
      if (t.extraFlags) dst.back().flags |= t.extraFlags;
    }
  }
  static void trimTail(std::vector<Node>& vec) {
    while (!vec.empty() && !vec.back().present) vec.pop_back();
  }
  static bool opaqueUnordered(const remixapi_RetainedInstance& r) {
    const auto& b = r.blend;
    return r.flags == 0 && (!r.useBlend || !b.alphaBlendEnabled ||
        (b.alphaBlendEnabled == 1 && b.colorBlendOp == 0 && b.srcColorBlendFactor == 1 &&
         b.dstColorBlendFactor == 0 && b.alphaBlendOp == 0 && b.srcAlphaBlendFactor == 1 &&
         b.dstAlphaBlendFactor == 0));
  }
  template<class FlushFn>
  bool queueOrderedVec(std::vector<Node>& vec, size_t count,
      const remixapi_RetainedInterface& api, uint64_t epoch, uint64_t& upserts,
      std::vector<uint64_t>& pendingIds, FlushFn&& flushFn) {
    if (vec.size() != count) return false;
    std::array<uint64_t, 64> ids{};
    std::array<remixapi_RetainedInstance, 64> changed{};
    uint32_t changes = 0;
    for (size_t i = 0; i < count; ++i) {
      auto& node = vec[i];
      if (!node.present || node.invalidMesh || node.seen != frame ||
          !(node.value.flags & REMIXAPI_RETAINED_ORDERED)) return false;
      ids[i] = node.value.id;
      if (!node.published || node.dirty) changed[changes++] = node.value;
    }
    if (changes) {
      if (!flushFn()) return false;
      if (api.BatchUpsert(epoch, changes, changed.data()) != REMIXAPI_ERROR_CODE_SUCCESS) return false;
    } else if (pendingIds.size() + count > REMIXAPI_RETAINED_MAX_BATCH) {
      if (!flushFn()) return false;
    }
    pendingIds.insert(pendingIds.end(), ids.begin(), ids.begin() + count);
    for (size_t i = 0; i < count; ++i) {
      auto& node = vec[i];
      node.sent = node.value; node.published = true; node.dirty = false;
    }
    upserts += changes;
    return true;
  }
  bool submitOrderedVec(std::vector<Node>& vec, size_t count,
      const remixapi_RetainedInterface& api, uint64_t epoch, uint64_t& upserts) {
    if (vec.size() != count) return false;
    std::array<uint64_t, 64> ids{};
    std::array<remixapi_RetainedInstance, 64> changed{};
    uint32_t changes = 0;
    for (size_t i = 0; i < count; ++i) {
      auto& node = vec[i];
      if (!node.present || node.invalidMesh || node.seen != frame ||
          !(node.value.flags & REMIXAPI_RETAINED_ORDERED)) return false;
      ids[i] = node.value.id;
      if (!node.published || node.dirty) changed[changes++] = node.value;
    }
    if (changes && api.BatchUpsert(epoch, changes, changed.data()) != REMIXAPI_ERROR_CODE_SUCCESS) return false;
    if (api.DrawOrdered(epoch, uint32_t(count), ids.data()) != REMIXAPI_ERROR_CODE_SUCCESS) return false;
    for (size_t i = 0; i < count; ++i) {
      auto& node = vec[i];
      node.sent = node.value; node.published = true; node.dirty = false;
    }
    upserts += changes;
    return true;
  }
  std::vector<Node>* touchGroupsImpl(uintptr_t entity, uint64_t generation, size_t count,
      const remixapi_Transform& transform, uint32_t categoryFlags, uint32_t wetTag,
      int doubleSided, bool stockBackfacePass) {
    if (!entity || !generation || !count || count > 64) return nullptr;
    auto it = groups.find(GroupKey{entity, generation});
    if (it == groups.end() || it->second.size() < count) { ++changeStats.missing; return nullptr; }
    auto& vec = it->second;
    for (size_t i = 0; i < count; ++i) {
      if (!vec[i].present || vec[i].invalidMesh) { ++changeStats.missing; return nullptr; }
    }
    if (vec.size() > count) return nullptr;
    unsigned reason = 0;
    for (size_t i = 0; i < count; ++i) {
      auto& node = vec[i];
      node.stockBackfacePass = stockBackfacePass;
      auto& value = node.value;
      const bool moved = std::memcmp(&value.transform, &transform, sizeof(transform)) != 0;
      const bool category = value.categoryFlags != categoryFlags;
      const bool wet = value.wetTag != wetTag;
      const bool sided = doubleSided >= 0 && value.doubleSided != uint32_t(doubleSided);
      if (moved || category || wet || sided) {
        if (!reason) reason = moved ? 1 : category ? 2 : wet ? 3 : 4;
        value.transform = transform;
        value.categoryFlags = categoryFlags;
        value.wetTag = wetTag;
        if (doubleSided >= 0) value.doubleSided = uint32_t(doubleSided);
        node.dirty = !node.published || std::memcmp(&value, &node.sent, sizeof(value)) != 0;
      }
      node.seen = frame;
    }
    if (reason == 1) ++changeStats.transform;
    else if (reason == 2) ++changeStats.category;
    else if (reason == 3) ++changeStats.wet;
    return &vec;
  }
public:
  RetainedCatalog() { groups.reserve(4096); }
  struct Delta {
    std::vector<remixapi_RetainedInstance> upserts;
    std::vector<uint64_t> removals;
    std::vector<uint64_t> hides, shows;

    bool submit(uint64_t epoch, const remixapi_RetainedInterface& api,
                const remixapi_RetainedVisibilityInterface& visibility) const {
      auto batches = [&](const auto& records, auto send) {
        for (size_t i=0; i<records.size(); i+=REMIXAPI_RETAINED_MAX_BATCH) {
          auto count=uint32_t(std::min<size_t>(REMIXAPI_RETAINED_MAX_BATCH, records.size()-i));
          if (send(count, records.data()+i) != REMIXAPI_ERROR_CODE_SUCCESS) return false;
        }
        return true;
      };
      if ((!hides.empty() || !shows.empty()) && !visibility.BatchSetVisibility) return false;
      return batches(removals, [&](auto count, auto ids){ return api.BatchRemove(epoch, count, ids); }) &&
             batches(upserts, [&](auto count, auto records){ return api.BatchUpsert(epoch, count, records); }) &&
             batches(hides, [&](auto count, auto ids){ return visibility.BatchSetVisibility(epoch, 0, count, ids); }) &&
             batches(shows, [&](auto count, auto ids){ return visibility.BatchSetVisibility(epoch, 1, count, ids); }) &&
             api.CommitFrame(epoch) == REMIXAPI_ERROR_CODE_SUCCESS;
    }
  };
  // Called after a successful remote Clear. Never carry a hidden ID across sessions.
  void startSession(bool useVisibility, size_t budget = VisibilityRecordBudget) {
    clear(); groups.reserve(4096); persistent = useVisibility; recordBudget = budget; totals = {};
  }
  bool visibilityEnabled() const { return persistent; }
  const VisibilityStats& visibilityStats() const { return totals; }
  void begin() { ++frame; prepared = false; }
  // An exterior scan may run before renderScene.before. Store its native
  // frame token, never the entity pointer, for the matching scene to consume.
  struct DeferMismatch { const char* reason=""; uint64_t stored=0,input=0; };
  template<bool Trace=false>
  bool deferVisibleGroups(uintptr_t entity,uint64_t generation,size_t count,uint64_t scan,
      const remixapi_Transform& transform,uint32_t wetTag,int doubleSided,DeferMismatch* mismatch=nullptr) {
    auto reject=[&](const char* reason,uint64_t stored=0,uint64_t input=0) {
      if constexpr(Trace){if(mismatch)*mismatch={reason,stored,input};}
      return false;
    };
    if(!persistent || !scan || !entity || !generation || !count || count>64)return reject("catalog_input");
    auto it=groups.find(GroupKey{entity,generation});
    if(it==groups.end() || it->second.empty() || !it->second[0].present) {
      if constexpr(!Trace)return false;
      for (const auto& kv : groups) {
        if (kv.first.entity == entity && !kv.second.empty())
          return reject("generation", kv.first.generation, generation);
      }
      return reject("no_entity",0,generation);
    }
    auto& vec = it->second;
    for(size_t i=0;i<count;++i) {
      if(i>=vec.size() || !vec[i].present)return reject("group_missing",i,count);
      const auto& n=vec[i];
      if(n.invalidMesh || n.removeOnAck)return reject("invalid");
      if(!n.published || n.dirty)return reject("unpublished_dirty",n.published,n.dirty);
      if(n.sent.flags)return reject("hidden_ordered",n.sent.flags);
      if(frame-n.seen>1)return reject("unseen",n.seen,frame);
      if(n.persistentGroupSize!=count)return reject("group_ineligible",n.persistentGroupSize,count);
      if(n.sent.categoryFlags)return reject("category",n.sent.categoryFlags);
      if(!n.stockBackfacePass)return reject("unknown_pass");
      if(n.sent.wetTag!=wetTag)return reject("wet",n.sent.wetTag,wetTag);
      if(doubleSided>=0 && n.sent.doubleSided!=uint32_t(doubleSided))return reject("double_sided",n.sent.doubleSided,doubleSided);
      if(std::memcmp(&n.sent.transform,&transform,sizeof(transform))) {
        if constexpr(Trace) {
          const auto& old=n.sent.transform.matrix;
          const auto& now=transform.matrix;
          for(size_t axis=0;axis<3;++axis)for(size_t col=0;col<4;++col) {
            uint32_t a,b;std::memcpy(&a,&old[axis][col],sizeof(a));std::memcpy(&b,&now[axis][col],sizeof(b));
            if(a!=b)return reject("transform_bits",a,b);
          }
        }
        return reject("transform_bits");
      }
    }
    if(vec.size()>count)return reject("group_tail");
    for(size_t i=0;i<count;++i)vec[i].deferredScan=scan;
    hasDeferred=true;
    return true;
  }
  void observe(uintptr_t key,remixapi_RetainedInstance value) {
    auto& vec=groups[GroupKey{key,0}];
    if(vec.empty())vec.resize(1);
    auto& node=vec[0];
    if(!node.present){node=Node{};node.present=true;++nodeCount;}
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
      const remixapi_RetainedInstance* records,size_t count,bool stockBackfacePass=false) {
    if(!entity || !generation || !records || !count || count>64)return false;
    bool eligible = persistent;
    for(size_t i=0;i<count;++i) {
      if(!records[i].mesh || (records[i].flags & ~REMIXAPI_RETAINED_ORDERED))return false;
      if(eligible && !opaqueUnordered(records[i]))eligible=false;
    }
    auto it = groups.find(GroupKey{entity, generation});
    if (it != groups.end()) {
      const auto& existing = it->second;
      for (size_t i = 0; i < count && i < existing.size(); ++i) {
        if (existing[i].present && existing[i].invalidMesh) return false;
      }
    }
    std::vector<Node>* vecPtr = nullptr;
    try {
      if (it == groups.end()) {
        std::vector<Node> fresh(count);
        for (size_t i = 0; i < count; ++i) fresh[i].present = true;
        auto res = groups.emplace(GroupKey{entity, generation}, std::move(fresh));
        vecPtr = &res.first->second;
        nodeCount += count;
      } else {
        vecPtr = &it->second;
        if (vecPtr->size() < count) vecPtr->resize(count);
        for (size_t i = 0; i < count; ++i) {
          if (!(*vecPtr)[i].present) { (*vecPtr)[i] = Node{}; (*vecPtr)[i].present = true; ++nodeCount; }
        }
      }
    } catch (...) {
      return false;
    }
    auto& vec = *vecPtr;
    for(size_t i=0;i<count;++i) {
      auto& node=vec[i];
      node.stockBackfacePass=stockBackfacePass;
      node.persistentGroupSize=eligible?uint8_t(count):0;
      if(!node.value.id)node.value.id=++serial;
      const auto id=node.value.id;
      node.value=records[i];node.value.id=id;
      node.seen=frame;
      node.dirty=!node.published || std::memcmp(&node.value,&node.sent,sizeof(node.value))!=0;
    }
    if(persistent && vec.size()>count) {
      // A rebuilt atomic may shrink. Its old tail must never reappear.
      for(size_t i=count;i<vec.size();++i) {
        if(vec[i].present){vec[i].invalidMesh=true;vec[i].persistentGroupSize=0;}
      }
    }
    return true;
  }
  // Geometry generation owns the immutable mesh/blend/picking fields. Validate
  // every group before updating the mutable state of an atomic.
  bool touchGroups(uintptr_t entity,uint64_t generation,size_t count,
      const remixapi_Transform& transform,uint32_t categoryFlags,uint32_t wetTag,int doubleSided=-1,
      bool stockBackfacePass=false) {
    return touchGroupsImpl(entity, generation, count, transform, categoryFlags, wetTag, doubleSided, stockBackfacePass) != nullptr;
  }
  bool submitOrdered(uintptr_t entity,uint64_t generation,size_t count,
      const remixapi_RetainedInterface& api,uint64_t epoch,uint64_t& upserts) {
    if(!count || count>64 || !api.BatchUpsert || !api.DrawOrdered)return false;
    auto it=groups.find(GroupKey{entity,generation});
    if(it==groups.end())return false;
    return submitOrderedVec(it->second, count, api, epoch, upserts);
  }
  template<class FlushFn>
  bool queueOrdered(uintptr_t entity,uint64_t generation,size_t count,
      const remixapi_RetainedInterface& api,uint64_t epoch,uint64_t& upserts,
      std::vector<uint64_t>& pendingIds,FlushFn&& flushFn) {
    if(!count || count>64 || !api.BatchUpsert || !api.DrawOrdered)return false;
    auto it=groups.find(GroupKey{entity,generation});
    if(it==groups.end())return false;
    return queueOrderedVec(it->second, count, api, epoch, upserts, pendingIds, std::forward<FlushFn>(flushFn));
  }
  template<class FlushFn>
  bool touchAndQueueOrdered(uintptr_t entity,uint64_t generation,size_t count,
      const remixapi_Transform& transform,uint32_t categoryFlags,uint32_t wetTag,int doubleSided,
      bool stockBackfacePass,const remixapi_RetainedInterface& api,uint64_t epoch,
      uint64_t& upserts,std::vector<uint64_t>& pendingIds,FlushFn&& flushFn,bool& orderedOk) {
    orderedOk = false;
    auto* vec = touchGroupsImpl(entity, generation, count, transform, categoryFlags, wetTag, doubleSided, stockBackfacePass);
    if (!vec) return false;
    if (!api.BatchUpsert || !api.DrawOrdered) return true;
    orderedOk = queueOrderedVec(*vec, count, api, epoch, upserts, pendingIds, std::forward<FlushFn>(flushFn));
    return true;
  }
  // Fused single-lookup path for touchGroups + submitOrdered.
  // Returns true if the group matched and was touched; orderedOk reports DrawOrdered result.
  bool touchAndSubmitOrdered(uintptr_t entity,uint64_t generation,size_t count,
      const remixapi_Transform& transform,uint32_t categoryFlags,uint32_t wetTag,int doubleSided,
      bool stockBackfacePass,const remixapi_RetainedInterface& api,uint64_t epoch,
      uint64_t& upserts,bool& orderedOk) {
    orderedOk = false;
    auto* vec = touchGroupsImpl(entity, generation, count, transform, categoryFlags, wetTag, doubleSided, stockBackfacePass);
    if (!vec) return false;
    if (!api.BatchUpsert || !api.DrawOrdered) return true;
    orderedOk = submitOrderedVec(*vec, count, api, epoch, upserts);
    return true;
  }
  void forgetMesh(uint64_t mesh) {
    if(persistent) {
      // No allocations in the destruction callback. Mark the complete opaque
      // atomic before its asset is released. Ordered records retire individually.
      for(auto& kv : groups) {
        auto& vec = kv.second;
        for(auto& node : vec) {
          if(!node.present || node.invalidMesh || node.value.mesh!=mesh)continue;
          node.invalidMesh=true;
          if(!node.persistentGroupSize)continue;
          const size_t lim = (std::min)(size_t(node.persistentGroupSize), vec.size());
          for(size_t i=0;i<lim;++i)if(vec[i].present)vec[i].invalidMesh=true;
        }
      }
      return;
    }
    std::vector<TaggedId> newlyRetired;
    for(auto it=groups.begin();it!=groups.end();) {
      auto& vec = it->second;
      for(size_t i=0;i<vec.size();++i) {
        auto& node = vec[i];
        if(node.present && node.value.mesh==mesh) {
          if(node.published)newlyRetired.push_back({it->first, i, node.value.id});
          node.present=false;--nodeCount;
        }
      }
      trimTail(vec);
      if(vec.empty())it=groups.erase(it);
      else ++it;
    }
    flushTaggedIds(newlyRetired, retired);
  }
  Delta prepare(bool compactVisibility=false,uint64_t outdoorScan=0,bool countSector=false) {
    if(persistent)return prepareVisibility(compactVisibility,outdoorScan,countSector);
    Delta result;
    std::vector<TaggedInst> upserts;
    std::vector<TaggedId> newlyRetired;
    for(auto it=groups.begin();it!=groups.end();) {
      auto& vec = it->second;
      for(size_t i=0;i<vec.size();++i) {
        auto& node = vec[i];
        if(!node.present)continue;
        if(node.seen!=frame) {
          if(node.published)newlyRetired.push_back({it->first, i, node.value.id});
          node.present=false;--nodeCount;
          continue;
        }
        if(!node.published || node.dirty)
          upserts.push_back({it->first, i, &node.value, 0});
      }
      trimTail(vec);
      if(vec.empty())it=groups.erase(it);
      else ++it;
    }
    flushTaggedInsts(upserts, result.upserts);
    flushTaggedIds(newlyRetired, retired);
    result.removals=retired;
    return result;
  }
  void acknowledge() {
    if(persistent) {
      if(!prepared)return;
      for(auto it=groups.begin();it!=groups.end();) {
        auto& vec = it->second;
        bool anyRemoved = false;
        for(auto& node : vec) {
          if(!node.present)continue;
          if(node.removeOnAck){node.present=false;--nodeCount;anyRemoved=true;continue;}
          const bool hidden=node.seen!=frame;
          if(!node.published || node.dirty || hidden!=bool(node.sent.flags&REMIXAPI_RETAINED_HIDDEN)) {
            node.sent=node.value;
            if(hidden)node.sent.flags|=REMIXAPI_RETAINED_HIDDEN;
            node.published=true;node.dirty=false;
          }
        }
        if(anyRemoved){trimTail(vec);if(vec.empty()){it=groups.erase(it);continue;}}
        ++it;
      }
      totals.hide+=next.hide;totals.show+=next.show;totals.reuse+=next.reuse;
      totals.prune+=next.prune;totals.evict+=next.evict;
      if(next.sectorKept)totals.sectorKept+=next.sectorKept;
      totals.compactHides+=next.compactHides;totals.compactShows+=next.compactShows;
      totals.compactCalls+=next.compactCalls;
      prepared=false;return;
    }
    for(auto& kv : groups) {
      for(auto& node : kv.second) {
        if(node.present && (!node.published || node.dirty)) {
          node.sent=node.value;node.published=true;node.dirty=false;
        }
      }
    }
    retired.clear();
  }
  void resynchronize() {
    prepared=false;
    for(auto& kv : groups)for(auto& node : kv.second)node.published=false;
    retired.clear();
  }
  void clear() { prepared=false;hasDeferred=false;groups.clear();nodeCount=0;retired.clear(); }
  const ChangeStats& changes() const { return changeStats; }
  size_t size() const { return nodeCount; }
private:
  Delta prepareVisibility(bool compactVisibility,uint64_t outdoorScan,bool countSector) {
    Delta result;
    prepared=false;next={};
    using Iterator=GroupMap::iterator;
    std::vector<Iterator> candidates;
    size_t remaining=nodeCount;
    const bool pressure=remaining>recordBudget;
    auto markExpired=[&](size_t groupIdx,Node& n) {
      if(hasDeferred && n.deferredScan) {
        if(n.deferredScan==outdoorScan && !n.invalidMesh && n.published && !n.dirty &&
            !(n.sent.flags&REMIXAPI_RETAINED_HIDDEN)) {
          if(countSector && groupIdx==0 && n.seen!=frame)++next.sectorKept;
          n.seen=frame;
        }
        n.deferredScan=0;
      }
      const bool missing=n.seen!=frame;
      const bool expired=frame-n.seen>=VisibilityLifetime;
      n.removeOnAck=n.invalidMesh || (missing && (!n.published || !n.persistentGroupSize || expired));
      if(n.removeOnAck && n.published && !n.invalidMesh && n.persistentGroupSize && expired)++next.prune;
    };
    if(pressure) {
      for(auto it=groups.begin();it!=groups.end();++it) {
        auto& vec = it->second;
        for(size_t i=0;i<vec.size();++i) {
          auto& n=vec[i];
          if(!n.present)continue;
          markExpired(i,n);
          if(n.removeOnAck)--remaining;
          else if(n.seen!=frame && i==0)candidates.push_back(it);
        }
      }
    }
    if(remaining>recordBudget && !candidates.empty()) {
      std::sort(candidates.begin(),candidates.end(),[](Iterator a,Iterator b){
        const auto sa=a->second[0].seen, sb=b->second[0].seen;
        return sa!=sb ? sa<sb : a->first<b->first;
      });
      for(auto it:candidates) {
        if(remaining<=recordBudget)break;
        auto& vec=it->second;
        const auto count=vec[0].persistentGroupSize;
        for(uint8_t i=0;i<count && i<vec.size();++i)if(vec[i].present)vec[i].removeOnAck=true;
        remaining-=count;next.evict+=count;
      }
    }
    std::vector<TaggedInst> upserts;
    std::vector<TaggedId> removals, hides, shows;
    for(auto& kv : groups) {
      auto& vec = kv.second;
      for(size_t i=0;i<vec.size();++i) {
        auto& n=vec[i];
        if(!n.present)continue;
        if(!pressure)markExpired(i,n);
        if(n.removeOnAck) {
          if(n.published)removals.push_back({kv.first, i, n.value.id});
          continue;
        }
        const bool hide=n.seen!=frame;
        const bool wasHidden=n.published && (n.sent.flags&REMIXAPI_RETAINED_HIDDEN);
        if(n.published && !n.dirty && hide==wasHidden)continue;
        auto wire=n.value;
        if(hide)wire.flags|=REMIXAPI_RETAINED_HIDDEN;
        bool onlyVisibility=false;
        if(n.published && hide!=wasHidden && (compactVisibility || wasHidden)) {
          // Match the complete last-published record, including geometry, transform,
          // blend, wetness and picking identity. Ignore only the HIDDEN bit.
          wire.flags^=REMIXAPI_RETAINED_HIDDEN;
          onlyVisibility=std::memcmp(&wire,&n.sent,sizeof(wire))==0;
          wire.flags^=REMIXAPI_RETAINED_HIDDEN;
        }
        if(compactVisibility && n.persistentGroupSize && onlyVisibility)
          (hide ? hides : shows).push_back({kv.first, i, wire.id});
        else
          upserts.push_back({kv.first, i, &n.value, hide ? REMIXAPI_RETAINED_HIDDEN : 0u});
        if(hide && !wasHidden)++next.hide;
        if(!hide && wasHidden) {
          ++next.show;
          if(onlyVisibility)++next.reuse;
        }
      }
    }
    flushTaggedInsts(upserts, result.upserts);
    flushTaggedIds(removals, result.removals);
    flushTaggedIds(hides, result.hides);
    flushTaggedIds(shows, result.shows);
    next.compactHides=result.hides.size();
    next.compactShows=result.shows.size();
    next.compactCalls=(next.compactHides+REMIXAPI_RETAINED_MAX_BATCH-1)/REMIXAPI_RETAINED_MAX_BATCH +
                      (next.compactShows+REMIXAPI_RETAINED_MAX_BATCH-1)/REMIXAPI_RETAINED_MAX_BATCH;
    hasDeferred=false;prepared=true;
    return result;
  }
};
}
