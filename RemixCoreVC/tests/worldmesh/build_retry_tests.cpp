#include "build_retry.h"
#include "opaque_groups.h"
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <set>
#include <new>

static unsigned checks=0;
static void check(bool value){++checks;if(!value){std::printf("Failed retry check %u\n",checks);std::exit(1);}}
using F=vcretry::Failure;
using A=vcretry::Action;
struct Source {uint64_t expected=0,actual=0;bool ready=true;};
struct Prepared {uint64_t hash=0;};
static vcretry::Result resolve(const Source& src,Prepared& dst) {
  if(!src.ready)return {F::TextureHash,0,7,src.expected};
  if(src.expected!=src.actual)return {F::TextureChanged,0,0,src.expected,src.actual};
  dst.hash=src.actual;return {};
}
int main() {
  // The failure of a LAST surface must prevent ALL earlier API allocation.
  // An output from a prior successful preflight also stays untouched on failure.
  for(size_t bad=0;bad<4;++bad) {
    std::vector<Source> source(4,{11,11,true});source[bad].ready=false;
    std::vector<Prepared> prepared{{99}};unsigned creates=0,queries=0;
    auto result=vcretry::PreflightAll(source,prepared,[&](const Source& s,Prepared& d){++queries;return resolve(s,d);});
    if(result)++creates;
    check(!result && result.failure==F::TextureHash);check(creates==0);
    check(queries==bad+1);check(prepared.size()==1 && prepared[0].hash==99);
    source[bad].ready=true;
    result=vcretry::PreflightAll(source,prepared,resolve);
    check(bool(result));check(prepared.size()==4);
    for(const auto& d:prepared)check(d.hash==11);
  }
  // Same Source address, changed content: a retry must query again and reject
  // publishing the old identity. Fresh capture is required before recovery.
  std::vector<Source> source{{17,17,true}};
  std::vector<Prepared> prepared;
  check(bool(vcretry::PreflightAll(source,prepared,resolve)));
  const Source* identity=&source[0];source[0].actual=23;
  auto result=vcretry::PreflightAll(source,prepared,resolve);
  check(identity==&source[0]);check(!result && result.failure==F::TextureChanged);
  check(result.expected==17 && result.actual==23);check(prepared[0].hash==17);
  check(vcretry::Decide(result.failure,1,100,101).action==A::Recapture);
  source[0].expected=23;
  check(bool(vcretry::PreflightAll(source,prepared,resolve)));check(prepared[0].hash==23);
  // Resolver exceptions precede every create and leave output unchanged.
  bool threw=false;
  try {vcretry::PreflightAll(source,prepared,[](const Source&,Prepared&)->vcretry::Result {throw std::bad_alloc();});}
  catch(const std::bad_alloc&){threw=true;}
  check(threw && prepared[0].hash==23);

  // Exhaustive classification: no GPU, COM, transient budget or material issue
  // is accidentally converted into a permanent rejection.
  const F permanent[]={F::OpaquePlan,F::SplitDisabled,F::MaterialSlot,F::SurfaceShape,F::AtomicBudget,F::UnsupportedZeroLegacyMaterial};
  for(auto f:permanent){auto d=vcretry::Decide(f,1,100,101);check(d.action==A::UntilInvalidated && d.retry==UINT64_MAX);}
  const F transient[]={F::EntryState,F::MaterialArray,F::GlobalBudget,F::MaterialUnreadable,F::MaterialUnsupported,
    F::TextureUnreadable,F::RasterExtension,F::TextureObject,F::TextureInterface,F::TextureHash,F::CreateMaterial,F::CreateMesh,F::Exception};
  for(auto f:transient) {
    auto d=vcretry::Decide(f,1,100,101);check(d.action==A::KeepCapture && d.retry==401);
    d=vcretry::Decide(f,2,100,401);check(d.action==A::KeepCapture && d.retry==1001);
    d=vcretry::Decide(f,3,100,1001);check(d.action==A::KeepCapture && d.retry==2201);
    d=vcretry::Decide(f,UINT32_MAX,100,1899);check(d.action==A::KeepCapture && d.retry==3099);
    d=vcretry::Decide(f,4,100,1900);check(d.action==A::Recapture && d.retry==3100);
  }
  check(vcretry::Decide(F::TextureBinding,1,10,11).action==A::Recapture);
  // Real legacy draw hash == geometry hash means material hash zero. It is
  // valid original data, but this runtime's API rejects it. Reject the ENTIRE
  // atomic before either material or mesh API creation, even in its last run.
  std::vector<vclegacy::DrawCapture> legacy(4);
  for(size_t i=0;i<legacy.size();++i) {
    legacy[i].legacyDrawHash=100+i;legacy[i].legacyGeometryHash=200+i;
    legacy[i].materialSlot=uint32_t(i);
  }
  legacy[2].legacyGeometryHash=legacy[2].legacyDrawHash;
  legacy[3].legacyGeometryHash=legacy[3].legacyDrawHash;
  unsigned apiCalls=0,recaptures=0;
  check(!vcretry::CheckLegacyGroup(legacy,SIZE_MAX,1,0));
  check(!vcretry::CheckLegacyGroup(legacy,1,SIZE_MAX,0));
  auto identityCheck=vcretry::CheckLegacyGroup(legacy,0,2,0);
  check(bool(identityCheck));
  identityCheck=vcretry::CheckLegacyGroup(legacy,2,2,1);
  if(identityCheck)++apiCalls;
  check(!identityCheck && identityCheck.failure==F::UnsupportedZeroLegacyMaterial);
  check(identityCheck.group==1 && identityCheck.zeroMaterialSurfaces==2 && identityCheck.slot==2);
  check(identityCheck.zeroMaterialDraw==102 && identityCheck.expected==102 && identityCheck.actual==102);
  check(apiCalls==0 && legacy[2].legacyGeometryHash==102); // no forged identity
  check(bool(vcretry::CheckLegacyGroup(legacy,2,2,1,true)));
  legacy[3].textureHash=7;
  check(!vcretry::CheckLegacyGroup(legacy,2,2,1,true));
  legacy[3].textureHash=0;
  const auto saved=legacy[3].legacyDrawHash;
  legacy[3].legacyDrawHash=legacy[3].legacyGeometryHash=0;
  check(!vcretry::CheckLegacyGroup(legacy,2,2,1,true));
  legacy[3].legacyDrawHash=legacy[3].legacyGeometryHash=saved;
  auto rejection=vcretry::Decide(identityCheck.failure,1,100,101);
  for(uint64_t f=102;f<10000;++f)if(f>=rejection.retry)++recaptures;
  check(recaptures==0 && rejection.retry==UINT64_MAX);
  // Existing geometry/stamp/mode invalidation resets the entry. A new capture
  // may then carry a supported material identity and be admitted normally.
  rejection={A::KeepCapture,0};legacy[2].legacyGeometryHash=202;legacy[3].legacyGeometryHash=203;
  check(10000>=rejection.retry);check(bool(vcretry::CheckLegacyGroup(legacy,2,2,1)));
  // Overflow-safe fixed-geometry and shared-budget boundaries.
  size_t bytes=0;
  check(vcretry::AddSurfaceBytes(3,3,64,204,bytes)==F::None && bytes==204);
  check(vcretry::AddSurfaceBytes(3,3,64,204,bytes)==F::AtomicBudget && bytes==204);
  bytes=0;check(vcretry::AddSurfaceBytes(0,3,64,204,bytes)==F::SurfaceShape && bytes==0);
  check(vcretry::AddSurfaceBytes(3,4,64,204,bytes)==F::SurfaceShape && bytes==0);
  check(vcretry::AddSurfaceBytes(SIZE_MAX,3,64,SIZE_MAX,bytes)==F::AtomicBudget && bytes==0);
  check(vcretry::AddSurfaceBytes(3,SIZE_MAX-3,64,204,bytes)==F::AtomicBudget && bytes==0);
  check(vcretry::CanAdmit(100,104,204));check(!vcretry::CanAdmit(100,105,204));
  check(!vcretry::CanAdmit(SIZE_MAX,1,204));check(!vcretry::CanAdmit(100,SIZE_MAX,204));

  // Ready memory counts allocated capacity, and dropping one failure snapshot
  // frees its vectors and ledger exactly once without disturbing another entry.
  std::vector<vclegacy::DrawCapture> first(1),second(1);
  first[0].vertices.reserve(100);first[0].vertices.resize(3);first[0].indices={0,1,2};
  second[0].vertices.resize(3);second[0].indices={0,1,2};
  size_t firstBytes=vcretry::CapturedBytes(first),secondBytes=vcretry::CapturedBytes(second);
  check(firstBytes>=100*sizeof(vcmesh::Vertex)+3*sizeof(uint32_t)+sizeof(vclegacy::DrawCapture));
  size_t total=firstBytes+secondBytes;
  const size_t heldSecond=secondBytes;
  vcretry::DropCaptured(first,firstBytes,total);
  check(first.empty() && first.capacity()==0 && firstBytes==0 && total==heldSecond);
  vcretry::DropCaptured(first,firstBytes,total);check(total==heldSecond);
  vcretry::DropCaptured(second,secondBytes,total);check(total==0 && second.capacity()==0);

  // Exercise the real transactional group builder AFTER the real preflight
  // barrier. A late API rejection returning a nonnull handle must release the
  // entire prefix, retain the untouched CPU identity, and permit a later retry.
  struct Group {uint64_t mesh=0;std::vector<uint64_t> materials;};
  const std::vector<vcgroup::Plan> plans{{0,1,{},1},{1,1,{},1},{2,1,{},1}};
  source={{31,31,true},{37,37,true},{41,41,true}};
  for(size_t failAt=0;failAt<3;++failAt)for(int stage=0;stage<3;++stage) {
    std::set<uint64_t> live;uint64_t serial=0;unsigned calls=0;std::vector<Group> groups;
    auto destroy=[&](Group& g)noexcept{if(g.mesh)live.erase(g.mesh);for(auto h:g.materials)live.erase(h);};
    check(bool(vcretry::PreflightAll(source,prepared,resolve)));
    auto build=[&](bool fail){return vcgroup::BuildAll(plans,groups,[&](const vcgroup::Plan& plan,Group& g){
      g.materials.reserve(1);g.materials.push_back(++serial);live.insert(serial);++calls;
      if(fail && plan.first==failAt && stage==0)return false;
      g.mesh=++serial;live.insert(serial);++calls;
      if(fail && plan.first==failAt && stage==1)return false;
      if(fail && plan.first==failAt && stage==2)throw std::runtime_error("late build allocation");
      return true;
    },destroy);};
    check(!build(true));check(live.empty() && groups.empty());check(calls>0);
    check(prepared.size()==3 && prepared[2].hash==41 && source[2].expected==41);
    check(vcretry::Decide(F::CreateMesh,1,50,51).action==A::KeepCapture);
    calls=0;check(bool(vcretry::PreflightAll(source,prepared,resolve)));
    check(build(false));check(groups.size()==3 && live.size()==6 && calls==6);
    for(auto& g:groups)destroy(g);groups.clear();check(live.empty());
  }
  std::printf("build retry tests: %u checks passed\n",checks);
}
