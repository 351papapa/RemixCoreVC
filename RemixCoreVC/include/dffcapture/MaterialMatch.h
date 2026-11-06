#pragma once
#include "DrawObserver.h"
#include <windows.h>
inline bool CaptureReadable(const void* pointer,size_t bytes) {
  uintptr_t at=reinterpret_cast<uintptr_t>(pointer), end=at+bytes;
  if(!at || end<at) return false;
  while(at<end) {
    MEMORY_BASIC_INFORMATION info{};
    if(!VirtualQuery(reinterpret_cast<void*>(at),&info,sizeof(info)) || info.State!=MEM_COMMIT || (info.Protect&(PAGE_GUARD|PAGE_NOACCESS))) return false;
    auto next=reinterpret_cast<uintptr_t>(info.BaseAddress)+info.RegionSize;
    if(next<=at)return false;at=next;
  }
  return true;
}
// VC 1.0 GeometryDestroy (0x64CFF2) loads the resource at +0x58.
// The SDK header inserts ignoredSurfaceProps and places repEntry at +0x64.
inline RwResEntry* VcGeometryEntry(RpGeometry* geometry) {
  return geometry && CaptureReadable(geometry,0x5c)
    ? *reinterpret_cast<RwResEntry**>(reinterpret_cast<unsigned char*>(geometry)+0x58) : nullptr;
}
// Buffer identity alone is insufficient when RW shares a VB across materials.
inline int MatchDrawMaterial(RpGeometry* geometry, RwResEntry* entry, const DffDrawInfo& draw) {
  if(!geometry || !CaptureReadable(entry,sizeof(RwResEntry)+sizeof(RxD3D8ResEntryHeader)) || draw.kind>1 || entry->size<(int)sizeof(RxD3D8ResEntryHeader)) return -1;
  auto header=reinterpret_cast<RxD3D8ResEntryHeader*>(entry+1);
  if(header->numMeshes>=4096 || sizeof(*header)+header->numMeshes*sizeof(RxD3D8InstanceData)>(size_t)entry->size) return -1;
  if(!CaptureReadable(entry,sizeof(RwResEntry)+sizeof(*header)+header->numMeshes*sizeof(RxD3D8InstanceData)))return -1;
  auto data=reinterpret_cast<RxD3D8InstanceData*>(header+1);
  int material=-1, matches=0;
  for(unsigned n=0;n<header->numMeshes;++n) {
    const auto& x=data[n];
    if((uintptr_t)x.vertexBuffer!=draw.vertexBuffer || x.primType!=draw.primitiveType) continue;
    if(draw.kind==1 && ((uintptr_t)x.indexBuffer!=draw.indexBuffer || x.baseIndex!=(uint32_t)draw.baseVertex || x.numVertices!=(int)draw.numVertices)) continue;
    if(draw.kind==0 && x.baseIndex!=draw.start) continue;
    for(int m=0;m<geometry->matList.numMaterials;++m) if(geometry->matList.materials[m]==x.material) {material=m;++matches;break;}
  }
  return matches==1 ? material : -1;
}
