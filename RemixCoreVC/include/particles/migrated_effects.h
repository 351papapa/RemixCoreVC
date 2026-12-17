#pragma once
#include "CoreIni.h"
#include "ModuleLogSwitch.h"
#include "effect_migration_policy.h"
#include "authored_particle_profiles.h"
#include "particle_effect_settings.h"
#include <array>

// API ownership for formerly captured RW exhaust/flame emitters. Materials use
// copied authored DDS assets, so no original texture classification is required.
namespace migrationfx {
inline bool loaded=false,exhaustEnabled=true,jetEnabled=true,cardEnabled=true;
inline FrameOwner exhaustOwner,jetOwner,cardOwner;
inline unsigned exhaustDraws=0,jetDraws=0,cardDraws=0;
inline float jetRange=65,exhaustRange=120,cardScale=1;
inline particlecfg::Curves exhaustCurves,jetCurves;
inline constexpr const char* sections[]={"Exhaust","Flamethrower","AuthoredFire","MolotovRing"};
inline std::array<remixapi_MaterialHandle,4> materials{};
inline std::array<remixapi_MeshHandle,4> meshes{};
struct ColoredCard{uint32_t rgb=0;remixapi_MeshHandle mesh=nullptr;};
inline std::array<ColoredCard,32> coloredCards{};
inline constexpr unsigned kFireFadeLevels=24;
inline std::array<remixapi_MaterialHandle,kFireFadeLevels> fireFadeMaterials{};
inline std::array<remixapi_MeshHandle,kFireFadeLevels> fireFadeMeshes{};
inline std::array<std::wstring,4> textures;
inline std::wstring fireEmission;
inline RwMatrix jetWorld{};
inline bool jetActive=false;
inline unsigned jetObserved=~0u;

inline std::wstring Path(const wchar_t* name){
    wchar_t path[MAX_PATH]{};GetModuleFileNameW(nullptr,path,MAX_PATH);
    wchar_t* slash=wcsrchr(path,L'\\');if(!slash)return {};
    slash[1]=0;return std::wstring(path)+name;
}
inline void Log(const char* message){
    if (FILE* f = modulelog::open<modulelog::ParticleAnchors>("ParticleMigration.log", "a")) {
        fprintf(f, "%s\n", message);
        fclose(f);
    }
}
inline void Load(){
    if(loaded)return;loaded=true;vehremix::LoadConfig();
    const auto ini=Path(L"VCRTXRemix\\ParticleAnchors.ini");
    exhaustEnabled=coreini::readIntW(L"Migration",L"Exhaust",1,ini.c_str())!=0;
    jetEnabled=coreini::readIntW(L"Migration",L"Flamethrower",1,ini.c_str())!=0;
    cardEnabled=coreini::readIntW(L"Migration",L"LegacyFireCards",1,ini.c_str())!=0;
    LoadAuthoredProfiles();
    const auto& settings=particlecfg::settings();
    particlecfg::particle(settings,"Exhaust",authoredExhaust.desc,exhaustCurves);
    particlecfg::particle(settings,"Flamethrower",authoredJet.desc,jetCurves);
    jetRange=settings.value("Flamethrower","Distance",65,1,1000);
    exhaustRange=settings.value("Exhaust","Distance",vehremix::s_exhaustEmitterMaxDist,1,1000);
    cardScale=settings.value("AuthoredFire","SizeScale",1,.001f,100);
    particlecfg::report();
    textures={Path(L"VCRTXRemix\\Textures\\api_exhaust.dds"),Path(L"VCRTXRemix\\Textures\\api_flamethrower.dds"),Path(L"VCRTXRemix\\Textures\\api_authored_fire.dds"),Path(L"VCRTXRemix\\Textures\\api_authored_fire.dds")};
    fireEmission=Path(L"VCRTXRemix\\Textures\\api_authored_fire_emissive.dds");
    Log("API migration configured: copied authored materials; frame-exclusive fallback; no runtime changes.");
}
inline bool Assets(unsigned kind){
    Load();if(meshes[kind])return true;
    if(!vehremix::IsReady() || GetFileAttributesW(textures[kind].c_str())==INVALID_FILE_ATTRIBUTES)return false;
    if(kind>=2 && GetFileAttributesW(fireEmission.c_str())==INVALID_FILE_ATTRIBUTES)return false;
    if(!materials[kind]){
        remixapi_MaterialInfoOpaqueEXT opaque{};opaque.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
        opaque.albedoConstant={1,1,1};opaque.opacityConstant=1;opaque.roughnessConstant=1;
        opaque.useDrawCallAlphaState=false;opaque.blendType_hasvalue=true;
        opaque.blendType_value=kind==0?3:0; // Preserve authored smoke blend and fire alpha blending.
        opaque.alphaTestType=7;
        remixapi_MaterialInfo mat{};mat.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;mat.pNext=&opaque;
        mat.hash=0x56434D49474D0000ULL+kind;mat.albedoTexture=textures[kind].c_str();
        mat.spriteSheetCol=5;mat.spriteSheetRow=kind==0?1:5;mat.spriteSheetFps=kind==0?20:kind==1?25:50;
        if(kind){mat.emissiveTexture=kind>=2?fireEmission.c_str():textures[kind].c_str();mat.emissiveIntensity=10;mat.emissiveColorConstant={1,1,1};}
        particlecfg::material(particlecfg::settings(),sections[kind],mat,opaque,kind>=2?fireEmission.c_str():textures[kind].c_str());
        particlecfg::report();
        materials[kind]=vehremix::CreateMaterial(&mat);if(!materials[kind])return false;
    }
    remixapi_HardcodedVertex vertices[4]{};
    const float half=kind==0?.025f:kind==1?.15f:.75f;
    for(unsigned i=0;i<4;++i){
        const unsigned corner=kind==0?(i==2?3:i==3?2:i):i;
        vertices[i].position[0]=corner&1?half:-half;vertices[i].position[1]=corner&2?half:-half;
        vertices[i].normal[2]=1;vertices[i].texcoord[0]=corner&1?1.f:0.f;vertices[i].texcoord[1]=corner&2?0.f:1.f;vertices[i].color=0xffffffff;
    }
    static const uint32_t exhaustIndices[]={0,1,2,2,3,0},jetIndices[]={0,1,3,3,2,0},cardIndices[]={0,1,2,1,3,2};
    const auto* indices=kind==0?exhaustIndices:kind==1?jetIndices:cardIndices;
    remixapi_MeshInfoSurfaceTriangles surface{};surface.vertices_values=vertices;surface.vertices_count=4;surface.indices_values=indices;surface.indices_count=6;surface.material=materials[kind];
    remixapi_MeshInfo mesh{};mesh.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO;mesh.hash=0x56434D4947470000ULL+kind;mesh.surfaces_values=&surface;mesh.surfaces_count=1;
    meshes[kind]=vehremix::CreateMesh(&mesh);
    if(meshes[kind]){char msg[80];sprintf_s(msg,"API migration asset ready kind=%u",kind);Log(msg);}
    return meshes[kind]!=nullptr;
}
inline void Prepare(){
    Load();vehremix::LoadConfig();const unsigned frame=CTimer::m_FrameCounter;
    const bool ready=vehremix::IsReady();
    exhaustOwner.begin(frame,exhaustEnabled,ready && !exhaustOwner.failed && Assets(0));
    jetOwner.begin(frame,jetEnabled,ready && !jetOwner.failed && Assets(1));
    cardOwner.begin(frame,cardEnabled,ready && !cardOwner.failed && Assets(2) && Assets(3));
    static unsigned last=0;
    if(CTimer::m_snTimeInMilliseconds-last>=5000){last=CTimer::m_snTimeInMilliseconds;char msg[180];sprintf_s(msg,"owners exhaust=%d jet=%d fire=%d submissions=%u/%u/%u failures=%d/%d/%d",exhaustOwner.owns,jetOwner.owns,cardOwner.owns,exhaustDraws,jetDraws,cardDraws,exhaustOwner.failed,jetOwner.failed,cardOwner.failed);Log(msg);}
}
inline bool ExhaustOwns(){Prepare();return exhaustOwner.owns;}
inline bool JetOwns(){Prepare();return jetOwner.owns;}
inline void Transform(remixapi_InstanceInfo& inst,const RwMatrix& m){
    inst.transform.matrix[0][0]=m.right.x;inst.transform.matrix[0][1]=m.up.x;inst.transform.matrix[0][2]=m.at.x;inst.transform.matrix[0][3]=m.pos.x;
    inst.transform.matrix[1][0]=m.right.y;inst.transform.matrix[1][1]=m.up.y;inst.transform.matrix[1][2]=m.at.y;inst.transform.matrix[1][3]=m.pos.y;
    inst.transform.matrix[2][0]=m.right.z;inst.transform.matrix[2][1]=m.up.z;inst.transform.matrix[2][2]=m.at.z;inst.transform.matrix[2][3]=m.pos.z;
}
inline void Exhaust(const RwMatrix& world){
    if(!ExhaustOwns())return;
    LoadAuthoredProfiles();
    remixapi_InstanceInfo inst{};inst.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;inst.mesh=meshes[0];inst.doubleSided=true;
    inst.categoryFlags=REMIXAPI_INSTANCE_CATEGORY_BIT_PARTICLE;inst.pNext=&authoredExhaust.desc;Transform(inst,world);
    if(vehremix::DrawInstance(&inst))++exhaustDraws;else {exhaustOwner.reject();Log("Exhaust DrawInstance failed; restore RW next frame.");}
}
inline void ObserveJet(bool active,const RwMatrix* world=nullptr){jetActive=active;jetObserved=CTimer::m_FrameCounter;if(world)jetWorld=*world;}
inline void RenderJet(){
    if(!JetOwns() || !flameCurrent(jetActive,jetObserved,CTimer::m_FrameCounter) || CTimer::m_UserPause || CTimer::m_CodePause)return;
    const auto camera=TheCamera.GetPosition();const float x=jetWorld.pos.x-camera.x,y=jetWorld.pos.y-camera.y,z=jetWorld.pos.z-camera.z;
    if(x*x+y*y+z*z>jetRange*jetRange)return;
    remixapi_InstanceInfo inst{};inst.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;inst.mesh=meshes[1];inst.doubleSided=true;
    inst.categoryFlags=REMIXAPI_INSTANCE_CATEGORY_BIT_PARTICLE;inst.pNext=&authoredJet.desc;Transform(inst,jetWorld);
    if(vehremix::DrawInstance(&inst))++jetDraws;else {jetOwner.reject();Log("Flamethrower DrawInstance failed; restore RW next frame.");}
}
inline remixapi_MeshHandle EnsureFadeFireMesh(unsigned level){
    if(level>=kFireFadeLevels)level=kFireFadeLevels-1;
    if(fireFadeMeshes[level])return fireFadeMeshes[level];
    const float u=float(level+1)/float(kFireFadeLevels);
    // Perceptual curve: smooth dark tail (u^1.5 opacity, u^2.0 emissive) so fading
    // flames vanish cleanly under HDR path tracing with zero abrupt pop.
    const float opMult=std::pow(u,1.5f);
    const float emMult=u*u;
    if(!fireFadeMaterials[level]){
        remixapi_MaterialInfoOpaqueEXT opaque{};opaque.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
        opaque.albedoConstant={1,1,1};opaque.opacityConstant=1;opaque.roughnessConstant=1;
        opaque.useDrawCallAlphaState=false;opaque.blendType_hasvalue=true;
        opaque.blendType_value=0;opaque.alphaTestType=7;
        remixapi_MaterialInfo mat{};mat.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;mat.pNext=&opaque;
        mat.hash=0x56434D4947460000ULL+level;mat.albedoTexture=textures[2].c_str();
        mat.spriteSheetCol=5;mat.spriteSheetRow=5;mat.spriteSheetFps=50;
        mat.emissiveTexture=fireEmission.c_str();mat.emissiveIntensity=10;mat.emissiveColorConstant={1,1,1};
        particlecfg::material(particlecfg::settings(),sections[2],mat,opaque,fireEmission.c_str());
        opaque.opacityConstant*=opMult;
        mat.emissiveIntensity*=emMult;
        fireFadeMaterials[level]=vehremix::CreateMaterial(&mat);
        if(!fireFadeMaterials[level])return nullptr;
    }
    remixapi_HardcodedVertex vertices[4]{};
    const uint32_t aByte=uint32_t((std::min)(255.f,(std::max)(1.f,opMult*255.f)));
    for(unsigned i=0;i<4;++i){
        vertices[i].position[0]=i&1?.75f:-.75f;vertices[i].position[1]=i&2?.75f:-.75f;
        vertices[i].normal[2]=1;vertices[i].texcoord[0]=i&1?1.f:0.f;vertices[i].texcoord[1]=i&2?0.f:1.f;
        vertices[i].color=(aByte<<24)|0x001482ffu;
    }
    static const uint32_t cardIndices[]={0,1,2,1,3,2};
    remixapi_MeshInfoSurfaceTriangles surface{};surface.vertices_values=vertices;surface.vertices_count=4;
    surface.indices_values=cardIndices;surface.indices_count=6;surface.material=fireFadeMaterials[level];
    remixapi_MeshInfo mesh{};mesh.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO;
    mesh.hash=0x56434D4946470000ULL+level;mesh.surfaces_values=&surface;mesh.surfaces_count=1;
    fireFadeMeshes[level]=vehremix::CreateMesh(&mesh);
    return fireFadeMeshes[level];
}
inline bool FireCard(float x,float y,float z,float size,uint32_t rgb,float alpha=1.f){
    Prepare();if(!cardOwner.owns || !Scene.m_pCamera || !finitePosition(x,y,z)||!std::isfinite(size)||!std::isfinite(alpha))return false;
    alpha=(std::min)(1.f,(std::max)(0.f,alpha));
    if(alpha<=0.015f || size<=0.005f)return true; // Fully faded out; suppress RW fallback.
    auto* frame=RwCameraGetFrame(Scene.m_pCamera);if(!frame)return false;
    size*=cardScale;
    remixapi_MeshHandle useMesh=nullptr;
    if(alpha<0.975f){
        const unsigned level=unsigned((std::min)(float(kFireFadeLevels-1),std::floor(alpha*float(kFireFadeLevels))));
        useMesh=EnsureFadeFireMesh(level);
    }
    if(!useMesh){
        ColoredCard* card=nullptr;
        for(auto& c:coloredCards)if(c.mesh && c.rgb==rgb){card=&c;break;}
        if(!card){
            for(auto& c:coloredCards)if(!c.mesh){card=&c;break;}
            if(!card)return false; // Fixed palette exhausted: this source retains RW rendering.
            remixapi_HardcodedVertex vertices[4]{};
            for(unsigned i=0;i<4;++i){vertices[i].position[0]=i&1?.75f:-.75f;vertices[i].position[1]=i&2?.75f:-.75f;vertices[i].normal[2]=1;vertices[i].texcoord[0]=i&1?1.f:0.f;vertices[i].texcoord[1]=i&2?0.f:1.f;vertices[i].color=0xff000000u|rgb;}
            static const uint32_t indices[]={0,1,2,1,3,2};
            remixapi_MeshInfoSurfaceTriangles surface{};surface.vertices_values=vertices;surface.vertices_count=4;surface.indices_values=indices;surface.indices_count=6;surface.material=materials[2];
            remixapi_MeshInfo mesh{};mesh.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO;mesh.hash=0x56434D4900000000ULL|rgb;mesh.surfaces_values=&surface;mesh.surfaces_count=1;
            card->mesh=vehremix::CreateMesh(&mesh);card->rgb=rgb;if(!card->mesh)return false;
        }
        useMesh=card->mesh;
    }
    const auto& camera=*RwFrameGetLTM(frame);RwMatrix world;RwMatrixSetIdentity(&world);
    world.right={camera.right.x*size,camera.right.y*size,camera.right.z*size};world.up={camera.up.x*size,camera.up.y*size,camera.up.z*size};world.at=camera.at;world.pos={x,y,z+.75f*size};
    remixapi_InstanceInfo inst{};inst.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;inst.mesh=useMesh;inst.doubleSided=true;inst.categoryFlags=REMIXAPI_INSTANCE_CATEGORY_BIT_PARTICLE;Transform(inst,world);
    if(vehremix::DrawInstance(&inst))++cardDraws;else {cardOwner.reject();Log("Authored fire DrawInstance failed; restore RW next frame.");}
    return true; // Own this entire frame even if a later source failed.
}
}
extern "C" __declspec(dllexport) int __cdecl VCRTX_DrawAuthoredFireV1(float x,float y,float z,float size,uint32_t rgb){return migrationfx::FireCard(x,y,z,size,rgb,1.f)?1:0;}
extern "C" __declspec(dllexport) int __cdecl VCRTX_DrawAuthoredFireV2(float x,float y,float z,float size,uint32_t rgb,float alpha){return migrationfx::FireCard(x,y,z,size,rgb,alpha)?1:0;}
