#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace vcdirect {
struct PipelineAddresses {
  uintptr_t engineSlot=0x7870c0,offsetSlot=0xa0fca0,callback=0x6405a0;
  uintptr_t nodeDefinition=0x6df9a8,nodeBody=0x67b810;
  std::array<uintptr_t,4> callbacks{{0x67bae0,0x67c640,0x67b6d0,0x678b30}};
};

// RenderWare owns these objects on its render thread. Cache only readability,
// never the selected pipeline or callback values. A changed pointer is probed
// immediately; unchanged mappings are probed again on the next scene frame.
template<class Pipeline,class Node,class Definition>
class PipelineGuard {
  struct Range {
    const void* pointer=nullptr;
    size_t size=0;
    uint64_t frame=UINT64_MAX;
    bool valid=false;
  };
  std::array<Range,7> ranges{};
  template<class Probe>
  bool read(size_t slot,const void* pointer,size_t size,uint64_t frame,Probe& probe) {
    auto& range=ranges[slot];
    if(range.pointer!=pointer || range.size!=size || range.frame!=frame) {
      range={pointer,size,frame,pointer && probe(pointer,size)};
    }
    return range.valid;
  }
public:
  template<class Probe>
  bool accepts(uint64_t frame,uintptr_t callback,const PipelineAddresses& addresses,Probe probe) {
    if(callback!=addresses.callback)return false;
    const auto* engineSlot=reinterpret_cast<const uintptr_t*>(addresses.engineSlot);
    const auto* offsetSlot=reinterpret_cast<const int32_t*>(addresses.offsetSlot);
    if(!read(0,engineSlot,sizeof(*engineSlot),frame,probe) ||
        !read(1,offsetSlot,sizeof(*offsetSlot),frame,probe))return false;
    const auto engine=*engineSlot;const auto offset=*offsetSlot;
    if(!engine || offset<0 || offset>65536 ||
        engine>std::numeric_limits<uintptr_t>::max()-uintptr_t(offset)-0x3c)return false;
    const auto* slot=reinterpret_cast<Pipeline* const*>(engine+uintptr_t(offset)+0x3c);
    if(!read(2,slot,sizeof(*slot),frame,probe))return false;
    const auto* pipeline=*slot;
    if(!read(3,pipeline,sizeof(Pipeline),frame,probe) || pipeline->locked ||
        pipeline->numNodes!=1 || pipeline->entryPoint!=0)return false;
    const Node* node=pipeline->nodes;
    if(!read(4,node,sizeof(Node),frame,probe) ||
        reinterpret_cast<uintptr_t>(node->nodeDef)!=addresses.nodeDefinition)return false;
    const Definition* definition=node->nodeDef;
    if(!read(5,definition,sizeof(Definition),frame,probe) ||
        reinterpret_cast<uintptr_t>(definition->nodeMethods.nodeBody)!=addresses.nodeBody)return false;
    const auto* callbacks=static_cast<const uintptr_t*>(node->privateData);
    if(!read(6,callbacks,4*sizeof(uintptr_t),frame,probe))return false;
    for(size_t i=0;i<4;++i)if(callbacks[i]!=addresses.callbacks[i])return false;
    return true;
  }
};
}
