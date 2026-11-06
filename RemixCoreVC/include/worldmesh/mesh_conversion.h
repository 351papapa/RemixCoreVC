#pragma once

// Pure CPU conversion. Deliberately independent of SDK binary struct layouts.
// The adapter must copy RW fields and zero-initialize remixapi_HardcodedVertex padding.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace vcmesh {
struct Vertex { float position[3], normal[3], uv[2]; uint32_t color; };
struct Triangle { uint32_t indices[3], material; };
enum class MissingNormals { AreaWeighted, FlatWhenMissing };
struct Input {
  const Vertex* vertices = nullptr;
  size_t vertexCount = 0;
  const Triangle* triangles = nullptr;
  size_t triangleCount = 0;
  uint32_t materialCount = 0;
  bool hasNormals = false;
  MissingNormals missingNormals = MissingNormals::AreaWeighted;
  // Requires negotiated V2 metadata downstream. Preserve source index sharing
  // and original normal bits; absent normal bytes are deterministic, not a tag.
  bool preserveSourceAttributes = false;
};
struct Limits {
  size_t maxInputVertices = 1000000;
  size_t maxInputTriangles = 1000000;
  size_t maxOutputVertices = 2000000;
  size_t maxOutputIndices = 3000000;
  size_t maxSurfaces = 4096;
};
struct Surface {
  std::vector<Vertex> vertices;
  std::vector<uint32_t> indices;
  uint32_t materialIndex = 0;
};
enum class Error { None, EmptyInput, NullInput, BudgetExceeded, IndexOverflow,
                   NonFiniteVertex, InvalidNormal, InvalidIndex, InvalidMaterial,
                   NoValidTriangles, AllocationFailure };
struct Result {
  std::vector<Surface> surfaces;
  size_t skippedDegenerate = 0;
  Error error = Error::None;
  explicit operator bool() const { return error == Error::None; }
};
// RwRGBA bytes are RGBA; Remix/D3D color is 0xAARRGGBB (BGRA in memory).
inline uint32_t PackRGBA(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
  return (uint32_t(a) << 24) | (uint32_t(r) << 16) | (uint32_t(g) << 8) | b;
}
inline bool ToRemixTransform(const float* right, const float* up, const float* at,
                             const float* pos, float (&out)[3][4]) {
  if (!right || !up || !at || !pos) return false;
  for (size_t i = 0; i < 3; ++i)
    if (!std::isfinite(right[i]) || !std::isfinite(up[i]) ||
        !std::isfinite(at[i]) || !std::isfinite(pos[i])) return false;
  for (size_t i = 0; i < 3; ++i) {
    out[i][0] = right[i]; out[i][1] = up[i];
    out[i][2] = at[i]; out[i][3] = pos[i];
  }
  return true;
}
namespace detail {
struct Vec { double x = 0, y = 0, z = 0; };
inline double LengthSquared(Vec v) { return v.x*v.x + v.y*v.y + v.z*v.z; }
inline Vec FaceNormal(const Vertex& a, const Vertex& b, const Vertex& c) {
  const double x1 = double(b.position[0])-a.position[0];
  const double y1 = double(b.position[1])-a.position[1];
  const double z1 = double(b.position[2])-a.position[2];
  const double x2 = double(c.position[0])-a.position[0];
  const double y2 = double(c.position[1])-a.position[1];
  const double z2 = double(c.position[2])-a.position[2];
  return {y1*z2-z1*y2, z1*x2-x1*z2, x1*y2-y1*x2};
}
inline void SetNormal(Vertex& v, Vec n) {
  const double inverse = 1.0/std::sqrt(LengthSquared(n));
  v.normal[0] = float(n.x*inverse);
  v.normal[1] = float(n.y*inverse);
  v.normal[2] = float(n.z*inverse);
}
inline Result Fail(Error error) { Result r; r.error = error; return r; }
} // namespace detail

