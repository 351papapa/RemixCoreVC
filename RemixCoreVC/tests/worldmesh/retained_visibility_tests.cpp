#include "retained_catalog.h"
#include <cstdlib>
#include <cstdio>
#include <new>

static long failAfter=-1;
void* operator new(size_t size) {
  if(failAfter==0){failAfter=-1;throw std::bad_alloc();}
  if(failAfter>0)--failAfter;
  if(auto ptr=std::malloc(size?size:1))return ptr;
  throw std::bad_alloc();
}
void operator delete(void* ptr) noexcept {std::free(ptr);}
void operator delete(void* ptr,size_t) noexcept {std::free(ptr);}
static unsigned checks=0;
#define CHECK(x) do { ++checks; if(!(x)) {std::printf("line %d: %s\n",__LINE__,#x);std::exit(1);} } while(0)
using Catalog=vcmesh::RetainedCatalog;
using Record=remixapi_RetainedInstance;
static constexpr auto ok=REMIXAPI_ERROR_CODE_SUCCESS;
static constexpr auto fail=REMIXAPI_ERROR_CODE_GENERAL_FAILURE;
static uint32_t probeSize=2, v3Requests=0, v2Requests=0, queries=0, rejectVersion=0, wrongVersion=0;
static char probe[2]={'3',0};
static remixapi_ErrorCode REMIXAPI_CALL query(const char* key,char* out,uint32_t size,uint32_t* actual) {
  ++queries;CHECK(!std::strcmp(key,"vc.client.retainedVisibilityVersion") && size==2);
  *actual=probeSize;std::memcpy(out,probe,sizeof(probe));return ok;
}
static remixapi_ErrorCode REMIXAPI_CALL upsert(uint64_t,uint32_t,const Record*){return ok;}
static remixapi_ErrorCode REMIXAPI_CALL ids(uint64_t,uint32_t,const uint64_t*){return ok;}
static remixapi_ErrorCode REMIXAPI_CALL epoch(uint64_t){return ok;}
static remixapi_ErrorCode REMIXAPI_CALL status(remixapi_RetainedStatus*){return ok;}
static remixapi_ErrorCode REMIXAPI_CALL getter(uint32_t v,uint32_t size,remixapi_RetainedInterface* out) {
  if(v==3)++v3Requests;else if(v==2)++v2Requests;else return fail;
  if(v==rejectVersion)return fail;
  *out={v==wrongVersion?0u:v,size,upsert,ids,epoch,epoch,status,ids};return ok;
}
static void negotiation() {
  remixapi_RetainedInterface api{};
  CHECK(vcmesh::BindRetained(false,query,getter,api) && api.version==2 && !queries && !v3Requests);
  CHECK(vcmesh::BindRetained(true,query,getter,api) && api.version==3 && queries==1 && v3Requests==1);
  probeSize=0;CHECK(vcmesh::BindRetained(true,query,getter,api) && api.version==2 && v3Requests==1);
  probeSize=2;probe[1]='x';CHECK(vcmesh::BindRetained(true,query,getter,api) && api.version==2 && v3Requests==1);
  probe[1]=0;rejectVersion=3;CHECK(vcmesh::BindRetained(true,query,getter,api) && api.version==2 && v3Requests==2);
  rejectVersion=0;wrongVersion=3;CHECK(vcmesh::BindRetained(true,query,getter,api) && api.version==2);
  rejectVersion=2;CHECK(!vcmesh::BindRetained(true,query,getter,api) && !api.BatchUpsert);
  CHECK(!vcmesh::BindRetained(true,query,nullptr,api));wrongVersion=rejectVersion=0;
}
static Record record(uint64_t mesh) {Record r{};r.mesh=mesh;r.blend.writeMask=15;return r;}
static bool hasHidden(const Record& r){return (r.flags&REMIXAPI_RETAINED_HIDDEN)!=0;}
static Catalog::Delta commit(Catalog& c){auto d=c.prepare();c.acknowledge();return d;}
static void sectorDefer() {
  Catalog c;
  Record g[]={record(11),record(12)};
  const auto transform=g[0].transform;
  auto reserve=[&](uint64_t scan) {return c.deferVisibleGroups(10,1,2,scan,transform,0,0);};
  auto finish=[&](uint64_t scan) {auto d=c.prepare(true,scan,true);c.acknowledge();return d;};
  c.startSession(true);
  CHECK(!reserve(1));
  c.begin();CHECK(c.observeGroups(10,1,g,2,true) && !reserve(1));finish(1);
  Catalog::DeferMismatch mismatch;
  CHECK(!c.deferVisibleGroups<true>(10,1,2,2,transform,5,0,&mismatch));
  CHECK(!std::strcmp(mismatch.reason,"wet") && mismatch.stored==0 && mismatch.input==5);
  CHECK(!c.deferVisibleGroups<true>(42,1,2,2,transform,0,0,&mismatch) && !std::strcmp(mismatch.reason,"no_entity"));
  // The native world scan can precede or follow renderScene.before.
  CHECK(reserve(2));c.begin();auto d=finish(2);
  CHECK(d.hides.empty() && d.shows.empty() && d.upserts.empty() && d.removals.empty());
  CHECK(c.visibilityStats().sectorKept==1);
  c.begin();CHECK(c.touchGroups(10,1,2,transform,0,0,0));finish(2);CHECK(!reserve(3));
  c.begin();CHECK(c.touchGroups(10,1,2,transform,0,0,0,true));finish(2);
  c.begin();CHECK(reserve(3));d=finish(3);CHECK(d.hides.empty() && c.visibilityStats().sectorKept==2);
  c.begin();CHECK(reserve(4));d=c.prepare(true,4);c.acknowledge();
  CHECK(d.hides.empty() && c.visibilityStats().sectorKept==2); // production keeps visibility with tracing off
  c.begin();d=finish(4);CHECK(d.hides.size()==2 && !reserve(5)); // hidden never resurrects
  c.begin();CHECK(c.observeGroups(10,1,g,2,true));d=finish(5);CHECK(d.shows.size()==2);
  CHECK(reserve(6));c.begin();d=finish(7);CHECK(d.hides.size()==2); // abandoned native frame
  c.begin();CHECK(c.observeGroups(10,1,g,2,true));finish(8);
  CHECK(reserve(9));c.begin();d=finish(0);CHECK(d.hides.size()==2); // indoor / inactive
  c.begin();CHECK(c.observeGroups(10,1,g,2,true));finish(10);
  CHECK(!c.deferVisibleGroups(10,2,2,11,transform,0,0));
  CHECK(!c.deferVisibleGroups(10,1,1,11,transform,0,0));
  CHECK(!c.deferVisibleGroups(10,1,2,11,transform,1,0));
  CHECK(!c.deferVisibleGroups(10,1,2,11,transform,0,1));
  auto moved=transform;moved.matrix[1][3]=0.5f;
  CHECK(!c.deferVisibleGroups(10,1,2,11,moved,0,0));
  c.begin();CHECK(c.touchGroups(10,1,2,moved,0,0,0,true));
  CHECK(!c.deferVisibleGroups(10,1,2,11,moved,0,0));finish(11); // dirty record
  c.begin();CHECK(c.observeGroups(10,1,g,2,true));finish(12);
  CHECK(reserve(13));c.forgetMesh(12);CHECK(!reserve(13));c.begin();
  d=finish(13);CHECK(d.removals.size()==2 && !reserve(14));
  c.begin();CHECK(c.observeGroups(10,1,g,2,true));finish(14);CHECK(reserve(15));
  c.startSession(true);c.begin();d=finish(15);CHECK(!reserve(16) && d.upserts.empty());
  g[1].flags=REMIXAPI_RETAINED_ORDERED;
  c.begin();CHECK(c.observeGroups(10,1,g,2,true));finish(16);CHECK(!reserve(17));
  g[1].flags=0;c.startSession(false);c.begin();CHECK(c.observeGroups(10,1,g,2,true));
  finish(17);CHECK(!reserve(18));c.begin();CHECK(finish(18).removals.size()==2);
}
static void lifecycle() {
  Catalog c;c.startSession(true);Record group[]={record(11),record(12)};
  c.begin();CHECK(c.observeGroups(10,1,group,2));auto d=commit(c);CHECK(d.upserts.size()==2);
  const uint64_t a=d.upserts[0].id,b=d.upserts[1].id;
  c.begin();d=c.prepare();CHECK(d.removals.empty() && d.upserts.size()==2 && hasHidden(d.upserts[0]));
  CHECK(c.visibilityStats().hide==0);CHECK(c.prepare().upserts.size()==2);c.acknowledge();CHECK(c.visibilityStats().hide==2);
  c.begin();CHECK(c.touchGroups(10,1,2,group[0].transform,0,0));d=commit(c);
  CHECK(d.upserts.size()==2 && !hasHidden(d.upserts[1]) && d.upserts[0].id==a && d.upserts[1].id==b);
  CHECK(c.visibilityStats().show==2 && c.visibilityStats().reuse==2);
  c.begin();d=commit(c);CHECK(d.upserts.size()==2);
  c.begin();group[0].transform.matrix[0][3]=12;CHECK(c.touchGroups(10,1,2,group[0].transform,9,7,1));d=commit(c);
  CHECK(d.upserts.size()==2 && d.upserts[0].id==a && d.upserts[1].id==b && !hasHidden(d.upserts[1]));
  for(const auto& r:d.upserts)CHECK(r.transform.matrix[0][3]==12 && r.wetTag==7 && r.categoryFlags==9 && r.doubleSided==1);
  CHECK(c.visibilityStats().reuse==2 && c.visibilityStats().show==4);
  for(unsigned absence=1;absence<120;++absence) {
    c.begin();d=commit(c);CHECK(d.removals.empty() && d.upserts.size()==(absence==1?2:0) && c.size()==2);
  }
  c.begin();d=c.prepare();CHECK(d.removals.size()==2 && d.upserts.empty() && !c.visibilityStats().prune);
  c.acknowledge();CHECK(c.size()==0 && c.visibilityStats().prune==2);
  c.begin();CHECK(c.observeGroups(10,1,group,2));d=commit(c);CHECK(d.upserts[0].id>b);
  c.begin();d=commit(c);CHECK(d.upserts.size()==2);
  c.resynchronize();c.begin();d=commit(c);CHECK(d.upserts.empty() && d.removals.empty() && c.size()==0);
}
static void completeGroups() {
  Catalog c;c.startSession(true);Record group[]={record(11),record(12)};
  group[1].useBlend=1;group[1].blend.alphaBlendEnabled=1;group[1].blend.dstColorBlendFactor=7;
  c.begin();CHECK(c.observeGroups(10,1,group,2));commit(c);c.begin();auto d=commit(c);
  CHECK(d.upserts.empty() && d.removals.size()==2 && !c.visibilityStats().hide);
  group[0].flags=group[1].flags=REMIXAPI_RETAINED_ORDERED;
  remixapi_RetainedInterface api{};api.BatchUpsert=upsert;api.DrawOrdered=ids;uint64_t changes=0;
  c.begin();CHECK(c.observeGroups(10,1,group,2));CHECK(c.submitOrdered(10,1,2,api,7,changes));
  CHECK(changes==2 && commit(c).upserts.empty());c.begin();d=commit(c);
  CHECK(d.upserts.empty() && d.removals.size()==2 && !c.visibilityStats().hide);
  group[0].flags=group[1].flags=0;group[1].useBlend=0;
  c.begin();CHECK(c.observeGroups(10,1,group,2));commit(c);
  c.begin();CHECK(c.observeGroups(10,2,group,2));d=commit(c);
  CHECK(d.upserts.size()==4 && hasHidden(d.upserts[0]) && !hasHidden(d.upserts[2]));
  c.forgetMesh(12);CHECK(!c.touchGroups(10,1,2,group[0].transform,0,0));
  CHECK(!c.observeGroups(10,2,group,2));d=commit(c);CHECK(d.upserts.empty() && d.removals.size()==4 && c.size()==0);
  c.begin();CHECK(c.observeGroups(10,3,group,2));commit(c);c.begin();CHECK(c.observeGroups(10,3,group,1));
  d=commit(c);CHECK(d.removals.size()==1 && c.size()==1);
  c.startSession(false);c.begin();CHECK(c.observeGroups(10,1,group,2));commit(c);
  c.begin();d=commit(c);CHECK(d.upserts.empty() && d.removals.size()==2);
}
static void pressureAndFailures() {
  Catalog c;c.startSession(true,3);Record group[]={record(11),record(12)};
  c.begin();CHECK(c.observeGroups(1,1,group,2));CHECK(c.observeGroups(2,1,group,1));commit(c);
  c.begin();CHECK(c.observeGroups(2,1,group,1));commit(c);
  c.begin();CHECK(c.observeGroups(3,1,group,2));auto d=commit(c);
  CHECK(d.removals.size()==2 && c.size()==3 && c.visibilityStats().evict==2);
  c.begin();CHECK(c.observeGroups(2,1,group,1));CHECK(c.observeGroups(3,1,group,2));CHECK(c.observeGroups(4,1,group,2));
  d=commit(c);CHECK(c.size()==5 && d.removals.empty() && d.upserts.size()==3 && c.visibilityStats().evict==2);
  c.startSession(true);c.begin();failAfter=1;CHECK(!c.observeGroups(10,1,group,2));CHECK(c.size()==0);
  CHECK(c.observeGroups(10,1,group,2));commit(c);c.begin();
  failAfter=1;bool failed=false;try{c.prepare();}catch(const std::bad_alloc&){failed=true;}
  CHECK(failed);c.acknowledge();CHECK(!c.visibilityStats().hide);
  d=commit(c);CHECK(d.upserts.size()==2 && c.visibilityStats().hide==2);
  failAfter=0;c.forgetMesh(11);CHECK(failAfter==0);failAfter=-1;d=commit(c);CHECK(d.removals.size()==2);
}
// Apply the actual outbound commands as a renderer would, then compare the
// visible object, geometry, transform and wetness of each member every frame.
static void visibleScene(bool compact) {
  Catalog c;c.startSession(true,32);
  std::map<uint64_t,Record> server;
  for(unsigned frame=1;frame<=360;++frame) {
    if(frame==190){server.clear();c.resynchronize();}
    c.begin();std::map<uint32_t,Record> expected;
    for(unsigned entity=1;entity<=30;++entity) {
      if((entity+frame/3)%7<3 || (entity==2 && frame>10 && frame<160))continue;
      const unsigned generation=1+frame/(53+entity);
      Record group[3];const size_t count=1+entity%3;
      for(size_t j=0;j<count;++j) {
        auto& r=group[j];r=record(100*generation+j);
        r.objectPickingValue=entity*4+uint32_t(j);r.wetTag=frame/17;r.doubleSided=1;
        r.transform.matrix[1][3]=float(frame/7);
        expected.emplace(r.objectPickingValue,r);
      }
      if(!c.touchGroups(entity,generation,count,group[0].transform,0,group[0].wetTag,1))
        CHECK(c.observeGroups(entity,generation,group,count));
    }
    auto d=c.prepare(compact);c.acknowledge();for(auto id:d.removals)CHECK(server.erase(id)==1);
    for(auto& r:d.upserts)server[r.id]=r;
    for(auto id:d.hides) {
      CHECK(server.count(id)==1 && !hasHidden(server.at(id)));
      server.at(id).flags|=REMIXAPI_RETAINED_HIDDEN;
    }
    for(auto id:d.shows) {
      CHECK(server.count(id)==1 && hasHidden(server.at(id)));
      server.at(id).flags&=~REMIXAPI_RETAINED_HIDDEN;
    }
    for(auto& pair:server) {
      auto r=pair.second;if(hasHidden(r))continue;r.id=0;
      auto e=expected.find(r.objectPickingValue);
      CHECK(e!=expected.end() && std::memcmp(&r,&e->second,sizeof(r))==0);
      expected.erase(e);
    }
    CHECK(expected.empty());
  }
}
// Mock the optional table independently of the negotiated V2/V3 retained table.
static unsigned probeCase=0,compactGetters=0;
static std::vector<std::pair<char,unsigned>> commands;
static unsigned rejectCommand=0;
static remixapi_ErrorCode command(char type,unsigned count) {
  commands.emplace_back(type,count);
  return rejectCommand==commands.size()?fail:ok;
}
static remixapi_ErrorCode REMIXAPI_CALL setVisible(uint64_t epoch,uint32_t visible,uint32_t count,const uint64_t* ids) {
  CHECK(epoch==71 && visible<=1 && count && count<=REMIXAPI_RETAINED_MAX_BATCH && ids && *ids);
  return command(visible?'S':'H',count);
}
static remixapi_ErrorCode REMIXAPI_CALL compactQuery(const char* key,char* out,uint32_t size,uint32_t* actual) {
  CHECK(!std::strcmp(key,"vc.client.retainedVisibilityDeltaVersion") && size==2);
  out[0]=probeCase==2?'0':'1';out[1]=probeCase==3?'x':0;*actual=probeCase==1?0:2;
  return probeCase==4?fail:ok;
}
static remixapi_ErrorCode REMIXAPI_CALL compactGetter(uint32_t v,uint32_t size,remixapi_RetainedVisibilityInterface* out) {
  ++compactGetters;CHECK(v==1 && size==sizeof(*out));
  *out={probeCase==5?2u:1u,probeCase==6?0u:size,probeCase==7?nullptr:setVisible};
  return probeCase==8?fail:ok;
}
static void compactNegotiation() {
  CHECK(!vcmesh::BindCompactVisibility(2,compactQuery,compactGetter).BatchSetVisibility && !compactGetters);
  CHECK(!vcmesh::BindCompactVisibility(3,compactQuery,nullptr).BatchSetVisibility);
  CHECK(!vcmesh::BindCompactVisibility(3,nullptr,compactGetter).BatchSetVisibility);
  for(probeCase=0;probeCase<=8;++probeCase)
    CHECK(bool(vcmesh::BindCompactVisibility(3,compactQuery,compactGetter).BatchSetVisibility)==(probeCase==0));
  CHECK(compactGetters==5);probeCase=0;
}
static remixapi_ErrorCode REMIXAPI_CALL removeCommand(uint64_t,uint32_t n,const uint64_t*){return command('R',n);}
static remixapi_ErrorCode REMIXAPI_CALL fullCommand(uint64_t,uint32_t n,const Record*){return command('U',n);}
static remixapi_ErrorCode REMIXAPI_CALL commitCommand(uint64_t){return command('C',0);}
static void compactSubmission() {
  remixapi_RetainedInterface api{3,sizeof(api),fullCommand,removeCommand,epoch,commitCommand,status,ids};
  const remixapi_RetainedVisibilityInterface visibility{1,sizeof(visibility),setVisible};
  Catalog c;c.startSession(true);
  Record group[8];
  for(unsigned i=0;i<8;++i)group[i]=record(100+i);
  c.begin();CHECK(c.observeGroups(10,1,group,8));auto initial=c.prepare(true);
  CHECK(initial.upserts.size()==8 && initial.hides.empty() && initial.shows.empty());c.acknowledge();
  c.begin();auto hide=c.prepare(true);CHECK(hide.upserts.empty() && hide.hides.size()==8 && hide.shows.empty());
  rejectCommand=1;commands.clear();CHECK(!hide.submit(71,api,visibility) && commands.size()==1);
  CHECK(!c.visibilityStats().compactHides && c.prepare(true).hides==hide.hides);
  rejectCommand=0;commands.clear();CHECK(hide.submit(71,api,visibility));c.acknowledge();
  CHECK(c.visibilityStats().compactHides==8 && c.visibilityStats().compactCalls==1);

  group[1].transform.matrix[2][3]=1;group[2].mesh=501;group[3].blend.writeMask=7;
  group[4].wetTag=2;group[5].categoryFlags=4;group[6].doubleSided=1;group[7].objectPickingValue=45;
  c.begin();CHECK(c.observeGroups(10,1,group,8));
  auto show=c.prepare(true);CHECK(show.shows.size()==1 && show.shows[0]==initial.upserts[0].id && show.upserts.size()==7);
  for(size_t i=0;i<show.upserts.size();++i) {
    auto expected=group[i+1];expected.id=initial.upserts[i+1].id;
    CHECK(!std::memcmp(&expected,&show.upserts[i],sizeof(expected)));
  }
  CHECK(c.prepare(false).upserts.size()==8);
  show=c.prepare(true);commands.clear();CHECK(show.submit(71,api,visibility));c.acknowledge();
  CHECK(c.visibilityStats().compactShows==1 && c.visibilityStats().reuse==1);
  c.begin();CHECK(c.observeGroups(10,1,group,8));auto unchanged=c.prepare(true);
  CHECK(unchanged.upserts.empty() && unchanged.shows.empty() && unchanged.hides.empty());c.acknowledge();

  Catalog::Delta mixed;mixed.removals={9};mixed.upserts.push_back(record(3));
  for(uint64_t i=0;i<4097;++i)mixed.hides.push_back(10+i);
  mixed.shows={6000};
  const std::vector<std::pair<char,unsigned>> expected={{'R',1},{'U',1},{'H',4096},{'H',1},{'S',1},{'C',0}};
  for(unsigned rejected=0;rejected<=expected.size();++rejected) {
    rejectCommand=rejected;commands.clear();CHECK(mixed.submit(71,api,visibility)==(rejected==0));
    CHECK(commands.size()==(rejected?rejected:expected.size()));
    CHECK(std::equal(commands.begin(),commands.end(),expected.begin()));
  }
  rejectCommand=0;commands.clear();CHECK(!mixed.submit(71,api,{}) && commands.empty());
  c.startSession(false);c.begin();CHECK(c.observeGroups(10,1,group,8));commit(c);
  c.begin();auto v2=c.prepare(true);CHECK(v2.removals.size()==8 && v2.shows.empty() && v2.hides.empty());
}
int main(){negotiation();compactNegotiation();lifecycle();completeGroups();pressureAndFailures();compactSubmission();sectorDefer();
  visibleScene(false);visibleScene(true);std::printf("PASS %u retained visibility checks\n",checks);}
