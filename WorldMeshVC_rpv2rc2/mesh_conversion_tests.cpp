#include "mesh_conversion.h"
#include <cstdlib>
#include <iostream>
#include <limits>

static size_t checks = 0;
#define CHECK(expr) do { ++checks; if (!(expr)) { std::cerr << "FAIL line " << __LINE__ << ": " #expr << '\n'; std::exit(1); } } while (0)
static bool Near(float a, float b) { return std::abs(a-b) < 1e-5f; }
int main() {
  using namespace vcmesh;
  Vertex vertices[] = {
    {{0,0,0},{0,0,2},{0,0},PackRGBA(0x12,0x34,0x56,0x78)},
    {{2,0,0},{0,0,2},{1,0},0xffffffff},
    {{0,2,0},{0,0,2},{0,1},0xffffffff},
    {{0,0,1},{0,0,2},{1,1},0xffffffff}
  };
  Triangle triangles[] = {{{0,1,2},1},{{0,3,1},0},{{0,1,2},1}};
  Input input{vertices,4,triangles,3,2,false};
  auto result = Convert(input);
  CHECK(result); CHECK(result.surfaces.size() == 2);
  CHECK(result.surfaces[0].materialIndex == 1); CHECK(result.surfaces[1].materialIndex == 0);
  CHECK(result.surfaces[0].vertices.size() == 3); CHECK(result.surfaces[0].indices.size() == 6);
  CHECK(result.surfaces[0].indices == std::vector<uint32_t>({0,1,2,0,1,2}));
  CHECK(result.surfaces[1].indices == std::vector<uint32_t>({0,1,2}));
  CHECK(result.surfaces[1].vertices[1].position[2] == 1);
  // Face areas: first/repeated XY each cross Z=4, XZ cross Y=2.
  CHECK(Near(result.surfaces[0].vertices[0].normal[1],float(2/std::sqrt(68.0))));
  CHECK(Near(result.surfaces[0].vertices[0].normal[2],float(8/std::sqrt(68.0))));
  CHECK(Near(result.surfaces[1].vertices[0].normal[2],result.surfaces[0].vertices[0].normal[2]));
  CHECK(result.surfaces[0].vertices[0].color == 0x78123456);
  CHECK(result.surfaces[0].vertices[1].uv[0] == 1);
  // Two perpendicular faces sharing vertices must retain their hard corner
  // when the original geometry omitted normals (the raster path was flat).
  input.missingNormals = MissingNormals::FlatWhenMissing;
  auto flat = Convert(input);
  CHECK(flat); CHECK(flat.surfaces.size() == 2);
  CHECK(flat.surfaces[0].vertices.size() == 6);
  CHECK(flat.surfaces[0].indices == std::vector<uint32_t>({0,1,2,3,4,5}));
  CHECK(Near(flat.surfaces[0].vertices[0].normal[1],0));
  CHECK(Near(flat.surfaces[0].vertices[0].normal[2],1));
  CHECK(Near(flat.surfaces[1].vertices[0].normal[1],1));
  CHECK(Near(flat.surfaces[1].vertices[0].normal[2],0));
  CHECK(flat.surfaces[0].vertices[3].color == vertices[0].color);
  CHECK(flat.surfaces[0].vertices[4].uv[0] == vertices[1].uv[0]);
  // Verify the corner remains hard even within a single material surface.
  triangles[1].material = 1;
  flat = Convert(input); CHECK(flat); CHECK(flat.surfaces.size() == 1);
  CHECK(flat.surfaces[0].vertices.size() == 9);
  CHECK(Near(flat.surfaces[0].vertices[0].normal[2],1));
  CHECK(Near(flat.surfaces[0].vertices[3].normal[1],1));
  Limits flatLimits; flatLimits.maxOutputVertices = 8;
  flat = Convert(input,flatLimits); CHECK(flat.error == Error::BudgetExceeded); CHECK(flat.surfaces.empty());
  flatLimits.maxOutputVertices = 9; CHECK(Convert(input,flatLimits));
  input.hasNormals = true;
  flat = Convert(input); CHECK(flat); CHECK(flat.surfaces[0].vertices.size() == 4);
  CHECK(Near(flat.surfaces[0].vertices[3].normal[2],1));
  input.hasNormals = false; input.missingNormals = MissingNormals::AreaWeighted; triangles[1].material = 0;
  input.hasNormals = true;
  result = Convert(input); CHECK(result); CHECK(Near(result.surfaces[0].vertices[0].normal[2],1));
  input.hasNormals = false;
  auto bad = input; bad.vertexCount = 0; CHECK(Convert(bad).error == Error::EmptyInput);
  bad = input; bad.vertices = nullptr; CHECK(Convert(bad).error == Error::NullInput);
  if (SIZE_MAX > UINT32_MAX) { bad = input; bad.vertexCount = size_t(UINT32_MAX)+1; CHECK(Convert(bad).error == Error::IndexOverflow); }
  bad = input; bad.triangleCount = SIZE_MAX; CHECK(Convert(bad).error == Error::IndexOverflow);
  bad = input; bad.materialCount = 0; CHECK(Convert(bad).error == Error::InvalidMaterial);
  triangles[1].indices[2] = 99; result = Convert(input);
  CHECK(result.error == Error::InvalidIndex); CHECK(result.surfaces.empty()); triangles[1].indices[2] = 1;
  triangles[1].material = 99; CHECK(Convert(input).error == Error::InvalidMaterial); triangles[1].material = 0;
  vertices[0].position[0] = std::numeric_limits<float>::infinity(); CHECK(Convert(input).error == Error::NonFiniteVertex); vertices[0].position[0] = 0;
  vertices[0].uv[1] = std::numeric_limits<float>::quiet_NaN(); CHECK(Convert(input).error == Error::NonFiniteVertex); vertices[0].uv[1] = 0;
  input.hasNormals = true; vertices[0].normal[2] = 0; CHECK(Convert(input).error == Error::InvalidNormal);
  vertices[0].normal[2] = std::numeric_limits<float>::infinity(); CHECK(Convert(input).error == Error::NonFiniteVertex);
  vertices[0].normal[2] = 2; input.hasNormals = false;
  Limits limits;
  limits.maxOutputVertices = 5; result = Convert(input,limits); CHECK(result.error == Error::BudgetExceeded); CHECK(result.surfaces.empty());
  limits = {}; limits.maxOutputIndices = 8; CHECK(Convert(input,limits).error == Error::BudgetExceeded);
  limits = {}; limits.maxSurfaces = 1; CHECK(Convert(input,limits).error == Error::BudgetExceeded);
  limits = {}; limits.maxInputVertices = 3; CHECK(Convert(input,limits).error == Error::BudgetExceeded);
  limits = {}; limits.maxInputTriangles = 2; CHECK(Convert(input,limits).error == Error::BudgetExceeded);
  limits = {}; limits.maxOutputVertices = 6; limits.maxOutputIndices = 9; limits.maxSurfaces = 2; CHECK(Convert(input,limits));
  triangles[2] = {{0,0,1},1}; result = Convert(input); CHECK(result); CHECK(result.skippedDegenerate == 1); CHECK(result.surfaces[0].indices.size() == 3);
  // Collinear but distinct indices must also be skipped.
  vertices[3].position[0] = 1; vertices[3].position[2] = 0;
  result = Convert(input); CHECK(result); CHECK(result.skippedDegenerate == 2);
  bad = input; bad.triangles = &triangles[1]; bad.triangleCount = 2; CHECK(Convert(bad).error == Error::NoValidTriangles);
  triangles[1] = {{0,2,1},1}; input.triangleCount = 2;
  result = Convert(input); CHECK(result); CHECK(Near(result.surfaces[0].vertices[0].normal[2],1));
  // Float-scale extremes must not overflow cross products or normalization.
  input.triangleCount = 1; vertices[1].position[0] = 1e30f; vertices[2].position[1] = 1e30f;
  result = Convert(input); CHECK(result); CHECK(Near(result.surfaces[0].vertices[0].normal[2],1));
  vertices[1].position[0] = 1e-30f; vertices[2].position[1] = 1e-30f;
  result = Convert(input); CHECK(result); CHECK(Near(result.surfaces[0].vertices[0].normal[2],1));
  float right[] = {0,1,0}, up[] = {-1,0,0}, at[] = {0,0,2}, pos[] = {10,20,30}, matrix[3][4]{};
  CHECK(ToRemixTransform(right,up,at,pos,matrix));
  const float p[] = {2,3,4}; float transformed[3]{};
  for (size_t row=0; row<3; ++row) { transformed[row]=matrix[row][3]; for(size_t col=0; col<3; ++col) transformed[row]+=matrix[row][col]*p[col]; }
  CHECK(Near(transformed[0],7)); CHECK(Near(transformed[1],22)); CHECK(Near(transformed[2],38));
  pos[0] = std::numeric_limits<float>::quiet_NaN(); CHECK(!ToRemixTransform(right,up,at,pos,matrix)); CHECK(matrix[0][3] == 10);
  CHECK(!ToRemixTransform(nullptr,up,at,pos,matrix));
  std::cout << "Passed " << checks << " checks\n";
}
