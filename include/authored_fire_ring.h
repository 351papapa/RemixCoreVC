#pragma once
namespace migrationfx {
inline std::array<remixapi_MeshHandle,256> ringMeshes{};
inline unsigned ringDraws=0;
struct RingSettings {
    unsigned duration=500,count=18;
    float startRadius=2,endRadius=5,height=.3f,size=1;
    RingSettings(){const auto& i=particlecfg::settings();
        duration=unsigned(i.value("MolotovRing","Lifetime",.5f,.05f,10)*1000);
        count=i.integer("MolotovRing","CardCount",18,1,64);
        startRadius=i.value("MolotovRing","StartRadius",2,0,100);endRadius=i.value("MolotovRing","EndRadius",5,0,100);
        height=i.value("MolotovRing","HeightOffset",.3f,-10,10);size=i.value("MolotovRing","SizeScale",1,.001f,100);particlecfg::report();}
};
inline const RingSettings& RingConfig(){static const RingSettings s;return s;}
inline bool FireRing(float x,float y,float z,uint32_t age){
    Prepare();
    if(!cardOwner.owns || !Scene.m_pCamera || !finitePosition(x,y,z))return false;
    const auto& config=RingConfig();
    if(age>=config.duration)return true;
    auto* frame=RwCameraGetFrame(Scene.m_pCamera);if(!frame)return false;
    const auto& camera=*RwFrameGetLTM(frame);
    const float k=float(age)/float(config.duration),rad=config.startRadius+(config.endRadius-config.startRadius)*k;
    const unsigned alpha=255-unsigned(200*k);
    auto& handle=ringMeshes[alpha];
    if(!handle){
        // Cache exact original 8-bit fade levels. At most 201 tiny immutable
        // meshes, independent of event count; no moving geometry uploads.
        remixapi_HardcodedVertex vertices[4]{};
        for(unsigned i=0;i<4;++i){
            vertices[i].position[0]=i&1?.35f:-.35f;vertices[i].position[1]=i&2?.35f:-.35f;
            vertices[i].normal[2]=1;vertices[i].texcoord[0]=i&1?1.f:0.f;vertices[i].texcoord[1]=i&2?0.f:1.f;
            vertices[i].color=(alpha<<24)|0x001482ffu;
        }
        static const uint32_t indices[]={0,1,2,2,1,3};
        remixapi_MeshInfoSurfaceTriangles surface{};surface.vertices_values=vertices;surface.vertices_count=4;surface.indices_values=indices;surface.indices_count=6;surface.material=materials[3];
        remixapi_MeshInfo mesh{};mesh.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO;mesh.hash=0x564352494e470000ULL+alpha;mesh.surfaces_values=&surface;mesh.surfaces_count=1;
        handle=vehremix::CreateMesh(&mesh);if(!handle)return false;
    }
    // Match RTXLights' old 18-card, 0.5-second wave: fixed impact centre,
    // radius 2->5 m, height 0.3 m, original tint and alpha 255->55.
    for(unsigned j=0;j<config.count;++j){
        const float angle=float(j)/float(config.count)*6.2831853071795864769f;
        RwMatrix world;RwMatrixSetIdentity(&world);world.right={camera.right.x*config.size,camera.right.y*config.size,camera.right.z*config.size};world.up={camera.up.x*config.size,camera.up.y*config.size,camera.up.z*config.size};world.at=camera.at;
        world.pos={x+cosf(angle)*rad,y+sinf(angle)*rad,z+config.height};
        remixapi_InstanceInfo inst{};inst.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;inst.mesh=handle;inst.doubleSided=true;
        inst.categoryFlags=REMIXAPI_INSTANCE_CATEGORY_BIT_PARTICLE | REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_MOTION_BLUR;
        Transform(inst,world);
        if(!vehremix::DrawInstance(&inst)){cardOwner.reject();Log("Authored ring submission failed; restore RW next frame.");return true;}
        ++ringDraws;
    }
    return true;
}
}
extern "C" __declspec(dllexport) int __cdecl VCRTX_AuthoredFireReadyV1(){migrationfx::Prepare();return migrationfx::cardOwner.owns?1:0;}
extern "C" __declspec(dllexport) int __cdecl VCRTX_DrawAuthoredFireRingV1(float x,float y,float z,uint32_t age){return migrationfx::FireRing(x,y,z,age)?1:0;}

extern "C" __declspec(dllexport) unsigned __cdecl VCRTX_AuthoredFireRingDurationV1(){return migrationfx::RingConfig().duration;}
