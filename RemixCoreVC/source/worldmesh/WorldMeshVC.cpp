#define NOMINMAX
#include "../../include/core/VcPluginConfigPath.h"
#include "../../include/core/DiagnosticLog.h"
#include <windows.h>
#include "config_ini.h"
#include <d3d9.h>
#include "plugin.h"
#include "CEntity.h"
#include "CSimpleModelInfo.h"
#include "bridge_remix_api.h"
#include "remix_game_surface.h"
#include "mesh_conversion.h"
#include "direct_assets.h"
#include "direct_start.h"
#include "direct_opaque_pass.h"
#include "early_admission.h"
#include "ordered_building.h"
#include "direct_identity.h"
#include "native_pipeline.h"
#include "retained_catalog.h"
#include "legacy_capture.h"
#include "opaque_groups.h"
#include "mesh_asset_cache.h"
#include "mesh_asset_key.h"
#include "shared_material_pool.h"
#include "fallback_stats.h"
#include "build_retry.h"
#include "legacy_attributes.h"
#include "v2_protocol_probe.h"
#include <stdexcept>
#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <map>
#include <unordered_map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>
#include "validation_view.h"
#include "d3d8.hpp"
#include <set>
#include "skin_asset.h"
#include "capture_skeleton.h"
#include "native_utilities.h"
#include "atomic_dispatch.h"
#include "skin_palette_writer.h"
#include "direct_material_state.h"
#include "core_material_client.h"
#include "core_host_client.h"
#if defined(REMIXCORE_EMBEDDED_WORLDMESH)
#include "../../include/rendering/colorfix.h"
#endif

namespace vegetation_ipl { bool owns_sm_model(int id); }

