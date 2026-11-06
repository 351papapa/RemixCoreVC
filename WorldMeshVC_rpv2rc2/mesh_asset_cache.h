#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>
namespace vcasset {
using Key=std::array<uint64_t,2>;
// The cache owns only API objects: never RW/COM pointers or retained instances.
// Publication allocates its map node BEFORE transferring GPU handle ownership.
template<class Group> class Cache {
  struct Item {std::vector<Group> groups;size_t bytes=0;uint64_t used=0;};
  std::map<Key,Item> items;
  size_t total=0;
public:
  size_t bytes()const{return total;}
  size_t size()const{return items.size();}
  template<class Destroy> void trim(size_t limit,Destroy destroy) {
    while(total>limit && !items.empty()) {
      auto oldest=items.begin();
      for(auto it=items.begin();it!=items.end();++it)if(it->second.used<oldest->second.used)oldest=it;
      for(auto& group:oldest->second.groups)destroy(group);
      total-=oldest->second.bytes;items.erase(oldest);
    }
  }
  template<class Destroy> void clear(Destroy destroy) {
    for(auto& p:items)for(auto& group:p.second.groups)destroy(group);
    items.clear();total=0;
  }
  template<class Destroy> bool put(Key key,std::vector<Group>& groups,size_t payload,uint64_t frame,size_t limit,Destroy destroy) {
    if(groups.empty()||!payload||payload>limit||items.find(key)!=items.end())return false;
    trim(limit-payload,destroy);
    try {
      auto result=items.try_emplace(key);
      if(!result.second)return false;
      auto& item=result.first->second;
      item.groups.swap(groups);item.bytes=payload;item.used=frame;total+=payload;
      return true;
    }catch(...){return false;} // caller still owns all handles if allocation failed
  }
  bool take(Key key,std::vector<Group>& groups,size_t& payload) {
    if(!groups.empty())return false;
    auto found=items.find(key);if(found==items.end())return false;
    auto& item=found->second;payload=item.bytes;groups.swap(item.groups);
    total-=item.bytes;items.erase(found);return true;
  }
};
}
