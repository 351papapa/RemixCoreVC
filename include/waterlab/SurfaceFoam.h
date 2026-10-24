#pragma once
#include "FoamTexture.h"
#include "FoamField.h"

namespace waterlab {
class SurfaceFoam {
public:
  FoamField field;
  unsigned shoreCount=0,wakeCount=0,contactCount=0,alive=0;
  bool enabled=true;
  float lifetime=7,shoreWidth=2.5f;
  struct Shore {float x=0,y=0,nx=0,ny=0,age=100;bool line=false;};
  std::array<Shore,4096> shores{};
  void clear(){field.clear();for(auto& s:shores)s.age=100;budget=0;dirty=true;}
  void center(float x,float y){field.center(x,y);}
  void emit(bool shore,float x,float y,float vx,float vy,float radius,float life,float nx=0,float ny=0,bool line=false){
    if(!enabled||!std::isfinite(x+y+vx+vy+radius+life)||radius<=0||life<=0)return;
    if(shore){
      const int ix=int(std::floor(x/.8f)),iy=int(std::floor(y/.8f));
      const unsigned key=(uint32_t(ix)*73856093u^uint32_t(iy)*19349663u)%shores.size();
      shores[key]={x,y,nx,ny,0,line};++shoreCount;
    }else{field.inject(x,y,radius,.85f,vx,vy);++wakeCount;}
  }
  void impact(float x,float y,float radius,float force){
    if(!enabled||!std::isfinite(x+y+radius+force))return;
    for(unsigned i=0;i<20;++i){const float a=i*6.2831853f/20,c=std::cos(a),s=std::sin(a);
      field.inject(x+c*radius*.7f,y+s*radius*.7f,.75f,std::clamp(force*.25f,.2f,1.2f),c*1.4f,s*1.4f);}
    wakeCount+=20;
  }
  void advance(float dt){
    if(!enabled||!std::isfinite(dt)||dt<=0)return;
    budget=std::min(budget+dt,.15f);
    while(budget>=1.0f/30){
      budget-=1.0f/30;
      for(auto& s:shores){
        s.age+=1.0f/30;if(s.age>9)continue;
        // Shore ribbons are generated directly below: their range and thin width
        // must not depend on the coarser, smaller wake-density simulation.

      }
      field.advance(1.0f/30,lifetime);dirty=true;
    }
    alive=0;for(const auto& c:field.cells)if(c.density>.02f)++alive;
  }
  bool create(remixapi_Interface& api,const wchar_t* texture,const wchar_t* normalTexture){
    remixapi_MaterialInfoOpaqueEXT opaque{};opaque.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
    opaque.albedoConstant={.42f,.47f,.46f};opaque.opacityConstant=1;opaque.roughnessConstant=.68f;
    opaque.useDrawCallAlphaState=0;opaque.blendType_hasvalue=1;opaque.blendType_value=0;opaque.alphaTestType=7;
    remixapi_MaterialInfo info{};info.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;info.pNext=&opaque;
    info.filterMode=1;info.wrapModeU=1;info.wrapModeV=1; // MDL linear + repeat, not Vulkan enum values.
    info.hash=0x574C4649454C4432ull;info.albedoTexture=texture;info.normalTexture=normalTexture;info.spriteSheetRow=1;info.spriteSheetCol=1;
    return api.CreateMaterial(&info,&material)==REMIXAPI_ERROR_CODE_SUCCESS;
  }
  template<class Height> bool draw(remixapi_Interface& api,Height height){
    if(!enabled)return true;
    if(dirty){
      dirty=false;
      std::vector<remixapi_HardcodedVertex> vertices;
      std::vector<uint32_t> indices;
      vertices.reserve(16000);indices.reserve(24000);
      constexpr int n=FoamField::side;
      for(int y=0;y<n-1;++y)for(int x=0;x<n-1;++x){
        const int k=y*n+x;
        if(std::max({field.cells[k].density,field.cells[k+1].density,field.cells[k+n].density,field.cells[k+n+1].density})<.015f)continue;
        const unsigned base=unsigned(vertices.size());bool water=true;
        for(int j=0;j<4;++j){
          const int ix=x+((j==1||j==2)?1:0),iy=y+(j>=2?1:0);
          const auto& c=field.cells[iy*n+ix];const float wx=field.ox+ix*FoamField::spacing,wy=field.oy+iy*FoamField::spacing;
          float z=0,dx=0,dy=0;water=height(wx,wy,z,dx,dy)&&water;
          remixapi_HardcodedVertex v{};v.position[0]=wx;v.position[1]=wy;v.position[2]=z+.035f;
          const float normal=1/std::sqrt(1+dx*dx+dy*dy);v.normal[0]=-dx*normal;v.normal[1]=-dy*normal;v.normal[2]=normal;
          const float t=field.time;
          const float noise=foamNoise(wx*.42f+t*.13f,wy*.42f-t*.09f);
          const float fine=foamNoise(wx*1.1f-t*.21f,wy*1.1f+t*.16f);
          const float density=1-std::exp(-c.density*2.8f);
          const float erosion=std::clamp((density-(noise*.38f+fine*.18f))/.5f,0.0f,1.0f);
          const float alpha=density*erosion;
          v.color=(uint32_t(alpha*255)<<24)|0x00ffffff;
          // Continuous world UVs move and warp with the local flow instead of rotating decals.
          v.texcoord[0]=wx/5.0f-t*.045f-c.vx*.14f+(noise-.5f)*.22f;
          v.texcoord[1]=wy/5.0f+t*.035f-c.vy*.14f+(fine-.5f)*.22f;
          vertices.push_back(v);
        }
        if(water)indices.insert(indices.end(),{base,base+1,base+2,base,base+2,base+3});
      }
      // Shore intersections are shaded by the runtime; this mesh contains advected wakes only.
      remixapi_MeshHandle next{};
      if(!indices.empty()){
        remixapi_MeshInfoSurfaceTriangles surface{};surface.vertices_values=vertices.data();surface.vertices_count=vertices.size();
        surface.indices_values=indices.data();surface.indices_count=indices.size();surface.material=material;
        remixapi_MeshInfo mesh{};mesh.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO;mesh.hash=0x574C4649454C4431ull+(++generation);
        mesh.surfaces_count=1;mesh.surfaces_values=&surface;
        if(api.CreateMesh(&mesh,&next)!=REMIXAPI_ERROR_CODE_SUCCESS)return false;
      }
      if(meshHandle)api.DestroyMesh(meshHandle);meshHandle=next;
    }
    if(!meshHandle)return true;
    remixapi_InstanceInfoBlendEXT blend{};blend.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_BLEND_EXT;
    blend.alphaTestEnabled=1;blend.alphaTestCompareOp=4;blend.alphaTestReferenceValue=1;
    blend.alphaBlendEnabled=1;blend.srcColorBlendFactor=6;blend.dstColorBlendFactor=7;
    blend.srcAlphaBlendFactor=1;blend.dstAlphaBlendFactor=7;blend.writeMask=15;
    blend.textureColorArg1Source=1;blend.textureColorOperation=1;
    blend.textureAlphaArg1Source=1;blend.textureAlphaArg2Source=2;blend.textureAlphaOperation=3;
    blend.tFactor=0xffffffff;blend.isVertexColorBakedLighting=0;
    remixapi_InstanceInfo instance{};instance.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;instance.pNext=&blend;
    instance.mesh=meshHandle;instance.doubleSided=1;instance.categoryFlags=REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_ANTI_CULLING;
    instance.transform.matrix[0][0]=1;instance.transform.matrix[1][1]=1;instance.transform.matrix[2][2]=1;
    return api.DrawInstance(&instance)==REMIXAPI_ERROR_CODE_SUCCESS;
  }
private:
  remixapi_MaterialHandle material{};
  remixapi_MeshHandle meshHandle{};
  uint64_t generation=0;
  float budget=0;
  bool dirty=true;
};
}
