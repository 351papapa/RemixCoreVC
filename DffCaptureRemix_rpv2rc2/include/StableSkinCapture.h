#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d9.h>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "../../WorldMeshVC_rpv2rc2/bridge_remix_api.h"
#include "../../WorldMeshVC_rpv2rc2/capture_skeleton.h"

namespace dff_stable_skin {

// ReVC's RpGeometry stores a ResEntry before the SDK's ignoredSurfaceProps
// field. The skin fields used here are all before that divergence.
struct GeometryVC {
  RwObject object;
  uint32_t flags;
  uint16_t locked;
  int16_t refs;
  int32_t trianglesCount, verticesCount, morphCount, uvCount;
  RpMaterialList materials;
  RpTriangle* triangles;
  RwRGBA* colors;
  RwTexCoords* uv[8];
  RpMeshHeader* mesh;
  RwResEntry* entry;
  RpMorphTarget* morph;
};
static_assert(offsetof(GeometryVC, entry) == 0x58, "VC geometry ResEntry offset");
static_assert(offsetof(GeometryVC, morph) == 0x5c, "VC geometry morph offset");
static_assert(sizeof(remixapi_HardcodedVertex) == 64, "Remix hardcoded vertex ABI");

struct Surface {
  int surface = -1;
  int material = -1;
  uint64_t meshHash = 0;
  uint64_t materialHash = 0;
  uint32_t vertices = 0;
  uint32_t indices = 0;
};

struct Result {
  bool attempted = false;
  std::vector<Surface> surfaces;
  std::string error;
};

inline bool Readable(const void* pointer, size_t bytes) {
  uintptr_t current = reinterpret_cast<uintptr_t>(pointer);
  const uintptr_t end = current + bytes;
  if (!current || !bytes || end < current) return false;
  while (current < end) {
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(reinterpret_cast<void*>(current), &info, sizeof(info)) ||
        info.State != MEM_COMMIT || (info.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
      return false;
    }
    const uintptr_t next =
        reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize;
    if (next <= current) return false;
    current = next;
  }
  return true;
}

inline bool NativeRead(void*, vcskin::Ptr address, void* output, size_t size) {
#if defined(_M_IX86)
  __try {
    std::memcpy(output, reinterpret_cast<const void*>(address), size);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
#else
  if (!Readable(reinterpret_cast<const void*>(address), size)) return false;
  std::memcpy(output, reinterpret_cast<const void*>(address), size);
  return true;
#endif
}

inline vcskin::Memory SkinMemory() {
  return {nullptr, &NativeRead};
}

inline bool TextureHash(remixapi_Interface& api, RpMaterial* material,
                        uint64_t& hash, std::string& error) {
  hash = 0;
  if (!material) {
    error = "surface material is null";
    return false;
  }
  if (!Readable(material, sizeof(*material))) {
    error = "surface material is unreadable";
    return false;
  }
  if (!material->texture) return true;
  if (!Readable(material->texture, sizeof(*material->texture)) ||
      !Readable(material->texture->raster, sizeof(*material->texture->raster))) {
    error = "texture or raster is unreadable";
    return false;
  }
  if (!api.dxvk_GetTextureHash) {
    error = "Remix texture hash API is unavailable";
    return false;
  }
  if (!Readable(reinterpret_cast<const void*>(0xA0D8B0), sizeof(int))) {
    error = "VC raster extension global is unreadable";
    return false;
  }
  const int offset = *reinterpret_cast<int*>(0xA0D8B0);
  if (offset < int(sizeof(RwRaster)) || offset > 4096) {
    error = "VC raster extension offset is invalid";
    return false;
  }
  auto extension =
      reinterpret_cast<unsigned char*>(material->texture->raster) + offset;
  if (!Readable(extension, sizeof(IUnknown*))) {
    error = "D3D texture wrapper is unreadable";
    return false;
  }
  auto texture8 = *reinterpret_cast<IUnknown**>(extension);
  if (!texture8) {
    error = "D3D texture wrapper is null";
    return false;
  }
  IDirect3DTexture9* texture9 = nullptr;
  const HRESULT query = texture8->QueryInterface(
      __uuidof(IDirect3DTexture9), reinterpret_cast<void**>(&texture9));
  if (FAILED(query) || !texture9) {
    if (texture9) texture9->Release();
    error = "raster does not expose IDirect3DTexture9";
    return false;
  }
  const auto status = api.dxvk_GetTextureHash(texture9, &hash);
  texture9->Release();
  if (status != REMIXAPI_ERROR_CODE_SUCCESS || !hash) {
    error = "Remix could not hash the material texture";
    return false;
  }
  return true;
}

inline Result Capture(remixapi_Interface& api, RpAtomic* atomic) {
  Result result;
  result.attempted = true;
  if (!atomic || !atomic->geometry) {
    result.error = "atomic or geometry is null";
    return result;
  }
  auto geometry = reinterpret_cast<GeometryVC*>(atomic->geometry);
  if (!Readable(geometry, sizeof(*geometry))) {
    result.error = "VC geometry is unreadable";
    return result;
  }
  if (geometry->locked || geometry->morphCount != 1 ||
      geometry->verticesCount <= 0 || geometry->verticesCount > 65536 ||
      geometry->uvCount > 1 || !geometry->materials.numMaterials ||
      geometry->materials.numMaterials > 128 ||
      !Readable(geometry->morph, sizeof(*geometry->morph)) ||
      !Readable(geometry->materials.materials,
                size_t(geometry->materials.numMaterials) * sizeof(RpMaterial*)) ||
      !Readable(geometry->morph->verts,
                size_t(geometry->verticesCount) * sizeof(RwV3d))) {
    result.error = "VC geometry does not have a capturable bind surface";
    return result;
  }
  if (geometry->uvCount &&
      !Readable(geometry->uv[0],
                size_t(geometry->verticesCount) * sizeof(RwTexCoords))) {
    result.error = "geometry UVs are unreadable";
    return result;
  }
  const auto mesh = geometry->mesh;
  if (!Readable(mesh, sizeof(*mesh)) || mesh->flags > 1 ||
      mesh->firstMeshOffset || !mesh->numMeshes || mesh->numMeshes > 128 ||
      mesh->totalIndicesInMesh > 192000) {
    result.error = "geometry mesh header is unsupported";
    return result;
  }
  const auto surfaces = reinterpret_cast<const RpMesh*>(mesh + 1);
  if (!Readable(surfaces, size_t(mesh->numMeshes) * sizeof(*surfaces))) {
    result.error = "geometry mesh list is unreadable";
    return result;
  }

  const auto memory = SkinMemory();
  vcskin::SkinView view;
  if (!Readable(reinterpret_cast<const void*>(0x78A0B4), sizeof(int32_t)) ||
      !Readable(reinterpret_cast<const void*>(0x78A0B8), sizeof(int32_t))) {
    result.error = "skin plugin offsets are unreadable";
    return result;
  }
  const auto viewStatus = vcskin::ReadView(
      memory, uint32_t(reinterpret_cast<uintptr_t>(atomic)),
      *reinterpret_cast<int32_t*>(0x78A0B4),
      *reinterpret_cast<int32_t*>(0x78A0B8), view);
  if (viewStatus != vcskin::Failure::None) {
    result.error = "skin view validation failed";
    return result;
  }
  vcskin::Influences influences;
  if (vcskin::CopyInfluences(memory, view, geometry->verticesCount,
                             influences) != vcskin::Failure::None) {
    result.error = "skin weights or bone indices are invalid";
    return result;
  }
  std::vector<vcskin::Joint> joints;
  if (vcskin::CopyCaptureSkeleton(memory, view, joints) !=
      vcskin::Failure::None) {
    result.error = "skin skeleton metadata is invalid";
    return result;
  }

  std::vector<remixapi_HardcodedVertex> vertices(geometry->verticesCount);
  for (int i = 0; i < geometry->verticesCount; ++i) {
    std::memcpy(vertices[i].position, &geometry->morph->verts[i],
                sizeof(vertices[i].position));
    if (geometry->uvCount) {
      std::memcpy(vertices[i].texcoord, &geometry->uv[0][i],
                  sizeof(vertices[i].texcoord));
    }
    for (float value : vertices[i].position) {
      if (!std::isfinite(value)) {
        result.error = "bind vertex contains a non-finite position";
        return result;
      }
    }
    for (float value : vertices[i].texcoord) {
      if (!std::isfinite(value)) {
        result.error = "bind vertex contains a non-finite UV";
        return result;
      }
    }
  }

  uint32_t totalIndices = 0;
  for (uint32_t index = 0; index < mesh->numMeshes; ++index) {
    const auto& source = surfaces[index];
    if (!source.numIndices || source.numIndices > mesh->totalIndicesInMesh ||
        !Readable(source.indices, size_t(source.numIndices) * sizeof(uint16_t))) {
      result.error = "surface indices are unreadable";
      return result;
    }
    totalIndices += source.numIndices;
    if (totalIndices > mesh->totalIndicesInMesh) {
      result.error = "surface indices exceed the mesh header";
      return result;
    }
    int materialIndex = -1;
    for (int candidate = 0; candidate < geometry->materials.numMaterials;
         ++candidate) {
      if (source.material == geometry->materials.materials[candidate]) {
        materialIndex = candidate;
        break;
      }
    }
    if (materialIndex < 0) {
      result.error = "surface material is absent from the geometry";
      return result;
    }
    uint64_t materialHash = 0;
    if (!TextureHash(api, source.material, materialHash, result.error))
      return result;
    vcskin::Surface prepared;
    // The native world/skinned path renders these bind surfaces with
    // D3DCULL_NONE. PrepareSurface therefore preserves source winding.
    if (!vcskin::PrepareSurface(vertices, source.indices, source.numIndices,
                                mesh->flags, D3DCULL_NONE, influences,
                                materialHash, joints, prepared)) {
      result.error = "stable skin surface preparation failed";
      return result;
    }
    result.surfaces.push_back(
        {int(index), materialIndex, prepared.key, materialHash,
         uint32_t(prepared.vertices.size()),
         uint32_t(prepared.indices.size())});
  }
  if (totalIndices != mesh->totalIndicesInMesh) {
    result.error = "surface index count does not match the mesh header";
    result.surfaces.clear();
  }
  return result;
}

}  // namespace dff_stable_skin
