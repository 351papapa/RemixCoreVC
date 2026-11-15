// Included inside CityLights.cpp after its structures and state.
static std::vector<CityLamp> g_bridgeLamps;

static std::unordered_set<uint64_t> g_bridgeOwned;
static bool g_bridgeLive=false;
// 1 = legacy provider (effect index), 2 = provider supplies the traffic-light
// verdict in Remix2DFXLampV1::effect. See Remix2DFXBridge.h.
static uint32_t g_bridgeAbiVersion=0;
static std::vector<int> g_bridgeAdditionalSource;
static std::unordered_set<size_t> g_bridgeClaimed;
static bool BridgeFiltersAdditional(size_t i){
    if(!g_bridgeLamps.empty() && i<g_cityAddCoronas.size() && g_cityAddCoronas[i].bridgeDuplicate) return true;
    // Both takeover classification and final emission must ignore a row whose
    // explicitly mapped provider source has been removed. Otherwise a hidden
    // row could suppress an unrelated source without supplying its replacement.
    if(i<g_bridgeAdditionalSource.size()) {
        const int source=g_bridgeAdditionalSource[i];
        if(source>=0 && size_t(source)<g_bridgeLamps.size() &&
           nativeipl::live::isRecordSuppressed(g_bridgeLamps[size_t(source)].nativeIplRecord)) return true;
    }
    return false;
}
static uint64_t BridgeCell(int x,int y){return (uint64_t(uint32_t(x))<<32)|uint32_t(y);}
static void BridgeMapAdditional(){
    g_bridgeAdditionalSource.assign(g_cityAddCoronas.size(),-1);g_bridgeClaimed.clear();
    std::unordered_map<uint64_t,std::vector<size_t>> grid;
    for(size_t j=0;j<g_bridgeLamps.size();++j){auto& l=g_bridgeLamps[j];grid[BridgeCell(int(floorf(l.x/4)),int(floorf(l.y/4)))].push_back(j);}
    for(size_t i=0;i<g_cityAddCoronas.size();++i){
        // Explicit duplicates belong to Project2DFX, regardless of position.
        if(g_cityAddCoronas[i].bridgeDuplicate)continue;
        auto& c=g_cityAddCoronas[i];float x=c.hasOricoor?c.oriX:c.x,y=c.hasOricoor?c.oriY:c.y,z=c.hasOricoor?c.oriZ:c.z;
        int cx=int(floorf(x/4)),cy=int(floorf(y/4));float best=c.hasOricoor?9.0f:0.01f;
        for(int dx=-1;dx<=1;++dx)for(int dy=-1;dy<=1;++dy){auto it=grid.find(BridgeCell(cx+dx,cy+dy));if(it==grid.end())continue;
            for(auto j:it->second){auto& l=g_bridgeLamps[j];float a=x-l.x,b=y-l.y,e=z-l.z,d=a*a+b*b+e*e;
                if(d<best){best=d;g_bridgeAdditionalSource[i]=int(j);}
            }
        }
        if(g_bridgeAdditionalSource[i]>=0 && !c.bridgeDuplicate)g_bridgeClaimed.insert(size_t(g_bridgeAdditionalSource[i]));
    }
}

// @2dfx is an ownership marker: those rows belong to the Project2DFX provider, so
// the dat path must not draw them *when the provider actually supplies them*.
//
// The guard used to be `g_bridgeLive` alone, which only means the provider module
// is loaded, and BridgeRefresh sets it before it knows whether the API works.
// Measured on this install: the shipped VCLodLights.asi exports none of
// GetRemix2DFXBridge / GetRemix2DFXTraffic / GetRemix2DFXApi, so g_bridgeLamps
// stays empty, nothing replaces the rows, and every one of the 3591 "@2dfx" rows
// (including 1071 street lamps and all the purple bridge lights) was dropped by
// both paths. The condition is therefore "the provider is really giving us lamps",
// not "its module is present". NoIPL additionally gates a row explicitly mapped
// to a removed provider lamp; unassociated world-anchored rows stay independent.