namespace {
// VC 1.0 does not contain the SDK's ignoredSurfaceProps field.
struct GeometryVC {
  RwObject object; uint32_t flags; uint16_t locked; int16_t refs;
  int32_t trianglesCount, verticesCount, morphCount, uvCount;
  RpMaterialList materials; RpTriangle* triangles; RwRGBA* colors;
  RwTexCoords* uv[8]; RpMeshHeader* mesh; RwResEntry* entry; RpMorphTarget* morph;
};
static_assert(offsetof(GeometryVC, entry) == 0x58);
static_assert(offsetof(GeometryVC, morph) == 0x5c);
static_assert(offsetof(RpAtomic, renderCallBack) == 0x48);
static_assert(sizeof(remixapi_HardcodedVertex) == 64);
static_assert(offsetof(RxPipelineNode, privateData) == 0x14);
static_assert(offsetof(RxNodeDefinition, nodeMethods) == 4);
bool readable(const void* p, size_t size) {
  uintptr_t at = reinterpret_cast<uintptr_t>(p), end = at + size;
  if (!at || end < at) return false;
  while (at < end) {
    MEMORY_BASIC_INFORMATION m{};
    if (!VirtualQuery(reinterpret_cast<void*>(at), &m, sizeof(m)) || m.State != MEM_COMMIT ||
        (m.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return false;
    auto next = reinterpret_cast<uintptr_t>(m.BaseAddress) + m.RegionSize;
    if (next <= at) return false;
    at = next;
  }
  return true;
}
struct MaterialStamp { RpMaterial* material; RwTexture* texture; RwRaster* raster; uint32_t rgba, slot, addressing; uint64_t textureHash=0; };
#include "skin_pending.inc"
struct MaterialKey {
  std::wstring texturePath;
  uint8_t wrapU=0,wrapV=0;
  bool textured=false;
  bool operator<(const MaterialKey& rhs)const {
    return std::tie(texturePath,wrapU,wrapV,textured)<std::tie(rhs.texturePath,rhs.wrapU,rhs.wrapV,rhs.textured);
  }
};
// All other MaterialInfo fields are constant; any future varying field belongs in this key.
using MaterialPool=vcmesh::SharedMaterialPool<MaterialKey,remixapi_MaterialHandle>;
struct MeshGroup {
  vclegacy::BlendState blend;uint32_t cullMode=0;
  remixapi_MeshHandle mesh=nullptr;
  std::vector<MaterialPool::Lease> materials;
};
struct PreparedMaterial {
  std::wstring texturePath;uint32_t addressing=0,slot=0;bool textured=false;uint64_t textureHash=0;
};
struct Entry {
  vcasset::Key assetKey{};bool assetKeyValid=false;
  uint32_t preCull=0;
  RpMeshHeader* directMesh=nullptr;uint16_t directMeshSerial=0;
  bool retiring=false;
  bool directPrewarmFailed=false,directPrewarmed=false;
  uint64_t directValidatedFrame=0;
  bool direct=false;uint32_t directFlags=0;uint64_t directRetry=0,lastSubmittedFrame=0;
  const void* directTriangles=nullptr;const void* directColors=nullptr;const void* directUv=nullptr;
  int model=-1;vcgroup::Failure failure=vcgroup::Failure::None;
  size_t plannedGroups=0;
  uint64_t capturedAt=0;uint32_t buildAttempts=0;vcretry::Result lastBuild;
  std::vector<MeshGroup> groups;
  bool needsOrder=false;
  // A published group's blend state is immutable until release resets the entry.
  void refreshGroupOrder() {
    needsOrder=std::any_of(groups.begin(),groups.end(),[](const MeshGroup& g){return !vclegacy::IsOpaqueBlend(g.blend);});
  }
  uintptr_t geometry=0; uint64_t captureGeneration=0; bool capturing=false;
  std::vector<vclegacy::DrawCapture> captured;

  std::vector<MaterialStamp> stamps;
  size_t bytes = 0, capturedBytes=0; uint64_t seen = 0, retry = 0;
  const void* vertices = nullptr; int count = 0;
  RpMorphTarget* morph=nullptr;RpMaterial** materialArray=nullptr;int materialCount=0;

};
class WorldMesh {
  using Render = void(__thiscall*)(CEntity*);
  using NativeEntityRender = void(__fastcall*)(void*, void*);
  using EntityRenderInterceptor = void(__cdecl*)(void*, NativeEntityRender);
  std::array<uint64_t, 8> handledEntityTypes{};
  using Destroy = RwBool(__cdecl*)(RpGeometry*);
  using Unlock = RpGeometry*(__cdecl*)(RpGeometry*);
  Render originalRender = nullptr;
  using NonRoadRender=void(__cdecl*)(CEntity*);
  using ClassifyEntity=void(__cdecl*)(void*);
  NonRoadRender originalNonRoad=nullptr;
  using GetOwnedEntityRender=NativeEntityRender(__cdecl*)(EntityRenderInterceptor);
  GetOwnedEntityRender getOwnedEntityRender=nullptr;
  bool orderedBuildingOwnership=false;
  uint8_t* silentBase=nullptr;
  vcordered::SilentWrapper silentExpected{};
  uint64_t silentCalls=0,silentHandled=0,silentNative=0;
  struct SilentInvocation { CEntity* entity;RpAtomic* atomic; };
  inline static thread_local SilentInvocation* pendingSilent=nullptr;
  CEntity* failedOrderedBuilding=nullptr;
  uint64_t orderedCandidates=0,orderedProofRejected=0,orderedPassRejected=0,orderedTaken=0;
  uint64_t orderedGroupsTaken=0,orderedMulti=0,orderedMixed=0,orderedNativeFallback=0;
  ClassifyEntity classifyEntity=nullptr;
  bool directAssets=false,earlySubmit=false,earlyInstalled=false;
  bool retainedOpaqueStatics=false, opaqueWorldRunning=false;
  bool vegetationRetained=false;
  uint64_t vegetationAtomic=0, vegetationSubmitted=0, vegetationNextObserverRetry=0;
  const volatile LONG* opaqueWorldState=nullptr;
  HANDLE opaqueWorldProcess=nullptr;
  uint32_t opaqueWorldInitialState=0;
  using LoadAtomic=bool(__cdecl*)(RwStream*,unsigned);
  LoadAtomic originalLoadAtomic=nullptr;
  bool directFirstVisible=false,directPrewarm=false,preparationInstalled=false;
  bool seedPending=true;size_t seedCursor=0;
  vcdirect::PreparationQueue<GeometryVC*> preparation;
  uint64_t directQueued=0,directQueueFull=0,directQueueCancelled=0;
  uint64_t directVisibleAttempts=0,directVisibleBuilds=0,directPrewarmAttempts=0,directPrewarmBuilds=0;
  uint64_t directBudgetOverrides=0,directBudgetDeferrals=0,directPrewarmHits=0;
  uint64_t directVisibleTicks=0,directPrewarmTicks=0;
  int prewarmBuildBudget=2,prewarmedThisFrame=0;
  size_t directPrewarmBytes=0;
  uint64_t directPrewarmTextureInvalidations=0;
  uint64_t nativeAtomicCalls=0;
  vcdirect::PipelineGuard<RxPipeline,RxPipelineNode,RxNodeDefinition> nativePipeline;
  uint64_t nativeCodeFrame=UINT64_MAX;bool nativeCodeValid=false;
  uint64_t deferredInvalidations=0,deferredRetirements=0;
  size_t pendingRetirements=0;
  int validationDirectApiRetained=-1;
  uint64_t directBuilds=0,directDraws=0,earlyAttempts=0,earlyHandled=0,earlyTicks=0;
  uint64_t earlyDirectBuilds=0,earlyPrewarmUses=0;
  std::array<uint64_t,8> directFallbacks{};
  uint64_t directBlendRejected=0;
  std::set<std::tuple<int,unsigned,unsigned>> directReportedFailures;
  void noteDirectFailure(int model,unsigned stage,unsigned reason) {
    if(!diagnostics || directReportedFailures.size()>=4096 ||
        !directReportedFailures.emplace(model,stage,reason).second)return;
    static const char* stages[]={"prewarm","first_visible","early_first_visible","pass"};
    static const char* reasons[]={"none","geometry","material","texture_alpha","texture_resource","budget","create","identity","blend_or_state"};
    log("direct_fallback_detail model="+std::to_string(model)+" stage="+stages[stage]+
        " reason="+reasons[reason]+" frame="+std::to_string(frame));
  }
  bool directBlendSupported(int model) {
    uint32_t source=0,destination=0,operation=0;
    const bool valid=pendingRenderState(D3DRS_SRCBLEND,source) &&
        pendingRenderState(D3DRS_DESTBLEND,destination) &&
        pendingRenderState(D3DRS_BLENDOP,operation) &&
        vcdirect::OpaqueAtFullAlpha(source,destination,operation);
    if(!valid){++directBlendRejected;noteDirectFailure(model,3,8);}
    return valid;
  }
  std::array<vcearly::Counts,size_t(vcearly::Origin::Count)> earlyAdmission{};
  std::array<vcearly::TimingSample,size_t(vcearly::Origin::Count)> earlyTiming{};
  Destroy originalDestroy = nullptr;
  Unlock originalUnlock = nullptr;
  using GetWetTag = unsigned int(__cdecl*)();
  GetWetTag getWetTag = nullptr;
  remixapi_Interface api{};
  remixapi_RetainedInterface retained{};
  remixapi_RetainedVisibilityInterface compactVisibility{};
  vcmesh::RetainedCatalog catalog;
  std::vector<uint64_t> pendingOrderedIds;
  static void setPendingOrderedFlag(bool value) noexcept {
#if defined(REMIXCORE_EMBEDDED_WORLDMESH)
    worldmesh::g_hasPendingOrdered = value;
#else
    (void)value;
#endif
  }
  bool flushOrderedLocked() {
    if(pendingOrderedIds.empty()) { setPendingOrderedFlag(false); return true; }
    setPendingOrderedFlag(false);
    if(!retainedReady || !retained.DrawOrdered) { pendingOrderedIds.clear(); return true; }
    bool ok=true;
    for(size_t i=0;i<pendingOrderedIds.size();i+=REMIXAPI_RETAINED_MAX_BATCH) {
      const auto n=uint32_t((std::min)(size_t(REMIXAPI_RETAINED_MAX_BATCH), pendingOrderedIds.size()-i));
      if(retained.DrawOrdered(epoch,n,pendingOrderedIds.data()+i)!=REMIXAPI_ERROR_CODE_SUCCESS) {
        ++failures; ok=false; break;
      }
    }
    pendingOrderedIds.clear();
    return ok;
  }
  vclegacy::Capture capture;
  vcasset::Cache<MeshGroup> assetCache;
  MaterialPool materialPool;
  bool sharedMaterials=false;
  uint64_t materialCreates=0,materialReuses=0,materialDestroys=0;
  bool assetCacheEnabled=false,clearing=false;
  uint64_t assetCacheHits=0;
  ValidationView validation;
  uint64_t lastViewPoll=0;
  std::ofstream measurements;
  int measureRun=0;
  bool cpuProfile=false;
  DWORD lastForegroundPid=~DWORD(0);
  uint64_t entityTicks=0,apiTicks=0,nativeTicks=0,commitTicks=0;
  struct CpuTimer {
    uint64_t* ticks;LARGE_INTEGER start{};
    explicit CpuTimer(uint64_t* value):ticks(value){if(ticks)QueryPerformanceCounter(&start);}
    ~CpuTimer(){if(ticks){LARGE_INTEGER now;QueryPerformanceCounter(&now);*ticks+=now.QuadPart-start.QuadPart;}}
  };
  int validationVolumeGroup=-1;
  int validationAerialSlices=-1;
  int validationAerialCompare=-1;
  int validationGpuTiming=-1;
  int validationDirectRetained=-1;
  int validationStableIdentity=-1;
  LARGE_INTEGER lastSample{},frequency{};
  bool captureReady=false, captureStarted=false;
  bool requestOriginalVertexAttributes=false;
  bool requestProtocolProbe=false;
  vcattributes::ProtocolProbe protocolProbe;
  vcattributes::Mode attributeMode;
  uint64_t captureSerial=0, ruleFingerprint=0, captureSuccess=0, captureFailed=0;
  uint64_t epoch=0, retainedUpserts=0, retainedRemoves=0, retainedCommits=0;
  uint64_t retainedReused=0, retainedRebuilt=0, frameUpserts=0;
  bool retainedReady=false, retainedFault=false, requestRetainedVisibility=false;
  bool requestCompactVisibility=true;
  bool zeroMaterialReady=false;
  bool orderedAlpha=false;
  bool explicitCamera=true, cameraSubmitted=false;
  bool bridgeCameraLogged=false;
  uint64_t cameraSubmissions=0, cameraFailures=0;
  bool submitCamera() {
    if(!explicitCamera || cameraSubmitted)return true;
    remixapi_CameraInfo camera{};
    camera.sType=REMIXAPI_STRUCT_TYPE_CAMERA_INFO;
    camera.type=REMIXAPI_CAMERA_TYPE_WORLD;
    // Device transforms may still belong to a vehicle reflection pass.
    const auto rwCamera=TheCamera.m_pRwCamera;
    if(!rwCamera || rwCamera->projectionType!=rwPERSPECTIVE ||
        rwCamera->viewWindow.x<=0 || rwCamera->viewWindow.y<=0 ||
        rwCamera->nearPlane<=0 || rwCamera->farPlane<=rwCamera->nearPlane)return false;
    const auto rwFrame=RwCameraGetFrame(rwCamera);
    if(!rwFrame)return false;
    RwMatrix inverse{};
    if(!RwMatrixInvert(&inverse,RwFrameGetLTM(rwFrame)))return false;
    const RwV3d rows[]={inverse.right,inverse.up,inverse.at,inverse.pos};
    for(size_t i=0;i<4;++i) {
      camera.view[i][0]=-rows[i].x;camera.view[i][1]=rows[i].y;camera.view[i][2]=rows[i].z;
    }
    camera.view[3][3]=1;
    camera.projection[0][0]=1/rwCamera->viewWindow.x;
    camera.projection[1][1]=1/rwCamera->viewWindow.y;
    camera.projection[2][0]=rwCamera->viewOffset.x*camera.projection[0][0];
    camera.projection[2][1]=rwCamera->viewOffset.y*camera.projection[1][1];
    camera.projection[3][0]=-camera.projection[2][0];
    camera.projection[3][1]=-camera.projection[2][1];
    camera.projection[2][2]=rwCamera->farPlane/(rwCamera->farPlane-rwCamera->nearPlane);
    camera.projection[2][3]=1;
    camera.projection[3][2]=-rwCamera->nearPlane*camera.projection[2][2];
    bool valid=true;
    for(size_t i=0;i<4;++i)for(size_t j=0;j<4;++j)
      valid=valid && std::isfinite(camera.view[i][j]) && std::isfinite(camera.projection[i][j]);
    valid=valid && std::abs(camera.view[3][3]-1.0f)<0.001f &&
      std::abs(camera.projection[3][3])<0.001f &&
      std::abs(camera.projection[2][3])>0.5f &&
      std::abs(camera.projection[0][0])>0.0001f && std::abs(camera.projection[1][1])>0.0001f;
    if(!valid || !api.SetupCamera || api.SetupCamera(&camera)!=REMIXAPI_ERROR_CODE_SUCCESS) {
      if(++cameraFailures==1)log("explicit camera rejected; keeping native draws for this frame");
      return false;
    }
    cameraSubmitted=true;++cameraSubmissions;
    return true;
  }
  uint64_t orderedAlphaDraws=0;
  uint64_t zeroMaterialSurfaces=0;
  std::recursive_mutex mutex;
  struct PtrHash {
    size_t operator()(const void* p) const noexcept {
      size_t x = reinterpret_cast<uintptr_t>(p);
      x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
      return x;
    }
  };
  std::unordered_map<GeometryVC*, Entry, PtrHash> entries;
  std::filesystem::path root, ini;
  uint64_t frame = 0, generation = 0, lastPoll = 0;
  DWORD sceneThread=0;
  uint64_t sceneScan=0, endedScan=0;
  unsigned resetScanFrame=0;
  bool sectorReset=false;
  bool sectorDiagnostics=false;
  uint64_t sectorKeptWindow=0;
  unsigned sectorWindowFrames=0;
  int sectorWindowArea=-1;
  struct SectorCount { const char* reason=nullptr; unsigned count=0,examples=0; };
  std::array<SectorCount,40> sectorRejects{};
  bool sectorReject(const char* reason,uintptr_t entity,uint64_t stored=0,uint64_t input=0) {
    for(auto& r:sectorRejects) {
      if(r.reason && std::strcmp(r.reason,reason)!=0)continue;
      r.reason=reason;++r.count;
      if(r.examples<2) {
        ++r.examples;
        log("[SectorSample] pid="+std::to_string(GetCurrentProcessId())+" frame="+std::to_string(frame)+
            " reason="+reason+" entity="+std::to_string(entity)+" stored="+std::to_string(stored)+" input="+std::to_string(input));
      }
      break;
    }
    return false;
  }
  void sectorReport() {
    const auto area=*(const int*)0x978810;
    if(sectorWindowFrames && (area!=sectorWindowArea || sectorWindowFrames>=120)) {
      std::string report="[SectorRetained] pid="+std::to_string(GetCurrentProcessId())+" frame="+std::to_string(frame)+
          " area="+std::to_string(sectorWindowArea)+" frames="+std::to_string(sectorWindowFrames)+
          " kept="+std::to_string(sectorKeptWindow);
      for(auto& r:sectorRejects)if(r.reason && r.count){report+=" "+std::string(r.reason)+"="+std::to_string(r.count);r.count=0;}
      log(report);
      sectorWindowFrames=0;sectorKeptWindow=0;
    }
    sectorWindowArea=area;++sectorWindowFrames;
  }
  size_t bytes = 0, readyCaptureBytes=0;
  uint64_t captureInvalidations=0;
  int mode = 0, buildBudget = 2, builtThisFrame = 0, maxVertices = 32000;
  int directAttemptsThisFrame = 0, cacheReattachesThisFrame = 0, recoveryFramesLeft = 0;
  bool lastCutsceneState = false, cutsceneStateKnown = false;
  int lastAreaState = 0;
  int activeBuildBudget() const { return recoveryFramesLeft > 0 ? (std::max)(buildBudget, 48) : buildBudget; }
  int activePrewarmBudget() const { return recoveryFramesLeft > 0 ? (std::max)(prewarmBuildBudget, 12) : prewarmBuildBudget; }
  int modelMin = 0, modelMax = 65535;
  bool diagnostics = false;
  bool installed = false, ready = false, inScene = false, capabilityLogged = false;
  bool eventsRegistered = false, installAttempted = false;
  uint64_t drawn = 0, fallback = 0, creates = 0, destroys = 0, failures = 0;
  std::array<uint64_t, 10> reasons{};
  vcgroup::FallbackStats groupedFallbacks;
  vcgroup::StatePolicy groupPolicy;
  RpAtomicCallBackRender defaultCallback = nullptr;
  CEntity* activeEntity = nullptr;
  CEntity* nonRoadPassEntity = nullptr;
  bool nonRoadSkipAtomic = false;
  RpAtomicCallBackRender activeCallback = nullptr;
  static constexpr size_t memoryBudget = 256ull * 1024 * 1024;
  void log(const std::string& text) {
    static DiagnosticLog output(root / L"logs" / L"WorldMeshVC.log");
    output.append(text, {}, true);
  }
  bool prepareMeasurementFile(const std::filesystem::path& target) {
    namespace fs = std::filesystem;
    struct Run {
      fs::path path;
      fs::file_time_type lastWrite;
    };
    std::vector<Run> prior;
    bool targetExists = false;
    std::error_code error;
    const auto folder = target.parent_path();
    const auto targetName = target.filename().native();
    constexpr std::wstring_view prefix = L"WorldMeshVC_frames_";
    constexpr std::wstring_view suffix = L".csv";
    for (fs::directory_iterator cursor(folder, error), end; !error && cursor != end; cursor.increment(error)) {
      const auto name = cursor->path().filename().native();
      const std::wstring_view view(name);
      if (!view.starts_with(prefix) || !view.ends_with(suffix) || view.size() <= prefix.size() + suffix.size()) continue;
      const auto id = view.substr(prefix.size(), view.size() - prefix.size() - suffix.size());
      if (!std::all_of(id.begin(), id.end(), [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; })) continue;
      const auto status = cursor->symlink_status(error);
      if (error) return false;
      if (name == targetName) {
        if (!fs::is_regular_file(status)) return false;
        targetExists = true;
        continue;
      }
      if (fs::is_regular_file(status)) {
        const auto lastWrite = cursor->last_write_time(error);
        if (error) return false;
        prior.push_back({cursor->path(), lastWrite});
      }
    }
    if (error) return false;
    if (prior.size() <= 2) return true;
    std::sort(prior.begin(), prior.end(), [](const Run& a, const Run& b) {
      return a.lastWrite != b.lastWrite ? a.lastWrite < b.lastWrite : a.path < b.path;
    });
    if (!targetExists && prior.size() == 3)
      return MoveFileExW(prior.front().path.c_str(), target.c_str(), 0) != 0;

    // Migrate pre-limit measurement history once, on the next actual capture.
    const auto archive = folder / L"WorldMeshVC_measurement_archive";
    fs::create_directory(archive, error);
    if (error) return false;
    for (size_t i = 0; i < prior.size() - 2; ++i) {
      const auto& source = prior[i].path;
      auto dest = archive / source.filename();
      if (!MoveFileExW(source.c_str(), dest.c_str(), 0)) {
        const DWORD moveError = GetLastError();
        if (moveError != ERROR_ALREADY_EXISTS && moveError != ERROR_FILE_EXISTS) return false;
        dest = archive / (source.stem().native() + L".pre-limit-" + std::to_wstring(GetTickCount64()) + source.extension().native());
        if (!MoveFileExW(source.c_str(), dest.c_str(), 0)) return false;
      }
    }
    return true;
  }
  void releaseGroup(MeshGroup& group) noexcept {
    if(group.mesh) {
      api.DestroyMesh(group.mesh);++destroys;group.mesh=nullptr;
    }
    group.materials.clear();
  }
  void dropCaptured(Entry& e) {
    vcretry::DropCaptured(e.captured,e.capturedBytes,readyCaptureBytes);e.capturedAt=0;
  }
  void release(Entry& e) {
    if(e.directPrewarmed)directPrewarmBytes-=e.bytes;
    if(e.captureGeneration)capture.Invalidate(e.geometry,e.captureGeneration);
    for(auto& group:e.groups)if(group.mesh)catalog.forgetMesh(reinterpret_cast<uintptr_t>(group.mesh));
    bytes-=e.bytes;
    const size_t cacheLimit=std::min(size_t(64*1024*1024),bytes<memoryBudget?memoryBudget-bytes:size_t(0));
    const bool kept=assetCacheEnabled && !clearing && e.assetKeyValid &&
      assetCache.put(e.assetKey,e.groups,e.bytes,frame,cacheLimit,[this](MeshGroup& group){releaseGroup(group);});
    if(!kept)for(auto& group:e.groups)releaseGroup(group);
    readyCaptureBytes-=e.capturedBytes;e={};
  }
  void invalidateGeometry(GeometryVC* geometry) {
    skinGeometries.erase(geometry);
    if(preparation.erase(geometry))++directQueueCancelled;
    auto it=entries.find(geometry);
    if(it==entries.end() || it->second.retiring)return;
    auto& entry=it->second;
    // Keep queued draws alive through this frame, including the period after commit.
    if(frame && entry.lastSubmittedFrame==frame && !entry.groups.empty()) {
      entry.retiring=true;++pendingRetirements;++deferredRetirements;
      if(entry.captureGeneration)capture.Invalidate(entry.geometry,entry.captureGeneration);
      return;
    }
    if(!pendingOrderedIds.empty())flushOrderedLocked();
    release(entry);entries.erase(it);
  }
  void retirePreviousFrame() {
    if(!pendingRetirements)return;
    if(!pendingOrderedIds.empty())flushOrderedLocked();
    for(auto it=entries.begin();it!=entries.end();) {
      if(it->second.retiring) {
        release(it->second);it=entries.erase(it);--pendingRetirements;
      } else ++it;
    }
  }
  void clear() {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if(sceneThread){resetScanFrame=CTimer::m_FrameCounter;sectorReset=true;}
    const auto before=destroys;clearing=true;
    pendingOrderedIds.clear();setPendingOrderedFlag(false);
    if(retainedReady)retained.Clear(++epoch);
    clearSkins();
    catalog.clear();capture.Reset();preparation.clear();seedCursor=0;seedPending=true;
    for (auto& pair : entries) release(pair.second);
    entries.clear();bytes=0;pendingRetirements=0;
    assetCache.clear([this](MeshGroup& group){releaseGroup(group);});materialPool.clear();clearing=false;
    if(destroys!=before)log("cache cleared; destroyed="+std::to_string(destroys-before)+" live_bytes=0");
  }
  void clearForRestart() {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if(sceneThread){resetScanFrame=CTimer::m_FrameCounter;sectorReset=true;}
    const auto before=destroys;
    pendingOrderedIds.clear();setPendingOrderedFlag(false);
    if(retainedReady)retained.Clear(++epoch);
    clearSkins();
    catalog.clear();capture.Reset();preparation.clear();seedCursor=0;seedPending=true;
    // Keep clearing=false so valid API-only MeshGroups (and their shared MaterialPool leases)
    // move into assetCache instead of destroying/recreating static world meshes on save load.
    for (auto& pair : entries) release(pair.second);
    entries.clear();bytes=0;pendingRetirements=0;
    recoveryFramesLeft=120;
    if(destroys!=before || assetCache.size())
      log("restart clear; preserved_cached="+std::to_string(assetCache.size())+
          " cached_bytes="+std::to_string(assetCache.bytes())+
          " destroyed="+std::to_string(destroys-before));
  }
  void poll() {
    auto now = GetTickCount64(); if (now - lastPoll < 1000) return;
    lastPoll = now;
    explicitCamera=worldmesh_ini::readIntW(L"Validation",L"ExplicitCamera",1,ini.c_str())!=0;
    const auto getPreview = vccorehost::services().modePreview;
    const int preview = getPreview ? getPreview(ini.c_str()) : -1;
    const int next = preview >= 0 && preview <= 3 ? preview :
      std::clamp(int(worldmesh_ini::readIntW(L"WorldMesh", L"Mode", 0, ini.c_str())), 0, 3);
    const bool opaqueStatics = next==3 &&
      worldmesh_ini::readIntW(L"WorldMesh",L"RetainedOpaqueStatics",0,ini.c_str())!=0;
    const bool wantVegetation = opaqueStatics &&
      worldmesh_ini::readIntW(L"WorldMesh",L"VegetationRetained",1,ini.c_str())!=0;
    if (mode != next || retainedOpaqueStatics != opaqueStatics || wantVegetation!=vegetationRetained) {
      clear();
      closeOpaqueWorldState();
      mode=next;
      retainedOpaqueStatics=opaqueStatics;
      vegetationRetained=wantVegetation;
      retainedFault=false;
      log("mode="+std::to_string(mode)+" retained_opaque_statics="+std::to_string(retainedOpaqueStatics));
    }
    const bool split=worldmesh_ini::readIntW(L"WorldMesh",L"SplitOpaqueStates",1,ini.c_str())!=0;
    if(groupPolicy.apply(split,[this]{clear();}))
      log("SplitOpaqueStates="+std::to_string(split)+"; mesh/capture/retained caches cleared");
    const bool nextSharedMaterials=worldmesh_ini::readIntW(L"WorldMesh",L"SharedMaterials",0,ini.c_str())==1;
    if(nextSharedMaterials!=sharedMaterials){clear();sharedMaterials=nextSharedMaterials;log("shared materials="+std::to_string(sharedMaterials));}
    const bool nextDirect=worldmesh_ini::readIntW(L"WorldMesh",L"DirectAssets",0,ini.c_str())==1;
    if(nextDirect!=directAssets){clear();directAssets=nextDirect;log("direct assets="+std::to_string(directAssets)+"; opaque prelit world; CPU native strip legacy aliases");}
    earlySubmit=worldmesh_ini::readIntW(L"WorldMesh",L"EarlySubmit",0,ini.c_str())==1;
    orderedBuildingOwnership=worldmesh_ini::readIntW(L"WorldMesh",L"OrderedBuildingOwnership",0,ini.c_str())==1;
    const bool nextFirst=worldmesh_ini::readIntW(L"WorldMesh",L"DirectFirstVisible",0,ini.c_str())==1;
    const bool nextPrewarm=!retainedOpaqueStatics &&
      worldmesh_ini::readIntW(L"WorldMesh",L"DirectPrewarm",0,ini.c_str())==1;
    if(nextFirst!=directFirstVisible || nextPrewarm!=directPrewarm) {
      clear();directFirstVisible=nextFirst;directPrewarm=nextPrewarm;
      log("direct_start first_visible="+std::to_string(directFirstVisible)+" prewarm="+std::to_string(directPrewarm));
    }
    const bool nextAssetCache=worldmesh_ini::readIntW(L"WorldMesh",L"MeshAssetCache",0,ini.c_str())==1;
    if(nextAssetCache!=assetCacheEnabled){clear();assetCacheEnabled=nextAssetCache;log("mesh asset cache="+std::to_string(assetCacheEnabled));}
    const bool nextOrderedAlpha=worldmesh_ini::readIntW(L"WorldMesh",L"OrderedAlpha",0,ini.c_str())==1;
    if(nextOrderedAlpha!=orderedAlpha){clear();orderedAlpha=nextOrderedAlpha;log("ordered alpha API="+std::to_string(orderedAlpha));}
    buildBudget = std::clamp(int(worldmesh_ini::readIntW(L"WorldMesh", L"BuildsPerFrame", 2, ini.c_str())), 1, 64);
    prewarmBuildBudget = std::clamp(int(worldmesh_ini::readIntW(L"WorldMesh", L"PrewarmBuildsPerFrame", 2, ini.c_str())), 0, 16);
    modelMin = int(worldmesh_ini::readIntW(L"WorldMesh", L"ModelMin", 0, ini.c_str()));
    modelMax = int(worldmesh_ini::readIntW(L"WorldMesh", L"ModelMax", 65535, ini.c_str()));
    diagnostics=worldmesh_ini::readIntW(L"WorldMesh",L"Diagnostics",0,ini.c_str())!=0;
    cpuProfile=worldmesh_ini::readIntW(L"Validation",L"CpuProfile",0,ini.c_str())==1;
    const int nextRun=int(worldmesh_ini::readIntW(L"Validation",L"Measure",0,ini.c_str()));
    if(nextRun!=measureRun){
      measurements.close();measureRun=nextRun;lastSample={};QueryPerformanceFrequency(&frequency);
      if(measureRun>0){
        const auto target = root / L"logs" / (L"WorldMeshVC_frames_" + std::to_wstring(measureRun) + L".csv");
        if (prepareMeasurementFile(target)) measurements.open(target);
        if (measurements.is_open())
          measurements<<"frame,mode,ms,draws,creates,destroys,bytes,upserts,removes,commits,errors,captures,capture_failed,foreground,paused,qpc,ordered_alpha_draws,zero_material_surfaces,retained_reused,retained_rebuilt,asset_cache_hits,asset_cache_bytes,foreground_pid,entity_ticks,api_ticks,native_ticks,commit_ticks\n";
        else log("could not open measurement CSV for run " + std::to_string(measureRun));
      }
    }
    const bool needsPairedSkinApi=installed && usesPairedSkin() && (!pairedSkinChecked || pairedSkinSupported);
    if (!ready && (mode>=2 || needsPairedSkinApi)) {
      api = {};
      ready = remixapi::bridge_initRemixApi(&api) == REMIXAPI_ERROR_CODE_SUCCESS &&
        api.CreateMesh && api.CreateMaterial && api.DrawInstance && api.DestroyMesh &&
        api.DestroyMaterial && api.dxvk_GetTextureHash && api.GetGameValue;
      if (ready) {
        char version[16]{}; uint32_t actual=0;
        ready=api.GetGameValue("vc.api.gameTextureMaterialVersion",version,sizeof(version),&actual)==REMIXAPI_ERROR_CODE_SUCCESS &&
          actual==2 && version[0]=='1' && version[1]==0;
        if(ready) ready=api.GetGameValue("vc.api.gameSurfaceVersion",version,sizeof(version),&actual)==REMIXAPI_ERROR_CODE_SUCCESS &&
          actual==2 && version[0]=='1' && version[1]==0;
#if defined(REMIXCORE_EMBEDDED_WORLDMESH)
        getWetTag = &ColorFix_GetSubmissionWetTag;
#else
        getWetTag = vccorehost::services().wetTag;
#endif
        ready=ready && getWetTag;
        if(ready)ready=api.GetGameValue("vc.api.legacySurfaceVersion",version,sizeof(version),&actual)==REMIXAPI_ERROR_CODE_SUCCESS && actual==2 && version[0]=='1';
      }
      if (!ready && !capabilityLogged) {
        log("API not ready: requires matching texture/surface API bridge and RemixCoreVC wet-tag export; original rendering retained");
        capabilityLogged = true;
      }
    }
    if (ready && mode >= 2 && !retainedOpaqueStatics && !captureReady) {
      captureReady = capture.Initialize(root/L"logs"/L"dff_remix_hashes.csv");
      ready = captureReady;
    }
    probePairedSkin();
    updateSkinHook();
    if(ready && !api.SetupCamera) {
      explicitCamera=false;
      if(!bridgeCameraLogged) {
        log("camera source=D3D9 bridge; SetupCamera is unavailable");
        bridgeCameraLogged=true;
      }
    }
    if(ready && mode >= 2) {
      const int stableIdentity=int(worldmesh_ini::readIntW(L"Validation",L"StableIdentity",-1,ini.c_str()));
      if(stableIdentity>=0 && stableIdentity<=1 && stableIdentity!=validationStableIdentity && api.SetConfigVariable) {
        clear();
        const auto result=api.SetConfigVariable("rtx.vcApi.stableRetainedIdentity",stableIdentity ? "True" : "False");
        log("validation_stable_identity requested="+std::to_string(stableIdentity)+" status="+std::to_string(result));
        if(result==REMIXAPI_ERROR_CODE_SUCCESS)validationStableIdentity=stableIdentity;
      }
      const int directApiRetained=int(worldmesh_ini::readIntW(L"Validation",L"DirectApiRetained",-1,ini.c_str()));
      if(directApiRetained>=0 && directApiRetained<=1 && directApiRetained!=validationDirectApiRetained && api.SetConfigVariable) {
        char version[4]{};uint32_t length=0;
        if(api.GetGameValue("vc.api.directRetainedVersion",version,sizeof(version),&length)==REMIXAPI_ERROR_CODE_SUCCESS &&
            length==2 && version[0]=='1' && version[1]==0) {
          clear();
          const auto result=api.SetConfigVariable("rtx.vcApi.directApiRetained",directApiRetained ? "True" : "False");
          log("validation_direct_api_retained requested="+std::to_string(directApiRetained)+" status="+std::to_string(result));
          if(result==REMIXAPI_ERROR_CODE_SUCCESS)validationDirectApiRetained=directApiRetained;
        }
      }
      const int directRetained=int(worldmesh_ini::readIntW(L"Validation",L"DirectRetained",-1,ini.c_str()));
      if(directRetained>=0 && directRetained<=1 && directRetained!=validationDirectRetained && api.SetConfigVariable) {
        const auto result=api.SetConfigVariable("rtx.vcApi.directRetained",directRetained ? "True" : "False");
        log("validation_direct_retained requested="+std::to_string(directRetained)+" status="+std::to_string(result));
        if(result==REMIXAPI_ERROR_CODE_SUCCESS)validationDirectRetained=directRetained;
      }
      const int gpuTiming=int(worldmesh_ini::readIntW(L"Validation",L"GpuStageTiming",-1,ini.c_str()));
      if(gpuTiming>=0 && gpuTiming<=1 && gpuTiming!=validationGpuTiming && api.SetConfigVariable) {
        const auto result=api.SetConfigVariable("rtx.profile.gpuStages",gpuTiming ? "True" : "False");
        log("validation_gpu_timing requested="+std::to_string(gpuTiming)+" status="+std::to_string(result));
        if(result==REMIXAPI_ERROR_CODE_SUCCESS)validationGpuTiming=gpuTiming;
      }
      const int volumeGroup=int(worldmesh_ini::readIntW(L"Validation",L"VolumeIntegrateWorkgroup8x8",-1,ini.c_str()));
      if(volumeGroup>=0 && volumeGroup<=1 && volumeGroup!=validationVolumeGroup && api.SetConfigVariable) {
        const auto result=api.SetConfigVariable("rtx.volumetrics.integrateWorkgroup8x8",volumeGroup ? "True" : "False");
        log("validation_volume_group requested="+std::to_string(volumeGroup)+" status="+std::to_string(result));
        if(result==REMIXAPI_ERROR_CODE_SUCCESS)validationVolumeGroup=volumeGroup;
      }
      {
        const int requested=int(worldmesh_ini::readIntW(L"Validation",L"AerialVisibilitySlices",-1,ini.c_str()));
        if(requested>=0 && requested<=1 && requested!=validationAerialSlices && api.SetConfigVariable) {
          const auto result=api.SetConfigVariable("rtx.atmosphere.aerialPerspectiveParallelVisibilitySlices",requested ? "True" : "False");
          log("validation_aerial_slices requested="+std::to_string(requested)+" status="+std::to_string(result));
          if(result==REMIXAPI_ERROR_CODE_SUCCESS)validationAerialSlices=requested;
        }
      }
      {
        const int requested=int(worldmesh_ini::readIntW(L"Validation",L"AerialVisibilityCompare",-1,ini.c_str()));
        if(requested>=0 && requested<=1 && requested!=validationAerialCompare && api.SetConfigVariable) {
          const auto result=api.SetConfigVariable("rtx.atmosphere.aerialPerspectiveValidateVisibilitySlices",requested ? "True" : "False");
          log("validation_aerial_compare requested="+std::to_string(requested)+" status="+std::to_string(result));
          if(result==REMIXAPI_ERROR_CODE_SUCCESS)validationAerialCompare=requested;
        }
      }
    }
    if(ready && mode!=0) {
      char rule[32]{};uint32_t actual=0;char* tail=nullptr;
      bool valid=api.GetGameValue("vc.api.legacySurfaceRule",rule,sizeof(rule),&actual)==REMIXAPI_ERROR_CODE_SUCCESS;
      uint64_t nextRule=valid?std::strtoull(rule,&tail,16):0;
      if(!valid || tail==rule || *tail) {clear();ready=false;return;}
      if(ruleFingerprint!=nextRule){clear();ruleFingerprint=nextRule;}
      char zeroVersion[2]{};uint32_t zeroSize=0;
      const bool nextZero=api.GetGameValue("vc.api.zeroLegacyMaterialVersion",zeroVersion,sizeof(zeroVersion),&zeroSize)==REMIXAPI_ERROR_CODE_SUCCESS &&
        zeroSize==2 && zeroVersion[0]=='1' && zeroVersion[1]==0;
      if(nextZero!=zeroMaterialReady){clear();zeroMaterialReady=nextZero;log("zero legacy material support="+std::to_string(nextZero));}
    }
    // Query the CLIENT key only: success requires the complete client/server/
    // runtime V2 chain. Unknown keys may return SUCCESS with actual_size==0.
    bool attributesAvailable=false;
    if(ready && mode!=0 && requestOriginalVertexAttributes){
      char value[2]{};uint32_t actual=0;
      const auto status=api.GetGameValue(vcattributes::ClientCapability,value,sizeof(value),&actual);
      attributesAvailable=vcattributes::AcceptCapability(true,status==REMIXAPI_ERROR_CODE_SUCCESS,actual,value,sizeof(value));
    }
    if(attributeMode.apply(attributesAvailable,[this]{clear();}))
      log("legacyVertexAttributesV2 active="+std::to_string(attributeMode.active)+"; all mesh/capture/retained caches cleared");
    const bool persistent=worldmesh_ini::readIntW(L"WorldMesh",L"RetainedVisibility",0,ini.c_str())==1;
    const bool compact=worldmesh_ini::readIntW(L"WorldMesh",L"CompactRetainedVisibility",1,ini.c_str())==1;
    if(persistent!=requestRetainedVisibility || (persistent && compact!=requestCompactVisibility)) {
      clear();retainedReady=false;retainedFault=false;requestRetainedVisibility=persistent;
    }
    requestCompactVisibility=compact;
    if(ready && mode==3 && !retainedReady && !retainedFault) {
      auto bridge=GetModuleHandleW(L"d3d9.dll");
      auto getter=bridge?reinterpret_cast<PFN_remixapi_GetRetainedInterface>(GetProcAddress(bridge,REMIXAPI_GET_RETAINED_INTERFACE_NAME)):nullptr;
      retainedReady=vcmesh::BindRetained(persistent,api.GetGameValue,getter,retained);
      remixapi_RetainedStatus status{};
      if(retainedReady)retainedReady=retained.GetStatus(&status)==REMIXAPI_ERROR_CODE_SUCCESS;
      if(retainedReady) {
        epoch=std::max(epoch,status.epoch)+1;
        retainedReady=retained.Clear(epoch)==REMIXAPI_ERROR_CODE_SUCCESS &&
          retained.GetStatus(&status)==REMIXAPI_ERROR_CODE_SUCCESS && status.epoch==epoch && !status.lastError;
      }
      retainedFault=!retainedReady;
      if(retainedReady && recoveryFramesLeft<120)recoveryFramesLeft=120;
      catalog.startSession(retainedReady && retained.version==REMIXAPI_RETAINED_VERSION);
      compactVisibility={};
      if(compact && catalog.visibilityEnabled()) {
        auto visibilityGetter=reinterpret_cast<PFN_remixapi_GetRetainedVisibilityInterface>(
            GetProcAddress(bridge,REMIXAPI_GET_RETAINED_VISIBILITY_INTERFACE_NAME));
        compactVisibility=vcmesh::BindCompactVisibility(retained.version,api.GetGameValue,visibilityGetter);
      }
      log("retained_compact requested="+std::to_string(compact)+" active="+std::to_string(compactVisibility.BatchSetVisibility!=nullptr));
      log("retained_visibility requested="+std::to_string(persistent)+" version="+std::to_string(retainedReady?retained.version:0)+
          " active="+std::to_string(catalog.visibilityEnabled()));
      log(retainedReady?"retained API ready; changed records only + one frame commit":"retained API unavailable; original rendering retained");
    }
    if(retainedOpaqueStatics && ready && retainedReady && !opaqueWorldState)openOpaqueWorldState();
  }
  void closeOpaqueWorldState() {
    if(opaqueWorldState)UnmapViewOfFile(const_cast<const LONG*>(opaqueWorldState));
    if(opaqueWorldProcess)CloseHandle(opaqueWorldProcess);
    opaqueWorldState=nullptr;
    opaqueWorldProcess=nullptr;
  }
  void openOpaqueWorldState() {
    char name[96]{};
    uint32_t actual=0;
    constexpr std::string_view prefix="Local\\RTXVC.RetainedWorld.v1.";
    if(api.GetGameValue("vc.api.retainedWorldMapping",name,sizeof(name),&actual)!=REMIXAPI_ERROR_CODE_SUCCESS ||
       actual<=prefix.size()+1 || actual>sizeof(name) || name[actual-1]!=0 ||
       !std::string_view(name,actual-1).starts_with(prefix))return;
    const auto first=name+prefix.size(), last=name+actual-1;
    DWORD pid=0;
    const auto parsed=std::from_chars(first,last,pid);
    if(parsed.ec!=std::errc{} || !pid || parsed.ptr==last || *parsed.ptr!='.' || parsed.ptr+1==last)return;
    HANDLE mapping=OpenFileMappingA(FILE_MAP_READ,FALSE,name);
    if(!mapping)return;
    opaqueWorldState=static_cast<const volatile LONG*>(MapViewOfFile(mapping,FILE_MAP_READ,0,0,sizeof(LONG)));
    CloseHandle(mapping);
    if(opaqueWorldState) {
      opaqueWorldProcess=OpenProcess(SYNCHRONIZE,FALSE,pid);
      if(!opaqueWorldProcess) {closeOpaqueWorldState();return;}
      opaqueWorldInitialState=static_cast<uint32_t>(*opaqueWorldState);
    }
    if(opaqueWorldState && diagnostics)log("retained_opaque_world status=shared");
  }
  bool opaqueWorldReady() {
    if(!ready || !retainedReady || !catalog.visibilityEnabled() || !compactVisibility.BatchSetVisibility ||
       !opaqueWorldState)return false;
    if(WaitForSingleObject(opaqueWorldProcess,0)!=WAIT_TIMEOUT) {closeOpaqueWorldState();return false;}
    // The Runtime publishes a single aligned 32-bit word. Its timestamp uses
    // the same system clock on both sides of the Bridge.
    const uint32_t state=static_cast<uint32_t>(*opaqueWorldState);
    if(state==opaqueWorldInitialState)return false;
    constexpr uint32_t clockMask=(1u<<30)-1;
    const uint32_t age=(GetTickCount()-(state>>2))&clockMask;
    if(age>500)return false;
    if(state&2u) {
      remixapi_RetainedStatus status{};
      if(retained.GetStatus(&status)!=REMIXAPI_ERROR_CODE_SUCCESS || status.epoch!=epoch || status.lastError) {
        ++failures;
        retained.Clear(++epoch);
        catalog.clear();
        retainedReady=false;
        retainedFault=true;
        log("retained_opaque_world submit fault; original rendering restored");
      }
      return false;
    }
    return (state&1u)!=0;
  }
  void begin() {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if(!pendingOrderedIds.empty())flushOrderedLocked();
    sceneThread=GetCurrentThreadId();
    sceneScan=uint64_t(CTimer::m_FrameCounter)+1;
    ++frame; retirePreviousFrame();builtThisFrame = 0; prewarmedThisFrame=0; directAttemptsThisFrame=0; cacheReattachesThisFrame=0; cameraSubmitted=false; poll();
    {
      const bool cutNow = *reinterpret_cast<const unsigned char*>(0xA10B63) != 0;
      const int areaNow = *reinterpret_cast<const int*>(0x978810);
      if (!cutsceneStateKnown) {
        cutsceneStateKnown = true;
        lastCutsceneState = cutNow;
        lastAreaState = areaNow;
        if (recoveryFramesLeft < 120) recoveryFramesLeft = 120;
      } else if (cutNow != lastCutsceneState || areaNow != lastAreaState) {
        lastCutsceneState = cutNow;
        lastAreaState = areaNow;
        if (recoveryFramesLeft < 90) recoveryFramesLeft = 90;
      }
      if (recoveryFramesLeft > 0 && ready && (mode != 3 || retainedReady)) --recoveryFramesLeft;
    }
    for(auto& done:capture.PollCompleted()) {
      auto it=entries.find(reinterpret_cast<GeometryVC*>(done.geometry));
      if(it==entries.end() || it->second.captureGeneration!=done.generation)continue;
      auto& e=it->second;e.capturing=false;
      if(done.success){
        const size_t payload=vcretry::CapturedBytes(done.draws);
        if(!vcretry::CanAdmit(readyCaptureBytes,payload,32*1024*1024)){e.retry=frame+30;e.failure=vcgroup::Failure::ReadyBudget;continue;}
        std::vector<vcgroup::Plan> plan;
        if(!vcgroup::PlanObserved(done.draws,plan,orderedAlpha,mode==3 && retainedReady && retained.DrawOrdered)) {
          ++captureFailed;e.retry=UINT64_MAX;e.failure=vcgroup::Failure::NormalizedState;continue;
        }
        if(!groupPolicy.accepts(plan.size())) {
          ++captureFailed;e.retry=UINT64_MAX;e.failure=vcgroup::Failure::SplitDisabled;
          if(captureFailed<50)log("capture fallback model="+std::to_string(e.model)+": mixed opaque states; SplitOpaqueStates=0");
          continue;
        }
        e.plannedGroups=plan.size();e.failure=vcgroup::Failure::None;
        e.capturedBytes=payload;readyCaptureBytes+=payload;e.captured=std::move(done.draws);e.capturedAt=frame;++captureSuccess;
      }
      else {
        ++captureFailed;
        // Retry delayed IO; structural/state mismatches stay on the original path
        // until the geometry is released, unlocked, or the mode is reset.
        e.retry=done.error.find("timeout")!=std::string::npos?frame+300:UINT64_MAX;
        e.failure=vcgroup::Classify(done.error);
        if(captureFailed<50)log("capture fallback model="+std::to_string(e.model)+": "+done.error);
      }
    }
    if (skinHookActive) pruneSkins();
    catalog.begin();
    inScene=installed && mode!=0 && (!retainedOpaqueStatics || opaqueWorldReady());
    if(retainedOpaqueStatics && diagnostics && opaqueWorldRunning!=inScene)
      log("retained_opaque_world active="+std::to_string(inScene)+" frame="+std::to_string(frame));
    opaqueWorldRunning=retainedOpaqueStatics && inScene;
    nativeSkinFrame=installed && usesPairedSkin() && ready && pairedSkinSupported && skinHookActive;
    try {prepareDirectAssets();}catch(...){++failures;}
    if(inScene && mode>=2 && ready && explicitCamera)submitCamera();
    if(measurements.is_open()){
      LARGE_INTEGER now;QueryPerformanceCounter(&now);
      DWORD foregroundPid=0;GetWindowThreadProcessId(GetForegroundWindow(),&foregroundPid);
      if(foregroundPid!=lastForegroundPid) {
        lastForegroundPid=foregroundPid;wchar_t path[MAX_PATH]{};DWORD length=MAX_PATH;
        HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,foregroundPid);
        if(process){QueryFullProcessImageNameW(process,0,path,&length);CloseHandle(process);}
        const auto filename=std::filesystem::path(path).filename().u8string();
        LASTINPUTINFO input{sizeof(input)};GetLastInputInfo(&input);
        log("measurement foreground pid="+std::to_string(foregroundPid)+" image="+
            std::string(filename.begin(),filename.end())+" input_age_ms="+std::to_string(GetTickCount()-input.dwTime));
      }
      if(lastSample.QuadPart)measurements<<frame<<','<<mode<<','<<double(now.QuadPart-lastSample.QuadPart)*1000.0/double(frequency.QuadPart)<<','<<drawn<<','<<creates<<','<<destroys<<','<<bytes<<','<<retainedUpserts<<','<<retainedRemoves<<','<<retainedCommits<<','<<failures<<','<<captureSuccess<<','<<captureFailed<<','<<(foregroundPid==GetCurrentProcessId())<<','<<(CTimer::m_UserPause || CTimer::m_CodePause)<<','<<now.QuadPart<<','<<orderedAlphaDraws<<','<<zeroMaterialSurfaces<<','<<retainedReused<<','<<retainedRebuilt<<','<<assetCacheHits<<','<<assetCache.bytes()<<','<<foregroundPid<<','<<entityTicks<<','<<apiTicks<<','<<nativeTicks<<','<<commitTicks<<'\n';
      lastSample=now;if(frame%120==0)measurements.flush();
    }
    if (mode != 0 && frame % 120 == 0) {
      materialPool.prune();
      for (auto it = entries.begin(); it != entries.end();) {
        if (frame - it->second.seen > 600) { release(it->second); it = entries.erase(it); }
        else {
          auto& e=it->second;
          if(!e.captured.empty() && !e.lastBuild && frame-e.capturedAt>=vcretry::CaptureLifetime) {
            dropCaptured(e);e.retry=std::max(e.retry,frame+300);
          }
          ++it;
        }
      }
      if(diagnostics || measureRun>0 || cpuProfile) {
      std::string line = "frame=" + std::to_string(frame) + " cached=" + std::to_string(entries.size()) +
        " vegetation_atomic="+std::to_string(vegetationAtomic)+" vegetation_retained="+std::to_string(vegetationSubmitted)+
        " bytes=" + std::to_string(bytes) + " api_draws=" + std::to_string(drawn) +
        " fallback=" + std::to_string(fallback) + " creates=" + std::to_string(creates) +
        " destroys=" + std::to_string(destroys) + " errors=" + std::to_string(failures)+
        " retained_live="+std::to_string(catalog.size())+" upserts="+std::to_string(retainedUpserts)+
        " captures="+std::to_string(captureSuccess)+" capture_failed="+std::to_string(captureFailed)+" capture_bytes="+std::to_string(readyCaptureBytes)+" invalidations="+std::to_string(captureInvalidations)+" removes="+std::to_string(retainedRemoves)+" commits="+std::to_string(retainedCommits)+
        " retained_reused="+std::to_string(retainedReused)+" retained_rebuilt="+std::to_string(retainedRebuilt)+
        " asset_cache_hits="+std::to_string(assetCacheHits)+" asset_cache_bytes="+std::to_string(assetCache.bytes())+" ordered_alpha_draws="+std::to_string(orderedAlphaDraws)+" zero_material_surfaces="+std::to_string(zeroMaterialSurfaces);
      if(orderedBuildingOwnership)
        log("ordered_building candidates="+std::to_string(orderedCandidates)+" proof_rejected="+std::to_string(orderedProofRejected)+
            " pass_rejected="+std::to_string(orderedPassRejected)+" handled="+std::to_string(orderedTaken)+
            " groups="+std::to_string(orderedGroupsTaken)+" multigroup="+std::to_string(orderedMulti)+
            " mixed="+std::to_string(orderedMixed)+" native_after_error="+std::to_string(orderedNativeFallback)+
            " stock_handled="+std::to_string(orderedTaken-silentHandled)+" silent_calls="+std::to_string(silentCalls)+
            " silent_handled="+std::to_string(silentHandled)+" silent_native="+std::to_string(silentNative)+
            " late_ordered="+std::to_string(orderedAlphaDraws-orderedTaken));
      for (size_t i = 0; i < reasons.size(); ++i) line += " r" + std::to_string(i) + "=" + std::to_string(reasons[i]);
      log(line);
      if(catalog.visibilityEnabled()) {
        const auto& v=catalog.visibilityStats();
        log("retained_visibility frame="+std::to_string(frame)+" hide="+std::to_string(v.hide)+" show="+std::to_string(v.show)+
            " reuse="+std::to_string(v.reuse)+" prune="+std::to_string(v.prune)+" evict="+std::to_string(v.evict));
        if(compactVisibility.BatchSetVisibility)log("retained_compact frame="+std::to_string(frame)+
            " hide_ids="+std::to_string(v.compactHides)+" show_ids="+std::to_string(v.compactShows)+
            " calls="+std::to_string(v.compactCalls));
      }
      const auto& changes=catalog.changes();
      log("retained_updates frame_batch="+std::to_string(frameUpserts)+" ordered_batch="+std::to_string(retainedUpserts-frameUpserts)+
          " touch_missing="+std::to_string(changes.missing)+" touch_transform="+std::to_string(changes.transform)+
          " touch_category="+std::to_string(changes.category)+" touch_wet="+std::to_string(changes.wet));
      log("api_materials shared="+std::to_string(sharedMaterials)+" pool="+std::to_string(materialPool.size())+
        " creates="+std::to_string(materialCreates)+" reuses="+std::to_string(materialReuses)+
        " destroys="+std::to_string(materialDestroys));
      if(cpuProfile) {
        log("api_cpu entity_ticks="+std::to_string(entityTicks)+" api_ticks="+std::to_string(apiTicks)+
            " native_ticks="+std::to_string(nativeTicks)+" commit_ticks="+std::to_string(commitTicks)+
            " ticks_hz="+std::to_string(frequency.QuadPart)+" missing="+std::to_string(changes.missing)+
            " transform="+std::to_string(changes.transform)+" category="+std::to_string(changes.category)+
            " wet="+std::to_string(changes.wet));
      }
      log("direct_assets enabled="+std::to_string(directAssets)+" builds="+std::to_string(directBuilds)+
          " draws="+std::to_string(directDraws)+" early_installed="+std::to_string(earlyInstalled)+
          " early_attempts="+std::to_string(earlyAttempts)+" early_handled="+std::to_string(earlyHandled)+
          " early_ticks="+std::to_string(earlyTicks)+" early_direct_builds="+std::to_string(earlyDirectBuilds)+
          " early_prewarm_uses="+std::to_string(earlyPrewarmUses)+" direct_blend_rejected="+std::to_string(directBlendRejected)+
          " deferred_invalidations="+std::to_string(deferredInvalidations)+
          " deferred_retirements="+std::to_string(deferredRetirements)+" pending_retirements="+std::to_string(pendingRetirements));
      log("direct_start first_visible="+std::to_string(directFirstVisible)+" prewarm="+std::to_string(directPrewarm)+
          " stream_hook="+std::to_string(preparationInstalled)+" queued="+std::to_string(directQueued)+
          " pending="+std::to_string(preparation.size())+" queue_full="+std::to_string(directQueueFull)+
          " cancelled="+std::to_string(directQueueCancelled)+" seed_pending="+std::to_string(seedPending)+
          " visible_attempts="+std::to_string(directVisibleAttempts)+" visible_builds="+std::to_string(directVisibleBuilds)+
          " prewarm_attempts="+std::to_string(directPrewarmAttempts)+" prewarm_builds="+std::to_string(directPrewarmBuilds)+
          " prewarm_first_uses="+std::to_string(directPrewarmHits)+" budget_overrides="+std::to_string(directBudgetOverrides)+
          " prewarm_bytes="+std::to_string(directPrewarmBytes)+" prewarm_texture_invalidations="+std::to_string(directPrewarmTextureInvalidations)+
          " budget_deferrals="+std::to_string(directBudgetDeferrals)+" visible_ticks="+std::to_string(directVisibleTicks)+
          " prewarm_ticks="+std::to_string(directPrewarmTicks)+" native_atomic_callbacks="+std::to_string(nativeAtomicCalls));
      for(size_t i=1;i<directFallbacks.size();++i)if(directFallbacks[i])
        log("direct_fallback reason="+std::to_string(i)+" count="+std::to_string(directFallbacks[i]));
      reportEarlyAdmission();
      log("api_camera explicit="+std::to_string(explicitCamera)+" submitted="+std::to_string(cameraSubmissions)+
          " failures="+std::to_string(cameraFailures));
      log("api_entities buildings="+std::to_string(handledEntityTypes[ENTITY_TYPE_BUILDING])+
          " objects="+std::to_string(handledEntityTypes[ENTITY_TYPE_OBJECT])+
          " dummies="+std::to_string(handledEntityTypes[ENTITY_TYPE_DUMMY]));
      if(diagnostics)groupedFallbacks.report([this](int model,vcgroup::Failure failure,uint64_t hits){
        log("grouped fallback model="+std::to_string(model)+" reason="+vcgroup::Name(failure)+" hits="+std::to_string(hits));
      });
      }
    }
  }
  void end() {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if(!pendingOrderedIds.empty())flushOrderedLocked();
    if(sectorDiagnostics)sectorReport();
    const bool allowSector=inScene && *(const int*)0x978810==0 &&
        sceneScan==uint64_t(CTimer::m_FrameCounter)+1 && (!explicitCamera || cameraSubmitted);
    endedScan=sceneScan;
    inScene=false;
    nativeSkinFrame=false;
    endPairedSkinScope();
    if(mode!=3 || !ready || !retainedReady || (retainedOpaqueStatics && catalog.size()==0))return;
    CpuTimer timer(cpuProfile?&commitTicks:nullptr);
    try {
      auto delta=catalog.prepare(compactVisibility.BatchSetVisibility!=nullptr,allowSector?sceneScan:0,sectorDiagnostics);
      if(!delta.submit(epoch,retained,compactVisibility))throw std::runtime_error("retained submission rejected");
      const auto previousKept=sectorDiagnostics?catalog.visibilityStats().sectorKept:0;
      catalog.acknowledge();frameUpserts+=delta.upserts.size();retainedUpserts+=delta.upserts.size();retainedRemoves+=delta.removals.size();++retainedCommits;
      if(sectorDiagnostics) {
        sectorKeptWindow+=catalog.visibilityStats().sectorKept-previousKept;
      }
      if(frame%120==0) {
        remixapi_RetainedStatus status{};
        const auto result=retained.GetStatus(&status);
        if(result!=REMIXAPI_ERROR_CODE_SUCCESS || status.lastError || status.epoch!=epoch) {
          log("retained status failed: result="+std::to_string(result)+" error="+std::to_string(status.lastError)+
              " expected_epoch="+std::to_string(epoch)+" runtime_epoch="+std::to_string(status.epoch)+
              " frame="+std::to_string(frame)+" runtime_commits="+std::to_string(status.commitCount));
          throw std::runtime_error("retained runtime status failed");
        }
        if(diagnostics)log("retained runtime count="+std::to_string(status.instanceCount)+" commits="+std::to_string(status.commitCount)+" submitted="+std::to_string(status.submittedCount));
      }
    } catch(...) {
      ++failures;retained.Clear(++epoch);catalog.clear();retainedReady=false;retainedFault=true;
      log("retained submission failed; original rendering restored on following frame; toggle Mode to retry");
    }
  }
  static uint32_t color(RwRGBA c) { return vcmesh::PackRGBA(c.red,c.green,c.blue,c.alpha); }
  static uint8_t wrapMode(uint32_t mode) {
    switch(mode) {case rwTEXTUREADDRESSCLAMP:return 0;case rwTEXTUREADDRESSMIRROR:return 2;case rwTEXTUREADDRESSBORDER:return 3;default:return 1;}
  }
  bool supportedMaterial(RpMaterial* m,bool modulate) {
    if(!readable(m,sizeof(RpMaterial)) || m->pipeline || m->color.alpha!=255)return false;
    (void)modulate;
    if(!m->texture)return true;
    if(!readable(m->texture,sizeof(RwTexture)) || !readable(m->texture->raster,sizeof(RwRaster)))return false;
    int offset=*reinterpret_cast<int*>(0xA0D8B0);
    if(offset<int(sizeof(RwRaster)) || offset>4096)return false;
    auto ext=reinterpret_cast<unsigned char*>(m->texture->raster)+offset;
    return readable(ext,10) && *reinterpret_cast<IUnknown**>(ext);
  }
  vcretry::Result resolveMaterial(RpMaterial* m,uint32_t slot,uint64_t expectedTexture,PreparedMaterial& out) {
    using F=vcretry::Failure;
    if(!readable(m,sizeof(RpMaterial)))return {F::MaterialUnreadable,slot};
    if(m->color.alpha!=255 || m->pipeline)return {F::MaterialUnsupported,slot};
    out.slot=slot;
    // Re-resolve the current COM resource and hash on EVERY retry, even when
    // texture/raster pointers match. Never publish an old captured identity
    // against different texture contents. No API resources exist at this stage.
    if(!m->texture)return expectedTexture?vcretry::Result{F::TextureBinding,slot,0,expectedTexture}:vcretry::Result{};
    auto texture=m->texture;
    if(!readable(texture,sizeof(RwTexture)) || !readable(texture->raster,sizeof(RwRaster)))return {F::TextureUnreadable,slot};
    const int offset=*reinterpret_cast<int*>(0xA0D8B0);
    if(offset<int(sizeof(RwRaster)) || offset>4096)return {F::RasterExtension,slot};
    auto ext=reinterpret_cast<unsigned char*>(texture->raster)+offset;
    if(!readable(ext,10))return {F::RasterExtension,slot};
    auto tex8=*reinterpret_cast<IUnknown**>(ext);
    if(!tex8)return {F::TextureObject,slot};
    IDirect3DTexture9* tex9=nullptr;
    const auto query=tex8->QueryInterface(__uuidof(IDirect3DTexture9),reinterpret_cast<void**>(&tex9));
    if(FAILED(query) || !tex9){if(tex9)tex9->Release();return {F::TextureInterface,slot,int64_t(query)};}
    uint64_t hash=0;const auto status=api.dxvk_GetTextureHash(tex9,&hash);tex9->Release();
    if(status!=REMIXAPI_ERROR_CODE_SUCCESS || !hash)return {F::TextureHash,slot,int64_t(status),expectedTexture,hash};
    if(hash!=expectedTexture)return {F::TextureChanged,slot,int64_t(status),expectedTexture,hash};
    wchar_t path[40]{};swprintf_s(path,L"game:0x%016llx",hash);out.texturePath=path;
    out.addressing=texture->filterAddressing;out.textured=true;return {};
  }
  vcretry::Result createMaterial(const PreparedMaterial& prepared,MeshGroup& group,remixapi_MaterialHandle& out) {
    remixapi_MaterialInfoOpaqueEXT opaque{};
    opaque.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
    opaque.albedoConstant=remixapi_Float3D{1,1,1};
    opaque.opacityConstant=1.f;opaque.roughnessConstant=0.7f;opaque.alphaTestType=7;
    opaque.useDrawCallAlphaState=true;opaque.enableDlssControlMask=true;
    remixapi_MaterialInfo info{};info.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;info.pNext=&opaque;
    info.hash=0x5643574d00000000ull + ++generation;
    info.albedoTexture=prepared.texturePath.empty()?nullptr:prepared.texturePath.c_str();
    if(prepared.textured) {
      info.filterMode=1;info.wrapModeU=wrapMode((prepared.addressing>>8)&15);
      info.wrapModeV=wrapMode((prepared.addressing>>12)&15);
    }
    remixapi_ErrorCode status=REMIXAPI_ERROR_CODE_SUCCESS;
    auto create=[&](remixapi_MaterialHandle& handle){
      ++materialCreates;status=api.CreateMaterial(&info,&handle);
      return status==REMIXAPI_ERROR_CODE_SUCCESS && handle;
    };
    auto destroy=[this](remixapi_MaterialHandle handle){api.DestroyMaterial(handle);++materialDestroys;};
    bool reused=false;
    const MaterialKey key{prepared.texturePath,info.wrapModeU,info.wrapModeV,prepared.textured};
    auto material=sharedMaterials?materialPool.acquire(key,create,destroy,reused):MaterialPool::create(create,destroy);
    if(!material)return {vcretry::Failure::CreateMaterial,prepared.slot,int64_t(status)};
    out=material->handle;
    group.materials.push_back(std::move(material));
    if(reused)++materialReuses;
    return {};
  }
  bool startCapture(GeometryVC* g,Entry& e,uint32_t preCull) {
    auto atomic=activeEntity?reinterpret_cast<RpAtomic*>(activeEntity->m_pRwObject):nullptr;
    auto resource=atomic && atomic->repEntry?atomic->repEntry:g->entry;
    if(!captureReady || e.capturing || !e.captured.empty() || !readable(resource,sizeof(RwResEntry)))return false;
    auto header=reinterpret_cast<RxD3D8ResEntryHeader*>(resource+1);
    if(!readable(header,sizeof(*header)) || !header->numMeshes || header->numMeshes>64)return false;
    const size_t size=sizeof(*header)+sizeof(RxD3D8InstanceData)*header->numMeshes;
    if(resource->size<int(size) || !readable(header,size) || !readable(g->materials.materials,g->materials.numMaterials*sizeof(void*)))return false;
    auto data=reinterpret_cast<RxD3D8InstanceData*>(header+1);
    std::vector<vclegacy::ResourceMesh> resources;
    std::vector<MaterialStamp> stamps;
    for(unsigned i=0;i<header->numMeshes;++i) {
      auto& d=data[i];int slot=-1;
      for(int j=0;j<g->materials.numMaterials;++j)if(g->materials.materials[j]==d.material){slot=j;break;}
      if(slot<0 || !supportedMaterial(d.material,(g->flags&rpGEOMETRYMODULATEMATERIALCOLOR)!=0))return false;
      auto mat=d.material;
      if(std::none_of(stamps.begin(),stamps.end(),[slot](const MaterialStamp& stamp){return stamp.slot==uint32_t(slot);}))
        stamps.push_back({mat,mat->texture,mat->texture?mat->texture->raster:nullptr,color(mat->color),uint32_t(slot),mat->texture?mat->texture->filterAddressing:0});
      resources.push_back({uint32_t(uintptr_t(d.vertexBuffer)),uint32_t(uintptr_t(d.indexBuffer)),int32_t(d.baseIndex),uint32_t(d.stride),d.vertexShader,uint32_t(d.numVertices),uint32_t(d.numIndices),d.primType,uint32_t(slot)});
    }
    const auto nextGeneration=++captureSerial;
    if(!capture.BeginAtomic(reinterpret_cast<uintptr_t>(g),nextGeneration,resources,attributeMode.active))return false;
    if(e.captureGeneration)capture.Invalidate(e.geometry,e.captureGeneration);
    e.geometry=reinterpret_cast<uintptr_t>(g);e.captureGeneration=nextGeneration;
    e.stamps=std::move(stamps);e.model=activeEntity?activeEntity->m_nModelIndex:-1;
    e.capturing=true;e.preCull=preCull;e.morph=g->morph;e.materialArray=g->materials.materials;e.materialCount=g->materials.numMaterials;
    e.vertices=g->morph->verts;e.count=g->verticesCount;captureStarted=true;++builtThisFrame;return true;
  }
  vcretry::Result build(GeometryVC* g,Entry& e) {
    using F=vcretry::Failure;
    ++builtThisFrame;
    if(attributeMode.active && requestProtocolProbe && protocolProbe.state==vcattributes::ProtocolProbe::State::Failed)return {F::ProtocolProbe};
    if(!e.groups.empty() || e.captured.empty())return {F::EntryState};
    if(!readable(g->materials.materials,size_t(g->materials.numMaterials)*sizeof(void*)))return {F::MaterialArray};
    std::vector<vcgroup::Plan> plans;
    if(!vcgroup::PlanObserved(e.captured,plans,orderedAlpha,mode==3 && retainedReady && retained.DrawOrdered))return {F::OpaquePlan};
    if(!groupPolicy.accepts(plans.size()))return {F::SplitDisabled};
    for(size_t i=0;i<plans.size();++i) {
      const auto identity=vcretry::CheckLegacyGroup(e.captured,plans[i].first,plans[i].count,uint32_t(i),zeroMaterialReady);
      if(!identity)return identity;
    }
    constexpr size_t atomicBudget=8*1024*1024;
    size_t payload=0;
    for(const auto& src:e.captured) {
      if(!vcattributes::CaptureCompatible(attributeMode.active,src.originalVertexAttributes))return {F::EntryState};
      if(src.materialSlot>=uint32_t(g->materials.numMaterials))return {F::MaterialSlot,src.materialSlot};
      const auto sizeFailure=vcretry::AddSurfaceBytes(src.vertices.size(),src.indices.size(),sizeof(remixapi_HardcodedVertex),atomicBudget,payload);
      if(sizeFailure!=F::None)return {sizeFailure,src.materialSlot};
    }
    if(!vcretry::CanAdmit(bytes,payload,memoryBudget))return {F::GlobalBudget};
    std::vector<PreparedMaterial> prepared;
    auto result=vcretry::PreflightAll(e.captured,prepared,[&](const vclegacy::DrawCapture& src,PreparedMaterial& dst){
      return resolveMaterial(g->materials.materials[src.materialSlot],src.materialSlot,src.textureHash,dst);
    });
    if(!result)return result;
    vcasset::Key key{};
    if(assetCacheEnabled){
      key=vcasset::Fingerprint(ruleFingerprint,e.model,attributeMode.active,zeroMaterialReady,e.captured,prepared);size_t cachedBytes=0;
      if(assetCache.take(key,e.groups,cachedBytes)){
        e.assetKey=key;e.assetKeyValid=true;e.bytes=cachedBytes;bytes+=cachedBytes;
        e.refreshGroupOrder();dropCaptured(e);e.buildAttempts=0;e.lastBuild={};++assetCacheHits;return {};
      }
      assetCache.trim(memoryBudget-bytes-payload,[this](MeshGroup& group){releaseGroup(group);});
    }
    uint32_t nextGroup=0;
    const bool built=vcgroup::BuildAll(plans,e.groups,[&](const vcgroup::Plan& plan,MeshGroup& group){
      const uint32_t groupIndex=nextGroup++;
      group.blend=plan.blend;group.cullMode=plan.cull;
      group.materials.reserve(plan.count);
      std::vector<std::vector<remixapi_HardcodedVertex>> vertices(plan.count);
      std::vector<std::vector<uint32_t>> indices(plan.count);
      std::vector<remixapi_MeshInfoSurfaceTriangles> surfaces(plan.count);
      std::vector<remixapi_LegacySurfaceIdentity> identities(plan.count);
      std::vector<remixapi_LegacySurfaceIdentityV2> identitiesV2(attributeMode.active?plan.count:0);
      for(size_t local=0;local<plan.count;++local) {
        const auto& src=e.captured[plan.first+local];auto& dst=vertices[local];
        dst.resize(src.vertices.size());indices[local]=src.indices;
        if(plan.cull==D3DCULL_CW)for(size_t k=0;k<indices[local].size();k+=3)std::swap(indices[local][k+1],indices[local][k+2]);
        for(size_t v=0;v<dst.size();++v) {
          memcpy(dst[v].position,src.vertices[v].position,12);memcpy(dst[v].normal,src.vertices[v].normal,12);
          memcpy(dst[v].texcoord,src.vertices[v].uv,8);dst[v].color=src.vertices[v].color;
        }
        auto& surface=surfaces[local];surface.vertices_values=dst.data();surface.vertices_count=dst.size();
        surface.indices_values=indices[local].data();surface.indices_count=indices[local].size();
        result=createMaterial(prepared[plan.first+local],group,surface.material);
        if(!result){result.group=groupIndex;return false;}
        identities[local]={src.legacyDrawHash,src.legacyGeometryHash,src.legacyDrawHash^src.legacyGeometryHash,ruleFingerprint};
        if(attributeMode.active)identitiesV2[local]=vcattributes::MakeIdentity(identities[local],src.sourceFvf);
      }
      remixapi_MeshInfoLegacySurfaceEXT legacy{};legacy.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO_LEGACY_SURFACE_EXT;
      legacy.surfaces_count=uint32_t(identities.size());legacy.surfaces_values=identities.data();
      remixapi_MeshInfoLegacySurfaceV2EXT legacyV2{};legacyV2.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO_LEGACY_SURFACE_V2_EXT;
      legacyV2.surfaces_count=uint32_t(identitiesV2.size());legacyV2.surfaces_values=identitiesV2.data();
      remixapi_MeshInfo mesh{};mesh.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO;mesh.pNext=&legacy;
      if(attributeMode.active)mesh.pNext=&legacyV2; // Exactly one extension, no V1+V2 chain.
      mesh.hash=0x5643574d00000000ull + ++generation;mesh.surfaces_values=surfaces.data();mesh.surfaces_count=surfaces.size();
      const bool probeThisCall=attributeMode.active && requestProtocolProbe && protocolProbe.state==vcattributes::ProtocolProbe::State::NotRun;
      const auto status=attributeMode.active && requestProtocolProbe
        ? protocolProbe.Create(true,api,mesh,identitiesV2,&group.mesh) : api.CreateMesh(&mesh,&group.mesh);
      if(group.mesh)++creates;
      if(probeThisCall){
        const auto& r=protocolProbe.report;const bool passed=protocolProbe.state==vcattributes::ProtocolProbe::State::Passed;
        if(!passed)++failures;
        std::string evidence="v2_protocol_probe result="+std::string(passed?"passed":"failed")+
          " model="+std::to_string(e.model)+" group="+std::to_string(groupIndex)+
          " reason="+vcattributes::ProtocolProbe::Name(r.failure)+
          " bad_attempted="+std::to_string(r.badAttempted)+" bad_status="+std::to_string(r.badStatus)+
          " bad_handle="+std::to_string(r.badHandle)+" cleanup_attempted="+std::to_string(r.cleanupAttempted)+
          " cleanup_status="+std::to_string(r.cleanupStatus);
        for(size_t q=0;q<r.queries.size();++q){const auto& query=r.queries[q];const auto tag=" q"+std::to_string(q);
          evidence+=tag+"_attempted="+std::to_string(query.attempted)+tag+"_status="+std::to_string(query.status)+
            tag+"_size="+std::to_string(query.actual)+tag+"_canary="+std::to_string(query.canary)+tag+"_content="+std::to_string(query.content);
        }
        log(evidence+" real_attempted="+std::to_string(r.realAttempted)+" real_status="+std::to_string(r.realStatus)+
          " real_handle="+std::to_string(r.realHandle)+" failure_latched="+std::to_string(!passed));
      }
      if(status!=REMIXAPI_ERROR_CODE_SUCCESS || !group.mesh){result={probeThisCall?F::ProtocolProbe:F::CreateMesh,UINT32_MAX,int64_t(status)};result.group=groupIndex;return false;}
      static const bool profileGeometry=[](){char value[2]{};return GetEnvironmentVariableA("RTX_VC_API_GEOMETRY_PROFILE",value,2)==1 && value[0]=='1';}();
      if(profileGeometry)for(size_t local=0;local<plan.count;++local){
        const auto& src=e.captured[plan.first+local];
        log("geometry_profile model="+std::to_string(e.model)+" generation="+std::to_string(e.captureGeneration)+
          " handle="+std::to_string(reinterpret_cast<uintptr_t>(group.mesh))+" group="+std::to_string(groupIndex)+
          " surface="+std::to_string(local)+" fvf="+std::to_string(src.sourceFvf)+
          " attributesV2="+std::to_string(src.originalVertexAttributes)+
          " normalAbsent="+std::to_string(src.originalVertexAttributes && !(src.sourceFvf&vcattributes::FvfNormal))+
          " sourceVertexRange="+std::to_string(src.sourceVertexRange)+" vertices="+std::to_string(src.vertices.size())+
          " indices="+std::to_string(src.indices.size())+" registered=1");
      }
      return true;
    },[&](MeshGroup& group){releaseGroup(group);});
    if(!built)return result?vcretry::Result{F::Exception}:result;
    e.refreshGroupOrder();
    // Publishing is finished; no throwing operation between ownership and accounting.
    for(const auto& src:e.captured)if(src.legacyDrawHash==src.legacyGeometryHash)++zeroMaterialSurfaces;
    e.assetKey=key;e.assetKeyValid=assetCacheEnabled;
    e.bytes=payload;bytes+=payload;dropCaptured(e);e.buildAttempts=0;e.lastBuild={};
    return {};
  }
  bool nativePipelineSupported() {
    if(nativeCodeFrame!=frame) {
      nativeCodeFrame=frame;
      const unsigned char dispatch[]={0x56,0x8b,0x74,0x24,0x08,0x8b,0x46,0x6c,0x85,0xc0,0x75,0x0f};
      const unsigned char instance[]={0x83,0xec,0x0c,0x33,0xc0,0x53,0x8b,0x5c,0x24,0x20,0x55,0x56,0x66,0x8b,0x43,0x04};
      const unsigned char vertex[]={0x83,0xec,0x24,0x8b,0x44,0x24,0x28,0x53,0x33,0xc9,0x55,0x8b,0x58,0x18,0x89,0x4c};
      nativeCodeValid=(skinHookActive?vcatomicdispatch::Intact():!memcmp(reinterpret_cast<const void*>(0x6405a0),dispatch,sizeof(dispatch))) &&
        !memcmp(reinterpret_cast<const void*>(0x678830),instance,sizeof(instance)) &&
        !memcmp(reinterpret_cast<const void*>(0x67bae0),vertex,sizeof(vertex));
    }
    return nativeCodeValid && nativePipeline.accepts(frame,reinterpret_cast<uintptr_t>(defaultCallback),
      vcdirect::PipelineAddresses{},[](const void* pointer,size_t size){return readable(pointer,size);});
  }
  #include "skin_host.inc"
  #include "direct_builder.inc"
  #include "direct_start.inc"
  bool canSubmitEarly(const Entry* entry) const {
    if(entry) {
      if(entry->retiring || entry->capturing)return false;
      if(!entry->groups.empty())return !entry->needsOrder;
      if(!entry->captured.empty() || frame<entry->retry ||
          (frame<entry->directRetry && !entry->directPrewarmFailed))return false;
    }
    return directAssets && directFirstVisible && mode==3 && retainedReady;
  }
  enum class DrawSite { Atomic, EarlyOpaque, StockOrderedBuilding };
  static bool directGeometryChanged(const Entry& e,const GeometryVC* g) {
    return e.direct && (e.directMesh!=g->mesh || !g->mesh || e.directMeshSerial!=g->mesh->serialNum ||
        e.directFlags!=g->flags || e.directTriangles!=g->triangles || e.directColors!=g->colors ||
        e.directUv!=g->uv[0] || g->locked);
  }
  static bool capturedGeometryChanged(const Entry& e,const GeometryVC* g,uint32_t cull) {
    return e.captureGeneration && ((e.direct?!vcdirect::SameWinding(e.preCull,cull):e.preCull!=cull) ||
        e.morph!=g->morph || e.vertices!=g->morph->verts || e.count!=g->verticesCount ||
        e.materialArray!=g->materials.materials || e.materialCount!=g->materials.numMaterials);
  }
  static bool materialChanged(const MaterialStamp& s,const GeometryVC* g) {
    return s.slot>=uint32_t(g->materials.numMaterials) || g->materials.materials[s.slot]!=s.material ||
        s.material->pipeline || s.material->texture!=s.texture || color(s.material->color)!=s.rgba ||
        (s.texture && (s.texture->raster!=s.raster || s.texture->filterAddressing!=s.addressing));
  }
  bool draw(CEntity* entity,DrawSite site=DrawSite::Atomic,bool* orderedAttempt=nullptr,Entry* knownEntry=nullptr) {
    const bool early=site!=DrawSite::Atomic;
    const bool stockOrdered=site==DrawSite::StockOrderedBuilding;
    const bool vegetation=vegetationRetained && vegetation_ipl::owns_sm_model(entity->m_nModelIndex);
    if(vegetation && early)return false;
    if(vegetation)++vegetationAtomic;
    if (!inScene || (entity->m_nType != ENTITY_TYPE_BUILDING &&
        entity->m_nType != ENTITY_TYPE_OBJECT && entity->m_nType != ENTITY_TYPE_DUMMY)) return false;
    if(retainedOpaqueStatics && (stockOrdered || entity->m_nType!=ENTITY_TYPE_BUILDING))return false;
    if (entity->m_nModelIndex < modelMin || entity->m_nModelIndex > modelMax) return false;
    auto object=entity->m_pRwObject;
    if (!object || RwObjectGetType(object)!=rpATOMIC) { ++reasons[0]; return false; }
    auto atomic=reinterpret_cast<RpAtomic*>(object);
    if (activeCallback!=defaultCallback || atomic->pipeline) { ++reasons[1]; return false; }
    const auto count=*reinterpret_cast<const int*>(0x40B818);
    auto table=*reinterpret_cast<CBaseModelInfo***>(0x40B824);
    if (entity->m_nModelIndex<0 || entity->m_nModelIndex>=count || !table) return false;
    auto model=table[entity->m_nModelIndex];
    if (!model || (model->m_nType!=MODEL_INFO_SIMPLE && model->m_nType!=MODEL_INFO_TIME)) return false;
    if(retainedOpaqueStatics && model->m_nType!=MODEL_INFO_SIMPLE)return false;
    auto simple=static_cast<CSimpleModelInfo*>(model);
    if (simple->m_nVisibility!=255 || simple->m_nFlags.bAdditiveRender || simple->m_nFlags.bNoZbufferWrite) {++reasons[2];return false;}
    auto g=reinterpret_cast<GeometryVC*>(atomic->geometry);
    Entry* foundPtr=knownEntry;
    if(!foundPtr) {
      auto existing=entries.find(g);
      if(existing!=entries.end())foundPtr=&existing->second;
    }
    if(stockOrdered) {
      if(!orderedAttempt || !foundPtr || !vcordered::ownsOrderedGroups(foundPtr,entity->m_nModelIndex) ||
          g->locked)return false;
    } else if(early && !canSubmitEarly(foundPtr))return false;
    // An unlocked/destroyed address may already name a different geometry this frame.
    if(foundPtr && foundPtr->retiring)return false;
    // Cached geometry/material pointers remain owned by RenderWare. The destroy
    // and unlock hooks retire them before their lifetime ends. Revalidate new
    // pointers, rather than making thousands of VirtualQuery syscalls per frame.
    const bool known=foundPtr && foundPtr->captureGeneration;
    if ((!known && !readable(g,sizeof(*g))) || g->morphCount!=1 || g->verticesCount<=0 || g->verticesCount>maxVertices ||
        g->trianglesCount<=0 || g->trianglesCount>64000 || g->materials.numMaterials<=0 ||
        g->materials.numMaterials>64 || (g->flags&rpGEOMETRYNATIVE)) {++reasons[3];return false;}
    if((!known || foundPtr->morph!=g->morph) && !readable(g->morph,sizeof(RpMorphTarget)))return false;
    if (mode==1 || !ready || (mode==3 && !retainedReady)) {++reasons[4];return false;}
    auto f=RpAtomicGetFrame(atomic); if(!f) return false;
    auto m=RwFrameGetLTM(f); if(!m) return false;
    remixapi_InstanceInfo instance{}; instance.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
    if (!vcmesh::ToRemixTransform(&m->right.x,&m->up.x,&m->at.x,&m->pos.x,instance.transform.matrix)) return false;
    uint32_t cull=0;
    if(!pendingRenderState(D3DRS_CULLMODE,cull) ||
        (cull!=D3DCULL_NONE && cull!=D3DCULL_CW && cull!=D3DCULL_CCW)){++reasons[7];return false;}
    auto& e=foundPtr?*foundPtr:entries.emplace(g,Entry{}).first->second;
    if(e.direct && ((entity->m_nType!=ENTITY_TYPE_BUILDING && entity->m_nType!=ENTITY_TYPE_DUMMY) ||
        !nativePipelineSupported()))return false;
    e.seen=frame;
    if(directGeometryChanged(e,g)){if(early)return false;if(e.lastSubmittedFrame==frame){++deferredInvalidations;return false;}++captureInvalidations;release(e);}
    if(capturedGeometryChanged(e,g,cull)){if(early)return false;if(e.lastSubmittedFrame==frame){++deferredInvalidations;return false;}++captureInvalidations;release(e);}
    for (auto& s:e.stamps) {
      if(materialChanged(s,g)){if(early)return false;if(e.lastSubmittedFrame==frame){++deferredInvalidations;return false;}++captureInvalidations;release(e);break;}
    }
    e.seen=frame;
    if(e.direct && e.directPrewarmed && !validatePrewarmTextures(e)) {
      if(early)return false;
      ++directPrewarmTextureInvalidations;release(e);e.seen=frame;
    }
    if(e.direct && ((entity->m_nType!=ENTITY_TYPE_BUILDING && entity->m_nType!=ENTITY_TYPE_DUMMY) ||
        (!early && !directPassSupported()) || !directBlendSupported(entity->m_nModelIndex)))return false;
    if(!vegetation && e.groups.empty() && directAssets && mode==3 && (entity->m_nType==ENTITY_TYPE_BUILDING || entity->m_nType==ENTITY_TYPE_DUMMY) &&
        (early || directPassSupported()) && directBlendSupported(entity->m_nModelIndex))tryBuildDirect(g,e,cull,true,early);
    if(e.direct)e.model=entity->m_nModelIndex;
    if(retainedOpaqueStatics && !vegetation && (!e.direct || e.needsOrder))return false;
    if(early && e.groups.empty())return false;
    if (e.groups.empty()) {
      if(frame<e.retry || builtThisFrame>=activeBuildBudget() || e.capturing) {
        ++reasons[5];
        groupedFallbacks.hit(entity->m_nModelIndex,frame<e.retry?e.failure:(e.capturing?vcgroup::Failure::WaitingCapture:vcgroup::Failure::BuildBudget));
        return false;
      }
      if(mode==2 && !vcgroup::CanSubmitImmediately(e.plannedGroups) && !e.captured.empty()) {
        // DrawInstance has no transaction/undo. Never emit a partial prefix.
        dropCaptured(e);e.retry=UINT64_MAX;e.failure=vcgroup::Failure::Mode2MultipleGroups;
        groupedFallbacks.hit(entity->m_nModelIndex,e.failure);return false;
      }
      if(e.captured.empty()) {
        // Only capture the first real native draw of an owned vegetation geometry.
        // Its texture, legacy replacement hash, winding and alpha state are read together.
        if(vegetation && !captureReady) {
          if(frame<vegetationNextObserverRetry)return false;
          captureReady=capture.Initialize(root/L"logs"/L"dff_remix_hashes.csv");
          vegetationNextObserverRetry=frame+300;
          if(!captureReady)return false;
        }
        if(!pendingOrderedIds.empty())flushOrderedLocked();
        if(!startCapture(g,e,cull)){e.retry=frame+30;e.failure=vcgroup::Failure::ResourceOrAdmission;++reasons[6];}return false;
      }
      const uint64_t vegetationHash=vegetation?e.captured.front().legacyDrawHash:0;
      vcretry::Result result{vcretry::Failure::Exception};
      try {result=build(g,e);} catch(...) {++failures;}
      if(!result) {
        // BuildAll already rolled back every GPU object. Preserve generation and
        // stamps so ordinary lifetime/material invalidation still retires retries.
        const bool changed=e.lastBuild.failure!=result.failure || e.lastBuild.slot!=result.slot ||
          e.lastBuild.status!=result.status || e.lastBuild.expected!=result.expected || e.lastBuild.actual!=result.actual ||
          e.lastBuild.group!=result.group || e.lastBuild.zeroMaterialSurfaces!=result.zeroMaterialSurfaces;
        if(e.buildAttempts!=UINT32_MAX)++e.buildAttempts;
        const auto decision=vcretry::Decide(result.failure,e.buildAttempts,e.capturedAt,frame);
        e.lastBuild=result;e.retry=decision.retry;e.failure=vcgroup::Failure::Build;
        if(decision.action!=vcretry::Action::KeepCapture)dropCaptured(e);
        if(diagnostics && (changed || e.buildAttempts==1 || (e.buildAttempts&(e.buildAttempts-1))==0))
          log("build fallback model="+std::to_string(entity->m_nModelIndex)+" reason="+vcretry::Name(result.failure)+
            " slot="+std::to_string(result.slot)+" status="+std::to_string(result.status)+
            " mesh_api_called="+std::to_string(result.failure==vcretry::Failure::CreateMesh)+
            " expected="+std::to_string(result.expected)+" actual="+std::to_string(result.actual)+
            " group="+std::to_string(result.group)+" zero_material_surfaces="+std::to_string(result.zeroMaterialSurfaces)+
            " zero_material_draw="+std::to_string(result.zeroMaterialDraw)+
            " attempt="+std::to_string(e.buildAttempts)+" action="+std::to_string(unsigned(decision.action))+
            " capture_bytes="+std::to_string(e.capturedBytes)+" retry="+std::to_string(e.retry));
        ++reasons[6];groupedFallbacks.hit(entity->m_nModelIndex,e.failure);return false;
      }
      if(vegetation && diagnostics)log("vegetation_mesh model="+std::to_string(entity->m_nModelIndex)+
          " legacy_hash="+std::to_string(vegetationHash)+" ordered="+std::to_string(e.needsOrder));
    }
    const bool needsOrder=e.needsOrder;
    if(early && needsOrder!=stockOrdered)return false;
    // API draws must not depend on a remaining native draw discovering this frame's camera.
    if(!submitCamera())return false;
    const uint32_t wetTag=getWetTag();
    if(mode==3) {
      const bool stockBackfacePass=nonRoadPassEntity==entity && !needsOrder && e.direct && cull==D3DCULL_CW;
      auto flushCb=[this](){ return flushOrderedLocked(); };
      const auto submitOrdered=[&] {
        if(orderedAttempt)*orderedAttempt=true;
        const auto groupCount=e.groups.size();
        const bool mixed=stockOrdered && groupCount>1 && std::any_of(e.groups.begin(),e.groups.end(),
            [](const MeshGroup& g){return vclegacy::IsOpaqueBlend(g.blend);});
        if(!catalog.queueOrdered(reinterpret_cast<uintptr_t>(entity),e.captureGeneration,groupCount,retained,epoch,retainedUpserts,pendingOrderedIds,flushCb))return false;
        if(!pendingOrderedIds.empty())setPendingOrderedFlag(true);
        if(stockOrdered){++orderedTaken;orderedGroupsTaken+=groupCount;orderedMulti+=groupCount>1;orderedMixed+=mixed;}
        return true;
      };
      if(needsOrder && !stockOrdered) {
        bool orderedOk=false;
        if(catalog.touchAndQueueOrdered(reinterpret_cast<uintptr_t>(entity),e.captureGeneration,e.groups.size(),
            instance.transform,instance.categoryFlags,wetTag,e.direct?int(cull==D3DCULL_NONE):-1,stockBackfacePass,
            retained,epoch,retainedUpserts,pendingOrderedIds,flushCb,orderedOk)) {
          if(!orderedOk){++failures;return false;}
          if(!pendingOrderedIds.empty())setPendingOrderedFlag(true);
          ++orderedAlphaDraws;
          if(vegetation)++vegetationSubmitted;
          ++handledEntityTypes[unsigned(entity->m_nType)&7];
          ++retainedReused;++drawn;e.lastSubmittedFrame=frame;recordDirectDraw(e);return true;
        }
      } else if(catalog.touchGroups(reinterpret_cast<uintptr_t>(entity),e.captureGeneration,e.groups.size(),
          instance.transform,instance.categoryFlags,wetTag,e.direct?int(cull==D3DCULL_NONE):-1,stockBackfacePass)) {
        if(needsOrder && !submitOrdered()) {
          ++failures;return false;
        }
        if(needsOrder)++orderedAlphaDraws;
        if(vegetation)++vegetationSubmitted;
        ++handledEntityTypes[unsigned(entity->m_nType)&7];
        ++retainedReused;++drawn;e.lastSubmittedFrame=frame;recordDirectDraw(e);return true;
      }
      ++retainedRebuilt;
      std::array<remixapi_RetainedInstance,64> records;size_t recordCount=0;
      for(const auto& group:e.groups) {
        remixapi_RetainedInstance record{};record.mesh=reinterpret_cast<uintptr_t>(group.mesh);
        record.transform=instance.transform;record.categoryFlags=instance.categoryFlags;
        record.doubleSided=(e.direct?cull:group.cullMode)==D3DCULL_NONE;record.wetTag=wetTag;record.useBlend=1;
        record.flags=needsOrder?REMIXAPI_RETAINED_ORDERED:0;
        record.blend.alphaTestEnabled=group.blend.alphaTestEnabled;
        record.blend.alphaTestReferenceValue=group.blend.alphaTestReferenceValue;
        record.blend.alphaTestCompareOp=group.blend.alphaTestCompareOp;
        record.blend.alphaBlendEnabled=group.blend.alphaBlendEnabled;
        record.blend.srcColorBlendFactor=group.blend.srcColorBlendFactor;
        record.blend.dstColorBlendFactor=group.blend.dstColorBlendFactor;
        record.blend.colorBlendOp=group.blend.colorBlendOp;
        record.blend.textureColorArg1Source=group.blend.textureColorArg1Source;
        record.blend.textureColorArg2Source=group.blend.textureColorArg2Source;
        record.blend.textureColorOperation=group.blend.textureColorOperation;
        record.blend.textureAlphaArg1Source=group.blend.textureAlphaArg1Source;
        record.blend.textureAlphaArg2Source=group.blend.textureAlphaArg2Source;
        record.blend.textureAlphaOperation=group.blend.textureAlphaOperation;
        record.blend.tFactor=group.blend.tFactor;
        record.blend.isTextureFactorBlend=group.blend.isTextureFactorBlend;
        record.blend.srcAlphaBlendFactor=group.blend.srcAlphaBlendFactor;
        record.blend.dstAlphaBlendFactor=group.blend.dstAlphaBlendFactor;
        record.blend.alphaBlendOp=group.blend.alphaBlendOp;
        record.blend.writeMask=group.blend.writeMask;
        record.blend.isVertexColorBakedLighting=group.blend.isVertexColorBakedLighting;
        records[recordCount++]=record;
      }
      if(!catalog.observeGroups(reinterpret_cast<uintptr_t>(entity),e.captureGeneration,records.data(),recordCount,stockBackfacePass)) {
        ++failures;groupedFallbacks.hit(entity->m_nModelIndex,vcgroup::Failure::RetainedPublish);return false;
      }
      if(needsOrder && !submitOrdered()) {
        ++failures;return false;
      }
    } else {
      if(!vcgroup::CanSubmitImmediately(e.groups.size())) {
        groupedFallbacks.hit(entity->m_nModelIndex,vcgroup::Failure::Mode2MultipleGroups);return false;
      }
      const auto& group=e.groups.front();instance.mesh=group.mesh;instance.doubleSided=group.cullMode==D3DCULL_NONE;
      remixapi_InstanceInfoBlendEXT blend{};blend.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_BLEND_EXT;
      blend.alphaTestEnabled=group.blend.alphaTestEnabled;
      blend.alphaTestReferenceValue=group.blend.alphaTestReferenceValue;
      blend.alphaTestCompareOp=group.blend.alphaTestCompareOp;
      blend.alphaBlendEnabled=group.blend.alphaBlendEnabled;
      blend.srcColorBlendFactor=group.blend.srcColorBlendFactor;
      blend.dstColorBlendFactor=group.blend.dstColorBlendFactor;
      blend.colorBlendOp=group.blend.colorBlendOp;
      blend.textureColorArg1Source=group.blend.textureColorArg1Source;
      blend.textureColorArg2Source=group.blend.textureColorArg2Source;
      blend.textureColorOperation=group.blend.textureColorOperation;
      blend.textureAlphaArg1Source=group.blend.textureAlphaArg1Source;
      blend.textureAlphaArg2Source=group.blend.textureAlphaArg2Source;
      blend.textureAlphaOperation=group.blend.textureAlphaOperation;
      blend.tFactor=group.blend.tFactor;
      blend.isTextureFactorBlend=group.blend.isTextureFactorBlend;
      blend.srcAlphaBlendFactor=group.blend.srcAlphaBlendFactor;
      blend.dstAlphaBlendFactor=group.blend.dstAlphaBlendFactor;
      blend.alphaBlendOp=group.blend.alphaBlendOp;
      blend.writeMask=group.blend.writeMask;
      blend.isVertexColorBakedLighting=group.blend.isVertexColorBakedLighting;
      remixapi_InstanceInfoGameSurfaceEXT surface{};surface.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_GAME_SURFACE_EXT;
      surface.wetTag=wetTag;surface.pNext=&blend;instance.pNext=&surface;
      if(!pendingOrderedIds.empty())flushOrderedLocked();
      if(api.DrawInstance(&instance)!=REMIXAPI_ERROR_CODE_SUCCESS) {
        ++failures;groupedFallbacks.hit(entity->m_nModelIndex,vcgroup::Failure::ImmediateDraw);return false;
      }
    }
    if(needsOrder)++orderedAlphaDraws;
    if(vegetation)++vegetationSubmitted;
    ++handledEntityTypes[unsigned(entity->m_nType)&7];
    ++drawn;e.lastSubmittedFrame=frame;recordDirectDraw(e);return true;
  }
  vcearly::PassState readDirectPass() {
    // RW's cache uses UINT32_MAX for states it never set. Keep pending writes;
    // only resolve unset entries through the existing device fallback helper.
    return vcearly::ReadPass(
      [](uint32_t id,uint32_t& value){RwD3D8GetRenderState(id,&value);},
      [](uint32_t id,uint32_t& value){return pendingRenderState(static_cast<D3DRENDERSTATETYPE>(id),value);});
  }
  bool directPassSupported() {
    return vcearly::Evaluate(readDirectPass(),vcdirect::Alpha255Passes)==vcearly::PassGate::None;
  }
  bool rejectEarly(vcearly::Origin origin,vcearly::Gate gate) {
    ++earlyAdmission[size_t(origin)].gates[size_t(gate)];return false;
  }
  void observeEarlyPassTiming() {
    // Diagnostics only: pair the first rejected early sample with this SAME
    // entity/frame at atomic entry, after the entity prelude. This is not the
    // per-surface draw state and is never reused to admit another draw/pass.
    if(!diagnostics || !activeEntity)return;
    bool needed=false;
    for(const auto& sample:earlyTiming)
      needed|=sample.valid && !sample.hasAtomic && sample.frame==frame &&
        sample.entity==reinterpret_cast<uintptr_t>(activeEntity);
    if(!needed)return;
    const auto state=readDirectPass();
    for(auto& sample:earlyTiming)if(sample.valid && !sample.hasAtomic && sample.frame==frame &&
        sample.entity==reinterpret_cast<uintptr_t>(activeEntity)) {
      sample.atomic=state;sample.hasAtomic=true;
    }
  }
  void reportEarlyAdmission() {
    for(size_t i=0;i<earlyAdmission.size();++i) {
      const auto& counts=earlyAdmission[i];if(!counts.visits)continue;
      std::string line="early_admission origin="+std::string(vcearly::Name(vcearly::Origin(i)))+
        " visits="+std::to_string(counts.visits)+" attempts="+std::to_string(counts.attempts)+
        " handled="+std::to_string(counts.handled)+" unset_reads="+std::to_string(counts.fallbackReads)+
        " budget_before_pass="+std::to_string(counts.budgetBeforePass)+" budget_after_pass="+std::to_string(counts.budgetAfterPass);
      for(size_t j=0;j<counts.gates.size();++j)if(counts.gates[j])
        line+=" reject_"+std::string(vcearly::Name(vcearly::Gate(j)))+"="+std::to_string(counts.gates[j]);
      for(size_t j=1;j<counts.pass.size();++j)if(counts.pass[j])
        line+=" pass_"+std::string(vcearly::Name(vcearly::PassGate(j)))+"="+std::to_string(counts.pass[j]);
      log(line);
      auto& sample=earlyTiming[i];
      if(diagnostics && sample.valid) {
        std::string evidence="early_pass_sample origin="+std::string(vcearly::Name(vcearly::Origin(i)))+
          " frame="+std::to_string(sample.frame)+" model="+std::to_string(sample.model)+
          " reason="+vcearly::Name(sample.gate)+" atomic_paired="+std::to_string(sample.hasAtomic);
        const auto append=[&](const char* stage,const vcearly::PassState& state) {
          evidence+=" "+std::string(stage)+"_unset="+std::to_string(state.fallbackMask)+
            " "+stage+"_failed="+std::to_string(state.failedMask);
          for(size_t k=0;k<vcearly::StateIds.size();++k)
            evidence+=" "+std::string(stage)+"_"+std::to_string(vcearly::StateIds[k])+"="+
              std::to_string(state.raw[k])+":"+std::to_string(state.effective[k]);
        };
        append("early",sample.early);if(sample.hasAtomic)append("atomic_entry",sample.atomic);
        log(evidence);
      }
      sample={};
    }
  }
  bool earlyBuildBudgetStops(const Entry* entry) const {
    if(builtThisFrame<activeBuildBudget())return false;
    if(!entry)return true;
    // Never bypass capture, retry, prewarm or geometry-lifetime bookkeeping.
    return entry->groups.empty() && entry->captureGeneration==0 && entry->directRetry==0 &&
      !entry->directPrewarmFailed && entry->retry==0 && entry->model<0;
  }
  void identifySilentPatch() {
    auto* base=reinterpret_cast<uint8_t*>(GetModuleHandleW(L"SilentPatchVC.asi"));
    if(!base)return;
    const auto* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* pe=reinterpret_cast<const IMAGE_NT_HEADERS32*>(base+dos->e_lfanew);
    if(pe->Signature!=IMAGE_NT_SIGNATURE || pe->FileHeader.TimeDateStamp!=0x6a80bda0 ||
        pe->OptionalHeader.SizeOfImage!=0x3b000)return;
    silentExpected=vcordered::silentWrapper(reinterpret_cast<uint32_t>(base));
    if(std::memcmp(base+0x90b0,silentExpected.data(),silentExpected.size())==0)silentBase=base;
  }
  bool stockOrderedPath(CEntity* entity,NativeEntityRender& wrapped) const {
    // A modded vtable or a competing render/lighting hook may emit more draws.
    const auto table=*reinterpret_cast<const uintptr_t* const*>(entity);
    if(reinterpret_cast<uintptr_t>(table)!=0x68658c || table[0x34/4]!=0x4887d0 ||
        table[0x38/4]!=0x4c9d90 || table[0x3c/4]!=0x4c9d80 || !getOwnedEntityRender)return false;
    auto original=getOwnedEntityRender(&entityRenderInterceptor);
    if(!original)return false;
    const vcordered::StockPath path{
      reinterpret_cast<const uint8_t*>(0x4c9da0),reinterpret_cast<const uint8_t*>(originalNonRoad),
      reinterpret_cast<uintptr_t>(&earlyNonRoadHook),reinterpret_cast<const uint8_t*>(0x4887d0),
      reinterpret_cast<const uint8_t*>(original),reinterpret_cast<const uint8_t*>(table[0x38/4]),
      reinterpret_cast<const uint8_t*>(table[0x3c/4])};
    if(!vcordered::stockOuter(path))return false;
    if(vcordered::nativeTrampoline(path.entity,path.entityOriginal,vcordered::EntityRender))return true;
    auto* base=silentBase;
    if(!base || !vcordered::jumpsTo(path.entityOriginal,reinterpret_cast<uintptr_t>(base+0x90b0)) ||
        std::memcmp(base+0x90b0,silentExpected.data(),silentExpected.size()) ||
        std::memcmp(path.entity+5,vcordered::EntityRender+5,sizeof(vcordered::EntityRender)-5) ||
        !vcordered::silentStockThunk(base+0x8ee0,reinterpret_cast<uint32_t>(base+0x3664c),
                                    *reinterpret_cast<const uint32_t*>(base+0x3664c)) ||
        *reinterpret_cast<uint8_t* const*>(base+0x3576c)!=base+0x8ee0)return false;
    wrapped=original;
    return true;
  }
  bool tryEarly(CEntity* entity,vcearly::Origin origin=vcearly::Origin::Entity,bool alreadyClassified=false,
      bool* orderedAttempt=nullptr) {
    auto& counts=earlyAdmission[size_t(origin)];++counts.visits;
    if(!earlySubmit)return rejectEarly(origin,vcearly::Gate::Disabled);
    if(!classifyEntity)return rejectEarly(origin,vcearly::Gate::Classifier);
    if(!inScene)return rejectEarly(origin,vcearly::Gate::Scene);
    if(mode<2)return rejectEarly(origin,vcearly::Gate::Mode);
    if(!ready)return rejectEarly(origin,vcearly::Gate::Api);
    if(activeEntity)return rejectEarly(origin,vcearly::Gate::Nested);
    if(!entity)return rejectEarly(origin,vcearly::Gate::Entity);
    // The captured alpha packet is valid at the atomic's actual draw position.
    if(vegetationRetained && vegetation_ipl::owns_sm_model(entity->m_nModelIndex))
      return rejectEarly(origin,vcearly::Gate::Draw);
    const bool isNonRoadFast = origin==vcearly::Origin::NonRoad && !diagnostics && nonRoadPassEntity==entity;
    const bool canSkipAtomic = isNonRoadFast && retainedOpaqueStatics;
    if(retainedOpaqueStatics && entity->m_nType!=ENTITY_TYPE_BUILDING) {
      if(canSkipAtomic)nonRoadSkipAtomic=true;
      return rejectEarly(origin,vcearly::Gate::Type);
    }
    if(entity->m_nType!=ENTITY_TYPE_BUILDING && entity->m_nType!=ENTITY_TYPE_DUMMY) {
      if(isNonRoadFast && entity->m_nType!=ENTITY_TYPE_OBJECT)nonRoadSkipAtomic=true;
      return rejectEarly(origin,vcearly::Gate::Type);
    }
    auto object=entity->m_pRwObject;
    if(!object || RwObjectGetType(object)!=rpATOMIC){if(isNonRoadFast)nonRoadSkipAtomic=true;return rejectEarly(origin,vcearly::Gate::Atomic);}
    auto atomic=reinterpret_cast<RpAtomic*>(object);
    if(atomic->renderCallBack!=defaultCallback){if(isNonRoadFast)nonRoadSkipAtomic=true;return rejectEarly(origin,vcearly::Gate::Callback);}
    if(atomic->pipeline){if(isNonRoadFast)nonRoadSkipAtomic=true;return rejectEarly(origin,vcearly::Gate::Pipeline);}
    bool budgetBlocked=false,stockOrdered=false;
    NativeEntityRender wrapped=nullptr;
    Entry* foundEntry=nullptr;
    std::unique_lock<std::recursive_mutex> lock(mutex);
    {
      auto existing=entries.find(reinterpret_cast<GeometryVC*>(atomic->geometry));
      Entry* entry=existing==entries.end()?nullptr:&existing->second;
      foundEntry=entry;
      if(!canSubmitEarly(entry)) {
        if(retainedOpaqueStatics || !orderedBuildingOwnership || !orderedAttempt || origin!=vcearly::Origin::NonRoad || mode!=3 ||
            !retainedReady || !orderedAlpha || !retained.DrawOrdered || !retained.BatchUpsert ||
            entity->m_nType!=ENTITY_TYPE_BUILDING || entity->bImBeingRendered ||
            !vcordered::ownsOrderedGroups(entry,entity->m_nModelIndex)) {
          if(canSkipAtomic && entry && entry->groups.empty() && !entry->capturing &&
             frame<entry->directRetry && !entry->directPrewarmFailed) nonRoadSkipAtomic=true;
          else if(isNonRoadFast && entry && entry->groups.empty() && !entry->capturing &&
             entry->captured.empty() && frame<entry->directRetry && frame<entry->retry &&
             !entry->directPrewarmFailed) nonRoadSkipAtomic=true;
          return rejectEarly(origin,vcearly::Gate::Draw);
        }
        ++orderedCandidates;
        if(!stockOrderedPath(entity,wrapped)){++orderedProofRejected;return rejectEarly(origin,vcearly::Gate::Draw);}
        stockOrdered=true;
      }
      budgetBlocked=earlyBuildBudgetStops(entry);
      // Only the Core interceptor has already classified this invocation. Independent
      // NonRoad/vtable hooks must preserve the original pass-dependent classification.
      if(budgetBlocked && alreadyClassified && !diagnostics) {
        ++counts.budgetBeforePass;
        return rejectEarly(origin,vcearly::Gate::Draw);
      }
    }
    const auto pass=readDirectPass();
    for(size_t k=0;k<vcearly::StateIds.size();++k)if(pass.fallbackMask&(1u<<k))++counts.fallbackReads;
    const auto gate=vcearly::Evaluate(pass,vcdirect::Alpha255Passes);
    if(gate!=vcearly::PassGate::None) {
      if(stockOrdered)++orderedPassRejected;
      ++counts.pass[size_t(gate)];
      auto& sample=earlyTiming[size_t(origin)];
      if(diagnostics && !sample.valid) {
        sample.valid=true;sample.entity=reinterpret_cast<uintptr_t>(entity);
        sample.frame=frame;sample.model=entity->m_nModelIndex;sample.gate=gate;sample.early=pass;
      }
      return rejectEarly(origin,vcearly::Gate::Pass);
    }
    ++earlyAttempts;++counts.attempts;
    if(wrapped) {
      lock.unlock();
      auto* base=silentBase;
      auto** slot=reinterpret_cast<void**>(base+0x3576c);
      const bool consumed=vcordered::scopedSlot(static_cast<void*>(base+0x8ee0),
          reinterpret_cast<void*>(&silentEntityHook),
          [slot](void* from,void* to){return InterlockedCompareExchangePointer(slot,to,from);},
          [&]{
            SilentInvocation call{entity,atomic};
            struct Restore {SilentInvocation* before;~Restore(){pendingSilent=before;}} restore{pendingSilent};
            pendingSilent=&call;
            ++silentCalls;
            classifyEntity(entity);
            // The real SilentPatch wrapper applies DrawBackfaces, calls its
            // now-scoped stock slot, then restores the original state itself.
            wrapped(entity,nullptr);
          });
      if(!consumed){++orderedProofRejected;return rejectEarly(origin,vcearly::Gate::Draw);}
      return true;
    }
    CpuTimer timer(cpuProfile?&earlyTicks:nullptr);
    struct Restore {
      WorldMesh& self;CEntity* entity;bool beingRendered;
      ~Restore(){entity->bImBeingRendered=beingRendered;self.activeEntity=nullptr;self.activeCallback=nullptr;}
    } restore{*this,entity,entity->bImBeingRendered!=0};
    // The classified funnel runs before the stock native render flag is raised.
    if(stockOrdered)classifyEntity(entity);
    entity->bImBeingRendered=true;activeEntity=entity;activeCallback=atomic->renderCallBack;
    if(!stockOrdered)classifyEntity(entity);
    if(budgetBlocked) {
      if(earlyBuildBudgetStops(foundEntry)) {
        ++counts.budgetAfterPass;
        if(canSkipAtomic)nonRoadSkipAtomic=true;
        return rejectEarly(origin,vcearly::Gate::Draw);
      }
    }
    const auto buildsBefore=directVisibleBuilds,prewarmUsesBefore=directPrewarmHits;
    bool handled=false;
    try {handled=draw(entity,stockOrdered?DrawSite::StockOrderedBuilding:DrawSite::EarlyOpaque,
        stockOrdered?orderedAttempt:nullptr,foundEntry);}catch(...) {++failures;return rejectEarly(origin,vcearly::Gate::Exception);}
    if(!handled)return rejectEarly(origin,vcearly::Gate::Draw);
    earlyDirectBuilds+=directVisibleBuilds-buildsBefore;
    earlyPrewarmUses+=directPrewarmHits-prewarmUsesBefore;
    ++earlyHandled;++counts.handled;return true;
  }
  static void __fastcall silentEntityHook(CEntity* entity,void*) {
    auto& self=get();
    const auto original=reinterpret_cast<NativeEntityRender>(self.silentBase+0x8ee0);
    auto* call=pendingSilent;
    if(!call || call->entity!=entity) {original(entity,nullptr);return;}
    // One native invocation per retained occurrence. Reentrant calls to this
    // slot, even for the same entity, transparently follow the stock thunk.
    pendingSilent=nullptr;
    auto native=[&]{if(!self.pendingOrderedIds.empty())self.flushOrdered();original(entity,nullptr);};
    auto* atomic=call->atomic;
    bool handled=false,attempted=false;
    if(!self.activeEntity && !entity->bImBeingRendered &&
        static_cast<void*>(entity->m_pRwObject)==atomic && atomic->renderCallBack==self.defaultCallback && !atomic->pipeline) {
      std::lock_guard<std::recursive_mutex> lock(self.mutex);
      struct Restore {
        WorldMesh& self;CEntity* entity;
        ~Restore(){entity->bImBeingRendered=false;self.activeEntity=nullptr;self.activeCallback=nullptr;}
      } restore{self,entity};
      self.activeEntity=entity;self.activeCallback=atomic->renderCallBack;entity->bImBeingRendered=true;
      try{handled=self.draw(entity,DrawSite::StockOrderedBuilding,&attempted);}catch(...){++self.failures;}
    }
    if(handled){++self.silentHandled;++self.earlyHandled;++self.earlyAdmission[size_t(vcearly::Origin::NonRoad)].handled;return;}
    ++self.silentNative;
    if(attempted){++self.orderedNativeFallback;++self.fallback;++self.nativeAtomicCalls;native();return;}
    // Geometry/material changed before the slot. Keep ordinary atomic
    // observation/capture invalidation and its single native fallback.
    withAtomicProxy(entity,native);
  }
  static void __cdecl earlyNonRoadHook(CEntity* entity) {
    auto& self=get();
    struct Scope {
      CEntity*& current;CEntity* previous;
      bool& skip;bool prevSkip;
      ~Scope(){current=previous;skip=prevSkip;}
    } scope{self.nonRoadPassEntity,self.nonRoadPassEntity,self.nonRoadSkipAtomic,self.nonRoadSkipAtomic};
    self.nonRoadPassEntity=entity;
    self.nonRoadSkipAtomic=false;
    vcordered::dispatchNonRoad(entity,self.failedOrderedBuilding,self.orderedNativeFallback,
      [&](bool& packetAttempted){return self.tryEarly(entity,vcearly::Origin::NonRoad,false,&packetAttempted);},
      [&]{self.originalNonRoad(entity);});
  }
  void installEarly(HMODULE module) {
    classifyEntity=vccorehost::services().classifyEntity;
    if(worldmesh_ini::readIntW(L"WorldMesh",L"EarlySubmit",0,ini.c_str())!=1 || !classifyEntity)return;
    const unsigned char signature[]={0x53,0x56,0x57,0x55,0x83,0xec,0x08,0x8b,0x5c,0x24,0x1c,0x8a,0x43,0x50,0x24,0x07};
    if(memcmp(reinterpret_cast<void*>(0x4c9da0),signature,sizeof(signature))){log("early world signature mismatch; legacy funnel retained");return;}
    auto create=reinterpret_cast<int(WINAPI*)(void*,void*,void**)>(GetProcAddress(module,"MH_CreateHook"));
    auto enable=reinterpret_cast<int(WINAPI*)(void*)>(GetProcAddress(module,"MH_EnableHook"));
    if(create(reinterpret_cast<void*>(0x4c9da0),reinterpret_cast<void*>(&earlyNonRoadHook),reinterpret_cast<void**>(&originalNonRoad)) ||
        enable(reinterpret_cast<void*>(0x4c9da0))){log("early world hook unavailable; legacy funnel retained");return;}
    earlyInstalled=true;log("early world hook installed at RenderOneNonRoad before lighting/render; road path uses classified entity entry");
  }
  static RpAtomic* __cdecl atomicHook(RpAtomic* atomic) {
    auto& self=get(); bool handled=false;
    auto callback=self.activeCallback;self.captureStarted=false;
    { std::lock_guard<std::recursive_mutex> lock(self.mutex);
      self.observeEarlyPassTiming();
      {CpuTimer timer(self.cpuProfile?&self.apiTicks:nullptr);
        try {
          handled=self.activeEntity && self.draw(self.activeEntity);
        } catch(...) {++self.failures;}
      }
      if(!handled) {
        ++self.fallback;
        if(!self.pendingOrderedIds.empty())self.flushOrderedLocked();
      }
    }
    bool captured=self.captureStarted;self.captureStarted=false;
    struct CaptureEnd {vclegacy::Capture* capture;~CaptureEnd(){if(capture)capture->EndAtomic();}} end{captured?&self.capture:nullptr};
    if(handled)return atomic;
    CpuTimer timer(self.cpuProfile?&self.nativeTicks:nullptr);
    ++self.nativeAtomicCalls;return callback(atomic);
  }
  template<class Native> static void renderEntity(CEntity* entity,Native native,bool alreadyClassified=false) {
    auto& self=get();
    if(self.failedOrderedBuilding && self.failedOrderedBuilding==entity) {
      ++self.fallback;++self.nativeAtomicCalls;native();return;
    }
    if(self.nonRoadPassEntity==entity && !self.diagnostics) {
      if(self.nonRoadSkipAtomic){if(!self.pendingOrderedIds.empty())self.flushOrdered();native();return;}
      withAtomicProxy(entity,native);
      return;
    }
    if(self.tryEarly(entity,vcearly::Origin::Entity,alreadyClassified))return;
    withAtomicProxy(entity,native);
  }
  template<class Native> static void withAtomicProxy(CEntity* entity,Native native) {
    auto& self=get();
    if((self.retainedOpaqueStatics && entity->m_nType!=ENTITY_TYPE_BUILDING) ||
        (entity->m_nType!=ENTITY_TYPE_BUILDING && entity->m_nType!=ENTITY_TYPE_OBJECT &&
         entity->m_nType!=ENTITY_TYPE_DUMMY)){native();return;}
    CpuTimer timer(self.cpuProfile?&self.entityTicks:nullptr);
    if(self.activeEntity)self.capture.AbortAtomic();
    auto object=entity->m_pRwObject;
    if(!self.inScene || !object || RwObjectGetType(object)!=rpATOMIC){native();return;}
    auto atomic=reinterpret_cast<RpAtomic*>(object);
    auto callback=atomic->renderCallBack;
    if(!callback || callback==atomicHook){native();return;}
    auto previousEntity=self.activeEntity; auto previousCallback=self.activeCallback;
    self.activeEntity=entity;self.activeCallback=callback;atomic->renderCallBack=atomicHook;
    // Preserve RemixCoreVC's entity classification and original bImBeingRendered lifetime.
    native();
    atomic->renderCallBack=callback;self.activeEntity=previousEntity;self.activeCallback=previousCallback;
  }
  static void __fastcall renderHook(CEntity* entity,void*) {
    renderEntity(entity,[&]{get().originalRender(entity);});
  }
  static void __cdecl entityRenderInterceptor(void* entity,NativeEntityRender native) {
    renderEntity(static_cast<CEntity*>(entity),[&]{native(entity,nullptr);},true);
  }
  static RwBool __cdecl destroyHook(RpGeometry* geometry) {
    auto& self=get(); std::lock_guard<std::recursive_mutex> lock(self.mutex);
    auto g=reinterpret_cast<GeometryVC*>(geometry);
    if(g && g->refs<=1)self.invalidateGeometry(g);
    return self.originalDestroy(geometry);
  }
  static RpGeometry* __cdecl unlockHook(RpGeometry* geometry) {
    auto& self=get(); std::lock_guard<std::recursive_mutex> lock(self.mutex);
    auto g=reinterpret_cast<GeometryVC*>(geometry);
    const bool tracked=self.preparation.contains(g) || self.entries.find(g)!=self.entries.end();
    self.invalidateGeometry(g);
    auto result=self.originalUnlock(geometry);
    if(result && tracked) {
      // Requeue the new unlocked contents, including a same-frame tombstone.
      // Final destruction always cancels this node even when no Entry exists.
      try {if(self.directPrewarm && self.directAssets && self.mode==3)self.preparation.push(reinterpret_cast<GeometryVC*>(result));}
      catch(...){++self.failures;}
    }
    return result;
  }
  void installPreparation(HMODULE module) {
    // VC 1.0 LoadAtomicFile(RwStream*, modelId), verified against both local EXEs.
    const unsigned char signature[]={0x53,0x8b,0x5c,0x24,0x08,0x6a,0x00,0x6a,0x00,0x6a,0x10,0x53,
      0xe8,0x7f,0x24,0x1c,0x00,0x83,0xc4,0x10,0x85,0xc0,0x74,0x3c};
    if(memcmp(reinterpret_cast<const void*>(0x48d630),signature,sizeof(signature))) {
      log("prewarm LoadAtomicFile signature mismatch; bounded model sweep and first-visible build remain available");return;
    }
    auto create=reinterpret_cast<int(WINAPI*)(void*,void*,void**)>(GetProcAddress(module,"MH_CreateHook"));
    auto enable=reinterpret_cast<int(WINAPI*)(void*)>(GetProcAddress(module,"MH_EnableHook"));
    if(!create || !enable || create(reinterpret_cast<void*>(0x48d630),reinterpret_cast<void*>(&loadAtomicHook),
        reinterpret_cast<void**>(&originalLoadAtomic)) || enable(reinterpret_cast<void*>(0x48d630))) {
      log("prewarm LoadAtomicFile hook unavailable; bounded model sweep and first-visible build remain available");return;
    }
    preparationInstalled=true;log("prewarm LoadAtomicFile hook installed; geometry queued after stream attachment, no native instancing");
  }
  void install() {
    if(installed || installAttempted) return;
    // A failed partial install must not create the same MinHook hooks again.
    installAttempted=true;
    const unsigned char destroySig[]={0x56,0x8b,0x74,0x24,0x08,0x66,0xff,0x4e,0x0e};
    const unsigned char unlockSig[]={0x55,0x57,0x8b,0x7c,0x24,0x0c,0x8b,0x47,0x54};
    if(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))!=0x400000 ||
        *reinterpret_cast<uintptr_t*>(0x6865c0)!=0x4887d0 ||
        memcmp(reinterpret_cast<void*>(0x64cfe0),destroySig,sizeof(destroySig)) ||
        memcmp(reinterpret_cast<void*>(0x64cd00),unlockSig,sizeof(unlockSig))) {log("signature mismatch; hooks not installed");return;}
    auto dll=GetModuleHandleW(L"MinHook.x86.dll"); if(!dll)dll=LoadLibraryW((root/L"MinHook.x86.dll").c_str());
    if(!dll){log("MinHook missing");return;}
    auto init=reinterpret_cast<int(WINAPI*)()>(GetProcAddress(dll,"MH_Initialize"));
    auto create=reinterpret_cast<int(WINAPI*)(void*,void*,void**)>(GetProcAddress(dll,"MH_CreateHook"));
    auto enable=reinterpret_cast<int(WINAPI*)(void*)>(GetProcAddress(dll,"MH_EnableHook"));
    auto disable=reinterpret_cast<int(WINAPI*)(void*)>(GetProcAddress(dll,"MH_DisableHook"));
    if(!init||!create||!enable||!disable)return;
    int status=init();if(status!=0&&status!=1)return;
    if(create(reinterpret_cast<void*>(0x64cfe0),reinterpret_cast<void*>(&destroyHook),reinterpret_cast<void**>(&originalDestroy)) ||
       create(reinterpret_cast<void*>(0x64cd00),reinterpret_cast<void*>(&unlockHook),reinterpret_cast<void**>(&originalUnlock))) {log("hook conflict; original rendering retained");return;}
    if(enable(reinterpret_cast<void*>(0x64cfe0)) || enable(reinterpret_cast<void*>(0x64cd00))) {
      disable(reinterpret_cast<void*>(0x64cfe0));disable(reinterpret_cast<void*>(0x64cd00));log("hook enable failed");return;
    }
    auto blank=RpAtomicCreate();if(blank){defaultCallback=blank->renderCallBack;RpAtomicDestroy(blank);}
    if(defaultCallback) {
      const auto core=vccorehost::services();
      const auto attach=core.registerEntityRender;
      if(attach && attach(1,&entityRenderInterceptor)) {
        getOwnedEntityRender=core.ownedEntityRender;
#if defined(REMIXCORE_EMBEDDED_WORLDMESH)
        // The host must establish its entity funnel before installing us. Do
        // not silently add a competing vtable owner when that contract fails.
        if(!getOwnedEntityRender || !getOwnedEntityRender(&entityRenderInterceptor)) {
          disable(reinterpret_cast<void*>(0x64cfe0));disable(reinterpret_cast<void*>(0x64cd00));
          log("embedded module disabled; Core entity funnel is not ready");return;
        }
#endif
        installEarly(dll);installPreparation(dll);
        identifySilentPatch();
        entries.reserve(4096);
        pendingOrderedIds.reserve(4096);
        installed=true;log("hooks installed; shared entity funnel covers buildings, objects and dummies after classification");return;
      }
    }
#if defined(REMIXCORE_EMBEDDED_WORLDMESH)
    disable(reinterpret_cast<void*>(0x64cfe0));disable(reinterpret_cast<void*>(0x64cd00));
    log("embedded module disabled; Core entity funnel registration failed");return;
#else
    if(defaultCallback){installEarly(dll);installPreparation(dll);}
    DWORD oldProtect=0;
    if(!defaultCallback || !VirtualProtect(reinterpret_cast<void*>(0x6865c0),sizeof(void*),PAGE_READWRITE,&oldProtect)){
      disable(reinterpret_cast<void*>(0x64cfe0));disable(reinterpret_cast<void*>(0x64cd00));log("building vtable unavailable");return;
    }
    originalRender=*reinterpret_cast<Render*>(0x6865c0);
    *reinterpret_cast<void**>(0x6865c0)=reinterpret_cast<void*>(&renderHook);
    DWORD ignored=0;VirtualProtect(reinterpret_cast<void*>(0x6865c0),sizeof(void*),oldProtect,&ignored);
    installed=true; log("hooks installed; building vtable + atomic proxy preserves RemixCoreVC classification");
#endif
  }
  template<bool Trace>
  bool checkOutdoorStatic(CEntity* entity) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    const auto gameFrame=CTimer::m_FrameCounter;
    const auto scan=uint64_t(gameFrame)+1;
    const auto id=reinterpret_cast<uintptr_t>(entity);
    auto reject=[&](const char* reason,uintptr_t entityId,uint64_t stored=0,uint64_t input=0) {
      if constexpr(Trace)return sectorReject(reason,entityId,stored,input);
      return false;
    };
    const auto thread=GetCurrentThreadId();
    if(thread!=sceneThread)return reject("thread",id,sceneThread,thread);
    if(!entity || *(const int*)0x978810!=0)return reject("area",id);
    if(endedScan==scan)return reject("timing",id,endedScan,scan);
    if(sectorReset && unsigned(gameFrame-resetScanFrame)<8)return reject("reset",id,resetScanFrame,gameFrame);
    sectorReset=false;
    if(!installed || mode!=3 || !ready || !retainedReady || !catalog.visibilityEnabled() || !getWetTag ||
        (retainedOpaqueStatics && !opaqueWorldRunning))return reject("mode",id,mode,
          unsigned(ready)+2u*retainedReady+4u*catalog.visibilityEnabled()+8u*opaqueWorldRunning);
    if(!catalog.size())return reject("empty_catalog",id);
    auto* obj=entity->m_pRwObject;
    if(!obj || RwObjectGetType(obj)!=rpATOMIC)return reject("rw_type",id);
    auto* atomic=reinterpret_cast<RpAtomic*>(obj);
    if(atomic->renderCallBack!=defaultCallback || atomic->pipeline)return reject("callback_pipeline",id);
    auto* g=reinterpret_cast<GeometryVC*>(atomic->geometry);
    const auto it=entries.find(g);
    if(it==entries.end())return reject("no_geometry",id,0,entity->m_nModelIndex);
    if(!g || g->locked || !g->morph)return reject("locked_morph",id);
    auto& e=it->second;
    if(e.retiring || !e.captureGeneration || e.groups.empty())return reject("geometry_unready",id,e.captureGeneration,e.groups.size());
    if(e.needsOrder)return reject("ordered",id);
    if(e.model!=entity->m_nModelIndex)return reject("model",id,e.model,entity->m_nModelIndex);
    if(directGeometryChanged(e,g))return reject("direct_geometry",id);
    // The stock opaque non-road pass establishes BACK before drawing its
    // static atomics. The supplemental scan runs between render passes and
    // commonly has NONE left over from the HUD. Require a matching real draw
    // from that exact entity/pass and the winding of the uploaded mesh.
    constexpr uint32_t cull=D3DCULL_CW;
    if(!e.direct || e.preCull!=cull)return reject("cull",id,e.preCull,cull);
    if(capturedGeometryChanged(e,g,cull))return reject("captured_geometry",id);
    for(const auto& s:e.stamps)if(materialChanged(s,g))return reject("material",id,s.slot,entity->m_nModelIndex);
    if(e.direct && (!nativePipelineSupported() || (e.directPrewarmed && !validatePrewarmTextures(e))))return reject("prewarm_pipeline",id);
    auto* f=RpAtomicGetFrame(atomic);
    if(!f)return reject("no_frame",id);
    auto* m=RwFrameGetLTM(f);
    remixapi_Transform transform{};
    if(!m || !vcmesh::ToRemixTransform(&m->right.x,&m->up.x,&m->at.x,&m->pos.x,transform.matrix))return reject("matrix",id);
    // The scan is outside the entity's ColorFix render window. Derive the same
    // static-world tag without mutating render state or classifying another draw.
    const auto current=getWetTag();
    uint32_t wet=0;
    if(current) {
      const int index=entity->m_nModelIndex, count=*reinterpret_cast<const int*>(0x40B818);
      const auto table=*reinterpret_cast<CBaseModelInfo***>(0x40B824);
      if(!table || index<0 || index>=count || !table[index] || table[index]->m_nType!=MODEL_INFO_SIMPLE)return reject("wet_model",id);
      // Preserve the acknowledged global-strength flag or the fallback strength.
      constexpr uint32_t classAndRoadMask = (0xffu << 24) | 0x100u;
      wet = (current & ~classAndRoadMask) | (2u << 24) | 0x200u;
      if(static_cast<CSimpleModelInfo*>(table[index])->m_nFlags.bIsRoad)wet|=0x100u;
    }
    if constexpr(!Trace)
      return catalog.deferVisibleGroups(id,e.captureGeneration,e.groups.size(),scan,transform,wet,0);
    vcmesh::RetainedCatalog::DeferMismatch failure;
    if(catalog.deferVisibleGroups<true>(id,e.captureGeneration,e.groups.size(),scan,transform,wet,0,&failure))return true;
    return reject(failure.reason,id,failure.stored,failure.input);
  }
