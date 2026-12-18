  struct SkinResource { MeshGroup group; size_t bytes=0; uint64_t seen=0; };
  struct SkinBinding { uint64_t key=0; MaterialStamp stamp{}; bool vertexAlpha=false; };
  struct SkinGeometry {
    RpMeshHeader* mesh=nullptr; uint16_t serial=0; uint32_t flags=0,cull=0;
    RpMorphTarget* morph=nullptr; const void* vertices=nullptr; const void* uv=nullptr;
    const void* weights=nullptr; const void* indices=nullptr; int count=0;
    uint32_t bones=0; uint64_t seen=0;
    std::vector<SkinBinding> surfaces;
  };
  std::unordered_map<GeometryVC*,SkinGeometry,PtrHash> skinGeometries;
  std::unordered_map<uint64_t,SkinResource> skinResources;
  size_t skinBytes=0;
  bool skinHookAttempted=false,skinHookInstalled=false,skinHookActive=false;
  bool pairedSkinChecked=false,pairedSkinSupported=false,pairedSkinMultiDrawSupported=false,nativeSkinFrame=false;
  bool pairedSkinScopeOpen=false;
  unsigned pairedSkinNativeDepth=0;
  uint64_t pairedSkinSubmissions=0;
  uint64_t skinAttempts=0,skinDraws=0,skinBuilds=0,skinRejected=0,skinUtilityFrame=UINT64_MAX;
  bool skinUtilitiesValid=false;
  std::array<uint64_t,12> skinReasons{};
  vcskin::PaletteShadow skinPalette;
  vccorematerial::Begin coreMaterialBegin=nullptr;
  vccorematerial::Restore coreMaterialRestore=nullptr;
  vccorematerial::Pending coreMaterialPending=nullptr;
  vccorematerial::Complete coreMaterialComplete=nullptr;
  #include "skin_material.inc"

  static bool skinRead(void*,vcskin::Ptr address,void* output,size_t size) {
    const auto* pointer=reinterpret_cast<const void*>(address);
    if(vcreadbatch::Scope::active) {
      if(!vcreadbatch::Scope::active->readable(pointer,size)) { return false; }
    } else if(!readable(pointer,size)) { return false; }
    return vcskin::NativeCpuRead(nullptr,address,output,size);
  }
  static vcskin::Memory skinMemory() { return {nullptr,&skinRead}; }
  bool usesPairedSkin() const {
    return mode==0 || retainedOpaqueStatics;
  }
  void probePairedSkin() {
    if(pairedSkinChecked || !usesPairedSkin() || !ready) { return; }
    char version[2]{};
    uint32_t size=0;
    pairedSkinSupported=api.SetConfigVariable &&
      api.GetGameValue("__remix.pairedLegacyDraw.version",version,sizeof(version),&size)==REMIXAPI_ERROR_CODE_SUCCESS &&
      size==sizeof(version) && version[0]=='1' && version[1]==0;
    char multiVersion[2]{};
    uint32_t multiSize=0;
    pairedSkinMultiDrawSupported=pairedSkinSupported &&
      api.GetGameValue("__remix.pairedLegacyDraw.multiDrawVersion",multiVersion,sizeof(multiVersion),&multiSize)==REMIXAPI_ERROR_CODE_SUCCESS &&
      multiSize==sizeof(multiVersion) && multiVersion[0]=='1' && multiVersion[1]==0;
    pairedSkinChecked=true;
    log(pairedSkinSupported
      ? (pairedSkinMultiDrawSupported
          ? "native-world GPU skin pairing available (multi-surface)"
          : "native-world GPU skin pairing available")
      : "native-world GPU skin pairing unavailable");
  }
  bool beginPairedSkinScope() {
    if(pairedSkinScopeOpen) { return false; }
    pairedSkinScopeOpen=api.SetConfigVariable("__remix.pairedLegacyDraw.begin","1")==REMIXAPI_ERROR_CODE_SUCCESS;
    return pairedSkinScopeOpen;
  }
  void endPairedSkinScope() noexcept {
    if(!pairedSkinScopeOpen) { return; }
    pairedSkinScopeOpen=false;pairedSkinNativeDepth=0;
    try { api.SetConfigVariable("__remix.pairedLegacyDraw.end","1"); } catch(...) {}
  }
  void clearSkins() {
    nativeSkinFrame=false;
    endPairedSkinScope();
    skinPalette.beforeOriginal(skinMemory(),vcskin::NativePaletteWriter());
    skinPalette.clear();skinGeometries.clear();
    for(auto& item:skinResources) { releaseGroup(item.second.group); }
    skinResources.clear();skinBytes=0;
  }
  void pruneSkins() {
    if(frame%120) { return; }
    for(auto it=skinGeometries.begin();it!=skinGeometries.end();) {
      if(frame-it->second.seen>600) { it=skinGeometries.erase(it); } else { ++it; }
    }
    std::set<uint64_t> used;
    for(const auto& entry:skinGeometries) {
      for(const auto& surface:entry.second.surfaces) { used.insert(surface.key); }
    }
    for(auto it=skinResources.begin();it!=skinResources.end();) {
      if(!used.count(it->first) && frame-it->second.seen>600) {
        skinBytes-=it->second.bytes;releaseGroup(it->second.group);it=skinResources.erase(it);
      } else { ++it; }
    }
    if (!diagnostics) return;
    log("gpu_skin attempts="+std::to_string(skinAttempts)+" draws="+std::to_string(skinDraws)+
      " paired_submissions="+std::to_string(pairedSkinSubmissions)+
      " builds="+std::to_string(skinBuilds)+" rejected="+std::to_string(skinRejected)+
      " geometries="+std::to_string(skinGeometries.size())+" resources="+std::to_string(skinResources.size())+
      " bytes="+std::to_string(skinBytes));
    for(size_t i=0;i<skinReasons.size();++i) {
      if(skinReasons[i]) { log("gpu_skin_fallback reason="+std::to_string(i)+" count="+std::to_string(skinReasons[i])); }
    }
  }
  bool skinPipeline(RpAtomic* atomic) {
    if(!skinHookActive || !vcatomicdispatch::Intact()) { return false; }
    if(skinUtilityFrame!=frame) {
      skinUtilityFrame=frame;skinUtilitiesValid=vcnativeutility::Intact();
    }
    if(!skinUtilitiesValid) { return false; }
    const auto pipeline=atomic->pipeline;
    if(!pipeline || pipeline!=*reinterpret_cast<RxPipeline**>(0x78a0d4) ||
        !readable(pipeline,sizeof(*pipeline)) || pipeline->locked || pipeline->numNodes!=1 ||
        pipeline->entryPoint!=0 || pipeline->pluginId!=0x116 || pipeline->pluginData!=1) { return false; }
    const auto node=pipeline->nodes;
    if(!readable(node,sizeof(*node)) || reinterpret_cast<uintptr_t>(node->nodeDef)!=0x6df8e8 ||
        reinterpret_cast<uintptr_t>(node->nodeDef->nodeMethods.nodeBody)!=0x66bc50 ||
        node->nodeDef->pipelineNodePrivateDataSize!=8 || !readable(node->privateData,8)) { return false; }
    const auto callbacks=static_cast<const uintptr_t*>(node->privateData);
    return callbacks[0]==0x678b30 && callbacks[1]==0x67b6d0;
  }
  bool skinMaterial(RpMaterial* material,uint32_t slot,PreparedMaterial& prepared) {
    if(!supportedMaterial(material,true)) { return false; }
    prepared.slot=slot;
    if(!material->texture) { return true; }
    const auto texture=material->texture;
    const int offset=*reinterpret_cast<int*>(0xA0D8B0);
    auto tex8=*reinterpret_cast<IUnknown**>(reinterpret_cast<unsigned char*>(texture->raster)+offset);
    IDirect3DTexture9* tex9=nullptr;
    if(FAILED(tex8->QueryInterface(__uuidof(IDirect3DTexture9),reinterpret_cast<void**>(&tex9))) || !tex9) {
      if(tex9) { tex9->Release(); } return false;
    }
    uint64_t hash=0;const auto status=api.dxvk_GetTextureHash(tex9,&hash);tex9->Release();
    if(status!=REMIXAPI_ERROR_CODE_SUCCESS || !hash) { return false; }
    wchar_t path[40]{};swprintf_s(path,L"game:0x%016llx",hash);
    prepared.texturePath=path;prepared.textured=true;prepared.textureHash=hash;
    prepared.addressing=texture->filterAddressing;return true;
  }
  bool buildSkin(RpAtomic* atomic,GeometryVC* geometry,const vcskin::SkinView& view,uint32_t cull,SkinGeometry& output) {
    if(!readable(geometry,sizeof(*geometry)) || geometry->locked || geometry->morphCount!=1 ||
        geometry->verticesCount<=0 || geometry->verticesCount>65536 || geometry->uvCount>1 ||
        !(geometry->flags&rpGEOMETRYNORMALS) || (geometry->flags&(rpGEOMETRYNATIVE|rpGEOMETRYNATIVEINSTANCE)) ||
        !readable(geometry->morph,sizeof(RpMorphTarget)) ||
        !readable(geometry->morph->verts,size_t(geometry->verticesCount)*sizeof(RwV3d)) ||
        !readable(geometry->morph->normals,size_t(geometry->verticesCount)*sizeof(RwV3d)) ||
        geometry->materials.numMaterials<=0 || geometry->materials.numMaterials>128 ||
        !readable(geometry->materials.materials,size_t(geometry->materials.numMaterials)*sizeof(void*))) { return false; }
    const bool prelit=(geometry->flags&rpGEOMETRYPRELIT)!=0;
    const bool textured=(geometry->flags&(rpGEOMETRYTEXTURED|rpGEOMETRYTEXTURED2))!=0;
    if((prelit && !readable(geometry->colors,size_t(geometry->verticesCount)*4)) ||
        (textured && !readable(geometry->uv[0],size_t(geometry->verticesCount)*8))) { return false; }
    const auto mesh=geometry->mesh;
    if(!readable(mesh,sizeof(*mesh)) || mesh->flags>1 || mesh->firstMeshOffset || !mesh->numMeshes ||
        mesh->numMeshes>128 || mesh->totalIndicesInMesh>192000) { return false; }
    const auto surfaces=reinterpret_cast<const RpMesh*>(mesh+1);
    if(!readable(surfaces,size_t(mesh->numMeshes)*sizeof(*surfaces))) { return false; }
    vcskin::Influences influences;std::vector<vcskin::Joint> joints;
    if(vcskin::CopyInfluences(skinMemory(),view,geometry->verticesCount,influences)!=vcskin::Failure::None ||
        vcskin::CopyCaptureSkeleton(skinMemory(),view,joints)!=vcskin::Failure::None) { return false; }
    std::vector<remixapi_HardcodedVertex> vertices(geometry->verticesCount);
    for(size_t i=0;i<vertices.size();++i) {
      auto& vertex=vertices[i];memcpy(vertex.position,&geometry->morph->verts[i],12);
      memcpy(vertex.normal,&geometry->morph->normals[i],12);
      if(textured) { memcpy(vertex.texcoord,&geometry->uv[0][i],8); }
      vertex.color=prelit?color(geometry->colors[i]):0xffffffffu;
      for(float value:vertex.position) { if(!std::isfinite(value)) { return false; } }
      for(float value:vertex.normal) { if(!std::isfinite(value)) { return false; } }
      for(float value:vertex.texcoord) { if(!std::isfinite(value)) { return false; } }
    }
    std::vector<PreparedMaterial> materials(mesh->numMeshes);
    std::vector<bool> alpha(mesh->numMeshes,false);
    uint64_t total=0;
    for(unsigned i=0;i<mesh->numMeshes;++i) {
      const auto& surface=surfaces[i];int slot=-1;
      if(!surface.numIndices || !readable(surface.indices,size_t(surface.numIndices)*2)) { return false; }
      total+=surface.numIndices;if(total>mesh->totalIndicesInMesh) { return false; }
      for(int j=0;j<geometry->materials.numMaterials;++j) {
        if(surface.material==geometry->materials.materials[j]) { slot=j;break; }
      }
      if(slot<0 || !skinMaterial(surface.material,slot,materials[i])) { return false; }
      const auto range=std::minmax_element(surface.indices,surface.indices+surface.numIndices);
      if(*range.second>=vertices.size()) { return false; }
      for(uint32_t v=*range.first;v<=*range.second;++v) {
        const auto sourceColor=prelit?color(geometry->colors[v]):0xffffffffu;
        alpha[i]=alpha[i] || ((sourceColor>>24)!=255);
        vertices[v].color=vcdirectmaterial::NativeColor(sourceColor,color(surface.material->color),
          prelit && (geometry->flags&rpGEOMETRYMODULATEMATERIALCOLOR));
      }
    }
    if(total!=mesh->totalIndicesInMesh) { return false; }
    SkinGeometry entry;
    entry.mesh=mesh;entry.serial=mesh->serialNum;entry.flags=geometry->flags;entry.cull=cull;
    entry.morph=geometry->morph;entry.vertices=geometry->morph->verts;entry.uv=geometry->uv[0];
    entry.weights=reinterpret_cast<void*>(view.weights);entry.indices=reinterpret_cast<void*>(view.indices);
    entry.count=geometry->verticesCount;entry.bones=view.boneCount;entry.seen=frame;
    for(unsigned i=0;i<mesh->numMeshes;++i) {
      vcskin::Surface surface;
      if(!vcskin::PrepareSurface(vertices,surfaces[i].indices,surfaces[i].numIndices,mesh->flags,cull,
          influences,materials[i].textureHash,joints,surface)) { return false; }
      auto resource=skinResources.find(surface.key);
      if(resource==skinResources.end()) {
        const size_t payload=surface.vertices.size()*64+surface.indices.size()*4+surface.weights.size()*8;
        if(payload>64*1024*1024-skinBytes) { return false; }
        SkinResource created;created.bytes=payload;created.seen=frame;
        remixapi_MeshInfoSurfaceTriangles info{};info.vertices_values=surface.vertices.data();
        info.vertices_count=surface.vertices.size();info.indices_values=surface.indices.data();info.indices_count=surface.indices.size();
        info.skinning_hasvalue=1;info.skinning_value={5,surface.weights.data(),uint32_t(surface.weights.size()),surface.bones.data(),uint32_t(surface.bones.size())};
        if(!createMaterial(materials[i],created.group,info.material)) { return false; }
        remixapi_MeshInfo meshInfo{};meshInfo.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO;meshInfo.hash=surface.key;
        meshInfo.surfaces_values=&info;meshInfo.surfaces_count=1;
        if(api.CreateMesh(&meshInfo,&created.group.mesh)!=REMIXAPI_ERROR_CODE_SUCCESS || !created.group.mesh) {
          releaseGroup(created.group);return false;
        }
        try { resource=skinResources.emplace(surface.key,std::move(created)).first; }
        catch(...) { releaseGroup(created.group);throw; }
        skinBytes+=payload;++creates;++skinBuilds;
        if(diagnostics) {
          char message[200]{};sprintf_s(message,"gpu_skin_asset key=%016llX vertices=%u indices=%u bones=%u",
            static_cast<unsigned long long>(surface.key),unsigned(surface.vertices.size()),unsigned(surface.indices.size()),view.boneCount);
          log(message);
        }
      }
      auto material=surfaces[i].material;auto texture=material->texture;
      entry.surfaces.push_back({surface.key,{material,texture,texture?texture->raster:nullptr,color(material->color),
        materials[i].slot,texture?texture->filterAddressing:0,materials[i].textureHash},alpha[i]});
    }
    output=std::move(entry);return true;
  }
  static remixapi_InstanceInfoBlendEXT skinApiBlend(const vclegacy::BlendState& s) {
    remixapi_InstanceInfoBlendEXT b{};b.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_BLEND_EXT;
    b.alphaTestEnabled=s.alphaTestEnabled;b.alphaTestReferenceValue=uint8_t(s.alphaTestReferenceValue);b.alphaTestCompareOp=s.alphaTestCompareOp;
    b.alphaBlendEnabled=s.alphaBlendEnabled;b.srcColorBlendFactor=s.srcColorBlendFactor;b.dstColorBlendFactor=s.dstColorBlendFactor;b.colorBlendOp=s.colorBlendOp;
    b.textureColorArg1Source=s.textureColorArg1Source;b.textureColorArg2Source=s.textureColorArg2Source;b.textureColorOperation=s.textureColorOperation;
    b.textureAlphaArg1Source=s.textureAlphaArg1Source;b.textureAlphaArg2Source=s.textureAlphaArg2Source;b.textureAlphaOperation=s.textureAlphaOperation;
    b.tFactor=s.tFactor;b.isTextureFactorBlend=s.isTextureFactorBlend;b.srcAlphaBlendFactor=s.srcAlphaBlendFactor;
    b.dstAlphaBlendFactor=s.dstAlphaBlendFactor;b.alphaBlendOp=s.alphaBlendOp;b.writeMask=s.writeMask;b.isVertexColorBakedLighting=s.isVertexColorBakedLighting;
    return b;
  }
  bool trySkin(RpAtomic* atomic) {
    const bool usePair=nativeSkinFrame;
    if((usesPairedSkin() ? !usePair : (!inScene || mode<2)) ||
       pairedSkinScopeOpen || !ready || !atomic || !atomic->pipeline) { return false; }
    if(atomic->pipeline!=*reinterpret_cast<RxPipeline**>(0x78a0d4)) { return false; }
    ++skinAttempts;
    const auto reject=[&](unsigned reason) { ++skinRejected;++skinReasons[reason];skinPalette.cancel();return false; };
    if(!skinPipeline(atomic)) { return reject(0); }
    vcskin::SkinView view;
    if(vcskin::ReadView(skinMemory(),uint32_t(reinterpret_cast<uintptr_t>(atomic)),
        *reinterpret_cast<int32_t*>(0x78A0B4),*reinterpret_cast<int32_t*>(0x78A0B8),view)!=vcskin::Failure::None) { return reject(1); }
    auto geometry=reinterpret_cast<GeometryVC*>(atomic->geometry);
    if(!geometry || geometry->locked || !geometry->mesh || !geometry->morph) { return reject(2); }
    if(usePair && (!readable(geometry->mesh,sizeof(*geometry->mesh)) || !geometry->mesh->numMeshes ||
        (!pairedSkinMultiDrawSupported && geometry->mesh->numMeshes!=1))) { return reject(2); }
    uint32_t cull=0,zwrite=0,ztest=0;
    if(!pendingRenderState(D3DRS_CULLMODE,cull) || cull<1 || cull>3 ||
        !pendingRenderState(D3DRS_ZWRITEENABLE,zwrite) || !pendingRenderState(D3DRS_ZENABLE,ztest) || !zwrite || !ztest) { return reject(3); }
    auto it=skinGeometries.find(geometry);
    if(it!=skinGeometries.end()) {
      const auto& e=it->second;
      bool valid=e.mesh==geometry->mesh && e.serial==geometry->mesh->serialNum && e.flags==geometry->flags && e.cull==cull &&
        e.morph==geometry->morph && e.vertices==geometry->morph->verts && e.uv==geometry->uv[0] && e.count==geometry->verticesCount &&
        e.bones==view.boneCount && e.weights==reinterpret_cast<void*>(view.weights) && e.indices==reinterpret_cast<void*>(view.indices);
      for(const auto& b:e.surfaces) {
        const auto& s=b.stamp;auto material=s.material;
        valid=valid && readable(material,sizeof(*material)) && !material->pipeline && color(material->color)==s.rgba &&
          material->texture==s.texture && (!s.texture || (readable(s.texture,sizeof(*s.texture)) &&
          s.texture->raster==s.raster && s.texture->filterAddressing==s.addressing));
      }
      if(!valid) { skinGeometries.erase(it);it=skinGeometries.end(); }
    }
    if(it==skinGeometries.end()) {
      SkinGeometry created;
      if(!buildSkin(atomic,geometry,view,cull,created)) { return reject(4); }
      it=skinGeometries.emplace(geometry,std::move(created)).first;
    }
    vcskin::Pose pose;
    if(skinPalette.prepare(skinMemory(),vcskin::NativeMatrixOps(),view,pose)!=vcskin::Failure::None) { return reject(5); }
    pose.bones.push_back({});
    if(!usePair && !submitCamera()) { return reject(6); }
    SkinMaterialNative native(*this);
    if(!native.save()) { return reject(7); }
    struct Rollback { SkinMaterialNative& native;bool committed=false;~Rollback(){if(!committed)native.restore();} } rollback{native};
    bool lighting=false;
    if(!prepareGeneralPrelude(atomic,geometry->flags,native,lighting)) { return reject(8); }
    std::vector<remixapi_InstanceInfoBlendEXT> blends;blends.reserve(it->second.surfaces.size());
    for(const auto& binding:it->second.surfaces) {
      const auto material=binding.stamp.material;
      if(!native.setTexture(material) || !native.setVertexAlpha(binding.vertexAlpha || material->color.alpha!=255) ||
          (lighting && !native.surfaceProperties(material,binding.vertexAlpha,(geometry->flags&rpGEOMETRYMODULATEMATERIALCOLOR)!=0))) { return reject(8); }
      vcdirectmaterial::Observed observed;vclegacy::BlendState blend;
      if(!native.observe(observed) || !vcdirectmaterial::Decode(observed,(geometry->flags&rpGEOMETRYPRELIT)!=0,blend)) { return reject(8); }
      uint32_t factor=0;const auto overridden=native.pendingColor(factor);
      if(overridden<0) { return reject(8); }
      if(overridden) { vcdirectmaterial::ApplyCoreColor(factor,blend); }
      blends.push_back(skinApiBlend(blend));
      if(!native.completeSurface()) { return reject(8); }
    }
    if(!native.prelude.finish(native)) { return reject(8); }
    remixapi_InstanceInfoBoneTransformsEXT bones{};bones.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_BONE_TRANSFORMS_EXT;
    bones.boneTransforms_values=pose.bones.data();bones.boneTransforms_count=uint32_t(pose.bones.size());
    if(usePair) {
      // RenderWare must enter its own callback with the original material and palette state.
      native.restore();rollback.committed=true;
      skinPalette.cancel();
      if(!beginPairedSkinScope()) { return reject(9); }
    }
    flushOrderedLocked();
    for(size_t i=0;i<it->second.surfaces.size();++i) {
      auto& resource=skinResources.at(it->second.surfaces[i].key);bones.pNext=&blends[i];
      remixapi_InstanceInfo instance{};instance.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;instance.pNext=&bones;
      instance.mesh=resource.group.mesh;instance.transform=pose.objectToWorld;instance.doubleSided=cull==D3DCULL_NONE;
      if(api.DrawInstance(&instance)!=REMIXAPI_ERROR_CODE_SUCCESS) {
        if(usePair) { endPairedSkinScope(); }
        ++failures;return reject(9);
      }
      resource.seen=frame;
    }
    if(usePair) {
      it->second.seen=frame;++pairedSkinSubmissions;
      return false;
    }
    rollback.committed=true;skinPalette.submitted();it->second.seen=frame;++skinDraws;return true;
  }
  static bool __cdecl skinDispatch(void* pointer,uintptr_t) {
    auto& self=get();std::lock_guard<std::recursive_mutex> lock(self.mutex);
    auto atomic=static_cast<RpAtomic*>(pointer);
    try {
      return self.trySkin(atomic);
    }
    catch(...) {
      if(!self.pairedSkinNativeDepth) { self.endPairedSkinScope(); }
      ++self.failures;self.skinPalette.cancel();return false;
    }
  }
  static void __cdecl skinBeforeNative(void*) {
    auto& self=get();
    if(self.pairedSkinScopeOpen) { ++self.pairedSkinNativeDepth; }
    self.skinPalette.beforeOriginal(skinMemory(),vcskin::NativePaletteWriter());
  }
  static void __cdecl skinAfterNative(void*,void*) {
    auto& self=get();
    if(self.pairedSkinScopeOpen && self.pairedSkinNativeDepth && !--self.pairedSkinNativeDepth) {
      self.endPairedSkinScope();
    }
    self.skinPalette.afterOriginal();
  }
  void installSkin(HMODULE module) {
    if(skinHookInstalled || defaultCallback!=reinterpret_cast<RpAtomicCallBackRender>(0x6405a0) ||
        memcmp(reinterpret_cast<void*>(0x6405a0),vcatomicdispatch::signature,sizeof(vcatomicdispatch::signature))) { return; }
    const auto core=vccorehost::services();
    coreMaterialBegin=core.materialBegin;
    coreMaterialRestore=core.materialRestore;
    coreMaterialPending=core.materialPending;
    coreMaterialComplete=core.materialComplete;
    if(!coreMaterialBegin || !coreMaterialRestore || !coreMaterialPending || !coreMaterialComplete) { return; }
    auto create=reinterpret_cast<int(WINAPI*)(void*,void*,void**)>(GetProcAddress(module,"MH_CreateHook"));
    auto enable=reinterpret_cast<int(WINAPI*)(void*)>(GetProcAddress(module,"MH_EnableHook"));
    auto disable=reinterpret_cast<int(WINAPI*)(void*)>(GetProcAddress(module,"MH_DisableHook"));
    auto remove=reinterpret_cast<int(WINAPI*)(void*)>(GetProcAddress(module,"MH_RemoveHook"));
    if(!create || !enable || !disable || !remove) { return; }
    if(create(reinterpret_cast<void*>(0x6405a0),reinterpret_cast<void*>(&vcatomicdispatch::Thunk),reinterpret_cast<void**>(&vcatomicdispatch::original))) { return; }
    vcatomicdispatch::attempt=&skinDispatch;vcatomicdispatch::before=&skinBeforeNative;vcatomicdispatch::completed=&skinAfterNative;
    if(enable(reinterpret_cast<void*>(0x6405a0)) || !vcatomicdispatch::Intact()) {
      disable(reinterpret_cast<void*>(0x6405a0));remove(reinterpret_cast<void*>(0x6405a0));
      vcatomicdispatch::attempt=nullptr;vcatomicdispatch::before=nullptr;vcatomicdispatch::completed=nullptr;return;
    }
    skinHookInstalled=skinHookActive=true;nativeCodeFrame=UINT64_MAX;
    log("GPU skin host installed; stable captured asset keys; bind geometry uploaded once; GPU vertex deformation");
  }
  void updateSkinHook() {
    const bool wantSkinHook=installed && (usesPairedSkin() ? pairedSkinSupported && ready : mode>=2);
    if(wantSkinHook==skinHookActive || (!skinHookInstalled && skinHookAttempted)) return;
    const auto module=GetModuleHandleW(L"MinHook.x86.dll");
    if(!module) return;
    if(!skinHookInstalled) {
      skinHookAttempted=true;
      installSkin(module);
      return;
    }
    const auto setHook=reinterpret_cast<int(WINAPI*)(void*)>(
        GetProcAddress(module,wantSkinHook?"MH_EnableHook":"MH_DisableHook"));
    if(setHook && !setHook(reinterpret_cast<void*>(0x6405a0))) {
      skinHookActive=wantSkinHook;
      nativeCodeFrame=UINT64_MAX;
    }
  }
