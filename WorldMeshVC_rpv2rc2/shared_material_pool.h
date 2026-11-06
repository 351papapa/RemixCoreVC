#pragma once
#include <functional>
#include <map>
#include <memory>
#include <utility>

namespace vcmesh {
// Mesh groups hold the strong references; the lookup never extends GPU lifetime.
template<class Key,class Handle> class SharedMaterialPool {
public:
  struct Resource {
    Handle handle{};
    std::function<void(Handle)> destroy;
    explicit Resource(std::function<void(Handle)> release):destroy(std::move(release)){}
    ~Resource(){if(handle)destroy(handle);}
    Resource(const Resource&)=delete;
    Resource& operator=(const Resource&)=delete;
  };
  using Lease=std::shared_ptr<Resource>;
private:
  std::map<Key,std::weak_ptr<Resource>> entries;
public:
  template<class Create,class Destroy>
  static Lease create(Create createHandle,Destroy destroyHandle) {
    auto lease=std::make_shared<Resource>(std::move(destroyHandle));
    // Own partial error handles too, including a create callback that throws.
    if(!createHandle(lease->handle) || !lease->handle)return {};
    return lease;
  }
  template<class Create,class Destroy>
  Lease acquire(const Key& key,Create createHandle,Destroy destroyHandle,bool& reused) {
    reused=false;
    auto found=entries.find(key);
    if(found!=entries.end()) {
      auto lease=found->second.lock();
      if(lease){reused=true;return lease;}
    }
    auto lease=create(std::move(createHandle),std::move(destroyHandle));
    // If map publication throws, lease still owns and releases the new handle.
    if(lease)entries[key]=lease;
    return lease;
  }
  void prune() {
    for(auto it=entries.begin();it!=entries.end();) {
      if(it->second.expired())it=entries.erase(it);
      else ++it;
    }
  }
  void clear(){entries.clear();}
  size_t size()const{return entries.size();}
};
}

