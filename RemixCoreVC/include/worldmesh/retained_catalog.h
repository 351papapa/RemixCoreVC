#pragma once
#include "remix_retained.h"
#include <cstdint>
#include <cstring>
#include <map>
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

  struct Key {
    uintptr_t entity=0;uint64_t generation=0;uint32_t group=0;
    bool operator<(const Key& rhs)const {
      return std::tie(entity,generation,group)<std::tie(rhs.entity,rhs.generation,rhs.group);
    }
  };
  struct Node {
    remixapi_RetainedInstance value{};
    remixapi_RetainedInstance sent{};
    uint64_t seen = 0, deferredScan = 0;
    bool published = false;
    bool dirty = true;
    bool stockBackfacePass = false;
    uint8_t persistentGroupSize = 0;
    bool invalidMesh = false, removeOnAck = false;
  };
  std::map<Key,Node> nodes;
  uint64_t serial = 0, frame = 0;
  std::vector<uint64_t> retired;
  bool persistent = false, prepared = false, hasDeferred = false;
  size_t recordBudget = VisibilityRecordBudget;
  VisibilityStats totals{}, next{};
  static bool opaqueUnordered(const remixapi_RetainedInstance& r) {
    const auto& b = r.blend;
    return r.flags == 0 && (!r.useBlend || !b.alphaBlendEnabled ||
        (b.alphaBlendEnabled == 1 && b.colorBlendOp == 0 && b.srcColorBlendFactor == 1 &&
         b.dstColorBlendFactor == 0 && b.alphaBlendOp == 0 && b.srcAlphaBlendFactor == 1 &&
         b.dstAlphaBlendFactor == 0));
  }
