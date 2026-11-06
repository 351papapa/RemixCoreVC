#pragma once
#include "CoreIni.h"
#include <map>
// The grenade bridge preserves the authored atlas and event animation. It is
// an API mesh animation, not a replacement particle simulation preset.
namespace migrationfx {
inline FrameOwner explosionOwner;
inline std::array<remixapi_MaterialHandle,2> explosionMaterials{};
inline std::map<uint64_t,remixapi_MeshHandle> explosionCards;
inline std::array<float,2> explosionScale{{1,1}};
inline unsigned explosionSubmissions=0;
inline bool ExplosionAssets(){
    if(!vehremix::IsReady())return false;
    static const std::array<std::wstring,2> paths={Path(L"VCRTXRemix\\Textures\\api_grenade_fireball.dds"),Path(L"VCRTXRemix\\Textures\\api_grenade_smoke.dds")};
    const char* sections[]={"GrenadeFireball","GrenadeSmoke"};
    for(unsigned layer=0;layer<2;++layer){
        if(explosionMaterials[layer])continue;
        if(GetFileAttributesW(paths[layer].c_str())==INVALID_FILE_ATTRIBUTES)return false;
        remixapi_MaterialInfoOpaqueEXT o{};o.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
        o.albedoConstant={1,1,1};o.opacityConstant=1;o.roughnessConstant=1;
        o.useDrawCallAlphaState=false;o.blendType_hasvalue=true;o.blendType_value=0;o.alphaTestType=7;
        remixapi_MaterialInfo m{};m.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;m.pNext=&o;
        m.hash=0x56434752454e0000ULL+layer;m.albedoTexture=paths[layer].c_str();
        m.spriteSheetCol=m.spriteSheetRow=layer?6:8;m.spriteSheetFps=layer?18:32;
        if(!layer){m.emissiveIntensity=10;m.emissiveTexture=paths[layer].c_str();m.emissiveColorConstant={1,1,1};}
        particlecfg::material(particlecfg::settings(),sections[layer],m,o,paths[layer].c_str());
        explosionScale[layer]=particlecfg::value(sections[layer],"SizeScale",1,.001f,100);
        explosionMaterials[layer]=vehremix::CreateMaterial(&m);
        if(!explosionMaterials[layer])return false;
    }
    particlecfg::report();return true;
}
inline bool ExplosionReady(){
    Load();
    static const bool enabled=coreini::readIntW(L"Migration",L"GrenadeExplosion",1,Path(L"VCRTXRemix\\ParticleAnchors.ini").c_str())!=0;
    return explosionOwner.begin(CTimer::m_FrameCounter,enabled,!explosionOwner.failed&&ExplosionAssets());
}
inline bool ExplosionCard(unsigned layer,float x,float y,float z,float hw,float hh,float rotation,uint32_t rgba){
    if(!ExplosionReady())return false;
    if(layer>1||!finitePosition(x,y,z)||!std::isfinite(hw+hh+rotation)||hw<=0||hh<=0||!Scene.m_pCamera)return true;
    const uint64_t key=(uint64_t(layer)<<32)|rgba;
    auto found=explosionCards.find(key);remixapi_MeshHandle mesh=nullptr;
    if(found!=explosionCards.end())mesh=found->second;
    else {
        // Exact original 8-bit tint/fade palette has <1024 states across both
        // kinds and both layers. Reuse immutable meshes across all explosions.
        if(explosionCards.size()>=1024){explosionOwner.reject();Log("Explosion palette limit reached; fallback next frame.");return true;}
        remixapi_HardcodedVertex v[4]{};
        for(unsigned i=0;i<4;++i){v[i].position[0]=i&1?1.f:-1.f;v[i].position[1]=i&2?1.f:-1.f;v[i].normal[2]=1;v[i].color=rgba;v[i].texcoord[0]=i&1?1.f:0.f;v[i].texcoord[1]=i&2?0.f:1.f;}
        static const uint32_t idx[]={0,1,2,2,1,3};
        remixapi_MeshInfoSurfaceTriangles s{};s.vertices_values=v;s.vertices_count=4;s.indices_values=idx;s.indices_count=6;s.material=explosionMaterials[layer];
        remixapi_MeshInfo m{};m.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO;m.hash=0x5647450000000000ULL|key;m.surfaces_values=&s;m.surfaces_count=1;
        mesh=vehremix::CreateMesh(&m);
        if(!mesh){explosionOwner.reject();Log("Explosion mesh failed; fallback next frame.");return true;}
        explosionCards.emplace(key,mesh);
    }
    auto* frame=RwCameraGetFrame(Scene.m_pCamera);if(!frame)return true;
    const auto& cam=*RwFrameGetLTM(frame);const float cs=cosf(rotation),sn=sinf(rotation);
    hw*=explosionScale[layer];hh*=explosionScale[layer];
    RwMatrix world;RwMatrixSetIdentity(&world);
    world.right={(cam.right.x*cs+cam.up.x*sn)*hw,(cam.right.y*cs+cam.up.y*sn)*hw,(cam.right.z*cs+cam.up.z*sn)*hw};
    world.up={(-cam.right.x*sn+cam.up.x*cs)*hh,(-cam.right.y*sn+cam.up.y*cs)*hh,(-cam.right.z*sn+cam.up.z*cs)*hh};
    world.at=cam.at;world.pos={x,y,z};
    remixapi_InstanceInfo instance{};instance.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;instance.mesh=mesh;instance.doubleSided=true;
    instance.categoryFlags=REMIXAPI_INSTANCE_CATEGORY_BIT_PARTICLE|REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_MOTION_BLUR;Transform(instance,world);
    if(!vehremix::DrawInstance(&instance)){explosionOwner.reject();Log("Explosion draw failed; fallback next frame.");}
    else if(++explosionSubmissions==1)Log("Grenade fireball/smoke API path submitted; RW explosion quads suppressed.");
    return true;
}
}
extern "C" __declspec(dllexport) int __cdecl VCRTX_ExplosionReadyV1(){return migrationfx::ExplosionReady()?1:0;}
extern "C" __declspec(dllexport) int __cdecl VCRTX_DrawExplosionCardV1(unsigned layer,float x,float y,float z,float hw,float hh,float rotation,uint32_t rgba){return migrationfx::ExplosionCard(layer,x,y,z,hw,hh,rotation,rgba)?1:0;}
