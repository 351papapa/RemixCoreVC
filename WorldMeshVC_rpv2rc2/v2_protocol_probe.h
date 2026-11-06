#pragma once
#include "legacy_attributes.h"
#include <array>
#include <vector>

namespace vcattributes {
// Explicit diagnostic only. A failed attempt stays failed for this process;
// clearing game resources must not turn it into a second intentional bad RPC.
class ProtocolProbe {
public:
  enum class State { NotRun, Passed, Failed };
  enum class Failure { None, Input, Rejection, UnexpectedHandle, Query, RealCreate, Exception };
  struct Query {
    bool attempted=false,canary=false,content=false;
    remixapi_ErrorCode status=REMIXAPI_ERROR_CODE_GENERAL_FAILURE;
    uint32_t actual=UINT32_MAX;
  };
  struct Report {
    Failure failure=Failure::None;
    bool badAttempted=false,badHandle=false,cleanupAttempted=false,realAttempted=false,realHandle=false;
    remixapi_ErrorCode badStatus=REMIXAPI_ERROR_CODE_GENERAL_FAILURE;
    remixapi_ErrorCode cleanupStatus=REMIXAPI_ERROR_CODE_GENERAL_FAILURE;
    remixapi_ErrorCode realStatus=REMIXAPI_ERROR_CODE_GENERAL_FAILURE;
    std::array<Query,3> queries{};
  } report;
  State state=State::NotRun;
  static const char* Name(Failure failure){
    switch(failure){
    case Failure::None:return "none";case Failure::Input:return "input";
    case Failure::Rejection:return "unexpected_rejection_status";
    case Failure::UnexpectedHandle:return "unexpected_bad_handle";
    case Failure::Query:return "query_contract";case Failure::RealCreate:return "real_create";
    case Failure::Exception:return "exception";
    }return "unknown";
  }
  // Disabled calls and calls after success are exactly one normal CreateMesh.
  // A mismatch/error on the intentional request never becomes real creation.
  template<class Api> remixapi_ErrorCode Create(bool enabled,Api& api,const remixapi_MeshInfo& mesh,
      const std::vector<remixapi_LegacySurfaceIdentityV2>& identities,remixapi_MeshHandle* out){
    if(!enabled || state==State::Passed)return api.CreateMesh(&mesh,out);
    if(!out)return REMIXAPI_ERROR_CODE_INVALID_ARGUMENTS;
    *out=nullptr;
    if(state==State::Failed)return REMIXAPI_ERROR_CODE_GENERAL_FAILURE;
    state=State::Failed; // Remains latched even on allocation or API exceptions.
    remixapi_MeshHandle badHandle=nullptr;
    try{
      if(identities.empty() || identities.size()!=mesh.surfaces_count){report.failure=Failure::Input;return REMIXAPI_ERROR_CODE_GENERAL_FAILURE;}
      auto altered=identities;
      for(auto& record:altered)record.identity.ruleFingerprint^=uint64_t(1);
      remixapi_MeshInfoLegacySurfaceV2EXT badExtension{};
      badExtension.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO_LEGACY_SURFACE_V2_EXT;
      badExtension.surfaces_count=uint32_t(altered.size());badExtension.surfaces_values=altered.data();
      auto badMesh=mesh;badMesh.pNext=&badExtension;
      report.badAttempted=true;
      report.badStatus=api.CreateMesh(&badMesh,&badHandle);
      report.badHandle=badHandle!=nullptr;
      if(badHandle){
        report.cleanupAttempted=true;const auto unexpected=badHandle;badHandle=nullptr;
        report.cleanupStatus=api.DestroyMesh(unexpected);
        report.failure=Failure::UnexpectedHandle;return REMIXAPI_ERROR_CODE_GENERAL_FAILURE;
      }
      if(report.badStatus!=REMIXAPI_ERROR_CODE_INVALID_ARGUMENTS){
        report.failure=Failure::Rejection;return REMIXAPI_ERROR_CODE_GENERAL_FAILURE;
      }
      for(uint32_t capacity=0;capacity<=2;++capacity){
        auto& query=report.queries[capacity];
        std::array<char,4> bytes{{'L','x','y','R'}};
        query.attempted=true;
        query.status=api.GetGameValue(ClientCapability,capacity?bytes.data()+1:nullptr,capacity,&query.actual);
        query.canary=bytes[0]=='L' && bytes[3]=='R' && (capacity!=1 || bytes[2]=='y');
        query.content=capacity<2 ? bytes[1]=='x' && bytes[2]=='y' : bytes[1]=='2' && bytes[2]=='\0';
        if(query.status!=REMIXAPI_ERROR_CODE_SUCCESS || query.actual!=2 || !query.canary || !query.content){
          report.failure=Failure::Query;return REMIXAPI_ERROR_CODE_GENERAL_FAILURE;
        }
      }
      report.realAttempted=true;
      report.realStatus=api.CreateMesh(&mesh,out);
      report.realHandle=*out!=nullptr;
      if(report.realStatus!=REMIXAPI_ERROR_CODE_SUCCESS || !*out){
        // Caller owns any unexpected real output and rolls back its atomic.
        report.failure=Failure::RealCreate;return REMIXAPI_ERROR_CODE_GENERAL_FAILURE;
      }
      state=State::Passed;return REMIXAPI_ERROR_CODE_SUCCESS;
    }catch(...){
      report.failure=Failure::Exception;
      if(badHandle){
        report.badHandle=true;report.cleanupAttempted=true;
        try{report.cleanupStatus=api.DestroyMesh(badHandle);}catch(...){}
      }
      // Real output, if any, is still owned by the caller's normal transaction.
      report.realHandle=*out!=nullptr;
      return REMIXAPI_ERROR_CODE_GENERAL_FAILURE;
    }
  }
};
}