public:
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
    clear(); persistent = useVisibility; recordBudget = budget; totals = {};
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
    auto first=nodes.find(Key{entity,generation,0});
    if(first==nodes.end()) {
      if constexpr(!Trace)return false;
      const auto any=nodes.lower_bound(Key{entity,0,0});
      if(any!=nodes.end() && any->first.entity==entity)return reject("generation",any->first.generation,generation);
      return reject("no_entity",0,generation);
    }
    auto it=first;
    for(size_t i=0;i<count;++i,++it) {
      if(it==nodes.end() || it->first.entity!=entity || it->first.generation!=generation ||
          it->first.group!=i)return reject("group_missing",i,count);
      const auto& n=it->second;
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
    if(it!=nodes.end() && it->first.entity==entity && it->first.generation==generation)return reject("group_tail");
    for(size_t i=0;i<count;++i,++first)first->second.deferredScan=scan;
    hasDeferred=true;
    return true;
  }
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
      const remixapi_RetainedInstance* records,size_t count,bool stockBackfacePass=false) {
    if(!entity || !generation || !records || !count || count>64)return false;
    bool eligible = persistent;
    for(size_t i=0;i<count;++i) {
      if(!records[i].mesh || (records[i].flags & ~REMIXAPI_RETAINED_ORDERED))return false;
      if(eligible && !opaqueUnordered(records[i]))eligible=false;
    }
    std::array<Key,64> inserted{};std::array<Node*,64> prepared{};size_t added=0;
    try {
      for(size_t i=0;i<count;++i) {
        Key key{entity,generation,uint32_t(i)};
        auto result=nodes.try_emplace(key);
        if(result.second)inserted[added++]=key;
        if(result.first->second.invalidMesh) {
          for(size_t j=0;j<added;++j)nodes.erase(inserted[j]);
          return false;
        }
        prepared[i]=&result.first->second;
      }
    }catch(...) {
      for(size_t i=0;i<added;++i)nodes.erase(inserted[i]);
      return false;
    }
    for(size_t i=0;i<count;++i) {
      auto& node=*prepared[i];
      node.stockBackfacePass=stockBackfacePass;
      node.persistentGroupSize=eligible?uint8_t(count):0;
      if(!node.value.id)node.value.id=++serial;
      const auto id=node.value.id;
      node.value=records[i];node.value.id=id;
      node.seen=frame;
      node.dirty=!node.published || std::memcmp(&node.value,&node.sent,sizeof(node.value))!=0;
    }
    if(persistent) {
      // A rebuilt atomic may shrink. Its old tail must never reappear.
      auto tail=nodes.lower_bound(Key{entity,generation,uint32_t(count)});
      for(;tail!=nodes.end() && tail->first.entity==entity && tail->first.generation==generation;++tail) {
        tail->second.invalidMesh=true;tail->second.persistentGroupSize=0;
      }
    }
    return true;
  }
  // Geometry generation owns the immutable mesh/blend/picking fields. Validate
  // every group before updating the mutable state of an atomic.
  bool touchGroups(uintptr_t entity,uint64_t generation,size_t count,
      const remixapi_Transform& transform,uint32_t categoryFlags,uint32_t wetTag,int doubleSided=-1,
      bool stockBackfacePass=false) {
    if(!entity || !generation || !count || count>64)return false;
    auto first=nodes.find(Key{entity,generation,0});
    auto it=first;
    for(size_t i=0;i<count;++i,++it) {
      if(it==nodes.end() || it->first.entity!=entity || it->first.generation!=generation ||
          it->first.group!=i || it->second.invalidMesh){++changeStats.missing;return false;}
    }
    if(it!=nodes.end() && it->first.entity==entity && it->first.generation==generation)return false;
    unsigned reason=0;
    for(size_t i=0;i<count;++i,++first) {
      auto& node=first->second;
      node.stockBackfacePass=stockBackfacePass;
      auto& value=node.value;
      const bool moved=std::memcmp(&value.transform,&transform,sizeof(transform))!=0;
      const bool category=value.categoryFlags!=categoryFlags;
      const bool wet=value.wetTag!=wetTag;
      const bool sided=doubleSided>=0 && value.doubleSided!=uint32_t(doubleSided);
      if(moved || category || wet || sided) {
        if(!reason)reason=moved?1:category?2:wet?3:4;
        value.transform=transform;
        value.categoryFlags=categoryFlags;
        value.wetTag=wetTag;
        if(doubleSided>=0)value.doubleSided=uint32_t(doubleSided);
        node.dirty=!node.published || std::memcmp(&value,&node.sent,sizeof(value))!=0;
      }
      node.seen=frame;
    }
    if(reason==1)++changeStats.transform;
    else if(reason==2)++changeStats.category;
    else if(reason==3)++changeStats.wet;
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
          it->first.group!=i || it->second.invalidMesh || it->second.seen!=frame || !(it->second.value.flags&REMIXAPI_RETAINED_ORDERED))return false;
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
    if(persistent) {
      // No allocations in the destruction callback. Mark the complete opaque
      // atomic before its asset is released. Ordered records retire individually.
      for(auto it=nodes.begin();it!=nodes.end();++it) {
        auto& node=it->second;
        if(node.invalidMesh || node.value.mesh!=mesh)continue;
        node.invalidMesh=true;
        if(!node.persistentGroupSize)continue;
        auto member=nodes.find(Key{it->first.entity,it->first.generation,0});
        for(uint8_t i=0;i<node.persistentGroupSize && member!=nodes.end();++i,++member) {
          if(member->first.entity!=it->first.entity || member->first.generation!=it->first.generation)break;
          member->second.invalidMesh=true;
        }
      }
      return;
    }
    for(auto it=nodes.begin();it!=nodes.end();) {
      if(it->second.value.mesh==mesh) {
        if(it->second.published)retired.push_back(it->second.value.id);
        it=nodes.erase(it);
      } else ++it;
    }
  }
  Delta prepare(bool compactVisibility=false,uint64_t outdoorScan=0,bool countSector=false) {
    if(persistent)return prepareVisibility(compactVisibility,outdoorScan,countSector);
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
    if(persistent) {
      if(!prepared)return;
      for(auto it=nodes.begin();it!=nodes.end();) {
        auto& node=it->second;
        if(node.removeOnAck) {it=nodes.erase(it);continue;}
        const bool hidden=node.seen!=frame;
        if(!node.published || node.dirty || hidden!=bool(node.sent.flags&REMIXAPI_RETAINED_HIDDEN)) {
          node.sent=node.value;
          if(hidden)node.sent.flags|=REMIXAPI_RETAINED_HIDDEN;
          node.published=true;node.dirty=false;
        }
        ++it;
      }
      totals.hide+=next.hide;totals.show+=next.show;totals.reuse+=next.reuse;
      totals.prune+=next.prune;totals.evict+=next.evict;
      if(next.sectorKept)totals.sectorKept+=next.sectorKept;
      totals.compactHides+=next.compactHides;totals.compactShows+=next.compactShows;
      totals.compactCalls+=next.compactCalls;
      prepared=false;return;
    }
    for(auto& pair:nodes) {
      auto& node=pair.second;
      if(!node.published || node.dirty) {
        node.sent=node.value;node.published=true;node.dirty=false;
      }
    }
    retired.clear();
  }
  void resynchronize() {
    prepared=false;
    for(auto& pair:nodes)pair.second.published=false;
    retired.clear();
  }
  void clear() { prepared=false;hasDeferred=false;nodes.clear();retired.clear(); }
  const ChangeStats& changes() const { return changeStats; }
  size_t size() const { return nodes.size(); }
