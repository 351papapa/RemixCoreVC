#pragma once
#include <unordered_map>
namespace vehmaterial {
using Owned=std::unordered_map<RpAtomic*,RpGeometry*>;
static Owned* active=nullptr;
static bool (*canEdit)(RpAtomic*)=nullptr;
struct Scope {Owned* previous;Scope(Owned& own):previous(active){active=&own;}~Scope(){active=previous;}};
// VC 3.4 geometry has NO SDK ignoredSurfaceProps at +0x54.
// Actual mesh/repEntry/morphTarget offsets are 0x54/0x58/0x5C.
static RpMorphTarget* MorphTargetsVC(RpGeometry* g){return *(RpMorphTarget**)((unsigned char*)g+0x5C);}
static_assert(offsetof(RpGeometry,texCoords)==0x34,"VC geometry prefix mismatch");
static_assert(offsetof(RpGeometry,matList)==0x20 && offsetof(RpGeometry,triangles)==0x2C && offsetof(RpGeometry,preLitLum)==0x30,"VC geometry field mismatch");
static_assert(offsetof(RpMaterial,refCount)==0x18 && sizeof(RpMaterial)==0x1C,"VC material layout mismatch");
static_assert(sizeof(RpMorphTarget)==0x1C,"VC morph target layout mismatch");
static RpGeometry* CloneGeometry(RpGeometry* source) {
    // VC's plugin registries, verified at RpMaterial/RpGeometryRegisterPlugin.
    #ifndef VEHLIGHTS_MATERIAL_TEST
    if(*(unsigned char*)0x6558D9!=0x68 || *(uintptr_t*)0x6558DA!=0x6DDCC0 ||
       *(unsigned char*)0x64D099!=0x68 || *(uintptr_t*)0x64D09A!=0x6DDB50)return nullptr;
    #endif
    if(source->flags & rpGEOMETRYNATIVE)return nullptr;
    auto copy=RpGeometryCreate(source->numVertices,source->numTriangles,
        (source->flags & 0xFFFF) | (source->numTexCoordSets<<16));
    if(!copy)return nullptr;
    bool valid=true;
    if(source->numMorphTargets>1 && RpGeometryAddMorphTargets(copy,source->numMorphTargets-1)<0)valid=false;
    if(copy->numMorphTargets!=source->numMorphTargets)valid=false;
    if(valid)for(int i=0;i<source->numMorphTargets;++i){
        auto& a=MorphTargetsVC(source)[i];auto& b=MorphTargetsVC(copy)[i];b.boundingSphere=a.boundingSphere;
        if(a.verts && b.verts)memcpy(b.verts,a.verts,sizeof(RwV3d)*source->numVertices);
        if(a.normals && b.normals)memcpy(b.normals,a.normals,sizeof(RwV3d)*source->numVertices);
    }
    if(source->preLitLum && copy->preLitLum)memcpy(copy->preLitLum,source->preLitLum,sizeof(RwRGBA)*source->numVertices);
    for(int i=0;i<source->numTexCoordSets;++i)if(source->texCoords[i] && copy->texCoords[i])memcpy(copy->texCoords[i],source->texCoords[i],sizeof(RwTexCoords)*source->numVertices);
    for(int i=0;valid && i<RpGeometryGetNumMaterials(source);++i){
        auto old=RpGeometryGetMaterial(source,i);auto mat=RpMaterialCreate();if(!mat){valid=false;break;}
        mat->color=old->color;mat->surfaceProps=old->surfaceProps;mat->pipeline=old->pipeline;
        RpMaterialSetTexture(mat,old->texture);
        if(!_rwPluginRegistryCopyObject((RwPluginRegistry*)0x6DDCC0,mat,old))valid=false;
        if(valid && _rpMaterialListAppendMaterial(&copy->matList,mat)!=i)valid=false;
        RpMaterialDestroy(mat);
    }
    if(valid){
        memcpy(copy->triangles,source->triangles,sizeof(RpTriangle)*source->numTriangles);
        if(!_rwPluginRegistryCopyObject((RwPluginRegistry*)0x6DDB50,copy,source))valid=false;
        if(valid && !RpGeometryUnlock(copy))valid=false;
    }
    if(!valid){RpGeometryDestroy(copy);return nullptr;}return copy;
}
static RpGeometry* PrivateGeometry(RpAtomic* atomic, bool verifiedLampMaterial=false) {
    if(!active || !atomic || (!verifiedLampMaterial && canEdit && !canEdit(atomic)))return nullptr;
    auto source=RpAtomicGetGeometry(atomic);if(!source)return nullptr;
    auto it=active->find(atomic);if(it!=active->end() && it->second==source)return source;
    auto copy=CloneGeometry(source);if(!copy)return nullptr;
    RpAtomicSetGeometry(atomic,copy,0);RpGeometryDestroy(copy);
    if(RpAtomicGetGeometry(atomic)!=copy)return nullptr;
    (*active)[atomic]=copy;return copy;
}
static void SetAtomicColor(RpAtomic* atomic,const RwRGBA& color) {
    auto geometry=PrivateGeometry(atomic);if(!geometry)return;
    RpGeometrySetFlags(geometry,RpGeometryGetFlags(geometry)|rpGEOMETRYMODULATEMATERIALCOLOR);
    for(int i=0;i<RpGeometryGetNumMaterials(geometry);++i)RpMaterialSetColor(RpGeometryGetMaterial(geometry,i),&color);
}

}
