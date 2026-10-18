#pragma once
#include <array>
#include <cmath>

namespace wallblood {
struct Mark {CVector position{},right{},up{},normal{};float scale{};uint32_t born{};unsigned variant{};bool active{};};
inline std::array<Mark,32> marks;
inline remixapi_MeshHandle meshes[4][16]{};
inline unsigned nextMark=0;
inline uint32_t lastHit=0,lastTime=0;
inline float Dot(const CVector& a,const CVector& b){return a.x*b.x+a.y*b.y+a.z*b.z;}
inline void Hit(const CVector& hit,const CVector& shot) {
    if(!engineparticles::enabled || !engineparticles::ready || !Scene.m_pCamera)return;
    const uint32_t now=CTimer::m_snTimeInMilliseconds;
    if(uint32_t(now-lastHit)<80)return;
    const float length=shot.Magnitude();
    if(!std::isfinite(length)||length<.001f)return;
    auto* frame=RwCameraGetFrame(Scene.m_pCamera);if(!frame)return;
    const auto& camera=RwFrameGetLTM(frame)->pos;
    if((hit-CVector(camera.x,camera.y,camera.z)).Magnitude()>40.f)return;
    lastHit=now;
    const CVector direction=shot*(1.f/length);
    CColPoint contact;CEntity* wall=nullptr;
    // Buildings only: no stale pointers or stationary decals on moving cars/peds.
    if(!CWorld::ProcessLineOfSight(hit+direction*.03f,hit+direction*2.5f,contact,wall,true,false,false,false,false,false,false))return;
    CVector normal=contact.m_vNormal;
    const float normalLength=normal.Magnitude();if(normalLength<.001f)return;
    normal*=1.f/normalLength;
    if(std::abs(normal.z)>.45f)return; // Walls, not a floor blood pool.
    if(Dot(normal,direction)>0)normal*= -1.f;
    CVector right(-normal.y,normal.x,0);right*=1.f/right.Magnitude();
    const CVector up(normal.y*right.z-normal.z*right.y,normal.z*right.x-normal.x*right.z,normal.x*right.y-normal.y*right.x);
    const unsigned variant=(now^(nextMark*7919u))%4;
    const float scale=.28f+.04f*variant;
    // Conservative planar footprint validation. Reject corners and holes rather
    // than stretching a camera-aligned quad or spilling beyond the wall.
    for(int y=-1;y<=1;++y)for(int x=-1;x<=1;++x) {
        const CVector sample=contact.m_vecPoint+right*(x*scale)+up*(y*scale);
        CColPoint check;CEntity* entity=nullptr;
        if(!CWorld::ProcessLineOfSight(sample+normal*.08f,sample-normal*.08f,check,entity,true,false,false,false,false,false,false) ||
            entity!=wall || std::abs(Dot(check.m_vNormal,normal))<.98f || (check.m_vecPoint-sample).Magnitude()>.025f)return;
    }
    for(const auto& mark:marks)if(mark.active && uint32_t(now-mark.born)<250 && (mark.position-contact.m_vecPoint).Magnitude()<.15f)return;
    marks[nextMark++%marks.size()]={contact.m_vecPoint+normal*.008f,right,up,normal,scale,now,variant,true};
    engineparticles::Log("Wall blood: ped impact projected onto validated building wall.");
}
inline bool Build() {
    for(unsigned variant=0;variant<4;++variant)for(unsigned fade=0;fade<16;++fade) {
        if(meshes[variant][fade])continue;
        remixapi_MaterialInfoOpaqueEXT opaque{};opaque.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
        opaque.albedoConstant={.22f,.006f,.003f};opaque.opacityConstant=.85f*(16-fade)/16.f;
        opaque.roughnessConstant=.75f;opaque.useDrawCallAlphaState=false;
        opaque.blendType_hasvalue=true;opaque.blendType_value=0;opaque.alphaTestType=7;
        remixapi_MaterialInfo material{};material.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;material.pNext=&opaque;
        material.hash=0x5643424c44000000ULL+variant*16+fade;
        auto mat=vehremix::CreateMaterial(&material);if(!mat)return false;
        // Geometry-authored irregular stain and satellite drops; no new texture.
        remixapi_HardcodedVertex vertices[9*17]{};uint32_t indices[9*16*3]{};
        for(unsigned blob=0;blob<9;++blob) {
            const uint32_t seed=engineparticles::fireHash(variant*913u+blob*7919u);
            const float angle=float(seed%6283)*.001f;
            const float radius=blob?.035f+float((seed>>12)%50)*.001f:.52f;
            const float offset=blob?.62f+float((seed>>20)%17)*.01f:0;
            const float cx=std::cos(angle)*offset,cy=std::sin(angle)*offset;
            auto* v=vertices+blob*17;v[0].position[0]=cx;v[0].position[1]=cy;
            for(unsigned j=0;j<17;++j){v[j].normal[2]=1;v[j].color=0xffffffff;}
            for(unsigned j=0;j<16;++j) {
                const float a=j*6.2831853f/16;
                const float r=radius*(.68f+float(engineparticles::fireHash(seed+j)%33)*.01f);
                v[j+1].position[0]=cx+std::cos(a)*r;v[j+1].position[1]=cy+std::sin(a)*r;
                auto* tri=indices+(blob*16+j)*3;tri[0]=blob*17;tri[1]=blob*17+j+1;tri[2]=blob*17+(j+1)%16+1;
            }
        }
        remixapi_MeshInfoSurfaceTriangles surface{};surface.vertices_values=vertices;surface.vertices_count=9*17;
        surface.indices_values=indices;surface.indices_count=9*16*3;surface.material=mat;
        remixapi_MeshInfo mesh{};mesh.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO;mesh.hash=0x5643424c45000000ULL+variant*16+fade;
        mesh.surfaces_values=&surface;mesh.surfaces_count=1;
        meshes[variant][fade]=vehremix::CreateMesh(&mesh);if(!meshes[variant][fade])return false;
    }
    return true;
}
inline void Render() {
    const uint32_t now=CTimer::m_snTimeInMilliseconds;
    if(now<lastTime)for(auto& mark:marks)mark.active=false;
    lastTime=now;
    bool active=false;for(auto& mark:marks){if(mark.active && uint32_t(now-mark.born)>=60000)mark.active=false;active|=mark.active;}
    if(!active || !Scene.m_pCamera || !Build())return;
    auto* frame=RwCameraGetFrame(Scene.m_pCamera);if(!frame)return;
    const auto& camera=RwFrameGetLTM(frame)->pos;
    for(const auto& mark:marks) {
        if(!mark.active || (mark.position-CVector(camera.x,camera.y,camera.z)).Magnitude()>40.f)continue;
        const unsigned age=now-mark.born,fade=age<45000?0:(std::min)(15u,(age-45000)*16/15000);
        remixapi_InstanceInfo inst{};inst.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;inst.mesh=meshes[mark.variant][fade];
        inst.categoryFlags=REMIXAPI_INSTANCE_CATEGORY_BIT_DECAL_STATIC|REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_ANTI_CULLING;
        const CVector axes[]={mark.right*mark.scale,mark.up*mark.scale,mark.normal,mark.position};
        for(unsigned col=0;col<4;++col){inst.transform.matrix[0][col]=axes[col].x;inst.transform.matrix[1][col]=axes[col].y;inst.transform.matrix[2][col]=axes[col].z;}
        vehremix::DrawInstance(&inst);
    }
}
}
