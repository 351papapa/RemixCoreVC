#pragma once
#include <cstddef>
#include <cstdint>
#include <list>
#include <iterator>
#include <unordered_map>

namespace vcdirect {
// Render-thread queue, protected by WorldMesh's lifecycle mutex. Cancellation
// removes the node itself: no stale FIFO tombstones survive address reuse.
template<class Key, size_t Capacity = 8192> class PreparationQueue {
  std::list<Key> order;
  std::unordered_map<Key, typename std::list<Key>::iterator> pending;
public:
  PreparationQueue() = default;
  PreparationQueue(const PreparationQueue&) = delete;
  PreparationQueue& operator=(const PreparationQueue&) = delete;
  bool contains(Key key) const { return pending.find(key)!=pending.end(); }
  bool push(Key key) {
    if(!key)return false;
    if(contains(key))return true;
    if(pending.size()>=Capacity)return false;
    order.push_back(key);
    try { pending.emplace(key,std::prev(order.end())); }
    catch(...) { order.pop_back();throw; }
    return true;
  }
  bool erase(Key key) {
    auto it=pending.find(key);if(it==pending.end())return false;
    order.erase(it->second);pending.erase(it);return true;
  }
  Key pop() {
    if(order.empty())return Key{};
    const auto key=order.front();pending.erase(key);order.pop_front();return key;
  }
  void clear() { pending.clear();order.clear(); }
  size_t size() const { return pending.size(); }
};
// NONE and CCW use the same uploaded winding; sidedness belongs to the instance.
// CW still needs flipped indices and must invalidate/rebuild the mesh.
inline bool SameWinding(uint32_t a,uint32_t b) { return (a==2)==(b==2); }
}
