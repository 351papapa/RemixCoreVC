#define NOMINMAX
#include "legacy_attributes.h"
#include "mesh_conversion.h"
#include <cstdlib>
#include <cstring>
#include <iostream>
static unsigned checks=0;
#define CHECK(x) do{++checks;if(!(x)){std::cerr<<"FAIL "<<__LINE__<<": " #x "\n";std::exit(1);}}while(0)
static void SameAttributes(const vcmesh::Vertex& original,const vcmesh::Vertex& emitted,bool hasNormal){
  CHECK(std::memcmp(original.position,emitted.position,12)==0);
  CHECK(std::memcmp(original.uv,emitted.uv,8)==0);CHECK(original.color==emitted.color);
  if(hasNormal)CHECK(std::memcmp(original.normal,emitted.normal,12)==0);
  else {const float zero[3]{};CHECK(std::memcmp(emitted.normal,zero,12)==0);}
}
int main(){
  using namespace vcattributes;using namespace vcmesh;
  const char version[]={'2',0},unterminated[]={'2','x'},wrong[]={'1',0};
  CHECK(std::strcmp(ClientCapability,"vc.client.legacyVertexAttributesVersion")==0);
  CHECK(AcceptCapability(true,true,2,version,2));
  CHECK(!AcceptCapability(false,true,2,version,2));CHECK(!AcceptCapability(true,false,2,version,2));
  for(uint32_t actual:{0u,1u,3u,UINT32_MAX})CHECK(!AcceptCapability(true,true,actual,version,2));
  CHECK(!AcceptCapability(true,true,2,version,1));CHECK(!AcceptCapability(true,true,2,nullptr,2));
  CHECK(!AcceptCapability(true,true,2,unterminated,2));CHECK(!AcceptCapability(true,true,2,wrong,2));
  // Capability transitions must clear all generations before changing capture mode.
  Mode mode;unsigned clearCount=0;bool expectedOld=false;std::vector<int> pending{1},ready{2},retained{3};
  auto clear=[&]{CHECK(mode.active==expectedOld);pending.clear();ready.clear();retained.clear();++clearCount;};
  CHECK(!mode.apply(false,clear));CHECK(clearCount==0);CHECK(mode.apply(true,clear));
  CHECK(mode.active);CHECK(pending.empty()&&ready.empty()&&retained.empty());CHECK(clearCount==1);
  CHECK(!mode.apply(true,clear));expectedOld=true;pending.push_back(4);ready.push_back(5);retained.push_back(6);
  CHECK(mode.apply(false,clear));CHECK(!mode.active);CHECK(clearCount==2);CHECK(pending.empty()&&ready.empty()&&retained.empty());
  CHECK(CaptureCompatible(false,false));CHECK(CaptureCompatible(true,true));
  CHECK(!CaptureCompatible(false,true));CHECK(!CaptureCompatible(true,false));
  const remixapi_LegacySurfaceIdentity originalIdentity{0x77,0x55,0x22,0x123400005678};
  for(uint32_t fvf:{0x142u,0x112u}){
    const auto record=MakeIdentity(originalIdentity,fvf);
    CHECK(std::memcmp(&record.identity,&originalIdentity,sizeof(originalIdentity))==0);
    CHECK(record.reserved==0);CHECK(record.vertexAttributeFlags==((fvf&0x10)?0u:1u));
  }
  // Original source-index topology is retained; identical tuple vertices with
  // different source indices are not welded. Normals have non-unit magnitude
  // and signed zero to prove V2 neither normalizes nor invents a sentinel.
  std::vector<Vertex> vertices={{{-0.0f,0,0},{-0.0f,0,2},{-0.0f,0},0xff123456},
    {{1,0,0},{0,0,3},{1,0},0x80123456},{{0,1,0},{0,0,4},{0,1},0x00123456},
    {{0,0,1},{0,2,0},{0,1},0xffffffff}};
  vertices.push_back(vertices[0]);
  std::vector<Triangle> triangles={{{0,1,2},0},{{0,3,1},0},{{4,1,2},0}};
  Input input{vertices.data(),vertices.size(),triangles.data(),triangles.size(),1,false,MissingNormals::FlatWhenMissing,true};
  for(bool present:{false,true}){
    input.hasNormals=present;auto result=Convert(input);CHECK(result);CHECK(result.surfaces.size()==1);
    const auto& surface=result.surfaces[0];CHECK(surface.vertices.size()==5);CHECK(surface.indices.size()==9);
    CHECK(surface.indices==std::vector<uint32_t>({0,1,2,0,3,1,4,1,2}));
    for(size_t i=0;i<surface.indices.size();++i)
      SameAttributes(vertices[triangles[i/3].indices[i%3]],surface.vertices[surface.indices[i]],present);
    // CW conversion reverses only corners 1/2; the same source tuple is retained.
    auto cw=surface.indices;for(size_t i=0;i<cw.size();i+=3)std::swap(cw[i+1],cw[i+2]);
    for(size_t i=0;i<cw.size();++i){const size_t corner=i%3==0?0:i%3==1?2:1;
      SameAttributes(vertices[triangles[i/3].indices[corner]],surface.vertices[cw[i]],present);}
  }
  input.preserveSourceAttributes=false;auto v1Normals=Convert(input);CHECK(v1Normals);
  CHECK(v1Normals.surfaces[0].vertices[0].normal[2]==1);CHECK(vertices[0].normal[2]==2);
  input.preserveSourceAttributes=true;
  input.hasNormals=false;Limits limits;limits.maxOutputVertices=8;
  CHECK(Convert(input,limits).error==Error::BudgetExceeded); // V1 flat needs 9.
  limits.maxOutputVertices=9;CHECK(Convert(input,limits));
  limits.maxOutputIndices=8;CHECK(Convert(input,limits).error==Error::BudgetExceeded);
  input.preserveSourceAttributes=false;auto v1=Convert(input);CHECK(v1);CHECK(v1.surfaces[0].vertices.size()==9);
  for(size_t i=0;i<9;++i)CHECK(v1.surfaces[0].indices[i]==i);
  CHECK(v1.surfaces[0].vertices[0].normal[2]==1);
  // Missing source normal memory can be arbitrary, output bytes deterministic.
  input.preserveSourceAttributes=true;vertices[0].normal[0]=std::numeric_limits<float>::quiet_NaN();
  auto absent=Convert(input);CHECK(absent);SameAttributes(vertices[0],absent.surfaces[0].vertices[0],false);
  input.hasNormals=true;CHECK(Convert(input).error==Error::NonFiniteVertex);
  vertices[0].normal[0]=0;vertices[0].normal[2]=0;CHECK(Convert(input).error==Error::InvalidNormal);
  input.hasNormals=false;
  // No-attribute changes to material grouping/degenerate and invalid data gates.
  triangles[0].material=1;input.materialCount=2;triangles.push_back({{0,0,1},0});
  input.triangles=triangles.data();input.triangleCount=triangles.size();
  auto groups=Convert(input);CHECK(groups);CHECK(groups.surfaces.size()==2);CHECK(groups.skippedDegenerate==1);
  CHECK(groups.surfaces[0].materialIndex==1);CHECK(groups.surfaces[1].materialIndex==0);
  triangles.back().indices[0]=99;CHECK(Convert(input).error==Error::InvalidIndex);
  triangles.back().indices[0]=0;triangles.back().material=9;CHECK(Convert(input).error==Error::InvalidMaterial);
  triangles.back().material=0;vertices[0].uv[0]=std::numeric_limits<float>::infinity();
  CHECK(Convert(input).error==Error::NonFiniteVertex);
  const float right[]={-1,0,0},up[]={0,1,0},at[]={0,0,1},pos[]={10,20,30};float matrix[3][4]{};
  CHECK(ToRemixTransform(right,up,at,pos,matrix));CHECK(matrix[0][0]==-1);CHECK(matrix[0][3]==10);
  std::cout<<"Passed "<<checks<<" V2 plugin policy/conversion checks\n";
}
