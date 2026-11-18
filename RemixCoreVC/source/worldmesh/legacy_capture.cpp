#define NOMINMAX
#include "legacy_capture.h"
#include "d3d8.hpp"
#include "DrawObserver.h"
#include "draw_observer_v2.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>
#include <deque>
#include <fstream>
#include <limits>

namespace vclegacy {
namespace {
static_assert(D3DFVF_NORMAL==0x10u,"V2 attribute flags must match observed FVF NORMAL");
constexpr size_t MaxPending=16, MaxDraws=64, MaxBytes=32*1024*1024;
constexpr uint32_t MaxVertices=65536, MaxIndices=192000;
constexpr uint64_t TimeoutMs=5000;
struct BufferUnlock {
  IDirect3DVertexBuffer8* vb=nullptr; IDirect3DIndexBuffer8* ib=nullptr;
  ~BufferUnlock(){if(vb)vb->Unlock();if(ib)ib->Unlock();}
};
uint32_t IndexCount(uint32_t primitive,uint32_t count) {
  if(!count || count>MaxIndices/3)return 0;
  if(primitive==D3DPT_TRIANGLELIST)return count*3;
  if(primitive==D3DPT_TRIANGLESTRIP || primitive==D3DPT_TRIANGLEFAN)return count+2;
  return 0;
}
// Only canonical untransformed fixed-function XYZ vertices; no skinning, RHW,
// programmable shader or non-2D texture coordinates. Observer admission requires UV set 0.
// Match the runtime selected-UV extraction even when unused UV sets follow it.
bool DecodeFVF(uint32_t fvf,uint32_t stride,size_t& normal,size_t& diffuse,size_t& uv,size_t& size) {
  const uint32_t allowed=D3DFVF_XYZ|D3DFVF_NORMAL|D3DFVF_DIFFUSE|D3DFVF_SPECULAR|D3DFVF_TEXCOUNT_MASK;
  if((fvf&D3DFVF_POSITION_MASK)!=D3DFVF_XYZ || (fvf&~allowed) || stride>128)return false;
  const uint32_t uvCount=(fvf&D3DFVF_TEXCOUNT_MASK)>>D3DFVF_TEXCOUNT_SHIFT;
  if(uvCount>8)return false;
  size=12; normal=diffuse=uv=SIZE_MAX;
  if(fvf&D3DFVF_NORMAL){normal=size;size+=12;}
  if(fvf&D3DFVF_DIFFUSE){diffuse=size;size+=4;}
  if(fvf&D3DFVF_SPECULAR)size+=4;
  if(uvCount){uv=size;size+=8*uvCount;}
  return stride>=size;
}
bool Snapshot(const DffDrawInfo& d,const std::vector<ResourceMesh>& meshes,DrawCapture& out,std::string& error,bool originalVertexAttributes=false) {
  auto fail=[&](const char* text){error=text;return false;};
  if(d.kind>1 || !d.vertexBuffer || !d.zWrite) {
    error="unsupported draw state/kind kind="+std::to_string(d.kind)+" alpha="+std::to_string(d.alphaBlend)+
      " src="+std::to_string(d.srcBlend)+" dst="+std::to_string(d.dstBlend)+" zwrite="+std::to_string(d.zWrite);
    return false;
  }
  if(d.cullMode<D3DCULL_NONE || d.cullMode>D3DCULL_CCW)return fail("unsupported cull state");
  const uint32_t count=IndexCount(d.primitiveType,d.primitiveCount);
  size_t normal,diffuse,uv,vertexSize;
  if(!count || !DecodeFVF(d.vertexShader,d.stride,normal,diffuse,uv,vertexSize)){error="unsupported FVF/topology fvf="+std::to_string(d.vertexShader)+" stride="+std::to_string(d.stride)+" primitive="+std::to_string(d.primitiveType)+" count="+std::to_string(d.primitiveCount);return false;}
  size_t matched=SIZE_MAX;
  for(size_t i=0;i<meshes.size();++i){const auto& r=meshes[i];
    if(r.vertexBuffer!=d.vertexBuffer || r.primitiveType!=d.primitiveType || r.stride!=d.stride || r.fvf!=d.vertexShader)continue;
    if(d.kind==1 && (r.indexBuffer!=d.indexBuffer || r.baseVertex!=d.baseVertex ||
        uint64_t(d.start)+count>r.numIndices || d.numVertices>r.numVertices))continue;
    if(d.kind==0 && (d.start<uint32_t(r.baseVertex) || uint64_t(d.start)+count>uint64_t(uint32_t(r.baseVertex))+r.numVertices))continue;
    if(matched!=SIZE_MAX)return fail("ambiguous RW resource mesh"); matched=i;
  }
  if(matched==SIZE_MAX)return fail("unmatched RW resource mesh");
  out.resourceMesh=uint32_t(matched);out.materialSlot=meshes[matched].materialSlot;out.primitiveType=d.primitiveType;
  out.sourceKind=d.kind;out.sourceStart=d.start;out.sourceCount=count;
  out.cullMode=d.cullMode;
  auto vb=reinterpret_cast<IDirect3DVertexBuffer8*>(uintptr_t(d.vertexBuffer));
  D3DVERTEXBUFFER_DESC vd{};
  if(FAILED(vb->GetDesc(&vd)) || vd.Pool!=D3DPOOL_MANAGED || (vd.Usage&D3DUSAGE_DYNAMIC))return fail("vertex buffer is not static managed");
  std::vector<uint32_t> raw(count);
  if(d.kind==1){
    if(!d.indexBuffer || !d.numVertices || d.numVertices>MaxVertices)return fail("invalid index draw range");
    auto ib=reinterpret_cast<IDirect3DIndexBuffer8*>(uintptr_t(d.indexBuffer));
    D3DINDEXBUFFER_DESC id{};
    if(FAILED(ib->GetDesc(&id)) || id.Pool!=D3DPOOL_MANAGED || (id.Usage&D3DUSAGE_DYNAMIC))return fail("index buffer is not static managed");
    const size_t width=id.Format==D3DFMT_INDEX16?2:id.Format==D3DFMT_INDEX32?4:0;
    const uint64_t offset=uint64_t(d.start)*width, bytes=uint64_t(count)*width;
    if(!width || offset+bytes>id.Size || bytes>UINT32_MAX)return fail("index byte range overflow");
    BYTE* data=nullptr;
    if(FAILED(ib->Lock(UINT(offset),UINT(bytes),&data,D3DLOCK_READONLY)))return fail("index lock failed");
    BufferUnlock unlock;unlock.ib=ib;
    if(!data)return fail("index lock returned null");
    for(size_t i=0;i<count;++i){if(width==2){uint16_t v;memcpy(&v,data+i*2,2);raw[i]=v;}else memcpy(&raw[i],data+i*4,4);}
  }else{for(uint32_t i=0;i<count;++i)raw[i]=i;}
  const auto bounds=std::minmax_element(raw.begin(),raw.end());
  const uint32_t low=*bounds.first,high=*bounds.second;
  if(uint64_t(high)-low+1>MaxVertices)return fail("vertex range budget");
  if(d.kind==1 && (low<d.minVertex || uint64_t(high)>=uint64_t(d.minVertex)+d.numVertices))return fail("indices outside declared vertex range");
  const int64_t first=(d.kind==1?int64_t(d.baseVertex):int64_t(d.start))+low;
  const uint64_t vertexCount=uint64_t(high)-low+1;
  out.sourceFvf=d.vertexShader;out.sourceVertexRange=uint32_t(vertexCount);
  if(first<0 || uint64_t(first)*d.stride+vertexCount*d.stride>vd.Size)return fail("vertex byte range overflow");
  std::vector<vcmesh::Vertex> vertices(static_cast<size_t>(vertexCount));
  {
    BYTE* data=nullptr;
    if(FAILED(vb->Lock(UINT(uint64_t(first)*d.stride),UINT(vertexCount*d.stride),&data,D3DLOCK_READONLY)))return fail("vertex lock failed");
    BufferUnlock unlock;unlock.vb=vb;
    if(!data)return fail("vertex lock returned null");
    for(size_t i=0;i<vertices.size();++i){auto& v=vertices[i];const auto p=data+i*d.stride;
      memcpy(v.position,p,12);if(normal!=SIZE_MAX)memcpy(v.normal,p+normal,12);
      if(uv!=SIZE_MAX)memcpy(v.uv,p+uv,8);v.color=0xffffffffu;if(diffuse!=SIZE_MAX)memcpy(&v.color,p+diffuse,4);
    }
  }
  std::vector<vcmesh::Triangle> triangles;triangles.reserve(d.primitiveCount);
  for(uint32_t i=0;i<d.primitiveCount;++i){uint32_t a,b,c;
    if(d.primitiveType==D3DPT_TRIANGLELIST){a=raw[i*3];b=raw[i*3+1];c=raw[i*3+2];}
    else if(d.primitiveType==D3DPT_TRIANGLESTRIP){a=raw[i];b=raw[i+1];c=raw[i+2];if(i&1)std::swap(a,b);}
    else{a=raw[0];b=raw[i+1];c=raw[i+2];}
    triangles.push_back({{a-low,b-low,c-low},0});
  }
  vcmesh::Limits limits;limits.maxInputVertices=MaxVertices;limits.maxInputTriangles=MaxIndices/3;
  limits.maxOutputVertices=MaxIndices;limits.maxOutputIndices=MaxIndices;limits.maxSurfaces=1;
  auto converted=vcmesh::Convert({vertices.data(),vertices.size(),triangles.data(),triangles.size(),1,normal!=SIZE_MAX,vcmesh::MissingNormals::FlatWhenMissing,originalVertexAttributes},limits);
  if(!converted || converted.surfaces.size()!=1)return fail("geometry conversion rejected");
  out.vertices=std::move(converted.surfaces[0].vertices);out.indices=std::move(converted.surfaces[0].indices);
  out.originalVertexAttributes=originalVertexAttributes;
  return true;
}
}
struct Capture::Impl {
  struct Pending {Completed value;std::vector<ResourceMesh> resources;std::vector<bool> hashes,states;uint64_t started=0;size_t bytes=0;bool ended=false,originalVertexAttributes=false;};
  std::deque<std::unique_ptr<Pending>> pending;
  Pending* active=nullptr;
  size_t heldBytes=0;
  std::filesystem::path csv,stateCsv;uint64_t offset=0,stateOffset=0;
  uint32_t subscription=0,thread=0;
  DffSubscribeDrawObserver subscribe=nullptr;
  DffUnsubscribeDrawObserver unsubscribe=nullptr;
  void DetachObserver() {
    if(!subscription || GetCurrentThreadId()!=thread)return;
    unsubscribe(subscription);
    subscription=0;
  }
  static uint32_t __cdecl Observe(void* user,const DffTraceEvent* event) {
    auto& self=*static_cast<Impl*>(user);
    if(!event || event->size!=sizeof(DffTraceEvent) || !self.active)return 0;
    auto& p=*self.active;
    if(event->phase==2)return p.value.error.empty()?1:0;
    if(!event->draw || event->draw->size!=sizeof(DffDrawInfo) || !p.value.error.empty())return 0;
    try {
      if(event->phase==0){
        if(event->pixelShader || event->texcoordIndex || event->textureTransformFlags){p.value.error="programmable pixel shader/generated or transformed UVs";return 0;}
        if(p.value.draws.size()>=MaxDraws){p.value.error="draw budget exceeded";return 0;}
        DrawCapture draw;draw.ordinal=uint32_t(p.value.draws.size());
        if(!Snapshot(*event->draw,p.resources,draw,p.value.error,p.originalVertexAttributes))return 0;
        const size_t bytes=draw.vertices.capacity()*sizeof(vcmesh::Vertex)+draw.indices.capacity()*4;
        if(bytes>MaxBytes-self.heldBytes){p.value.error="pending memory budget exceeded";return 0;}
        p.value.draws.push_back(std::move(draw));p.hashes.push_back(false);p.states.push_back(false);p.bytes+=bytes;self.heldBytes+=bytes;
        return 1;
      }
      if(event->phase==1 && !p.value.draws.empty()){
        auto& draw=p.value.draws.back();draw.session=event->session;draw.token=event->token;
        if(!draw.session || !draw.token)p.value.error="converter supplied empty trace identity";
      }
    }catch(...){p.value.error="capture allocation failure";}
    return 0;
  }
};
Capture::Capture():impl(new Impl){}
Capture::~Capture(){impl->DetachObserver();}
bool Capture::Initialize(const std::filesystem::path& path){
  if(impl->subscribe)return GetCurrentThreadId()==impl->thread;
  auto dll=GetModuleHandleW(L"d3d8.dll");if(!dll)return false;
  auto subscribe=reinterpret_cast<DffSubscribeDrawObserver>(GetProcAddress(dll,"D3D8to9_SubscribeDrawObserver"));
  auto unsubscribe=reinterpret_cast<DffUnsubscribeDrawObserver>(GetProcAddress(dll,"D3D8to9_UnsubscribeDrawObserver"));
  if(!subscribe || !unsubscribe)return false;
  impl->csv=path;std::error_code ec;auto size=std::filesystem::file_size(path,ec);impl->offset=ec?0:size;
  impl->stateCsv=path.parent_path()/L"dff_remix_states.csv";size=std::filesystem::file_size(impl->stateCsv,ec);impl->stateOffset=ec?0:size;
  impl->thread=GetCurrentThreadId();
  impl->unsubscribe=unsubscribe;
  impl->subscribe=subscribe;
  return true;
}
bool Capture::BeginAtomic(uintptr_t geometry,uint64_t generation,const std::vector<ResourceMesh>& resources,bool originalVertexAttributes){
  if(!impl->subscribe || GetCurrentThreadId()!=impl->thread || impl->subscription || impl->active || !geometry || !generation || resources.empty() || resources.size()>MaxDraws || impl->pending.size()>=MaxPending || impl->heldBytes>=MaxBytes)return false;
  for(const auto& p:impl->pending)if(p->value.geometry==geometry && p->value.generation==generation)return false;
  auto p=std::make_unique<Impl::Pending>();p->value.geometry=geometry;p->value.generation=generation;p->resources=resources;p->started=GetTickCount64();
  p->originalVertexAttributes=originalVertexAttributes;
  p->value.draws.reserve(MaxDraws);p->hashes.reserve(MaxDraws);p->states.reserve(MaxDraws);
  impl->pending.push_back(std::move(p));
  impl->subscription=impl->subscribe(&Impl::Observe,impl.get());
  if(!impl->subscription){
    impl->pending.pop_back();
    return false;
  }
  impl->active=impl->pending.back().get();
  return true;
}
void Capture::EndAtomic(){
  if(!impl->active)return;
  impl->DetachObserver();
  auto& p=*impl->active;p.ended=true;
  if(p.value.error.empty()){
    // Current stock static pipeline emits each resource mesh in exactly one
    // draw. Reject partial/duplicate passes instead of silently omitting faces
    // or applying one replacement twice. Split pipelines remain original draws.
    std::array<bool,MaxDraws> seen{};
    for(const auto& d:p.value.draws){
      if(d.resourceMesh>=p.resources.size() || seen[d.resourceMesh]){p.value.error="duplicate resource mesh draw";break;}
      const auto& r=p.resources[d.resourceMesh];
      const bool full=d.sourceKind==1 ? d.sourceStart==0 && d.sourceCount==r.numIndices :
        d.sourceStart==uint32_t(r.baseVertex) && d.sourceCount==r.numVertices;
      if(!full){p.value.error="partial resource mesh draw";break;}
      seen[d.resourceMesh]=true;
    }
    if(p.value.error.empty() && !std::all_of(seen.begin(),seen.begin()+p.resources.size(),[](bool b){return b;}))p.value.error="missing resource mesh draw";
  }
  impl->active=nullptr;
}
void Capture::AbortAtomic(){
  if(!impl->active)return;
  impl->DetachObserver();
  impl->active->value.error="nested or aborted atomic capture";
  impl->active->ended=true;
  impl->active=nullptr;
}
void Capture::Invalidate(uintptr_t geometry,uint64_t generation){
  for(auto it=impl->pending.begin();it!=impl->pending.end();)if((*it)->value.geometry==geometry && (*it)->value.generation==generation){
    if(impl->active==it->get()){
      impl->DetachObserver();
      impl->active=nullptr;
    }
    impl->heldBytes-=(*it)->bytes;it=impl->pending.erase(it);
  }else ++it;
}
void Capture::Reset(){
  impl->DetachObserver();
  impl->active=nullptr;impl->pending.clear();impl->heldBytes=0;
}
std::vector<Completed> Capture::PollCompleted(){
  std::vector<Completed> out;if(impl->pending.empty() || GetCurrentThreadId()!=impl->thread)return out;
  std::error_code ec;auto size=std::filesystem::file_size(impl->csv,ec);
  if(!ec){
    if(size<impl->offset)impl->offset=0;
    std::ifstream in(impl->csv,std::ios::binary);in.seekg(std::streamoff(impl->offset));
    const uint64_t start=impl->offset;std::string line;
    for(size_t lines=0;lines<4096 && impl->offset-start<2*1024*1024 && std::getline(in,line);++lines){
      if(in.eof())break;impl->offset=uint64_t(in.tellg());
      uint32_t session=0,token=0;unsigned long long draw=0,texture=0,geometry=0;char trailing=0;
      if(sscanf_s(line.c_str(),"%u,%u,%llx,%llx,%llx %c",&session,&token,&draw,&texture,&geometry,&trailing,1u)!=5 || !session || !token || !draw || !geometry)continue;
      for(auto& p:impl->pending)for(size_t i=0;i<p->value.draws.size();++i){auto& d=p->value.draws[i];
        if(d.session!=session || d.token!=token)continue;
        if(p->hashes[i] && (d.legacyDrawHash!=draw || d.legacyGeometryHash!=geometry || d.textureHash!=texture))p->value.error="ambiguous runtime hashes";
        d.legacyDrawHash=draw;d.legacyGeometryHash=geometry;d.textureHash=texture;p->hashes[i]=true;
      }
    }
  }
  size=std::filesystem::file_size(impl->stateCsv,ec);
  if(!ec){
    if(size<impl->stateOffset)impl->stateOffset=0;
    std::ifstream in(impl->stateCsv,std::ios::binary);in.seekg(std::streamoff(impl->stateOffset));
    const uint64_t start=impl->stateOffset;std::string line;
    for(size_t lines=0;lines<4096 && impl->stateOffset-start<2*1024*1024 && std::getline(in,line);++lines){
      if(in.eof())break;impl->stateOffset=uint64_t(in.tellg());
      if(!line.empty() && line.back()=='\r')line.pop_back();
      std::array<uint32_t,23> fields{};const char* at=line.data();const char* end=at+line.size();bool valid=true;
      for(size_t i=0;i<fields.size();++i){auto parsed=std::from_chars(at,end,fields[i]);
        if(parsed.ec!=std::errc{} || (i+1<fields.size()?(parsed.ptr==end || *parsed.ptr!=','):parsed.ptr!=end)){valid=false;break;}
        at=parsed.ptr+(i+1<fields.size()?1:0);
      }
      if(!valid || !fields[0] || !fields[1])continue;
      BlendState state;memcpy(&state,fields.data()+2,sizeof(state));const uint32_t vkCull=fields[22];
      for(auto& p:impl->pending)for(size_t i=0;i<p->value.draws.size();++i){auto& d=p->value.draws[i];
        if(d.session!=fields[0] || d.token!=fields[1])continue;
        if(!IsSupportedBlend(state) || state.writeMask!=15 || state.alphaTestReferenceValue>255 || state.alphaTestCompareOp>7 ||
            state.textureColorOperation>6 || state.textureAlphaOperation>6 || state.textureColorArg1Source>3 || state.textureColorArg2Source>3 ||
            state.textureAlphaArg1Source>3 || state.textureAlphaArg2Source>3 || state.alphaTestEnabled>1 || state.isTextureFactorBlend>1 || state.isVertexColorBakedLighting>1)
          p->value.error="unsupported normalized draw state";
        if(vkCull!=d.cullMode-1)p->value.error="capture cull state disagrees with runtime";
        if(p->states[i] && d.blend!=state)p->value.error="ambiguous runtime draw states";
        d.blend=state;p->states[i]=true;
      }
    }
  }
  const auto now=GetTickCount64();
  for(auto it=impl->pending.begin();it!=impl->pending.end();){auto& p=**it;
    if(!p.ended){++it;continue;}
    const bool ready=!p.hashes.empty() && std::all_of(p.hashes.begin(),p.hashes.end(),[](bool b){return b;}) &&
      std::all_of(p.states.begin(),p.states.end(),[](bool b){return b;});
    if(!ready && p.value.error.empty() && now-p.started<TimeoutMs){++it;continue;}
    if(!ready && p.value.error.empty()) {
      size_t missing=0;std::string identities;
      for(size_t i=0;i<p.value.draws.size();++i) {
        if(p.hashes[i] && p.states[i])continue;
        const auto& draw=p.value.draws[i];
        if(missing<8)identities+=" ["+std::to_string(draw.ordinal)+":"+
          std::to_string(draw.session)+":"+std::to_string(draw.token)+
          (p.hashes[i]?"":" hash")+(p.states[i]?"":" state")+"]";
        ++missing;
      }
      p.value.error="runtime hash/state timeout generation="+std::to_string(p.value.generation)+
        " elapsed_ms="+std::to_string(now-p.started)+" missing="+std::to_string(missing)+
        "/"+std::to_string(p.value.draws.size())+" offsets="+std::to_string(impl->offset)+
        ":"+std::to_string(impl->stateOffset)+identities;
    }
    // Each draw has passed the unchanged raw and normalized opaque-state gates.
    // The consumer partitions contiguous state runs, preserving every surface.
    p.value.success=ready && p.value.error.empty();impl->heldBytes-=p.bytes;out.push_back(std::move(p.value));it=impl->pending.erase(it);
  }
  return out;
}
}