static bool g_bridgeEnabled=true,g_bridgeGrow=true;
static float g_bridgeGrowStart=260.0f,g_bridgeGrowEnd=1000.0f,g_bridgeGrowMax=4.0f;
static uint64_t BridgeKey(uint32_t entity,uint32_t model,uint32_t index){
    return (uint64_t(entity)<<32)|(uint64_t(model)<<16)|index;
}
static void BridgeConfigure() {
    static bool configured=false;
    if(!configured){
        configured=true;
        const char* ini=".\\VCRTXRemix\\RTXLights.ini";
        g_bridgeEnabled=coreini::readIntA("Project2DFXBridge","Enable",1,ini)!=0;
        g_bridgeGrow=coreini::readIntA("Project2DFXBridge","GrowWithDistance",1,ini)!=0;
        g_bridgeGrowStart=float(coreini::readIntA("Project2DFXBridge","GrowStart",260,ini));
        g_bridgeGrowEnd=float(coreini::readIntA("Project2DFXBridge","GrowEnd",1000,ini));
        g_bridgeGrowMax=float(coreini::readIntA("Project2DFXBridge","GrowMax",4,ini));
        if(g_bridgeGrowEnd<=g_bridgeGrowStart)g_bridgeGrowEnd=g_bridgeGrowStart+1;
        g_bridgeGrowMax=std::max(1.0f,g_bridgeGrowMax);
    }
}
static void BridgeRefresh(int stamp) {
    g_bridgeLamps.clear();g_bridgeOwned.clear();g_bridgeLive=false;g_bridgeAbiVersion=0;g_bridgeAdditionalSource.clear();g_bridgeClaimed.clear();
    BridgeConfigure();
    if(!g_bridgeEnabled)return;
    HMODULE module=GetModuleHandleA("VCLodLights.asi");
    if(!module)return;
    auto get=reinterpret_cast<GetRemix2DFXApiV1>(GetProcAddress(module,"GetRemix2DFXBridge"));
    if(!get)return;
    auto api=get(2);if(!api)api=get(1);
    if(!api||api->size!=sizeof(*api)||(api->version!=1&&api->version!=2)||api->lampSize!=sizeof(Remix2DFXLampV1)||!api->Copy)return;
    g_bridgeAbiVersion=api->version;
    g_bridgeLive=true; // provider availability, independent of individual lamps
    auto count=api->Copy(nullptr,0);if(!count||count>1000000)return;
    static std::vector<Remix2DFXLampV1> data;data.resize(count);
    if(api->Copy(data.data(),count)!=count)return;
    for(const auto& src:data){
        if(src.model>65535)continue;
        auto& defs=g_cityDefs[uint16_t(src.model)];
        int index=-1;
        for(size_t j=0;j<defs.size();++j){
            auto& d=defs[j];float x=d.offX-src.localX,y=d.offY-src.localY,z=d.offZ-src.localZ;
            if(x*x+y*y+z*z<0.0025f){index=int(j);break;}
        }
        if(index<0){
            CityLampDef def{};def.offX=src.localX;def.offY=src.localY;def.offZ=src.localZ;
            def.r=uint8_t(src.rgba);def.g=uint8_t(src.rgba>>8);def.b=uint8_t(src.rgba>>16);def.a=uint8_t(src.rgba>>24);
            def.drawDist=src.drawDistance;def.noDistance=1;def.customSize=0;
            index=int(defs.size());defs.push_back(def);
        }
        g_bridgeOwned.insert(BridgeKey(src.entity,src.model,index));
        if(!src.active)continue;
        CityLamp lamp{};lamp.entity=src.entity;lamp.modelIndex=uint16_t(src.model);lamp.defIndex=index;
        lamp.nativeIplRecord=nativeipl::live::stableSourceRecordId(src.entity,int(src.model),
            src.localX,src.localY,src.localZ,src.x,src.y,src.z);
        lamp.x=src.x;lamp.y=src.y;lamp.z=src.z;lamp.frameSeen=stamp;
        lamp.rawCorona=src.coronaSize;lamp.rawPoint=src.pointRange;lamp.fromBridge=true;lamp.sourceIsProvider=true;
        lamp.facingEW=fabsf(src.localX)>fabsf(src.localY);
        if(g_bridgeAbiVersion>=2){
            lamp.bridgeHasEffect=1;
            lamp.bridgeTraffic=(src.effect&Remix2DFXEffect_Traffic)!=0;
            lamp.bridgeRgba=src.rgba;
            lamp.bridgeLit=(src.effect&Remix2DFXEffect_Lit)?1:0;
            lamp.bridgeState=uint8_t((src.effect&Remix2DFXEffect_StateMask)>>Remix2DFXEffect_StateShift);
            lamp.bridgeType=uint8_t((src.effect&Remix2DFXEffect_TypeMask)>>Remix2DFXEffect_TypeShift);
        }
        g_bridgeLamps.push_back(lamp);
    }
    BridgeMapAdditional();
    static bool logged=false;if(!logged){logged=true;CityLog("[2DFXBridge] ABI v%u connected; %u raw-effect lamps (DAT sizes ignored)",g_bridgeAbiVersion,count);}
}

