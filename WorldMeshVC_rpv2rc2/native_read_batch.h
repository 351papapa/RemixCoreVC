#pragma once
#include <cstddef>
#include <cstdint>
#include <limits>
#include <windows.h>
namespace vcreadbatch {
inline thread_local bool enabled=true;
inline thread_local uint64_t queries=0,hits=0;
// Only use inside a bounded inspection with no native/COM callbacks. Cache
// mapping proofs, never values. Every new inspection starts empty; no proof
// survives a draw, frame, callback or destruction/unlock notification.
class Scope {
  struct Range {uintptr_t begin=0,end=0;};
  Range ranges[8]{};unsigned next=0;
  Scope* previous=nullptr;bool installed=false;
public:
  static inline thread_local Scope* active=nullptr;
  Scope(){if(enabled){previous=active;active=this;installed=true;}}
  void finish(){if(installed){active=previous;installed=false;}}
  ~Scope(){finish();}
  Scope(const Scope&)=delete;Scope& operator=(const Scope&)=delete;
  bool readable(const void* pointer,size_t size) {
    uintptr_t at=reinterpret_cast<uintptr_t>(pointer);
    if(!at || size>(std::numeric_limits<uintptr_t>::max)()-at)return false;
    const uintptr_t end=at+size;
    while(at<end) {
      bool found=false;
      for(const auto& range:ranges)if(at>=range.begin && at<range.end){at=range.end;found=true;++hits;break;}
      if(found)continue;
      MEMORY_BASIC_INFORMATION m{};++queries;
      if(!VirtualQuery(reinterpret_cast<const void*>(at),&m,sizeof(m)) || m.State!=MEM_COMMIT ||
          (m.Protect&(PAGE_GUARD|PAGE_NOACCESS)))return false;
      const auto begin=reinterpret_cast<uintptr_t>(m.BaseAddress);
      if(m.RegionSize>(std::numeric_limits<uintptr_t>::max)()-begin)return false;
      const auto stop=begin+m.RegionSize;if(begin>at || stop<=at)return false;
      ranges[next]={begin,stop};next=(next+1)%8;at=stop;
    }
    return true;
  }
};
}
