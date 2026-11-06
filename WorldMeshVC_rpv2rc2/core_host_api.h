#pragma once
#include "core_material_client.h"

// Shared by the host definitions and the embedded WorldMesh translation unit.
// Keep the direct-call types identical instead of casting between two ABI structs.
using DirectMaterialSnapshotV1 = vccorematerial::Snapshot;
namespace vccorehost {
using NativeEntityRender = void(__fastcall*)(void*, void*);
using EntityRenderInterceptor = void(__cdecl*)(void*, NativeEntityRender);
struct Services {
  int (__cdecl* modePreview)(const wchar_t*) = nullptr;
  unsigned (__cdecl* wetTag)() = nullptr;
  void (__cdecl* classifyEntity)(void*) = nullptr;
  int (__cdecl* registerEntityRender)(unsigned, EntityRenderInterceptor) = nullptr;
  NativeEntityRender (__cdecl* ownedEntityRender)(EntityRenderInterceptor) = nullptr;
  vccorematerial::Begin materialBegin = nullptr;
  vccorematerial::Restore materialRestore = nullptr;
  vccorematerial::Pending materialPending = nullptr;
  vccorematerial::Complete materialComplete = nullptr;
};
}

// MSVC requires the first declaration to agree with the exported definition.
// Embedded clients call the same image directly; standalone clients resolve it
// dynamically, so neither client needs dllimport or an import library.
#if defined(REMIXCORE_HOST_API_EXPORTS)
#define VCCOREHOST_API __declspec(dllexport)
#else
#define VCCOREHOST_API
#endif
extern "C" {
VCCOREHOST_API int __cdecl RemixCoreVC_GetWorldMeshModePreview(const wchar_t* iniPath);
VCCOREHOST_API unsigned __cdecl RemixCoreVC_GetCurrentWetTag();
VCCOREHOST_API void __cdecl RemixCoreVC_ClassifyEntityV1(void* entity);
VCCOREHOST_API int __cdecl RemixCoreVC_RegisterEntityRenderV1(unsigned version, vccorehost::EntityRenderInterceptor interceptor);
VCCOREHOST_API vccorehost::NativeEntityRender __cdecl RemixCoreVC_GetOwnedEntityRenderV1(vccorehost::EntityRenderInterceptor expected);
VCCOREHOST_API int __cdecl RemixCoreVC_BeginDirectMaterialStateV1(unsigned version, DirectMaterialSnapshotV1* snapshot);
VCCOREHOST_API int __cdecl RemixCoreVC_RestoreDirectMaterialStateV1(unsigned version, const DirectMaterialSnapshotV1* snapshot);
VCCOREHOST_API int __cdecl RemixCoreVC_EvaluatePendingMaterialColorV1(unsigned version, unsigned* factor);
VCCOREHOST_API int __cdecl RemixCoreVC_CompleteDirectMaterialDrawV1(unsigned version);
}
#undef VCCOREHOST_API

namespace vccorehost {
inline Services linkedServices() {
  return {&RemixCoreVC_GetWorldMeshModePreview, &RemixCoreVC_GetCurrentWetTag,
    &RemixCoreVC_ClassifyEntityV1, &RemixCoreVC_RegisterEntityRenderV1,
    &RemixCoreVC_GetOwnedEntityRenderV1, &RemixCoreVC_BeginDirectMaterialStateV1,
    &RemixCoreVC_RestoreDirectMaterialStateV1, &RemixCoreVC_EvaluatePendingMaterialColorV1,
    &RemixCoreVC_CompleteDirectMaterialDrawV1};
}
}