static void BridgeSubmitTraffic(){
 if(!g_bridgeEnabled)return;
 auto module=GetModuleHandleA("VCLodLights.asi");if(!module)return;
 auto get=reinterpret_cast<GetRemix2DFXTrafficApiV1>(GetProcAddress(module,"GetRemix2DFXTraffic"));
 if(!get){Stock2DFX::Submit(module);return;}
 auto api=get(2);if(!api)api=get(1);if(!api||api->size!=sizeof(*api)||api->lampSize!=sizeof(Remix2DFXTrafficV1)||(api->version!=1&&api->version!=2)||!api->Copy)return;
 auto count=api->Copy(nullptr,0);if(count>100000)return;
 static std::vector<Remix2DFXTrafficV1> lamps;lamps.resize(count);if(api->Copy(lamps.data(),count)!=count)return;
 // Older bridge providers export only a faded radius. Latch the first valid radius for
 // that ID while it remains in the snapshot; released IDs may belong to another vehicle.
 static std::unordered_map<uint32_t, std::pair<float, unsigned>> starRadii;
 const unsigned frame = CTimer::m_FrameCounter;
 for(auto& l:lamps){
   float a=float(uint8_t(l.rgba>>24))/255.f;
   float r=float(uint8_t(l.rgba))/255.f*kCoronaRadianceScale*a;
   float g=float(uint8_t(l.rgba>>8))/255.f*kCoronaRadianceScale*a;
   float b=float(uint8_t(l.rgba>>16))/255.f*kCoronaRadianceScale*a;
   float radius=std::max(kCoronaRadiusMin,l.size*kCoronaRadiusScale);
   auto& star = starRadii[l.id];
   if (star.second != frame && star.second + 1u != frame) star.first = 0.f;
   if (!(star.first > 0.f) && std::isfinite(l.size) && l.size > 0.f) star.first = radius;
   star.second = frame;
   LightSourceScope sourceScope("3_PROJECT2DFX", "bridge_traffic", l.id);
   SubmitCityLight(0x5452414600000000ULL|l.id,l.x,l.y,l.z,r,g,b,radius,g_corona2DFXVolumetric,true);

   // CoronaBoard: the distance gate and de-duplication live in PushLampAt (see
   // CoronaBoard.h). Pushed right after the light, so a board can only exist where
   // a light is.
   coronaboard::PushLampAt(l.x, l.y, l.z,
     uint8_t(l.rgba), uint8_t(l.rgba>>8), uint8_t(l.rgba>>16), true, coronaboard::kSrcBridgeTraffic,
     coronaboard::StarKind::Point, 0x5452414600000000ULL | l.id, star.first);
 }
 for(auto it=starRadii.begin();it!=starRadii.end();){
   if(it->second.second!=frame)it=starRadii.erase(it);else ++it;
 }
 static int diagFrame=0;if(++diagFrame%300==0)CityLog("[2DFXBridge] distant traffic lights=%u (shared light culling)",count);
}
static void BridgeSubmitTrafficGuarded(){
 __try { BridgeSubmitTraffic(); }
 __except(EXCEPTION_EXECUTE_HANDLER){
   static bool logged=false;if(!logged){logged=true;CityLog("[Stock2DFX] invalid snapshot; traffic submission skipped");}
 }
}