// Input arrays must contain the declared counts. Output is all-or-nothing on
// errors. Zero-area triangles are skipped; bad indices/materials are errors.
// Surfaces and vertices retain first-use order and winding. By default, missing
// normals are averaged across material boundaries without welding source vertices
// (UV seams). FlatWhenMissing duplicates each triangle's corners, matching the
// per-face shading of an original draw without vertex normals. Existing normals
// are normalized and preserved regardless of missingNormals.
// preserveSourceAttributes is a separate negotiated V2 path: original normal
// bits survive and missing normals remain absent through explicit downstream metadata.
inline Result Convert(const Input& in, const Limits& limits = {}) {
  using namespace detail;
  if (!in.vertexCount || !in.triangleCount) return Fail(Error::EmptyInput);
  if (!in.vertices || !in.triangles) return Fail(Error::NullInput);
  if (in.vertexCount > UINT32_MAX || in.triangleCount > SIZE_MAX/3)
    return Fail(Error::IndexOverflow);
  if (in.vertexCount > limits.maxInputVertices ||
      in.triangleCount > limits.maxInputTriangles) return Fail(Error::BudgetExceeded);
  if (!in.materialCount) return Fail(Error::InvalidMaterial);
  try {
    for (size_t i = 0; i < in.vertexCount; ++i) {
      const Vertex& v = in.vertices[i];
      for (float p : v.position) if (!std::isfinite(p)) return Fail(Error::NonFiniteVertex);
      for (float u : v.uv) if (!std::isfinite(u)) return Fail(Error::NonFiniteVertex);
      if (in.hasNormals) {
        for (float n : v.normal) if (!std::isfinite(n)) return Fail(Error::NonFiniteVertex);
        if (LengthSquared({v.normal[0],v.normal[1],v.normal[2]}) == 0)
          return Fail(Error::InvalidNormal);
      }
    }
    const bool flat = !in.hasNormals && in.missingNormals == MissingNormals::FlatWhenMissing && !in.preserveSourceAttributes;
    std::vector<Vec> sums, fallback;
    if (!in.hasNormals && !flat && !in.preserveSourceAttributes) { sums.resize(in.vertexCount); fallback.resize(in.vertexCount); }
    Result result;
    // First pass validates every triangle before producing any output.
    for (size_t i = 0; i < in.triangleCount; ++i) {
      const Triangle& t = in.triangles[i];
      for (uint32_t index : t.indices) if (index >= in.vertexCount) return Fail(Error::InvalidIndex);
      if (t.material >= in.materialCount) return Fail(Error::InvalidMaterial);
      const Vec n = FaceNormal(in.vertices[t.indices[0]], in.vertices[t.indices[1]], in.vertices[t.indices[2]]);
      if (LengthSquared(n) == 0) { ++result.skippedDegenerate; continue; }
      if (!in.hasNormals && !flat && !in.preserveSourceAttributes) for (uint32_t index : t.indices) {
        Vec& sum = sums[index]; sum.x += n.x; sum.y += n.y; sum.z += n.z;
        if (LengthSquared(fallback[index]) == 0) fallback[index] = n;
      }
    }
    if (result.skippedDegenerate == in.triangleCount) return Fail(Error::NoValidTriangles);
    const size_t validCount = in.triangleCount-result.skippedDegenerate;
    if (validCount > limits.maxOutputIndices/3) return Fail(Error::BudgetExceeded);
    // V2 must not broaden admission merely because missing normals no longer
    // expand every face. Apply the old flat output budget before remapping.
    if(in.preserveSourceAttributes && !in.hasNormals &&
       in.missingNormals==MissingNormals::FlatWhenMissing &&
       validCount>limits.maxOutputVertices/3)return Fail(Error::BudgetExceeded);
    std::unordered_map<uint32_t, size_t> materialToSurface;
    std::vector<std::unordered_map<uint32_t,uint32_t>> remaps;
    size_t totalVertices = 0;
    for (size_t i = 0; i < in.triangleCount; ++i) {
      const Triangle& t = in.triangles[i];
      const Vec faceNormal = FaceNormal(in.vertices[t.indices[0]], in.vertices[t.indices[1]], in.vertices[t.indices[2]]);
      if (LengthSquared(faceNormal) == 0) continue;
      auto found = materialToSurface.find(t.material);
      size_t surfaceIndex;
      if (found == materialToSurface.end()) {
        surfaceIndex = result.surfaces.size();
        if (surfaceIndex >= limits.maxSurfaces || surfaceIndex >= UINT32_MAX) return Fail(Error::BudgetExceeded);
        materialToSurface.emplace(t.material,surfaceIndex);
        result.surfaces.emplace_back(); result.surfaces.back().materialIndex = t.material;
        remaps.emplace_back();
      } else surfaceIndex = found->second;
      auto& surface = result.surfaces[surfaceIndex];
      auto& remap = remaps[surfaceIndex];
      for (uint32_t oldIndex : t.indices) {
        auto vertex = flat ? remap.end() : remap.find(oldIndex);
        uint32_t newIndex;
        if (vertex == remap.end()) {
          if (totalVertices >= limits.maxOutputVertices) return Fail(Error::BudgetExceeded);
          if (surface.vertices.size() >= UINT32_MAX) return Fail(Error::IndexOverflow);
          newIndex = uint32_t(surface.vertices.size());
          Vertex v = in.vertices[oldIndex];
          if(in.preserveSourceAttributes){
            if(!in.hasNormals)for(auto& component:v.normal)component=0.0f;
          }else{
            Vec n = in.hasNormals ? Vec{v.normal[0],v.normal[1],v.normal[2]} : (flat ? faceNormal : sums[oldIndex]);
            // Opposing faces may cancel exactly; use the first incident face.
            if (LengthSquared(n) == 0) n = fallback[oldIndex];
            SetNormal(v,n);
          }
          surface.vertices.push_back(v);
          if (!flat) remap.emplace(oldIndex,newIndex);
          ++totalVertices;
        } else newIndex = vertex->second;
        surface.indices.push_back(newIndex);
      }
    }
    return result;
  } catch (const std::bad_alloc&) { return Fail(Error::AllocationFailure); }
    catch (const std::length_error&) { return Fail(Error::AllocationFailure); }
}
} // namespace vcmesh
