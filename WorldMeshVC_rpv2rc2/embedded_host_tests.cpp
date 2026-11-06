// Compile as an x86 console test. No Windows loader API, game or ASI is linked.
#define REMIXCORE_EMBEDDED_WORLDMESH 1
#include "core_host_client.h"
#include <cassert>
#include <type_traits>

static_assert(sizeof(DirectMaterialSnapshotV1) == 28);
static_assert(std::is_same_v<DirectMaterialSnapshotV1, vccorematerial::Snapshot>);
namespace {
int entity = 0;
vccorehost::EntityRenderInterceptor owner = nullptr;
void __fastcall native(void* value, void*) { assert(value == &entity); ++entity; }
void __cdecl intercept(void* value, vccorehost::NativeEntityRender original) { original(value, nullptr); }
}
extern "C" {
int __cdecl RemixCoreVC_GetWorldMeshModePreview(const wchar_t* path) { return path[0] == L'W' ? 3 : -1; }
unsigned __cdecl RemixCoreVC_GetCurrentWetTag() { return 0x102; }
void __cdecl RemixCoreVC_ClassifyEntityV1(void* value) { assert(value == &entity); ++entity; }
int __cdecl RemixCoreVC_RegisterEntityRenderV1(unsigned version, vccorehost::EntityRenderInterceptor callback) {
  if(version != 1 || !callback || (owner && owner != callback)) return 0;
  owner = callback;return 1;
}
vccorehost::NativeEntityRender __cdecl RemixCoreVC_GetOwnedEntityRenderV1(vccorehost::EntityRenderInterceptor expected) {
  return expected && expected == owner ? &native : nullptr;
}
int __cdecl RemixCoreVC_BeginDirectMaterialStateV1(unsigned version, DirectMaterialSnapshotV1* value) {
  if(version != 1 || !value || value->size != 28) return -1;
  value->rgba = 0x12345678;value->wetSurfaceFlags = 0x100;return 1;
}
int __cdecl RemixCoreVC_RestoreDirectMaterialStateV1(unsigned version, const DirectMaterialSnapshotV1* value) {
  return version == 1 && value->version == 1 && value->rgba == 0x12345678 && value->wetSurfaceFlags == 0x100 ? 1 : -1;
}
int __cdecl RemixCoreVC_EvaluatePendingMaterialColorV1(unsigned version, unsigned* value) {
  if(version != 1 || !value) return -1;*value = 0xaabbccdd;return 1;
}
int __cdecl RemixCoreVC_CompleteDirectMaterialDrawV1(unsigned version) { return version == 1 ? 1 : -1; }
}
int main() {
  const auto api = vccorehost::services();
  assert(api.modePreview(L"WorldMeshVC.ini") == 3 && api.wetTag() == 0x102);
  api.classifyEntity(&entity);
  assert(!api.ownedEntityRender(&intercept));
  assert(api.registerEntityRender(1, &intercept) == 1);
  assert(api.registerEntityRender(1, &intercept) == 1);
  assert(api.registerEntityRender(2, &intercept) == 0);
  owner(&entity, api.ownedEntityRender(&intercept));
  assert(entity == 2);
  vccorematerial::Snapshot snapshot{};
  assert(api.materialBegin(1, &snapshot) == 1 && api.materialRestore(1, &snapshot) == 1);
  unsigned factor = 0;
  assert(api.materialPending(1, &factor) == 1 && factor == 0xaabbccdd);
  assert(api.materialComplete(1) == 1 && api.materialComplete(0) == -1);
}
