  #include "direct_asset_cache.h"
  vcdirect::Failure directMaterial(RpMaterial* material,uint32_t slot,bool textured,PreparedMaterial& out) {
    using F=vcdirect::Failure;
    if(!supportedMaterial(material,true) || color(material->color)!=0xffffffffu)return F::Material;
    out.slot=slot;
    if(!material->texture)return F::None;
    if(!textured)return F::Material;
    auto texture=material->texture;
    const int offset=*reinterpret_cast<int*>(0xA0D8B0);
    auto tex8=*reinterpret_cast<IUnknown**>(reinterpret_cast<unsigned char*>(texture->raster)+offset);
    IDirect3DTexture9* tex9=nullptr;
    if(FAILED(tex8->QueryInterface(__uuidof(IDirect3DTexture9),reinterpret_cast<void**>(&tex9))) || !tex9) {
      if(tex9)tex9->Release();return F::TextureResource;
    }
    struct ReleaseTexture {IDirect3DTexture9* texture;~ReleaseTexture(){texture->Release();}} release{tex9};
    const auto levels=tex9->GetLevelCount();
    if(!levels || levels>16)return F::TextureResource;
    uint64_t pixels=0;
    for(unsigned level=0;level<levels;++level) {
      D3DSURFACE_DESC description{};
      if(FAILED(tex9->GetLevelDesc(level,&description)) || !description.Width || !description.Height ||
          description.Width>8192 || description.Height>8192 || description.Pool!=D3DPOOL_MANAGED ||
          (description.Usage&(D3DUSAGE_DYNAMIC|D3DUSAGE_RENDERTARGET|D3DUSAGE_DEPTHSTENCIL)))return F::TextureResource;
      pixels+=uint64_t(description.Width)*description.Height;
      if(pixels>64ull*1024*1024)return F::Budget;
      if(vcdirect::NoAlphaFormat(description.Format))continue;
      D3DLOCKED_RECT locked{};
      if(FAILED(tex9->LockRect(level,&locked,nullptr,D3DLOCK_READONLY)))return F::TextureResource;
      const bool opaque=locked.Pitch>0 && vcdirect::OpaqueLevel(description.Format,description.Width,
          description.Height,locked.pBits,size_t(locked.Pitch));
      tex9->UnlockRect(level);
      if(!opaque)return F::TextureAlpha;
    }
    uint64_t hash=0;
    if(api.dxvk_GetTextureHash(tex9,&hash)!=REMIXAPI_ERROR_CODE_SUCCESS || !hash)return F::TextureResource;
    wchar_t path[40]{};swprintf_s(path,L"game:0x%016llx",hash);out.texturePath=path;
    out.addressing=texture->filterAddressing;out.textured=true;out.textureHash=hash;
    return F::None;
  }
  vcdirect::Failure buildDirect(GeometryVC* geometry,Entry& entry,uint32_t cull,bool speculative=false) {
    using F=vcdirect::Failure;
    // This builder is also called before any entity draw. Do not rely on draw's
    // validation having run, and never dereference morph before checking it.
    if(!readable(geometry,sizeof(*geometry)) || geometry->morphCount!=1 ||
        geometry->verticesCount<=0 || geometry->verticesCount>maxVertices ||
        geometry->trianglesCount<=0 || geometry->trianglesCount>64000 ||
        geometry->materials.numMaterials<=0 || geometry->materials.numMaterials>64 ||
        !readable(geometry->morph,sizeof(RpMorphTarget)))return F::Geometry;
    if(cull!=D3DCULL_NONE && cull!=D3DCULL_CW && cull!=D3DCULL_CCW)return F::Geometry;
    if(!entry.groups.empty() || entry.capturing || !entry.captured.empty())return F::Geometry;
    if(!nativePipelineSupported() ||
        (geometry->flags&(rpGEOMETRYNATIVE|rpGEOMETRYNATIVEINSTANCE)))return F::Identity;
    // The native strip's authored key is independent of API vertex packing.
    if(!(geometry->flags&rpGEOMETRYPRELIT) || geometry->uvCount>1 || geometry->locked ||
        !readable(geometry->triangles,size_t(geometry->trianglesCount)*sizeof(RpTriangle)) ||
        !readable(geometry->morph->verts,size_t(geometry->verticesCount)*sizeof(RwV3d)) ||
        !readable(geometry->colors,size_t(geometry->verticesCount)*sizeof(RwRGBA)) ||
        !readable(geometry->materials.materials,size_t(geometry->materials.numMaterials)*sizeof(void*)))return F::Geometry;
    const bool textured=(geometry->flags&(rpGEOMETRYTEXTURED|rpGEOMETRYTEXTURED2))!=0;
    const bool normals=(geometry->flags&rpGEOMETRYNORMALS)!=0;
    if(textured && (geometry->uvCount!=1 || !readable(geometry->uv[0],size_t(geometry->verticesCount)*sizeof(RwTexCoords))))return F::Geometry;
    if(normals && !readable(geometry->morph->normals,size_t(geometry->verticesCount)*sizeof(RwV3d)))return F::Geometry;
    std::vector<vcmesh::Vertex> vertices(geometry->verticesCount);
    for(size_t i=0;i<vertices.size();++i) {
      auto& vertex=vertices[i];
      memcpy(vertex.position,&geometry->morph->verts[i],12);
      if(normals)memcpy(vertex.normal,&geometry->morph->normals[i],12);
      if(textured)memcpy(vertex.uv,&geometry->uv[0][i],8);
      const auto& rgba=geometry->colors[i];
      if(rgba.alpha!=255)return F::Material;
      vertex.color=vcmesh::PackRGBA(rgba.red,rgba.green,rgba.blue,rgba.alpha);
    }
    const auto* meshHeader=geometry->mesh;
    if(!readable(meshHeader,sizeof(*meshHeader)) || meshHeader->flags!=1 ||
        !meshHeader->numMeshes || meshHeader->numMeshes>64 || meshHeader->firstMeshOffset!=0 ||
        !meshHeader->totalIndicesInMesh || meshHeader->totalIndicesInMesh>192000)return F::Identity;
    const auto* meshes=reinterpret_cast<const RpMesh*>(reinterpret_cast<const uint8_t*>(meshHeader+1)+meshHeader->firstMeshOffset);
    if(!readable(meshes,size_t(meshHeader->numMeshes)*sizeof(*meshes)))return F::Identity;
    // The original D3D8 node uses geometry's cache exclusively for one morph.
    const auto* resource=geometry->entry;
    const RxD3D8InstanceData* native=nullptr;
    if(resource) {
      if(!readable(resource,sizeof(*resource)))return F::Identity;
      const auto* header=reinterpret_cast<const RxD3D8ResEntryHeader*>(resource+1);
      const size_t expected=sizeof(*header)+size_t(meshHeader->numMeshes)*sizeof(RxD3D8InstanceData);
      if(resource->size<int(expected) || !readable(header,expected) ||
          header->serialNumber!=meshHeader->serialNum || header->numMeshes!=meshHeader->numMeshes)return F::Identity;
      native=reinterpret_cast<const RxD3D8InstanceData*>(header+1);
    }
    vcmesh::Limits limits;limits.maxInputVertices=maxVertices;limits.maxInputTriangles=192000;
    limits.maxOutputVertices=131072;limits.maxOutputIndices=192000;limits.maxSurfaces=1;
    vcmesh::Result converted;
    std::vector<uint64_t> identities;identities.reserve(meshHeader->numMeshes);
    std::array<uint32_t,64> nativeFvfs{};
    size_t totalIndices=0;
    for(unsigned i=0;i<meshHeader->numMeshes;++i) {
      const auto& mesh=meshes[i];int slot=-1;
      if(mesh.numIndices<3 || mesh.numIndices>192000 ||
          !readable(mesh.indices,size_t(mesh.numIndices)*sizeof(*mesh.indices)))return F::Identity;
      totalIndices+=mesh.numIndices;if(totalIndices>meshHeader->totalIndicesInMesh)return F::Identity;
      for(int j=0;j<geometry->materials.numMaterials;++j)if(geometry->materials.materials[j]==mesh.material){slot=j;break;}
      if(slot<0)return F::Identity;
      if(native) {
        const auto range=std::minmax_element(mesh.indices,mesh.indices+mesh.numIndices);
        const auto& data=native[i];
        if(data.remapped || !data.indexBuffer || data.primType!=D3DPT_TRIANGLESTRIP ||
            data.material!=mesh.material || data.minVert!=*range.first ||
            data.numVertices!=int(*range.second-*range.first+1) || data.numIndices!=int(mesh.numIndices))return F::Identity;
        if(attributeMode.active) {
          const uint32_t expectedFvf=D3DFVF_XYZ|D3DFVF_DIFFUSE|(normals?D3DFVF_NORMAL:0u)|(textured?D3DFVF_TEX1:0u);
          const uint32_t expectedStride=12+(normals?12:0)+4+(textured?8:0);
          if(data.vertexShader!=expectedFvf || data.stride!=int(expectedStride))return F::Identity;
        }
        nativeFvfs[i]=data.vertexShader;
      }
      uint64_t identity=0;
      auto surface=attributeMode.active?
        vcdirect::ConvertNativeStripExactAttributes(vertices.data(),vertices.size(),mesh.indices,mesh.numIndices,
          normals,textured,limits,ruleFingerprint,identity):
        vcdirect::ConvertNativeStrip(vertices.data(),vertices.size(),mesh.indices,mesh.numIndices,
          normals,limits,ruleFingerprint,identity);
      if(!surface || surface.surfaces.size()!=1)return F::Identity;
      surface.surfaces[0].materialIndex=uint32_t(slot);
      identities.push_back(identity);converted.surfaces.push_back(std::move(surface.surfaces[0]));
    }
    if(totalIndices!=meshHeader->totalIndicesInMesh)return F::Identity;
    size_t payload=0;
    std::vector<PreparedMaterial> materials(converted.surfaces.size());
    std::vector<MaterialStamp> stamps;stamps.reserve(converted.surfaces.size());
    std::vector<vcgroup::Plan> plans;plans.reserve(converted.surfaces.size());
    for(size_t i=0;i<converted.surfaces.size();++i) {
      const auto& surface=converted.surfaces[i];
      if(vcretry::AddSurfaceBytes(surface.vertices.size(),surface.indices.size(),sizeof(remixapi_HardcodedVertex),8*1024*1024,payload)!=vcretry::Failure::None)return F::Budget;
      auto* material=geometry->materials.materials[surface.materialIndex];
      const auto failure=directMaterial(material,surface.materialIndex,textured,materials[i]);
      if(failure!=F::None)return failure;
      if((!materials[i].textureHash && !zeroMaterialReady) || !(identities[i]^materials[i].textureHash))return F::Identity;
      stamps.push_back({material,material->texture,material->texture?material->texture->raster:nullptr,
          color(material->color),surface.materialIndex,material->texture?material->texture->filterAddressing:0,materials[i].textureHash});
      vclegacy::BlendState blend{};
      blend.alphaTestCompareOp=7;blend.srcColorBlendFactor=1;blend.srcAlphaBlendFactor=1;
      blend.textureColorArg1Source=materials[i].textured?1:2;blend.textureColorArg2Source=2;
      blend.textureColorOperation=materials[i].textured?3:1;
      blend.textureAlphaArg1Source=2;blend.textureAlphaOperation=1;
      blend.writeMask=15;blend.isVertexColorBakedLighting=1;
      plans.push_back({i,1,blend,cull});
    }
    if(!vcretry::CanAdmit(bytes,payload,memoryBudget) || !groupPolicy.accepts(plans.size()))return F::Budget;
    if(speculative && (!vcretry::CanAdmit(directPrewarmBytes,payload,64*1024*1024) ||
        !vcretry::CanAdmit(bytes,payload,memoryBudget-64*1024*1024)))return F::Budget;
    vcasset::Key assetKey{};bool cacheHit=false;
    if(assetCacheEnabled) {
      DirectAssetKeyState state;
      state.ruleFingerprint=ruleFingerprint;state.geometryFlags=geometry->flags;state.cull=cull;
      state.originalAttributes=attributeMode.active;state.zeroMaterial=zeroMaterialReady;state.nativeLayout=native!=nullptr;
      state.vertexAttributeFlags=attributeMode.active && !normals?REMIXAPI_LEGACY_VERTEX_ATTRIBUTE_NORMAL_ABSENT:0u;
      assetKey=directAssetFingerprint(state,converted.surfaces,identities,materials,plans,nativeFvfs.data());
      size_t cachedBytes=0;
      cacheHit=assetCache.take(assetKey,entry.groups,cachedBytes);
      if(cacheHit){payload=cachedBytes;++assetCacheHits;}
      else assetCache.trim(memoryBudget-bytes-payload,[this](MeshGroup& group){releaseGroup(group);});
    }
    F failure=F::Create;
    const bool built=cacheHit || vcgroup::BuildAll(plans,entry.groups,[&](const vcgroup::Plan& plan,MeshGroup& group) {
      const auto& source=converted.surfaces[plan.first];
      group.blend=plan.blend;group.cullMode=cull;
      std::vector<remixapi_HardcodedVertex> apiVertices(source.vertices.size());
      for(size_t i=0;i<apiVertices.size();++i) {
        memcpy(apiVertices[i].position,source.vertices[i].position,12);
        memcpy(apiVertices[i].normal,source.vertices[i].normal,12);
        memcpy(apiVertices[i].texcoord,source.vertices[i].uv,8);apiVertices[i].color=source.vertices[i].color;
      }
      auto indices=source.indices;
      if(cull==D3DCULL_CW)for(size_t i=0;i<indices.size();i+=3)std::swap(indices[i+1],indices[i+2]);
      remixapi_MeshInfoSurfaceTriangles surface{};
      surface.vertices_values=apiVertices.data();surface.vertices_count=apiVertices.size();
      surface.indices_values=indices.data();surface.indices_count=indices.size();
      if(!createMaterial(materials[plan.first],group,surface.material))return false;
      remixapi_MeshInfo mesh{};mesh.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO;
      mesh.hash=0x5643444900000000ull + ++generation;
      remixapi_LegacySurfaceIdentity identity{identities[plan.first]^materials[plan.first].textureHash,
          identities[plan.first],materials[plan.first].textureHash,ruleFingerprint};
      remixapi_MeshInfoLegacySurfaceEXT alias{};alias.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO_LEGACY_SURFACE_EXT;
      alias.surfaces_count=1;alias.surfaces_values=&identity;
      // This describes authored CPU normal presence; it is not a claimed native FVF.
      const auto identityV2=vcattributes::MakeIdentity(identity,normals?vcattributes::FvfNormal:0u);
      remixapi_MeshInfoLegacySurfaceV2EXT aliasV2{};aliasV2.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO_LEGACY_SURFACE_V2_EXT;
      aliasV2.surfaces_count=1;aliasV2.surfaces_values=&identityV2;
      mesh.pNext=attributeMode.active?static_cast<void*>(&aliasV2):static_cast<void*>(&alias);
      mesh.surfaces_values=&surface;mesh.surfaces_count=1;
      const auto result=api.CreateMesh(&mesh,&group.mesh);
      if(group.mesh)++creates;
      return result==REMIXAPI_ERROR_CODE_SUCCESS && group.mesh;
    },[&](MeshGroup& group){releaseGroup(group);});
    if(!built)return failure;
    entry.refreshGroupOrder();
    entry.assetKey=assetKey;entry.assetKeyValid=assetCacheEnabled;
    entry.geometry=reinterpret_cast<uintptr_t>(geometry);entry.captureGeneration=++captureSerial;
    entry.directMesh=geometry->mesh;entry.directMeshSerial=geometry->mesh->serialNum;
    entry.direct=true;entry.preCull=cull;entry.stamps=std::move(stamps);
    entry.morph=geometry->morph;entry.vertices=geometry->morph->verts;entry.count=geometry->verticesCount;
    entry.materialArray=geometry->materials.materials;entry.materialCount=geometry->materials.numMaterials;
    entry.directFlags=geometry->flags;entry.directTriangles=geometry->triangles;
    entry.directColors=geometry->colors;entry.directUv=geometry->uv[0];
    entry.bytes=payload;bytes+=payload;entry.seen=frame;
    if(activeEntity)entry.model=activeEntity->m_nModelIndex;
    if(!cacheHit)++directBuilds;
    if(diagnostics)try {log("direct_asset model="+std::to_string(entry.model)+" surfaces="+std::to_string(entry.groups.size())+
        " bytes="+std::to_string(payload)+" legacy_capture=0 legacy_mesh_alias=cpu_native_strip attributesV2="+
        std::to_string(attributeMode.active)+" cache_hit="+std::to_string(cacheHit));}catch(...){++failures;}
    return F::None;
  }
