  bool tryBuildDirect(GeometryVC* geometry,Entry& entry,uint32_t cull,bool visible,bool early=false) {
    if(!directAssets || mode!=3 || !ready || !retainedReady || entry.retiring ||
        !entry.groups.empty() || entry.capturing || !entry.captured.empty() ||
        frame<entry.retry)return false;
    // A speculative prewarm failure must not prevent the first real draw from
    // retrying with its live state/resources. Consume that exception only once.
    if(frame<entry.directRetry && !(visible && entry.directPrewarmFailed))return false;
    // First visibility never overrides the frame's creation budget.
    const int curBuildBudget = activeBuildBudget();
    const int curPrewarmBudget = activePrewarmBudget();
    const int maxDirectAttempts = (std::max)(curBuildBudget * 2, 64);
    if((visible && (builtThisFrame>=curBuildBudget || directAttemptsThisFrame>=maxDirectAttempts || cacheReattachesThisFrame>=128)) ||
        (!visible && (prewarmedThisFrame>=curPrewarmBudget || directPrewarmBytes>=64*1024*1024))) {
      if(visible){++directBudgetDeferrals;noteDirectFailure(activeEntity?activeEntity->m_nModelIndex:entry.model,early?2:1,unsigned(vcdirect::Failure::Budget));}
      return false;
    }
    if(visible) {
      preparation.erase(geometry);++directVisibleAttempts;++directAttemptsThisFrame;

    } else ++directPrewarmAttempts;
    entry.directPrewarmFailed=!visible;
    const uint64_t cacheHitsBefore = assetCacheHits;
    CpuTimer timer(cpuProfile?(visible?&directVisibleTicks:&directPrewarmTicks):nullptr);
    vcdirect::Failure result=vcdirect::Failure::Create;
    try { result=buildDirect(geometry,entry,cull,!visible); } catch(...) { ++failures; }
    if(result!=vcdirect::Failure::None) {
      ++directFallbacks[size_t(result)];
      noteDirectFailure(activeEntity?activeEntity->m_nModelIndex:entry.model,visible?(early?2:1):0,unsigned(result));
      // Resource readiness and allocation pressure can change next frame.
      const bool transient=result==vcdirect::Failure::TextureResource ||
        result==vcdirect::Failure::Budget || result==vcdirect::Failure::Create;
      entry.directRetry=frame+(transient?1:300);entry.seen=frame;
      return false;
    }
    const bool wasCacheHit = assetCacheHits > cacheHitsBefore;
    if (visible) {
      if (wasCacheHit) ++cacheReattachesThisFrame;
      else ++builtThisFrame;
    } else if (!wasCacheHit) {
      ++prewarmedThisFrame;
    }
    entry.directPrewarmFailed=false;
    entry.directPrewarmed=!visible;
    if(visible)++directVisibleBuilds;else {++directPrewarmBuilds;directPrewarmBytes+=entry.bytes;}
    return true;
  }
  bool validatePrewarmTextures(Entry& entry) {
    if(entry.directValidatedFrame==frame)return true;
    for(const auto& stamp:entry.stamps) {
      PreparedMaterial material;
      // Runtime hashes may be cached and cover only mip 0. Recheck the complete
      // alpha/format/resource contract, not just the stored replacement key.
      if(directMaterial(stamp.material,stamp.slot,
          (entry.directFlags&(rpGEOMETRYTEXTURED|rpGEOMETRYTEXTURED2))!=0,material)!=vcdirect::Failure::None ||
          material.textureHash!=stamp.textureHash)return false;
    }
    entry.directValidatedFrame=frame;return true;
  }
  void recordDirectDraw(Entry& entry) {
    if(!entry.direct)return;
    ++directDraws;
    if(entry.directPrewarmed) {
      ++directPrewarmHits;directPrewarmBytes-=entry.bytes;entry.directPrewarmed=false;
    }
  }
  void queuePreparation(GeometryVC* geometry,int model=-1) {
    if(!directPrewarm || !directAssets || mode!=3 || !geometry)return;
    const auto found=entries.find(geometry);
    if(found!=entries.end() && (!found->second.groups.empty() || found->second.capturing ||
        !found->second.captured.empty() || frame<found->second.directRetry))return;
    if(preparation.contains(geometry))return;
    if(preparation.push(geometry)){
      ++directQueued;if(model>=0)entries[geometry].model=model;
    }else ++directQueueFull;
  }
  void queueAtomic(RpAtomic* atomic,int model=-1) {
    if(!readable(atomic,sizeof(*atomic)) || RwObjectGetType(atomic)!=rpATOMIC ||
        atomic->renderCallBack!=defaultCallback || atomic->pipeline)return;
    queuePreparation(reinterpret_cast<GeometryVC*>(atomic->geometry),model);
  }
  void seedPreparation() {
    if(!seedPending)return;
    const auto count=*reinterpret_cast<const int*>(0x40B818);
    auto table=*reinterpret_cast<CBaseModelInfo***>(0x40B824);
    if(count<=0 || count>65536 || !readable(table,size_t(count)*sizeof(*table)))return;
    // A bounded sweep covers models loaded before our initGame hook and resets.
    // Slot 2 at 0x30 is also the related-model union when numAtomics<3.
    for(unsigned scanned=0;seedCursor<size_t(count) && scanned<128;++seedCursor,++scanned) {
      if(int(seedCursor)<modelMin || int(seedCursor)>modelMax)continue;
      auto model=table[seedCursor];
      if(!readable(model,sizeof(CSimpleModelInfo)) ||
          (model->m_nType!=MODEL_INFO_SIMPLE && model->m_nType!=MODEL_INFO_TIME))continue;
      auto simple=static_cast<CSimpleModelInfo*>(model);
      if(simple->m_nNumAtomics>3 || simple->m_nFlags.bAdditiveRender || simple->m_nFlags.bNoZbufferWrite)continue;
      for(unsigned slot=0;slot<simple->m_nNumAtomics;++slot) {
        if(slot==2 && simple->m_nFlags.bIsBigBuilding)continue;
        RpAtomic* atomic=nullptr;
        memcpy(&atomic,reinterpret_cast<const uint8_t*>(simple)+0x28+slot*sizeof(atomic),sizeof(atomic));
        queueAtomic(atomic,int(seedCursor));
      }
    }
    if(seedCursor>=size_t(count))seedPending=false;
  }
  void prepareDirectAssets() {
    if(!directPrewarm || !directAssets || mode!=3 || !ready || !retainedReady || !installed)return;
    // Guard the CURRENT native identity rules before speculative CPU/API work.
    if(!nativePipelineSupported())return;
    seedPreparation();
    const auto initial=preparation.size();
    const int curPrewarmBudget = activePrewarmBudget();
    for(size_t inspected=0;inspected<initial && inspected<64 && prewarmedThisFrame<curPrewarmBudget &&
        directPrewarmBytes<64*1024*1024;++inspected) {
      auto geometry=preparation.pop();if(!geometry)break;
      auto& entry=entries[geometry];
      if(entry.retiring) { preparation.push(geometry);continue; }
      // No camera/pass/render-state queries and no retained publication here.
      // The visible draw independently checks pass, entity, material and cull.
      // Original RenderNonRoads -> RW CULLBACK(2) -> D3DCULL_CW(2).
      tryBuildDirect(geometry,entry,D3DCULL_CW,false);
    }
  }
  void queueLoadedModel(unsigned id) {
    const auto count=*reinterpret_cast<const int*>(0x40B818);
    auto table=*reinterpret_cast<CBaseModelInfo***>(0x40B824);
    if(count<=0 || count>65536 || id>=unsigned(count) || int(id)<modelMin || int(id)>modelMax ||
        !readable(table,size_t(count)*sizeof(*table)))return;
    auto model=table[id];
    if(!readable(model,sizeof(CSimpleModelInfo)) ||
        (model->m_nType!=MODEL_INFO_SIMPLE && model->m_nType!=MODEL_INFO_TIME))return;
    auto simple=static_cast<CSimpleModelInfo*>(model);
    if(simple->m_nNumAtomics>3 || simple->m_nFlags.bAdditiveRender || simple->m_nFlags.bNoZbufferWrite)return;
    for(unsigned slot=0;slot<simple->m_nNumAtomics;++slot) {
      if(slot==2 && simple->m_nFlags.bIsBigBuilding)continue;
      RpAtomic* atomic=nullptr;
      memcpy(&atomic,reinterpret_cast<const uint8_t*>(simple)+0x28+slot*sizeof(atomic),sizeof(atomic));
      queueAtomic(atomic,int(id));
    }
  }
  static bool __cdecl loadAtomicHook(RwStream* stream,unsigned id) {
    auto& self=get();const bool loaded=self.originalLoadAtomic(stream,id);
    if(loaded && self.directPrewarm && self.directAssets && self.mode==3) {
      std::lock_guard<std::recursive_mutex> lock(self.mutex);
      // A successful empty stream chunk may still have no atomic attached.
      try {self.queueLoadedModel(id);}catch(...){++self.failures;}
    }
    return loaded;
  }
