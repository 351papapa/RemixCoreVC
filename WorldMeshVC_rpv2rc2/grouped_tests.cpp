#include "opaque_groups.h"
#include "retained_catalog.h"
#include "fallback_stats.h"
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <set>
#include <new>
// Test-only failure injection for std::map allocation during atomic publication.
static int failAllocationAfter=-1;
void* operator new(size_t size) {
  if(failAllocationAfter==0)throw std::bad_alloc();
  if(failAllocationAfter>0)--failAllocationAfter;
  if(auto p=std::malloc(size?size:1))return p;
  throw std::bad_alloc();
}
void operator delete(void* p) noexcept {std::free(p);}
void operator delete(void* p,size_t) noexcept {std::free(p);}
static unsigned checks=0;
static void check(bool value){++checks;if(!value){std::printf("Failed grouped check %u\n",checks);std::exit(1);}}

static vclegacy::DrawCapture draw(uint32_t ordinal,uint32_t factor,uint32_t cull=1) {
  vclegacy::DrawCapture d;d.ordinal=ordinal;d.materialSlot=10+ordinal;d.cullMode=cull;
  d.legacyDrawHash=100+ordinal;d.legacyGeometryHash=200+ordinal;d.textureHash=300+ordinal;
  d.blend.writeMask=15;d.blend.alphaTestCompareOp=7;d.blend.tFactor=factor;
  d.vertices.resize(3);d.indices={0,1,2};return d;
}
static remixapi_RetainedInstance record(uint64_t mesh,float x) {
  remixapi_RetainedInstance r{};r.mesh=mesh;r.transform.matrix[0][0]=1;
  r.transform.matrix[1][1]=1;r.transform.matrix[2][2]=1;r.transform.matrix[0][3]=x;
  r.useBlend=1;r.blend.writeMask=15;return r;
}
int main() {
  std::vector<vclegacy::DrawCapture> source;
  source.push_back(draw(0,1));source.push_back(draw(1,1));
  source.push_back(draw(2,2));source.push_back(draw(3,1));source.push_back(draw(4,1,2));
  std::vector<vcgroup::Plan> plan;
  check(vcgroup::PlanOpaque(source,plan));check(plan.size()==4);
  check(plan[0].first==0 && plan[0].count==2);check(plan[1].first==2 && plan[1].count==1);
  check(plan[2].first==3 && plan[2].count==1);check(plan[3].first==4 && plan[3].cull==2);
  std::vector<uint64_t> identities;std::vector<uint32_t> materials;
  for(const auto& p:plan)for(size_t i=0;i<p.count;++i) {
    identities.push_back(source[p.first+i].legacyDrawHash);
    materials.push_back(source[p.first+i].materialSlot);
  }
  for(size_t i=0;i<source.size();++i) {
    check(identities[i]==100+i);check(materials[i]==10+i);
    check(source[i].indices==std::vector<uint32_t>({0,1,2}));
  }
  // Full state comparison: alpha-test threshold alone needs a new run.
  auto cutout=source;cutout[1].blend.alphaTestEnabled=1;cutout[1].blend.alphaTestReferenceValue=128;
  check(vcgroup::PlanOpaque(cutout,plan));check(plan.size()==5);
  cutout[1].blend.alphaBlendEnabled=1;
  check(!vcgroup::PlanOpaque(cutout,plan));check(plan.size()==5); // failure leaves output untouched
  auto alias=source;auto& state=alias[1].blend;
  state.alphaBlendEnabled=1;state.srcColorBlendFactor=1;state.srcAlphaBlendFactor=1;
  check(vclegacy::IsOpaqueBlend(state));check(vcgroup::PlanOpaque(alias,plan));
  check(plan[1].blend==state);
  state.dstColorBlendFactor=1;check(!vcgroup::PlanOpaque(alias,plan));state.dstColorBlendFactor=0;
  state.srcColorBlendFactor=6;check(!vcgroup::PlanOpaque(alias,plan));state.srcColorBlendFactor=1;
  state.colorBlendOp=1;check(!vcgroup::PlanOpaque(alias,plan));state.colorBlendOp=0;
  state.dstAlphaBlendFactor=1;check(!vcgroup::PlanOpaque(alias,plan));state.dstAlphaBlendFactor=0;
  state.srcAlphaBlendFactor=6;check(!vcgroup::PlanOpaque(alias,plan));state.srcAlphaBlendFactor=1;
  state.alphaBlendOp=1;check(!vcgroup::PlanOpaque(alias,plan));state.alphaBlendOp=0;
  state.alphaBlendEnabled=2;check(!vcgroup::PlanOpaque(alias,plan));
  cutout=source;cutout[0].blend.writeMask=7;check(!vcgroup::PlanOpaque(cutout,plan));
  cutout=source;cutout[0].cullMode=0;check(!vcgroup::PlanOpaque(cutout,plan));
  cutout=source;cutout[0].legacyDrawHash=0;check(!vcgroup::PlanOpaque(cutout,plan));
  cutout=source;cutout[1].ordinal=9;check(!vcgroup::PlanOpaque(cutout,plan));
  check(!vcgroup::PlanOpaque({},plan));
  check(vcgroup::PlanOpaque(source,plan));
  check(!vcgroup::CanSubmitImmediately(plan.size()));check(vcgroup::CanSubmitImmediately(1));
  check(!vcgroup::CanSubmitImmediately(0));

  // Ordered alpha is admitted only as one homogeneous API call, preserving
  // native call position and making failure-before-publication fallback atomic.
  auto over=std::vector<vclegacy::DrawCapture>{draw(0,1),draw(1,1)};
  for(auto& d:over){auto& b=d.blend;b.alphaBlendEnabled=1;b.srcColorBlendFactor=6;b.dstColorBlendFactor=7;b.srcAlphaBlendFactor=1;b.dstAlphaBlendFactor=7;}
  check(!vcgroup::PlanOpaque(over,plan));check(vcgroup::PlanObserved(over,plan,true));check(plan.size()==1 && plan[0].count==2);
  check(!vclegacy::IsOpaqueBlend(plan[0].blend));check(vclegacy::IsOrderedOverBlend(plan[0].blend));
  over[1].blend.alphaBlendEnabled=0;check(!vcgroup::PlanObserved(over,plan,true));check(plan.size()==1);
  over[1].blend=over[0].blend;over[1].blend.tFactor=2;check(!vcgroup::PlanObserved(over,plan,true));
  over[1].blend=over[0].blend;for(auto& d:over)d.blend.srcColorBlendFactor=1;check(vcgroup::PlanObserved(over,plan,true));
  for(auto& d:over)d.blend.dstColorBlendFactor=1;check(!vcgroup::PlanObserved(over,plan,true));
  check(vcgroup::PlanOpaque(source,plan));

  // Simulated resource ownership follows the exact BuildAll path used by plugin.
  // Fail after material allocation or after mesh allocation in EACH run. All
  // earlier resources and the failing run must be released; none is published.
  struct Group {uint64_t mesh=0;std::vector<uint64_t> materials,hashes;};
  for(size_t failing=0;failing<plan.size();++failing)for(int stage=0;stage<3;++stage) {
    std::set<uint64_t> live;uint64_t serial=0;size_t index=0;unsigned destroyed=0;
    std::vector<Group> groups;
    auto acquire=[&](){auto id=++serial;live.insert(id);return id;};
    bool ok=vcgroup::BuildAll(plan,groups,[&](const vcgroup::Plan& p,Group& g){
      const auto current=index++;
      g.materials.reserve(p.count);
      for(size_t j=0;j<p.count;++j)g.materials.push_back(acquire());
      if(current==failing && stage==0)return false;
      g.mesh=acquire();
      if(current==failing && stage==1)return false;
      if(current==failing && stage==2)throw std::bad_alloc();
      return true;
    },[&](Group& g){
      if(g.mesh)check(live.erase(g.mesh)==1);
      for(auto id:g.materials)check(live.erase(id)==1);
      ++destroyed;
    });
    check(!ok);check(groups.empty());check(live.empty());check(destroyed==failing+1);
  }
  std::vector<Group> groups;
  unsigned next=0;
  check(vcgroup::BuildAll(plan,groups,[&](const vcgroup::Plan& p,Group& g){
    g.mesh=++next;
    for(size_t i=0;i<p.count;++i)g.hashes.push_back(source[p.first+i].legacyDrawHash);
    return true;
  },[](Group&){check(false);}));
  check(groups.size()==plan.size());check(groups[0].hashes==std::vector<uint64_t>({100,101}));
  check(groups[1].hashes==std::vector<uint64_t>({102}));check(groups[2].hashes==std::vector<uint64_t>({103}));
  check(!vcgroup::BuildAll(plan,groups,[](const auto&,auto&){return true;},[](auto&){check(false);}));

  vcmesh::RetainedCatalog catalog;
  std::vector<remixapi_RetainedInstance> records={record(11,3),record(12,3),record(13,3)};
  catalog.begin();check(catalog.observeGroups(100,1,records));
  auto delta=catalog.prepare();check(delta.upserts.size()==3);check(delta.removals.empty());
  std::vector<uint64_t> ids;for(const auto& r:delta.upserts)ids.push_back(r.id);
  check(std::set<uint64_t>(ids.begin(),ids.end()).size()==3);
  for(const auto& r:delta.upserts)check(r.transform.matrix[0][3]==3);
  catalog.acknowledge();
  catalog.begin();check(catalog.observeGroups(100,1,records));
  delta=catalog.prepare();check(delta.upserts.empty());check(delta.removals.empty());catalog.acknowledge();
  // A different placement of the same geometry must have independent IDs.
  catalog.begin();check(catalog.observeGroups(100,1,records));check(catalog.observeGroups(200,1,records));
  delta=catalog.prepare();check(delta.upserts.size()==3);
  for(const auto& r:delta.upserts)check(r.id>ids.back());catalog.acknowledge();
  // Leaving visibility removes ALL groups of that entity.
  catalog.begin();check(catalog.observeGroups(200,1,records));delta=catalog.prepare();
  check(delta.upserts.empty());check(delta.removals==ids);check(catalog.size()==3);catalog.acknowledge();
  // Reused entity pointer/new generation never reuses old group IDs.
  catalog.begin();check(catalog.observeGroups(200,2,records));delta=catalog.prepare();
  check(delta.upserts.size()==3 && delta.removals.size()==3);
  for(const auto& r:delta.upserts)check(r.id>ids.back());catalog.acknowledge();
  // Invalid second record cannot mark a visible prefix or overwrite prior state.
  auto invalid=records;invalid[1].mesh=0;
  catalog.begin();check(!catalog.observeGroups(200,2,invalid));delta=catalog.prepare();
  check(delta.upserts.empty());check(delta.removals.size()==3);check(catalog.size()==0);catalog.acknowledge();
  catalog.begin();check(catalog.observeGroups(100,4,records));catalog.acknowledge();
  // Destruction covers published and unpublished groups without stale replay.
  catalog.forgetMesh(11);catalog.forgetMesh(12);catalog.forgetMesh(13);
  delta=catalog.prepare();check(catalog.size()==0);check(delta.removals.size()==3);catalog.acknowledge();
  catalog.begin();check(catalog.observeGroups(100,5,records));
  catalog.forgetMesh(11);catalog.forgetMesh(12);catalog.forgetMesh(13);
  delta=catalog.prepare();check(delta.upserts.empty() && delta.removals.empty());
  catalog.begin();check(catalog.observeGroups(100,6,records));catalog.acknowledge();catalog.clear();
  delta=catalog.prepare();check(catalog.size()==0 && delta.upserts.empty() && delta.removals.empty());
  // Caller-supplied IDs must not override catalog stable ownership.
  records[0].id=99999;catalog.begin();check(catalog.observeGroups(100,7,records));
  delta=catalog.prepare();check(delta.upserts[0].id!=99999);const auto stable=delta.upserts[0].id;catalog.acknowledge();
  records[0].transform.matrix[0][3]=4;catalog.begin();check(catalog.observeGroups(100,7,records));
  delta=catalog.prepare();check(delta.upserts.size()==1 && delta.upserts[0].id==stable);catalog.acknowledge();

  // One existing run, followed by two new runs: fail allocation of the last
  // map node. The existing run's proposed transform MUST NOT be overwritten.
  catalog.clear();std::vector<remixapi_RetainedInstance> one={record(11,9)};
  catalog.begin();check(catalog.observeGroups(900,9,one));catalog.acknowledge();
  auto expanding=records;expanding[0]=one[0];expanding[0].transform.matrix[0][3]=99;
  catalog.begin();failAllocationAfter=1;
  const bool published=catalog.observeGroups(900,9,expanding);
  failAllocationAfter=-1;
  check(!published);check(catalog.size()==1);
  check(catalog.observeGroups(900,9,one));delta=catalog.prepare();
  check(delta.upserts.empty() && delta.removals.empty());catalog.acknowledge();

  vcgroup::FallbackStats stats;
  stats.hit(849,vcgroup::Failure::RawDrawState);stats.hit(849,vcgroup::Failure::RawDrawState);
  stats.hit(672,vcgroup::Failure::TraceTimeout);unsigned reports=0;uint64_t hits=0;
  stats.report([&](int model,vcgroup::Failure failure,uint64_t n){
    ++reports;hits+=n;check((model==849 && failure==vcgroup::Failure::RawDrawState) || model==672);
  });check(reports==2 && hits==3);
  stats.report([](int,vcgroup::Failure,uint64_t){check(false);});
  stats.hit(849,vcgroup::Failure::RawDrawState);
  stats.report([](int model,vcgroup::Failure,uint64_t n){check(model==849 && n==1);});
  check(vcgroup::Classify("runtime hash/state timeout")==vcgroup::Failure::TraceTimeout);
  check(vcgroup::Classify("unsupported draw state/kind")==vcgroup::Failure::RawDrawState);
  check(vcgroup::Classify("vertex lock failed")==vcgroup::Failure::BufferOrRange);

  // Same-binary policy toggles invoke the SAME clear operation the plugin uses
  // for mesh/capture/retained ownership, even when re-enabling a rejected model.
  vcgroup::StatePolicy policy;check(policy.enabled());check(policy.accepts(4));
  check(policy.accepts(1));check(!policy.accepts(0));
  catalog.clear();catalog.begin();std::vector<remixapi_RetainedInstance> groupRecords;
  std::set<uint64_t> liveMeshes;
  for(const auto& group:groups){liveMeshes.insert(group.mesh);groupRecords.push_back(record(group.mesh,1));}
  check(catalog.observeGroups(123,20,groupRecords));catalog.acknowledge();
  bool pendingCapture=true;uint64_t blockedRetry=0;unsigned clears=0;
  auto clearPolicyState=[&]{
    ++clears;
    for(const auto& group:groups)check(liveMeshes.erase(group.mesh)==1);
    groups.clear();catalog.clear();pendingCapture=false;blockedRetry=0;
  };
  check(policy.apply(false,clearPolicyState));check(clears==1);
  check(groups.empty() && liveMeshes.empty() && catalog.size()==0 && !pendingCapture);
  check(!policy.enabled());check(policy.accepts(1));check(!policy.accepts(2));
  check(!policy.apply(false,[]{check(false);}));check(clears==1);
  blockedRetry=UINT64_MAX; // disabled mixed-state result must not loop warmups
  check(policy.apply(true,clearPolicyState));check(clears==2 && blockedRetry==0);
  check(policy.enabled() && policy.accepts(4));
  check(!policy.apply(true,[]{check(false);}));
  // A failed clear cannot change policy while old resources remain owned.
  try {policy.apply(false,[]{throw std::runtime_error("clear failed");});check(false);}
  catch(const std::runtime_error&) {check(policy.enabled());}
  std::printf("Passed %u grouped checks\n",checks);
}
