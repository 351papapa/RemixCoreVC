#pragma once

// Virtual mirrored light frames. Bind in the model's undeformed space once,
// then use only the opposite component's live matrix (no per-frame allocation).
namespace vehmirror {
inline std::string OppositeName(const char* raw) {
    std::string n=raw?raw:"";
    if(n.compare(0,5,"door_") && n.compare(0,5,"wing_"))return {};
    if(n.size()<7)return {};
    if(n[5]=='l')n[5]='r';else if(n[5]=='r')n[5]='l';else return {};
    if(n[6]!='f' && n[6]!='r')return {};
    return n;
}
inline bool IsPairedPart(RwFrame* f) {return f && !OppositeName(GetFrameNodeName(f)).empty();}
inline RwFrame* Opposite(RpClump* clump,RwFrame* part) {
    auto name=OppositeName(GetFrameNodeName(part));if(name.empty())return nullptr;
    if(auto f=CClumpModelInfo::GetFrameFromName(clump,name.c_str()))return f;
    // Some models have no separate opposite-side _hi_ok/_hi_dam frame.
    name=name.substr(0,7)+"_dummy";
    return CClumpModelInfo::GetFrameFromName(clump,name.c_str());
}
inline RwMatrix Relative(RwFrame* f,RwFrame* stop=nullptr) {
    RwMatrix result;RwMatrixSetIdentity(&result);
    for(int depth=0;f && f!=stop && RwFrameGetParent(f) && depth<64;++depth,f=RwFrameGetParent(f)) {
        RwMatrix next;RwMatrixMultiply(&next,&result,RwFrameGetMatrix(f));result=next;
    }
    return result;
}
inline const VehicleMirrorBinding* Find(const VehicleLightData& d,RwFrame* f) {
    for(const auto& b:d.mirrorBindings)if(b.source==f)return &b;
    return nullptr;
}
inline bool SourceRight(const VehicleLightData&,const vehremixcoords::LightSpace& space,RwFrame* f) {
    auto p=vehlight::FindAncestorPart(f);
    if(IsPairedPart(p)) {const char* n=GetFrameNodeName(p);return n[5]=='r';}
    return space.RightSide(space.FramePosition(f));
}
inline void Collect(CVehicle* v,VehicleLightData& d) {
    d.mirrorBindings.clear();
    auto model=static_cast<CVehicleModelInfo*>(CModelInfo::GetModelInfo(v->m_nModelIndex));
    if(!model || !model->m_pClump)return;
    auto bind=[&](RwFrame* f) {
        if(!f || Find(d,f))return;
        auto part=vehlight::FindAncestorPart(f);if(!IsPairedPart(part))return;
        auto target=Opposite(v->m_pRwClump,part);if(!target)return;
        auto restSource=CClumpModelInfo::GetFrameFromName(model->m_pClump,GetFrameNodeName(part));
        auto restTarget=CClumpModelInfo::GetFrameFromName(model->m_pClump,GetFrameNodeName(target));
        if(!restSource || !restTarget)return;
        auto local=Relative(f,part),source=Relative(restSource),targetRest=Relative(restTarget);
        RwMatrix inModel;RwMatrixMultiply(&inModel,&local,&source);
        inModel.right.x=-inModel.right.x;inModel.up.x=-inModel.up.x;
        inModel.at.x=-inModel.at.x;inModel.pos.x=-inModel.pos.x;
        // Reflection makes the basis left handed. Reverse the transverse axis.
        inModel.right.x=-inModel.right.x;inModel.right.y=-inModel.right.y;inModel.right.z=-inModel.right.z;
        RwMatrixUpdate(&inModel);
        RwMatrix inverse,targetLocal;RwMatrixInvert(&inverse,&targetRest);
        RwMatrixMultiply(&targetLocal,&inModel,&inverse);
        d.mirrorBindings.push_back({f,target,targetLocal});
    };
    for(auto* list:{&d.headlightPositions,&d.headlight1Positions,&d.headlight2Positions,&d.indicatorsFList,&d.indicatorsRList})for(auto f:*list)bind(f);
    for(auto f:{d.dHeadlights,d.dHeadlights1,d.dHeadlights2,d.dTaillights,d.dTaillights1,d.dTaillights2,d.taillightCacheFrame,d.dBrakelights,d.dReversing,d.dFoglights})bind(f);
}
inline RwMatrix World(const VehicleMirrorBinding& b) {
    RwMatrix result;RwMatrixMultiply(&result,&b.local,RwFrameGetLTM(b.target));return result;
}
inline CVector Position(const VehicleLightData& d,const vehremixcoords::LightSpace& s,RwFrame* f) {
    if(auto b=Find(d,f)) {auto m=World(*b);return {m.pos.x,m.pos.y,m.pos.z};}
    return s.Mirror(s.FramePosition(f));
}
inline CVector Forward(const VehicleLightData& d,const vehremixcoords::LightSpace& s,RwFrame* f) {
    if(auto b=Find(d,f)) {auto m=World(*b);return {m.up.x,m.up.y,m.up.z};}
    auto v=s.FrameForward(f),r=s.UnitRight();float dot=v.x*r.x+v.y*r.y+v.z*r.z;
    return {v.x-2*dot*r.x,v.y-2*dot*r.y,v.z-2*dot*r.z};
}
}
