#include "retained_catalog.h"
#include "reference_retained_catalog.h"
#include <cstdio>
#include <cstdlib>
#include <chrono>

static uint64_t checks=0;
static void expect(bool ok) {
  ++checks;
  if(!ok){std::printf("FAIL differential check %llu\n",checks);std::exit(1);}
}
template<class T> bool equal(const std::vector<T>& a,const std::vector<T>& b) {
  return a.size()==b.size() && (a.empty() || !std::memcmp(a.data(),b.data(),a.size()*sizeof(T)));
}
struct Sink {
  std::vector<remixapi_RetainedInstance> upserts;
  std::vector<uint64_t> draws;
  bool failUpsert=false,failDraw=false;
};
static Sink* sink=nullptr;
static remixapi_ErrorCode REMIXAPI_CALL upsert(uint64_t epoch,uint32_t count,const remixapi_RetainedInstance* records) {
  expect(epoch==7);sink->upserts.insert(sink->upserts.end(),records,records+count);
  return sink->failUpsert?REMIXAPI_ERROR_CODE_GENERAL_FAILURE:REMIXAPI_ERROR_CODE_SUCCESS;
}
static remixapi_ErrorCode REMIXAPI_CALL draw(uint64_t epoch,uint32_t count,const uint64_t* ids) {
  expect(epoch==7);sink->draws.insert(sink->draws.end(),ids,ids+count);
  return sink->failDraw?REMIXAPI_ERROR_CODE_GENERAL_FAILURE:REMIXAPI_ERROR_CODE_SUCCESS;
}
template<class Catalog> static bool observe(Catalog& catalog,uintptr_t entity,uint64_t generation,
    const std::vector<remixapi_RetainedInstance>& records,bool direct,bool ordered,
    remixapi_RetainedInterface& api,uint64_t& upserts) {
  const auto& r=records.front();
  if(!catalog.touchGroups(entity,generation,records.size(),r.transform,r.categoryFlags,r.wetTag,direct?int(r.doubleSided):-1))
    expect(catalog.observeGroups(entity,generation,records));
  return !ordered || catalog.submitOrdered(entity,generation,records.size(),api,7,upserts);
}
template<class Catalog> static double measure() {
  Catalog catalog;
  std::vector<remixapi_RetainedInstance> records(8);
  for(unsigned j=0;j<records.size();++j){records[j].mesh=j+1;records[j].transform.matrix[0][0]=1;}
  const auto start=std::chrono::steady_clock::now();
  uint64_t total=0;
  for(unsigned frame=0;frame<180;++frame) {
    catalog.begin();
    for(unsigned entity=1;entity<=1024;++entity) {
      for(auto& r:records){r.transform.matrix[0][3]=float(entity+frame);r.wetTag=frame;}
      const auto& r=records.front();
      if(!catalog.touchGroups(entity,1,records.size(),r.transform,0,r.wetTag))
        catalog.observeGroups(entity,1,records);
    }
    auto delta=catalog.prepare();total+=delta.upserts.size();catalog.acknowledge();
  }
  expect(total==180ull*1024*8);
  return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
}
int main() {
  vcmesh_reference::RetainedCatalog before;
  vcmesh::RetainedCatalog after;
  remixapi_RetainedInterface api{};api.BatchUpsert=upsert;api.DrawOrdered=draw;
  uint64_t beforeCount=0,afterCount=0;
  for(unsigned frame=1;frame<=4000;++frame) {
    before.begin();after.begin();
    if(frame%257==0){before.clear();after.clear();}
    if(frame%113==0){before.resynchronize();after.resynchronize();}
    if(frame%71==0){before.forgetMesh(2);after.forgetMesh(2);}
    for(unsigned entity=1;entity<=24;++entity) {
      if((frame+entity)%11==0)continue;
      const unsigned count=entity%6+1;
      const uint64_t generation=1+(frame/(41+entity));
      const bool ordered=entity%2==0,direct=entity%3==0;
      std::vector<remixapi_RetainedInstance> records(count);
      for(unsigned j=0;j<count;++j) {
        auto& r=records[j];r.mesh=j+1;
        r.transform.matrix[0][0]=1;r.transform.matrix[1][1]=1;r.transform.matrix[2][2]=1;
        r.transform.matrix[0][3]=entity%4?float(frame/3):float(entity);
        r.categoryFlags=frame/17;r.wetTag=frame/7;
        r.doubleSided=direct?((frame/23)&1):(j&1);
        r.flags=ordered?REMIXAPI_RETAINED_ORDERED:0;
        r.useBlend=1;r.objectPickingValue=entity*100+j;
        r.blend.writeMask=15;r.blend.alphaBlendEnabled=ordered;
        r.blend.alphaTestReferenceValue=j;r.blend.tFactor=unsigned(generation);
      }
      for(unsigned pass=0;pass<(frame%13==0?3u:1u);++pass) {
        if(pass)for(auto& r:records)r.wetTag=pass==1?0:frame/7;
        Sink a,b;a.failUpsert=b.failUpsert=frame%101==0;a.failDraw=b.failDraw=frame%97==0;
        sink=&a;const bool okA=observe(before,entity,generation,records,direct,ordered,api,beforeCount);
        sink=&b;const bool okB=observe(after,entity,generation,records,direct,ordered,api,afterCount);
        expect(okA==okB);expect(equal(a.upserts,b.upserts));expect(a.draws==b.draws);
        expect(beforeCount==afterCount);
      }
    }
    const auto a=before.prepare();const auto b=after.prepare();
    expect(equal(a.upserts,b.upserts));expect(a.removals==b.removals);expect(before.size()==after.size());
    if(frame%89){before.acknowledge();after.acknowledge();}
  }
  // A missing or extra group cannot partially update or mark an atomic visible.
  for(unsigned count: {1u,2u,4u,64u}) {
    vcmesh::RetainedCatalog c;std::vector<remixapi_RetainedInstance> records(3);
    for(auto& r:records){r.mesh=9;r.transform.matrix[0][0]=1;}
    c.begin();expect(c.observeGroups(100,1,records));auto original=c.prepare();c.acknowledge();
    c.begin();auto transform=records[0].transform;transform.matrix[0][3]=99;
    expect(!c.touchGroups(100,1,count,transform,3,99));
    const auto delta=c.prepare();expect(delta.upserts.empty());expect(delta.removals.size()==3);
  }
  const auto beforeMs=measure<vcmesh_reference::RetainedCatalog>();
  const auto afterMs=measure<vcmesh::RetainedCatalog>();
  std::printf("PASS %llu differential/ordering/lifetime checks; 4000 frames\n",checks);
  std::printf("CPU workload: before %.3f ms, after %.3f ms (not a game FPS measurement)\n",beforeMs,afterMs);
}
