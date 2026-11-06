#pragma once
#include "core_host_api.h"
#if !defined(REMIXCORE_EMBEDDED_WORLDMESH)
#include <windows.h>
#endif

namespace vccorehost {
inline Services services() {
#if defined(REMIXCORE_EMBEDDED_WORLDMESH)
  // No ASI filename, export lookup, or separately loaded WorldMesh is needed.
  return linkedServices();
#else
  Services api;
  const auto core = GetModuleHandleW(L"RemixCoreVC.asi");
  if (!core) return api;
  api.modePreview = reinterpret_cast<decltype(api.modePreview)>(GetProcAddress(core, "RemixCoreVC_GetWorldMeshModePreview"));
  api.wetTag = reinterpret_cast<decltype(api.wetTag)>(GetProcAddress(core, "RemixCoreVC_GetCurrentWetTag"));
  api.classifyEntity = reinterpret_cast<decltype(api.classifyEntity)>(GetProcAddress(core, "RemixCoreVC_ClassifyEntityV1"));
  api.registerEntityRender = reinterpret_cast<decltype(api.registerEntityRender)>(GetProcAddress(core, "RemixCoreVC_RegisterEntityRenderV1"));
  api.ownedEntityRender = reinterpret_cast<decltype(api.ownedEntityRender)>(GetProcAddress(core, "RemixCoreVC_GetOwnedEntityRenderV1"));
  api.materialBegin = reinterpret_cast<decltype(api.materialBegin)>(GetProcAddress(core, "RemixCoreVC_BeginDirectMaterialStateV1"));
  api.materialRestore = reinterpret_cast<decltype(api.materialRestore)>(GetProcAddress(core, "RemixCoreVC_RestoreDirectMaterialStateV1"));
  api.materialPending = reinterpret_cast<decltype(api.materialPending)>(GetProcAddress(core, "RemixCoreVC_EvaluatePendingMaterialColorV1"));
  api.materialComplete = reinterpret_cast<decltype(api.materialComplete)>(GetProcAddress(core, "RemixCoreVC_CompleteDirectMaterialDrawV1"));
  return api;
#endif
}
}