private:
  Delta prepareVisibility(bool compactVisibility,uint64_t outdoorScan,bool countSector) {
    Delta result;
    prepared=false;next={};
    using Iterator=decltype(nodes)::iterator;
    std::vector<Iterator> candidates;
    size_t remaining=nodes.size();
    const bool pressure=remaining>recordBudget;
    auto markExpired=[&](const Key& key,Node& n) {
      if(hasDeferred && n.deferredScan) {
        if(n.deferredScan==outdoorScan && !n.invalidMesh && n.published && !n.dirty &&
            !(n.sent.flags&REMIXAPI_RETAINED_HIDDEN)) {
          if(countSector && key.group==0 && n.seen!=frame)++next.sectorKept;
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
      for(auto it=nodes.begin();it!=nodes.end();++it) {
        auto& n=it->second;
        markExpired(it->first,n);
        if(n.removeOnAck)--remaining;
        else if(n.seen!=frame && it->first.group==0)candidates.push_back(it);
      }
    }
    if(remaining>recordBudget && !candidates.empty()) {
      std::sort(candidates.begin(),candidates.end(),[](Iterator a,Iterator b){
        return a->second.seen!=b->second.seen ? a->second.seen<b->second.seen : a->first<b->first;
      });
      for(auto first:candidates) {
        if(remaining<=recordBudget)break;
        const auto count=first->second.persistentGroupSize;
        for(uint8_t i=0;i<count;++i,++first)first->second.removeOnAck=true;
        remaining-=count;next.evict+=count;
      }
    }
    for(auto& entry:nodes) {
      auto& n=entry.second;
      if(!pressure)markExpired(entry.first,n);
      if(n.removeOnAck) {
        if(n.published)result.removals.push_back(n.value.id);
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
        (hide ? result.hides : result.shows).push_back(wire.id);
      else
        result.upserts.push_back(wire);
      if(hide && !wasHidden)++next.hide;
      if(!hide && wasHidden) {
        ++next.show;
        if(onlyVisibility)++next.reuse;
      }
    }
    next.compactHides=result.hides.size();
    next.compactShows=result.shows.size();
    next.compactCalls=(next.compactHides+REMIXAPI_RETAINED_MAX_BATCH-1)/REMIXAPI_RETAINED_MAX_BATCH +
                      (next.compactShows+REMIXAPI_RETAINED_MAX_BATCH-1)/REMIXAPI_RETAINED_MAX_BATCH;
    hasDeferred=false;prepared=true;
    return result;
  }
};
}
