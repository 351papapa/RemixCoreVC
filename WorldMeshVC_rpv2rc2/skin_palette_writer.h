#pragma once
#include "skin_palette_shadow.h"

namespace vcskin {
// Render-thread owned memory transaction. Every destination and every expected
// byte is checked before the first write. The commit callback cannot fail,
// allocate, dispatch work, call game code or change mappings. Caller guarantees
// that these CPU cache pages are not unmapped/modified concurrently. This is the
// same ownership required by native 66C510; not a cross-thread atomic primitive.
struct CpuWriteAccess {
  void* context=nullptr;
  bool (*writable)(void*,Ptr,size_t)=nullptr;
  bool (*read)(void*,Ptr,void*,size_t)=nullptr;
  void (*commit)(void*,Ptr,const void*,size_t)=nullptr;
};
inline bool ApplyPaletteBatch(const CpuWriteAccess& memory,const WriteSpan* spans,size_t count) {
  if(!spans || count!=3 || !memory.writable || !memory.read || !memory.commit)return false;
  // This writer is deliberately limited to the original CPU palette and its
  // two cache-key fields. It cannot be used as an arbitrary game-memory writer.
  if(!spans[0].address || !spans[0].bytes || spans[0].bytes>256*sizeof(Matrix) ||
      spans[0].bytes%sizeof(Matrix) || spans[1].address!=0x78A0E4 || spans[1].bytes!=4 ||
      spans[2].address!=0x78A0E8 || spans[2].bytes!=4)return false;
  constexpr size_t capacity=256*sizeof(Matrix)+8;
  std::array<uint8_t,capacity> staged{},previous{};
  size_t offsets[3]{};size_t total=0;
  for(size_t i=0;i<count;++i) {
    const auto& s=spans[i];const uint64_t end=uint64_t(s.address)+s.bytes;
    if(!s.expected || !s.replacement || end>uint64_t(UINT32_MAX)+1 ||
        !memory.writable(memory.context,s.address,s.bytes))return false;
    for(size_t j=0;j<i;++j)if(uint64_t(s.address)<uint64_t(spans[j].address)+spans[j].bytes &&
        uint64_t(spans[j].address)<end)return false;
    offsets[i]=total;
    if(!memory.read(memory.context,s.address,previous.data()+total,s.bytes) ||
        std::memcmp(previous.data()+total,s.expected,s.bytes))return false;
    std::memcpy(staged.data()+total,s.replacement,s.bytes);total+=s.bytes;
  }
  // No fallible operation occurs below this point; no prefix can be published
  // because a later span failed validation. Replacement bytes are private copies.
  for(size_t i=0;i<count;++i)memory.commit(memory.context,spans[i].address,staged.data()+offsets[i],spans[i].bytes);
  return true;
}
} // namespace vcskin

#if defined(_WIN32) && defined(_M_IX86)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
namespace vcskin {
inline bool NativeCpuWritable(void*,Ptr address,size_t bytes) {
  const uint64_t end=uint64_t(address)+bytes;
  if(!address || !bytes || end>uint64_t(UINT32_MAX)+1)return false;
  uint64_t current=address;
  while(current<end) {
    MEMORY_BASIC_INFORMATION page{};
    if(VirtualQuery(reinterpret_cast<const void*>(uintptr_t(current)),&page,sizeof(page))!=sizeof(page) ||
        page.State!=MEM_COMMIT || (page.Protect&(PAGE_GUARD|PAGE_NOACCESS)))return false;
    const DWORD protection=page.Protect&0xff;
    if(protection!=PAGE_READWRITE && protection!=PAGE_WRITECOPY &&
        protection!=PAGE_EXECUTE_READWRITE && protection!=PAGE_EXECUTE_WRITECOPY)return false;
    const uint64_t next=uint64_t(reinterpret_cast<uintptr_t>(page.BaseAddress))+page.RegionSize;
    if(next<=current)return false;
    current=next;
  }
  return true;
}
inline bool NativeCpuRead(void*,Ptr address,void* output,size_t size) {
  __try {std::memcpy(output,reinterpret_cast<const void*>(address),size);return true;}
  __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
}
inline void NativeCpuCommit(void*,Ptr address,const void* source,size_t size) {
  std::memcpy(reinterpret_cast<void*>(address),source,size);
}
inline WriteBatch NativePaletteWriter() {
  return {nullptr,[](void*,const WriteSpan* spans,size_t count) {
    Ptr currentPalette=0;
    if(!NativeCpuRead(nullptr,0x78A0BC,&currentPalette,4) || !spans || !count || spans[0].address!=currentPalette)return false;
    const CpuWriteAccess access{nullptr,NativeCpuWritable,NativeCpuRead,NativeCpuCommit};
    return ApplyPaletteBatch(access,spans,count);
  }};
}
} // namespace vcskin
#endif
