#define NOMINMAX
#include "v2_protocol_probe.h"
#include "opaque_groups.h"
#include "build_retry.h"
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
static unsigned checks=0;
#define CHECK(x) do{++checks;if(!(x)){std::cerr<<"FAIL "<<__LINE__<<": " #x "\n";std::exit(1);}}while(0)
using Probe=vcattributes::ProtocolProbe;
struct MockApi {
  enum Fault {None,BadAccepted,BadWrongError,BadErrorHandle,QueryStatus0,QuerySize1,QueryWrite1,
    QueryCanary2,QueryValue2,RealError,RealNull,RealErrorHandle,BadThrowsHandle,QueryThrows,RealThrowsHandle,CleanupThrows};
  Fault fault=None;
  const remixapi_MeshInfo* original=nullptr;
  std::vector<remixapi_LegacySurfaceIdentityV2> records;
  unsigned badCreates=0,realCreates=0,queries=0,destroys=0;
  std::vector<int> sequence;
  static remixapi_MeshHandle Handle(){return reinterpret_cast<remixapi_MeshHandle>(uintptr_t(0x1234));}
  remixapi_ErrorCode CreateMesh(const remixapi_MeshInfo* mesh,remixapi_MeshHandle* out){
    CHECK(mesh->hash==original->hash);CHECK(mesh->surfaces_values==original->surfaces_values);
    CHECK(mesh->surfaces_count==original->surfaces_count);
    const auto* ext=static_cast<const remixapi_MeshInfoLegacySurfaceV2EXT*>(mesh->pNext);
    CHECK(ext->sType==REMIXAPI_STRUCT_TYPE_MESH_INFO_LEGACY_SURFACE_V2_EXT);CHECK(ext->pNext==nullptr);
    CHECK(ext->surfaces_count==records.size());
    const bool bad=ext->surfaces_values[0].identity.ruleFingerprint!=records[0].identity.ruleFingerprint;
    for(size_t i=0;i<records.size();++i){auto expected=records[i];if(bad)expected.identity.ruleFingerprint^=1;
      CHECK(std::memcmp(&ext->surfaces_values[i],&expected,sizeof(expected))==0);}
    *out=nullptr;
    if(bad){
      ++badCreates;sequence.push_back(0);
      if(fault==BadAccepted || fault==BadErrorHandle || fault==BadThrowsHandle || fault==CleanupThrows)*out=Handle();
      if(fault==BadThrowsHandle)throw std::runtime_error("mock bad create");
      if(fault==BadAccepted)return REMIXAPI_ERROR_CODE_SUCCESS;
      if(fault==BadWrongError)return REMIXAPI_ERROR_CODE_GENERAL_FAILURE;
      return REMIXAPI_ERROR_CODE_INVALID_ARGUMENTS;
    }
    ++realCreates;sequence.push_back(1);
    if(fault!=RealNull && fault!=RealError)*out=Handle();
    if(fault==RealThrowsHandle)throw std::runtime_error("mock real create");
    if(fault==RealError || fault==RealErrorHandle)return REMIXAPI_ERROR_CODE_GENERAL_FAILURE;
    return REMIXAPI_ERROR_CODE_SUCCESS;
  }
  remixapi_ErrorCode DestroyMesh(remixapi_MeshHandle handle){
    CHECK(handle==Handle());++destroys;sequence.push_back(2);
    if(fault==CleanupThrows)throw std::runtime_error("mock cleanup");
    return REMIXAPI_ERROR_CODE_SUCCESS;
  }
  remixapi_ErrorCode GetGameValue(const char* key,char* value,uint32_t capacity,uint32_t* actual){
    CHECK(std::strcmp(key,vcattributes::ClientCapability)==0);CHECK(capacity<=2);
    CHECK(capacity==queries);CHECK(capacity==0?value==nullptr:value!=nullptr);
    ++queries;sequence.push_back(int(10+capacity));*actual=2;
    if(fault==QueryThrows)throw std::runtime_error("mock query");
    if(fault==QueryStatus0 && capacity==0)return REMIXAPI_ERROR_CODE_GENERAL_FAILURE;
    if(fault==QuerySize1 && capacity==1)*actual=0;
    if(fault==QueryWrite1 && capacity==1){value[0]='2';value[1]=0;}
    if(capacity==2){value[0]='2';value[1]=0;
      if(fault==QueryCanary2)value[2]='!';
      if(fault==QueryValue2)value[1]='x';
    }
    return REMIXAPI_ERROR_CODE_SUCCESS;
  }
};
int main(){
  const remixapi_LegacySurfaceIdentity identity{7,3,4,0x12345678};
  std::vector<remixapi_LegacySurfaceIdentityV2> ids={vcattributes::MakeIdentity(identity,0x142),vcattributes::MakeIdentity(identity,0x112)};
  remixapi_MeshInfoLegacySurfaceV2EXT ext{REMIXAPI_STRUCT_TYPE_MESH_INFO_LEGACY_SURFACE_V2_EXT,nullptr,uint32_t(ids.size()),ids.data()};
  remixapi_MeshInfoSurfaceTriangles surfaces[2]{};
  remixapi_MeshInfo mesh{};mesh.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO;mesh.hash=0x12345;mesh.pNext=&ext;
  mesh.surfaces_count=2;mesh.surfaces_values=surfaces;
  auto makeApi=[&](MockApi::Fault fault){MockApi api;api.original=&mesh;api.records=ids;api.fault=fault;return api;};
  {
    Probe probe;auto api=makeApi(MockApi::None);remixapi_MeshHandle output=nullptr;
    CHECK(probe.Create(false,api,mesh,ids,&output)==REMIXAPI_ERROR_CODE_SUCCESS);
    CHECK(output==MockApi::Handle());CHECK(probe.state==Probe::State::NotRun);
    CHECK(api.realCreates==1 && api.badCreates==0 && api.queries==0 && api.destroys==0);
  }
  {
    Probe probe;auto api=makeApi(MockApi::None);remixapi_MeshHandle output=nullptr;
    CHECK(probe.Create(true,api,mesh,ids,&output)==REMIXAPI_ERROR_CODE_SUCCESS);
    CHECK(probe.state==Probe::State::Passed);CHECK(probe.report.failure==Probe::Failure::None);
    CHECK(probe.report.badStatus==REMIXAPI_ERROR_CODE_INVALID_ARGUMENTS);CHECK(!probe.report.badHandle);
    CHECK(probe.report.realAttempted && probe.report.realHandle);
    CHECK(api.sequence==std::vector<int>({0,10,11,12,1}));
    for(const auto& query:probe.report.queries)CHECK(query.attempted && query.actual==2 && query.canary && query.content);
    CHECK(probe.Create(true,api,mesh,ids,&output)==REMIXAPI_ERROR_CODE_SUCCESS);
    CHECK(api.badCreates==1 && api.realCreates==2 && api.queries==3);
    CHECK(std::memcmp(ids.data(),api.records.data(),ids.size()*sizeof(ids[0]))==0);
  }
  for(auto fault:{MockApi::BadAccepted,MockApi::BadWrongError,MockApi::BadErrorHandle,MockApi::QueryStatus0,
      MockApi::QuerySize1,MockApi::QueryWrite1,MockApi::QueryCanary2,MockApi::QueryValue2,
      MockApi::RealError,MockApi::RealNull,MockApi::RealErrorHandle,MockApi::BadThrowsHandle,
      MockApi::QueryThrows,MockApi::RealThrowsHandle,MockApi::CleanupThrows}){
    Probe probe;auto api=makeApi(fault);remixapi_MeshHandle output=nullptr;
    CHECK(probe.Create(true,api,mesh,ids,&output)!=REMIXAPI_ERROR_CODE_SUCCESS);
    CHECK(probe.state==Probe::State::Failed);CHECK(probe.report.failure!=Probe::Failure::None);CHECK(api.badCreates==1);
    if(fault==MockApi::BadAccepted || fault==MockApi::BadErrorHandle || fault==MockApi::BadThrowsHandle || fault==MockApi::CleanupThrows){
      CHECK(api.destroys==1);CHECK(probe.report.cleanupAttempted);CHECK(api.queries==0);CHECK(!output);
    }
    // The parent atomic transaction owns real handles, including error outputs.
    if(output){CHECK(probe.report.realHandle);CHECK(api.DestroyMesh(output)==REMIXAPI_ERROR_CODE_SUCCESS);}
    const auto calls=api.sequence.size();output=MockApi::Handle();
    CHECK(probe.Create(true,api,mesh,ids,&output)!=REMIXAPI_ERROR_CODE_SUCCESS);CHECK(!output);CHECK(api.sequence.size()==calls);
  }
  { // Real output on error must be rolled back by the actual production transaction.
    struct Group{remixapi_MeshHandle mesh=nullptr;};std::vector<Group> groups;
    std::vector<vcgroup::Plan> plans(1);Probe probe;auto api=makeApi(MockApi::RealErrorHandle);
    const bool ok=vcgroup::BuildAll(plans,groups,[&](const auto&,Group& group){
      return probe.Create(true,api,mesh,ids,&group.mesh)==REMIXAPI_ERROR_CODE_SUCCESS;
    },[&](Group& group){if(group.mesh)api.DestroyMesh(group.mesh);});
    CHECK(!ok);CHECK(groups.empty());CHECK(api.realCreates==1);CHECK(api.destroys==1);
  }
  const auto decision=vcretry::Decide(vcretry::Failure::ProtocolProbe,1,1,2);
  CHECK(decision.action==vcretry::Action::UntilInvalidated);CHECK(decision.retry==UINT64_MAX);
  CHECK(std::strcmp(vcretry::Name(vcretry::Failure::ProtocolProbe),"ProtocolProbe")==0);
  std::cout<<"Passed "<<checks<<" V2 protocol probe policy checks (mock API, not live queue proof)\n";
}
