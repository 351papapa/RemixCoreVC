  struct GeneralMaterialPrelude {
    bool black=false,prelit=false,textured=false;
    uint32_t savedDither=0,savedShade=0;
    template<class Ops> bool begin(Ops& ops,bool hasPrelit,bool hasTexture,bool lighting) {
      prelit=hasPrelit;textured=hasTexture;black=!lighting && !prelit;
      if(lighting) {
        if(!ops.setRS(141,prelit?1:0) || !ops.setRS(148,prelit?1:0))return false;
      } else if(black) {
        if(!ops.getRS(26,savedDither) || !ops.getRS(9,savedShade) ||
            !ops.setRS(60,0xff000000u) || !ops.setRS(26,0) || !ops.setRS(9,1))return false;
      }
      if(!textured) {
        if(!ops.nullTexture())return false;
        if(black && (!ops.setTSS(1,3) || !ops.setTSS(3,3) || !ops.setTSS(4,1)))return false;
      }
      return true;
    }
    template<class Ops> bool afterTexture(Ops& ops)const {
      return !black || !textured || (ops.setTSS(1,3) && ops.setTSS(3,3));
    }
    template<class Ops> bool finish(Ops& ops)const {
      if(!black)return true;
      if(!ops.setRS(26,savedDither) || !ops.setRS(9,savedShade))return false;
      // Original 0x678df5 then 0x678e00 writes ARG2 twice, not ARG1/ARG2.
      // Preserve those writes and leave TFACTOR/alpha state as native does.
      if(ops.rasterBound())return ops.setTSS(1,4) && ops.setTSS(3,2) && ops.setTSS(3,0);
      return ops.setTSS(1,3) && ops.setTSS(3,0);
    }
  };
  struct SkinMaterialNative {
    WorldMesh& world;
    GeneralMaterialPrelude prelude;
    using Lighting=void(__cdecl*)(RpAtomic*);
    using VertexAlpha=RwBool(__cdecl*)(RwBool);
    using SurfaceProps=RwBool(__cdecl*)(const RwRGBA*,const RwSurfaceProperties*,RwBool);
    struct Saved {
      vccorematerial::Snapshot core{};
      std::array<uint32_t,15> rs{};
      std::array<uint32_t,2> rwBlend{};
      std::array<uint32_t,21> tss{};
      std::array<uint32_t,6> logicalTexture{};
      std::array<uint32_t,2> alpha{};
      std::array<unsigned char,68> materialCache{},materialScratch{};
      D3DMATERIAL8 deviceMaterial{};
      IDirect3DBaseTexture8* texture=nullptr;
      UINT palette=0;bool paletteNeeded=false;
    } saved;
    static constexpr unsigned rsIds[15]={15,27,60,137,141,145,148,9,26,136,19,20,14,28,34};
    static constexpr unsigned tssIds[21]={1,2,3,4,5,6,11,13,14,15,16,17,18,19,20,21,24,25,26,27,28};
    IDirect3DDevice8* device=nullptr;
    explicit SkinMaterialNative(WorldMesh& owner):world(owner){}
    ~SkinMaterialNative(){if(saved.texture)saved.texture->Release();}
    bool save() {
      if(!world.coreMaterialBegin || !world.coreMaterialRestore ||
          !world.coreMaterialPending || !world.coreMaterialComplete)return false;
      device=*reinterpret_cast<IDirect3DDevice8**>(0x7897a8);
      if(!device || FAILED(device->GetTexture(0,&saved.texture)) ||
          FAILED(device->GetMaterial(&saved.deviceMaterial)))return false;
      for(size_t i=0;i<saved.rs.size();++i)
        if(!pendingRenderState(static_cast<D3DRENDERSTATETYPE>(rsIds[i]),saved.rs[i]))return false;
      for(size_t i=0;i<saved.tss.size();++i)
        if(!pendingTextureState(0,tssIds[i],saved.tss[i]))return false;
      memcpy(saved.logicalTexture.data(),reinterpret_cast<const void*>(0x787f40),24);
      memcpy(saved.alpha.data(),reinterpret_cast<const void*>(0x787f20),8);
      memcpy(saved.rwBlend.data(),reinterpret_cast<const void*>(0x788000),8);
      memcpy(saved.materialCache.data(),reinterpret_cast<const void*>(0x789760),68);
      memcpy(saved.materialScratch.data(),reinterpret_cast<const void*>(0x6ddeb8),68);
      // Palette changes only matter for paletted rasters. Requesting this query
      // on every ordinary D3D8to9 texture would reject adapters without palettes.
      const auto raster=reinterpret_cast<RwRaster*>(saved.logicalTexture[0]);
      const int ext=*reinterpret_cast<int*>(0xa0d8b0);
      saved.paletteNeeded=raster && *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(raster)+ext+4);
      if(saved.paletteNeeded && FAILED(device->GetCurrentTexturePalette(&saved.palette)))return false;
      saved.core.size=sizeof(saved.core);saved.core.version=1;
      return world.coreMaterialBegin(1,&saved.core)==1;
    }
    void restore() {
      // Restore driver bindings AND RenderWare's mirrors, otherwise a repeated
      // texture/material would be skipped by the original native cache checks.
      device->SetTexture(0,saved.texture);
      if(saved.paletteNeeded)device->SetCurrentTexturePalette(saved.palette);
      device->SetMaterial(&saved.deviceMaterial);
      memcpy(reinterpret_cast<void*>(0x787f40),saved.logicalTexture.data(),24);
      memcpy(reinterpret_cast<void*>(0x787f20),saved.alpha.data(),8);
      memcpy(reinterpret_cast<void*>(0x788000),saved.rwBlend.data(),8);
      memcpy(reinterpret_cast<void*>(0x789760),saved.materialCache.data(),68);
      memcpy(reinterpret_cast<void*>(0x6ddeb8),saved.materialScratch.data(),68);
      for(size_t i=0;i<saved.rs.size();++i)RwD3D8SetRenderState(rsIds[i],saved.rs[i]);
      for(size_t i=0;i<saved.tss.size();++i)RwD3D8SetTextureStageState(0,tssIds[i],saved.tss[i]);
      world.coreMaterialRestore(1,&saved.core);
    }
    bool setTexture(RpMaterial* material) {
      // The candidate refuses paletted source textures until palette rollback
      // has a validated adapter query. Ordinary managed textures are supported.
      return RwD3D8SetTexture(material?material->texture:nullptr,0)!=0 && prelude.afterTexture(*this);
    }
    bool nullTexture(){return RwD3D8SetTexture(nullptr,0)!=0;}
    bool getRS(unsigned id,uint32_t& value){return pendingRenderState(static_cast<D3DRENDERSTATETYPE>(id),value);}
    bool setRS(unsigned id,uint32_t value){return RwD3D8SetRenderState(id,value)!=0;}
    bool setTSS(unsigned id,uint32_t value){return RwD3D8SetTextureStageState(0,id,value)!=0;}
    bool rasterBound()const{return *reinterpret_cast<const uintptr_t*>(0x787f40)!=0;}
    bool setVertexAlpha(bool enabled) {
      return reinterpret_cast<VertexAlpha>(0x659cf0)(enabled?TRUE:FALSE)!=0;
    }
    uint8_t materialAlpha(RpMaterial* material)const{return material->color.alpha;}
    bool surfaceProperties(RpMaterial* material,bool vertexAlpha,bool modulate) {
      if(!RwD3D8SetRenderState(D3DRS_DIFFUSEMATERIALSOURCE,vertexAlpha?1:0))return false;
      return reinterpret_cast<SurfaceProps>(0x65f7f0)(&material->color,&material->surfaceProps,modulate?0x40:0)!=0;
    }
    int pendingColor(uint32_t& factor){return world.coreMaterialPending(1,&factor);}
    bool completeSurface(){return world.coreMaterialComplete(1)==1;}
    bool observe(vcdirectmaterial::Observed& o) {
      struct Field{unsigned id;uint32_t* value;};
      const Field states[]={{15,&o.alphaTest},{25,&o.alphaFunction},{24,&o.alphaReference},{27,&o.alphaBlend},
        {19,&o.sourceBlend},{20,&o.destinationBlend},{171,&o.blendOperation},{60,&o.textureFactor},
        {168,&o.writeMask},{137,&o.lighting},{141,&o.colorVertex},{145,&o.diffuseSource},{146,&o.specularSource}};
      for(const auto& state:states)
        if(!pendingRenderState(static_cast<D3DRENDERSTATETYPE>(state.id),*state.value))return false;
      const Field stages[]={{1,&o.colorOp},{2,&o.colorArg1},{3,&o.colorArg2},
        {4,&o.alphaOp},{5,&o.alphaArg1},{6,&o.alphaArg2}};
      for(const auto& state:stages)if(!pendingTextureState(0,state.id,*state.value))return false;
      // The original D3D8 pipeline cannot enable D3D9 separate-alpha states.
      // A plugin making device-direct D3D9 changes needs a separate adapter.
      return true;
    }
  };
  bool prepareGeneralPrelude(RpAtomic* atomic,uint32_t geometryFlags,
      SkinMaterialNative& native,bool& lighting) {
    uint32_t texcoord=0,transform=0,stage1=0;
    if(!pendingTextureState(0,11,texcoord) || !pendingTextureState(0,24,transform) ||
        !pendingTextureState(1,1,stage1) || texcoord!=0 || transform!=0 || stage1!=1)return false;
    reinterpret_cast<SkinMaterialNative::Lighting>(0x67b6d0)(atomic);
    uint32_t lightState=0;if(!pendingRenderState(D3DRS_LIGHTING,lightState))return false;
    lighting=lightState!=0;
    return native.prelude.begin(native,(geometryFlags&rpGEOMETRYPRELIT)!=0,
        (geometryFlags&(rpGEOMETRYTEXTURED|rpGEOMETRYTEXTURED2))!=0,lighting);
  }