public:
  bool deferOutdoorStatic(CEntity* entity) {
    return sectorDiagnostics?checkOutdoorStatic<true>(entity):checkOutdoorStatic<false>(entity);
  }
  static WorldMesh& get(){static WorldMesh* self=new WorldMesh;return *self;}
  bool installModule() { install();return installed; }
  bool isInstalled() const { return installed; }
  void flushOrdered() { std::lock_guard<std::recursive_mutex> lock(mutex); flushOrderedLocked(); }
  void setup() {
    if(eventsRegistered)return;
    eventsRegistered=true;
    wchar_t exe[32768]{};GetModuleFileNameW(nullptr,exe,32768);root=std::filesystem::path(exe).parent_path();ini=vcconfig::path(root,L"WorldMeshVC.ini");
    char sectorStats[2]{};
    const auto envSize=GetEnvironmentVariableA("VC_SECTOR_FEED_STATS",sectorStats,sizeof(sectorStats));
    sectorDiagnostics=envSize?envSize==1 && sectorStats[0]=='1':
        worldmesh_ini::readIntW(L"Culling",L"SectorFeedDiagnostics",0,vcconfig::path(root,L"NoCull.ini").c_str())==1;
    std::error_code ec;std::filesystem::create_directories(root/L"logs",ec);
    char attributesOption[2]{};
    const auto attributesLength=GetEnvironmentVariableA("RTX_VC_API_LEGACY_VERTEX_ATTRIBUTES_V2",attributesOption,sizeof(attributesOption));
    requestOriginalVertexAttributes=attributesLength ? attributesLength==1 && attributesOption[0]=='1'
      : worldmesh_ini::readIntW(L"WorldMesh",L"LegacyVertexAttributesV2",0,ini.c_str())==1;
    char probeOption[2]{};
    requestProtocolProbe=GetEnvironmentVariableA("RTX_VC_API_V2_PROTOCOL_PROBE",probeOption,sizeof(probeOption))==1 && probeOption[0]=='1';
    if(requestProtocolProbe)log("v2_protocol_probe requested=1; pending first negotiated V2 mesh; intentional runtime rejection expected");
    log("legacyVertexAttributesV2 requested="+std::to_string(requestOriginalVertexAttributes)+"; requires exact three-hop capability 2");
    groupPolicy.apply(worldmesh_ini::readIntW(L"WorldMesh",L"SplitOpaqueStates",1,ini.c_str())!=0,[this]{clear();});
    log("WorldMeshVC retry candidate startup; material preflight=all; unsupported zero legacy material guard=1; retry=300/600/1200 frames; capture lifetime=1800 frames; SplitOpaqueStates="+std::to_string(groupPolicy.enabled()));
    log("WorldMeshVC startup; mode 0=native rendering with optional paired RTX skin 1=probe 2=API 3=retained");
#if defined(REMIXCORE_EMBEDDED_WORLDMESH)
    log("embedded in RemixCoreVC; host-owned lifecycle and direct Core services");
#else
    plugin::Events::initGameEvent += []{get().install();};
#endif
    plugin::Events::renderSceneEvent.before += []{get().begin();};
    plugin::Events::gameProcessEvent.before += []{
      auto& self=get();const auto now=GetTickCount64();
      if(now-self.lastViewPoll>1000){self.lastViewPoll=now;self.validation.poll(self.ini);}
      self.validation.tick();
    };
    plugin::Events::renderSceneEvent.after += []{get().end();};
    plugin::Events::restartGameEvent.before += []{get().validation.restore();get().clearForRestart();};
    plugin::Events::shutdownRwEvent.before += []{get().validation.restore();get().inScene=false;get().clear();get().closeOpaqueWorldState();};
    plugin::Events::d3dLostEvent.before += []{get().inScene=false;get().clear();get().closeOpaqueWorldState();get().ready=false;get().retainedReady=false;get().retainedFault=false;};
    plugin::Events::d3dResetEvent.after += []{get().clear();get().closeOpaqueWorldState();get().ready=false;get().retainedReady=false;get().retainedFault=false;};
  }
};
#if !defined(REMIXCORE_EMBEDDED_WORLDMESH)
struct Bootstrap{Bootstrap(){WorldMesh::get().setup();}} bootstrap;
#endif
}
#if defined(REMIXCORE_EMBEDDED_WORLDMESH)
namespace worldmesh {
bool g_hasPendingOrdered = false;
void flushOrderedImpl() { WorldMesh::get().flushOrdered(); }
void registerEvents() { WorldMesh::get().setup(); }
bool install() { registerEvents();return WorldMesh::get().installModule(); }
bool isInstalled() { return WorldMesh::get().isInstalled(); }
bool DeferOutdoorStatic(CEntity* entity) { return WorldMesh::get().deferOutdoorStatic(entity); }
}
#else
BOOL WINAPI DllMain(HINSTANCE module,DWORD reason,LPVOID){if(reason==DLL_PROCESS_ATTACH)DisableThreadLibraryCalls(module);return TRUE;}
#endif
