// Standalone x86 tests: include implementation to exercise buffer/triangle path
// with deterministic COM mocks; never loads a game or installs an observer.
#include "mesh_conversion.h"
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#define private public
#include "legacy_capture.h"
#undef private
#include "../../source/worldmesh/legacy_capture.cpp"
#include <iostream>
#include <cstdlib>
static unsigned checks=0;
static void __stdcall NoUnsubscribe(uint32_t){}
static uint32_t __cdecl NoTrace(void*,const DffTraceEvent*){return 0;}
#define CHECK(x) do{++checks;if(!(x)){std::cerr<<"FAIL "<<__LINE__<<": " #x "\n";std::exit(1);}}while(0)
template<class Interface,class Desc> struct MockBuffer:Interface {
  std::vector<uint8_t> data;Desc desc{};bool failLock=false;unsigned locks=0,unlocks=0;UINT lastOffset=0,lastSize=0;
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID,void**)override{return E_NOINTERFACE;}
  ULONG STDMETHODCALLTYPE AddRef()override{return 1;} ULONG STDMETHODCALLTYPE Release()override{return 1;}
  HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice8**)override{return E_NOTIMPL;}
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID,const void*,DWORD,DWORD)override{return E_NOTIMPL;}
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID,void*,DWORD*)override{return E_NOTIMPL;}
  HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID)override{return E_NOTIMPL;}
  DWORD STDMETHODCALLTYPE SetPriority(DWORD)override{return 0;} DWORD STDMETHODCALLTYPE GetPriority()override{return 0;}
  void STDMETHODCALLTYPE PreLoad()override{} D3DRESOURCETYPE STDMETHODCALLTYPE GetType()override{return D3DRTYPE_VERTEXBUFFER;}
  HRESULT STDMETHODCALLTYPE GetDesc(Desc* out)override{*out=desc;out->Size=UINT(data.size());return S_OK;}
  HRESULT STDMETHODCALLTYPE Lock(UINT offset,UINT size,BYTE** out,DWORD flags)override{
    ++locks;lastOffset=offset;lastSize=size;
    CHECK(flags==D3DLOCK_READONLY);if(failLock || uint64_t(offset)+size>data.size())return E_FAIL;
    *out=data.data()+offset;return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Unlock()override{++unlocks;return S_OK;}
};
int main(){
  static_assert(sizeof(void*)==4,"capture observer is x86");
  MockBuffer<IDirect3DVertexBuffer8,D3DVERTEXBUFFER_DESC> vb;vb.desc.Pool=D3DPOOL_MANAGED;
  MockBuffer<IDirect3DIndexBuffer8,D3DINDEXBUFFER_DESC> ib;ib.desc.Pool=D3DPOOL_MANAGED;ib.desc.Format=D3DFMT_INDEX16;
  struct V{float x,y,z;uint32_t color;float u,v;};
  const V verts[]={{99,99,99,0,0,0},{99,99,99,0,0,0},{99,99,99,0,0,0},
    {0,0,0,0xff123456,0,0},{1,0,0,0xffabcdef,1,0},{0,1,0,0xffffffff,0,1},{1,1,0,0xffaabbcc,1,1}};
  vb.data.resize(sizeof(verts));memcpy(vb.data.data(),verts,sizeof(verts));
  const uint16_t indices[]={99,1,2,3,4};ib.data.resize(sizeof(indices));memcpy(ib.data.data(),indices,sizeof(indices));
  DffDrawInfo d{};d.size=sizeof(d);d.kind=1;d.primitiveType=D3DPT_TRIANGLESTRIP;d.baseVertex=2;d.minVertex=1;d.numVertices=4;d.start=1;d.primitiveCount=2;d.stride=24;d.vertexShader=D3DFVF_XYZ|D3DFVF_DIFFUSE|D3DFVF_TEX1;d.vertexBuffer=uint32_t(uintptr_t(&vb));d.indexBuffer=uint32_t(uintptr_t(&ib));d.zWrite=1;d.cullMode=D3DCULL_NONE;
  std::vector<vclegacy::ResourceMesh> meshes{{d.vertexBuffer,d.indexBuffer,2,24,d.vertexShader,4,5,D3DPT_TRIANGLESTRIP,7}};
  vclegacy::DrawCapture out;std::string error;
  CHECK(vclegacy::Snapshot(d,meshes,out,error));CHECK(out.materialSlot==7);CHECK(out.resourceMesh==0);
  CHECK(out.vertices.size()==6);CHECK(out.indices.size()==6);CHECK(vb.lastOffset==72);CHECK(vb.lastSize==96);CHECK(ib.lastOffset==2);
  CHECK(out.sourceFvf==d.vertexShader);CHECK(out.sourceVertexRange==4);
  CHECK(out.vertices[0].color==0xff123456);CHECK(out.vertices[1].uv[0]==1);
  CHECK(out.vertices[3].position[1]==1);CHECK(out.vertices[4].position[0]==1);
  for(const auto& v:out.vertices)CHECK(v.normal[2]==1);
  CHECK(vb.locks==vb.unlocks);CHECK(ib.locks==ib.unlocks);
  auto checkOriginalAttributes=[&](){
    vclegacy::DrawCapture original;
    CHECK(vclegacy::Snapshot(d,meshes,original,error,true));
    CHECK(original.originalVertexAttributes);CHECK(original.sourceFvf==d.vertexShader);
    CHECK(original.indices.size()==out.indices.size());
    for(size_t i=0;i<out.indices.size();++i){
      const auto& a=out.vertices[out.indices[i]];const auto& b=original.vertices[original.indices[i]];
      CHECK(std::memcmp(a.position,b.position,12)==0);CHECK(std::memcmp(a.uv,b.uv,8)==0);CHECK(a.color==b.color);
      const float zero[3]{};CHECK(std::memcmp(b.normal,zero,12)==0);
    }
    return original;
  };
  CHECK(checkOriginalAttributes().vertices.size()==4);
  { // Actual normal-present FVF uses raw non-unit values in V2, V1 unchanged.
    struct N{float x,y,z,nx,ny,nz,u,v;};N nv[7]{};
    for(size_t i=0;i<7;++i)nv[i]={verts[i].x,verts[i].y,verts[i].z,-0.0f,0,float(i+2),verts[i].u,verts[i].v};
    MockBuffer<IDirect3DVertexBuffer8,D3DVERTEXBUFFER_DESC> normalVB;normalVB.desc.Pool=D3DPOOL_MANAGED;
    normalVB.data.resize(sizeof(nv));std::memcpy(normalVB.data.data(),nv,sizeof(nv));
    auto nd=d;nd.vertexBuffer=uint32_t(uintptr_t(&normalVB));nd.stride=sizeof(N);nd.vertexShader=D3DFVF_XYZ|D3DFVF_NORMAL|D3DFVF_TEX1;
    auto nm=meshes;nm[0].vertexBuffer=nd.vertexBuffer;nm[0].stride=nd.stride;nm[0].fvf=nd.vertexShader;
    vclegacy::DrawCapture nout;CHECK(vclegacy::Snapshot(nd,nm,nout,error,true));
    CHECK(nout.originalVertexAttributes);CHECK(nout.vertices.size()==4);CHECK(nout.vertices[0].normal[2]==5);
    CHECK(std::memcmp(nout.vertices[0].normal,&nv[3].nx,12)==0);CHECK(nout.vertices[0].color==0xffffffff);
    CHECK(vclegacy::Snapshot(nd,nm,nout,error));CHECK(!nout.originalVertexAttributes);CHECK(nout.vertices[0].normal[2]==1);
  }
  { // Two UV sets: select the first, preserve raw normals and bounds.
    struct N {float x,y,z,nx,ny,nz,u,v,secondU,secondV;};N nv[7]{};
    for(size_t i=0;i<7;++i)nv[i]={verts[i].x,verts[i].y,verts[i].z,0,0,float(i+2),verts[i].u,verts[i].v,91,92};
    MockBuffer<IDirect3DVertexBuffer8,D3DVERTEXBUFFER_DESC> multi;multi.desc.Pool=D3DPOOL_MANAGED;
    multi.data.resize(sizeof(nv));std::memcpy(multi.data.data(),nv,sizeof(nv));
    auto nd=d;nd.vertexBuffer=uint32_t(uintptr_t(&multi));nd.stride=sizeof(N);nd.vertexShader=D3DFVF_XYZ|D3DFVF_NORMAL|D3DFVF_TEX2;
    auto nm=meshes;nm[0].vertexBuffer=nd.vertexBuffer;nm[0].stride=nd.stride;nm[0].fvf=nd.vertexShader;
    vclegacy::DrawCapture nout;CHECK(vclegacy::Snapshot(nd,nm,nout,error,true));CHECK(nout.vertices.size()==4);
    for(size_t i=0;i<4;++i){CHECK(std::memcmp(nout.vertices[i].uv,&nv[i+3].u,8)==0);CHECK(std::memcmp(nout.vertices[i].normal,&nv[i+3].nx,12)==0);CHECK(std::memcmp(nout.vertices[i].position,&nv[i+3].x,12)==0);}
    nd.stride=32;nm[0].stride=32;CHECK(!vclegacy::Snapshot(nd,nm,nout,error,true));
    nd.stride=40;nm[0].stride=40;nd.vertexShader|=D3DFVF_TEXCOORDSIZE3(1);nm[0].fvf=nd.vertexShader;
    CHECK(!vclegacy::Snapshot(nd,nm,nout,error,true));
  }
  auto bad=d;bad.minVertex=2;CHECK(!vclegacy::Snapshot(bad,meshes,out,error));
  bad=d;bad.baseVertex=-100;meshes[0].baseVertex=-100;CHECK(!vclegacy::Snapshot(bad,meshes,out,error));meshes[0].baseVertex=2;
  bad=d;bad.start=UINT32_MAX;CHECK(!vclegacy::Snapshot(bad,meshes,out,error));
  bad=d;bad.vertexShader=D3DFVF_XYZRHW;CHECK(!vclegacy::Snapshot(bad,meshes,out,error));
  bad=d;bad.vertexShader|=D3DFVF_TEX2;CHECK(!vclegacy::Snapshot(bad,meshes,out,error));
  bad=d;bad.kind=3;CHECK(!vclegacy::Snapshot(bad,meshes,out,error));
  bad=d;bad.alphaBlend=1;CHECK(vclegacy::Snapshot(bad,meshes,out,error));
  bad.zWrite=0;CHECK(!vclegacy::Snapshot(bad,meshes,out,error));
  vb.desc.Usage=D3DUSAGE_DYNAMIC;CHECK(!vclegacy::Snapshot(d,meshes,out,error));vb.desc.Usage=0;
  meshes.push_back(meshes[0]);CHECK(!vclegacy::Snapshot(d,meshes,out,error));meshes.pop_back();
  vb.failLock=true;CHECK(!vclegacy::Snapshot(d,meshes,out,error));vb.failLock=false;
  // Degenerate strip links retain parity: second non-degenerate triangle occurs
  // at original ordinal 4, not at compressed ordinal 1.
  const uint16_t degens[]={1,2,3,3,1,2,3};ib.data.resize(sizeof(degens));memcpy(ib.data.data(),degens,sizeof(degens));
  d.start=0;d.primitiveCount=5;meshes[0].numIndices=7;
  CHECK(vclegacy::Snapshot(d,meshes,out,error));CHECK(out.indices.size()==9);
  CHECK(out.vertices[6].normal[2]==1);
  checkOriginalAttributes();
  // Fan expansion and 32-bit indices.
  const uint32_t fan[]={1,2,4,3};ib.desc.Format=D3DFMT_INDEX32;ib.data.resize(sizeof(fan));memcpy(ib.data.data(),fan,sizeof(fan));
  d.primitiveType=D3DPT_TRIANGLEFAN;d.primitiveCount=2;meshes[0].primitiveType=D3DPT_TRIANGLEFAN;meshes[0].numIndices=4;
  CHECK(vclegacy::Snapshot(d,meshes,out,error));CHECK(out.vertices.size()==6);for(const auto& v:out.vertices)CHECK(v.normal[2]==1);
  CHECK(checkOriginalAttributes().vertices.size()==4);
  // Non-indexed list observes StartVertex exactly once.
  d.kind=0;d.start=3;d.primitiveType=D3DPT_TRIANGLELIST;d.primitiveCount=1;meshes[0].primitiveType=D3DPT_TRIANGLELIST;meshes[0].baseVertex=3;
  CHECK(vclegacy::Snapshot(d,meshes,out,error));CHECK(out.vertices[0].position[0]==0);CHECK(vb.lastOffset==72);
  CHECK(checkOriginalAttributes().vertices.size()==3);
  // Exercise generation ownership, incomplete CSV lines and conflicting hashes.
  meshes[0].numVertices=3;
  vclegacy::Capture capture;
  capture.impl->subscription=1;capture.impl->thread=GetCurrentThreadId();capture.impl->unsubscribe=&NoUnsubscribe;
  capture.impl->csv="legacy_capture_test.csv";
  capture.impl->stateCsv="legacy_capture_states_test.csv";
  {std::ofstream file(capture.impl->csv,std::ios::trunc);}
  {std::ofstream file(capture.impl->stateCsv,std::ios::trunc);}
  vclegacy::BlendState normalState;normalState.alphaTestCompareOp=7;normalState.srcColorBlendFactor=1;normalState.srcAlphaBlendFactor=1;
  normalState.writeMask=15;normalState.tFactor=0xffffffff;normalState.textureColorOperation=3;normalState.textureColorArg1Source=1;
  normalState.textureColorArg2Source=2;normalState.textureAlphaOperation=1;normalState.textureAlphaArg1Source=1;normalState.isVertexColorBakedLighting=1;
  auto writeState=[&](uint32_t token,vclegacy::BlendState state,uint32_t cull=0){
    uint32_t fields[20];memcpy(fields,&state,sizeof(state));std::ofstream file(capture.impl->stateCsv,std::ios::app);
    file<<"7,"<<token;for(auto v:fields)file<<','<<v;file<<','<<cull<<'\n';
  };
  DffTraceEvent trace{sizeof(DffTraceEvent),2,nullptr,0,0,0,0,0};
  {
    vclegacy::Capture modeCapture;modeCapture.impl->subscription=1;modeCapture.impl->thread=GetCurrentThreadId();modeCapture.impl->unsubscribe=&NoUnsubscribe;
    CHECK(modeCapture.BeginAtomic(0x8000,1,meshes,true));
    auto observed=trace;observed.phase=0;observed.draw=&d;
    CHECK(vclegacy::Capture::Impl::Observe(modeCapture.impl.get(),&observed)==1);
    CHECK(modeCapture.impl->active->value.draws[0].originalVertexAttributes);
    const auto& retained=modeCapture.impl->active->value.draws[0];
    CHECK(modeCapture.impl->heldBytes==retained.vertices.capacity()*sizeof(vcmesh::Vertex)+retained.indices.capacity()*4);
    modeCapture.EndAtomic();modeCapture.Reset();CHECK(modeCapture.impl->pending.empty());CHECK(modeCapture.impl->heldBytes==0);
    CHECK(modeCapture.BeginAtomic(0x8000,2,meshes));
    CHECK(vclegacy::Capture::Impl::Observe(modeCapture.impl.get(),&observed)==1);
    CHECK(!modeCapture.impl->active->value.draws[0].originalVertexAttributes);
    modeCapture.Invalidate(0x8000,2);CHECK(!modeCapture.impl->active);CHECK(modeCapture.impl->heldBytes==0);
  }
  CHECK(!vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace));
  CHECK(capture.BeginAtomic(0x1234,1,meshes));CHECK(!capture.BeginAtomic(0x5678,1,meshes));
  CHECK(vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace)==1);
  trace.phase=0;trace.draw=&d;CHECK(vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace)==1);
  trace.phase=1;trace.session=7;trace.token=23;vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace);capture.EndAtomic();
  {std::ofstream file(capture.impl->csv,std::ios::app);file<<"7,23,1234,4444,5678";}
  CHECK(capture.PollCompleted().empty());
  {std::ofstream file(capture.impl->csv,std::ios::app);file<<"\n";}
  CHECK(capture.PollCompleted().empty());writeState(23,normalState);
  auto completed=capture.PollCompleted();CHECK(completed.size()==1);CHECK(completed[0].success);CHECK(completed[0].generation==1);
  CHECK(completed[0].draws[0].blend==normalState);CHECK(completed[0].draws[0].cullMode==D3DCULL_NONE);
  CHECK(completed[0].draws[0].legacyDrawHash==0x1234);CHECK(capture.impl->heldBytes==0);
  CHECK(capture.BeginAtomic(0x1234,2,meshes));trace.phase=0;CHECK(vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace)==1);
  trace.phase=1;trace.token=24;vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace);capture.EndAtomic();
  capture.Invalidate(0x1234,2);CHECK(capture.impl->pending.empty());CHECK(capture.impl->heldBytes==0);
  CHECK(capture.BeginAtomic(0x1234,3,meshes));trace.phase=0;CHECK(vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace)==1);
  trace.phase=1;trace.token=25;vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace);capture.EndAtomic();
  {std::ofstream file(capture.impl->csv,std::ios::app);file<<"7,24,1111,2222,3333\n7,25,1111,2222,3333\n7,25,2222,2222,3333\n";}
  completed=capture.PollCompleted();CHECK(completed.size()==1);CHECK(!completed[0].success);CHECK(completed[0].error=="ambiguous runtime hashes");
  CHECK(capture.BeginAtomic(0x1234,4,meshes));trace.phase=0;trace.pixelShader=1;CHECK(!vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace));capture.EndAtomic();
  completed=capture.PollCompleted();CHECK(completed.size()==1);CHECK(!completed[0].success);trace.pixelShader=0;
  CHECK(capture.BeginAtomic(0x1234,5,meshes));trace.phase=0;CHECK(vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace)==1);
  trace.phase=1;trace.token=26;vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace);capture.EndAtomic();capture.impl->pending.front()->started=GetTickCount64()-6000;
  completed=capture.PollCompleted();CHECK(completed.size()==1);CHECK(completed[0].error.find("runtime hash/state timeout generation=5 ")==0);
  CHECK(completed[0].error.find("missing=1/1")!=std::string::npos);
  CHECK(completed[0].error.find("[0:7:26 hash state]")!=std::string::npos);
  CHECK(capture.BeginAtomic(0x1234,6,meshes));trace.phase=0;CHECK(vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace)==1);
  capture.AbortAtomic();CHECK(!capture.impl->active);capture.EndAtomic();completed=capture.PollCompleted();CHECK(completed.size()==1);CHECK(!completed[0].success);
  CHECK(capture.BeginAtomic(0x1234,7,meshes));capture.EndAtomic();completed=capture.PollCompleted();CHECK(completed[0].error=="missing resource mesh draw");
  CHECK(capture.BeginAtomic(0x1234,8,meshes));trace.phase=0;CHECK(vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace)==1);
  CHECK(vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace)==1);capture.EndAtomic();completed=capture.PollCompleted();CHECK(completed[0].error=="duplicate resource mesh draw");
  meshes[0].numVertices=4;CHECK(capture.BeginAtomic(0x1234,9,meshes));CHECK(vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace)==1);
  capture.EndAtomic();completed=capture.PollCompleted();CHECK(completed[0].error=="partial resource mesh draw");meshes[0].numVertices=3;
  for(unsigned i=0;i<16;++i){CHECK(capture.BeginAtomic(0x2000+i,1,meshes));capture.EndAtomic();}
  CHECK(!capture.BeginAtomic(0x3000,1,meshes));capture.Reset();CHECK(capture.impl->pending.empty());
  // Different opaque factors are preserved for the consumer's separate groups.
  // Both hashes/states must arrive before success.
  MockBuffer<IDirect3DVertexBuffer8,D3DVERTEXBUFFER_DESC> vb2;vb2.data=vb.data;vb2.desc=vb.desc;
  auto second=meshes[0];second.vertexBuffer=uint32_t(uintptr_t(&vb2));second.materialSlot=8;meshes.push_back(second);
  CHECK(capture.BeginAtomic(0x4000,1,meshes));trace.phase=0;CHECK(vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace)==1);
  trace.phase=1;trace.token=31;vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace);
  d.vertexBuffer=second.vertexBuffer;trace.phase=0;CHECK(vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace)==1);
  trace.phase=1;trace.token=32;vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace);capture.EndAtomic();
  {std::ofstream file(capture.impl->csv,std::ios::app);file<<"7,31,1111,2222,3333\n7,32,1111,2222,3333\n";}
  writeState(31,normalState);auto tinted=normalState;tinted.tFactor=0xff888888;writeState(32,tinted);
  completed=capture.PollCompleted();CHECK(completed.size()==1);CHECK(completed[0].success);CHECK(completed[0].draws[1].blend==tinted);
  meshes.pop_back();d.vertexBuffer=meshes[0].vertexBuffer;
  CHECK(capture.BeginAtomic(0x4000,2,meshes));trace.phase=0;CHECK(vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace)==1);
  trace.phase=1;trace.token=33;vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace);capture.EndAtomic();
  writeState(33,normalState,1);completed=capture.PollCompleted();CHECK(completed.size()==1);CHECK(completed[0].error=="capture cull state disagrees with runtime");
  // Cutout state preserves threshold and comparison exactly.
  CHECK(capture.BeginAtomic(0x4000,3,meshes));trace.phase=0;CHECK(vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace)==1);
  trace.phase=1;trace.token=34;vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace);capture.EndAtomic();
  auto cutout=normalState;cutout.alphaTestEnabled=1;cutout.alphaTestCompareOp=6;cutout.alphaTestReferenceValue=128;
  {std::ofstream file(capture.impl->csv,std::ios::app);file<<"7,34,1111,2222,3333\n";}writeState(34,cutout);
  completed=capture.PollCompleted();CHECK(completed.size()==1);CHECK(completed[0].success);CHECK(completed[0].draws[0].blend==cutout);
  // Raw alpha-enable is admitted only after the runtime confirms an opaque alias.
  d.alphaBlend=1;
  CHECK(capture.BeginAtomic(0x4000,4,meshes));trace.phase=0;CHECK(vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace)==1);
  trace.phase=1;trace.token=35;vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace);capture.EndAtomic();
  auto alias=normalState;alias.alphaBlendEnabled=1;alias.srcColorBlendFactor=1;alias.dstColorBlendFactor=0;
  alias.colorBlendOp=0;alias.srcAlphaBlendFactor=1;alias.dstAlphaBlendFactor=0;alias.alphaBlendOp=0;
  {std::ofstream file(capture.impl->csv,std::ios::app);file<<"7,35,1111,2222,3333\n";}writeState(35,alias);
  completed=capture.PollCompleted();CHECK(completed.size()==1);CHECK(completed[0].success);CHECK(completed[0].draws[0].blend==alias);
  CHECK(capture.BeginAtomic(0x4000,5,meshes));trace.phase=0;CHECK(vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace)==1);
  trace.phase=1;trace.token=36;vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace);capture.EndAtomic();
  alias.srcColorBlendFactor=6;alias.dstColorBlendFactor=7;
  {std::ofstream file(capture.impl->csv,std::ios::app);file<<"7,36,1111,2222,3333\n";}writeState(36,alias);
  completed=capture.PollCompleted();CHECK(completed.size()==1);CHECK(!completed[0].success);
  CHECK(completed[0].error=="unsupported normalized draw state");
  CHECK(capture.BeginAtomic(0x4000,6,meshes));trace.phase=0;CHECK(vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace)==1);
  trace.phase=1;trace.token=37;vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace);capture.EndAtomic();
  alias.dstAlphaBlendFactor=7;
  {std::ofstream file(capture.impl->csv,std::ios::app);file<<"7,37,1111,2222,3333\n";}writeState(37,alias);
  completed=capture.PollCompleted();CHECK(completed.size()==1);CHECK(completed[0].success);CHECK(completed[0].draws[0].blend==alias);
  // A timeout identifies precisely which half of the asynchronous reply is missing.
  CHECK(capture.BeginAtomic(0x4000,7,meshes));trace.phase=0;CHECK(vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace)==1);
  trace.phase=1;trace.token=38;vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace);capture.EndAtomic();
  {std::ofstream file(capture.impl->csv,std::ios::app);file<<"7,38,1111,2222,3333\n";}
  capture.impl->pending.front()->started=GetTickCount64()-6000;
  completed=capture.PollCompleted();CHECK(completed.size()==1);CHECK(!completed[0].success);
  CHECK(completed[0].error.find("[0:7:38 state]")!=std::string::npos);
  CHECK(capture.BeginAtomic(0x4000,8,meshes));trace.phase=0;CHECK(vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace)==1);
  trace.phase=1;trace.token=39;vclegacy::Capture::Impl::Observe(capture.impl.get(),&trace);capture.EndAtomic();
  writeState(39,normalState);
  capture.impl->pending.front()->started=GetTickCount64()-6000;
  completed=capture.PollCompleted();CHECK(completed.size()==1);CHECK(!completed[0].success);
  CHECK(completed[0].error.find("[0:7:39 hash]")!=std::string::npos);
  std::filesystem::remove(capture.impl->csv);
  std::filesystem::remove(capture.impl->stateCsv);
  char dllPath[32768]{};
  const auto dllPathSize=GetEnvironmentVariableA("VC_CAPTURE_TEST_D3D8",dllPath,sizeof(dllPath));
  CHECK(dllPathSize<sizeof(dllPath));
  auto dll=LoadLibraryA(dllPathSize?dllPath:"../../stage2_converter_build/bin/d3d8.dll");CHECK(dll);
  auto subscribe=reinterpret_cast<DffSubscribeDrawObserver>(GetProcAddress(dll,"D3D8to9_SubscribeDrawObserver"));
  auto unsubscribe=reinterpret_cast<DffUnsubscribeDrawObserver>(GetProcAddress(dll,"D3D8to9_UnsubscribeDrawObserver"));
  CHECK(subscribe);CHECK(unsubscribe);CHECK(GetProcAddress(dll,"D3D8to9_SetDrawObserver"));
  uint32_t subscriptions[8]{};for(auto& id:subscriptions){id=subscribe(&NoTrace,nullptr);CHECK(id);}
  CHECK(!subscribe(&NoTrace,nullptr));unsubscribe(subscriptions[0]);subscriptions[0]=subscribe(&NoTrace,nullptr);CHECK(subscriptions[0]);
  for(auto id:subscriptions)unsubscribe(id);FreeLibrary(dll);
  std::cout<<"Passed "<<checks<<" capture checks\n";
}
