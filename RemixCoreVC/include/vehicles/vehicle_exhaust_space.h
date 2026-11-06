#pragma once
#include <array>
namespace vehremixcoords {
inline RwMatrix SocketMatrix(const LightSpace& space,RwFrame* frame,const CVector& fallback){
    if(frame&&(!space.chassis||space.UnderChassis(frame)))return *RwFrameGetLTM(frame);
    RwMatrix local;RwMatrixSetIdentity(&local);
    if(frame){
        for(int depth=0;frame&&RwFrameGetParent(frame)&&depth<64;++depth,frame=RwFrameGetParent(frame)){
            RwMatrix next;RwMatrixMultiply(&next,&local,RwFrameGetMatrix(frame));RwMatrixCopy(&local,&next);
        }
    }else local.pos={fallback.x,fallback.y,fallback.z};
    RwMatrix result;RwMatrixSetIdentity(&result);
    auto right=space.Direction({local.right.x,local.right.y,local.right.z});
    auto forward=space.Direction({local.up.x,local.up.y,local.up.z});
    auto up=space.Direction({local.at.x,local.at.y,local.at.z});
    auto pos=space.Point({local.pos.x,local.pos.y,local.pos.z});
    result.right={right.x,right.y,right.z};result.up={forward.x,forward.y,forward.z};
    result.at={up.x,up.y,up.z};result.pos={pos.x,pos.y,pos.z};
    RwMatrixUpdate(&result);return result;
}
inline RwMatrix EmitterMatrix(const LightSpace& space,RwFrame* frame,const CVector& fallback,bool mirrored){
    const auto socket=SocketMatrix(space,frame,fallback);
    CVector pos{socket.pos.x,socket.pos.y,socket.pos.z};
    if(mirrored)pos=space.Mirror(pos);
    // The mesh lies in XY. Keep its Y axis along chassis-up so the quad
    // stays vertical relative to the vehicle, regardless of exported dummy axes.
    // Socket ancestry drives position; chassis drives orientation and bike lean.
    RwMatrix result;RwMatrixSetIdentity(&result);
    result.right={space.right.x,space.right.y,space.right.z};
    result.up={space.up.x,space.up.y,space.up.z};
    result.at={-space.forward.x,-space.forward.y,-space.forward.z};
    result.pos={pos.x,pos.y,pos.z};
    RwMatrixUpdate(&result);return result;
}
struct ExhaustSocket {bool present;RwFrame* frame;CVector fallback;RwFrame* plate;RwFrame* mirror;};
inline std::array<ExhaustSocket,3> ExhaustSockets(const VehicleLightData& d){return {{
    {d.hasVanillaExhaustPos,d.dExhaust,d.vanillaExhaustLocalPos,d.exhaustPlateFrame,d.exhaustPlateFrame2},
    {d.hasExhaust1Pos,d.dExhaust1,d.cachedExhaust1LocalPos,d.exhaust1PlateFrame,d.exhaust1PlateFrame2},
    {d.hasExhaust2Pos,d.dExhaust2,d.cachedExhaust2LocalPos,d.exhaust2PlateFrame,d.exhaust2PlateFrame2}
}};}
inline void UpdateExhaustPlates(CVehicle* vehicle,const VehicleLightData& data,const LightSpace& space){
    if(!vehicle||!vehicle->m_pRwClump)return;
    auto root=RpClumpGetFrame(vehicle->m_pRwClump);if(!root)return;
    RwMatrix inverseRoot;RwMatrixInvert(&inverseRoot,RwFrameGetLTM(root));
    for(const auto& socket:ExhaustSockets(data)){
        if(!socket.present)continue;
        for(int side=0;side<2;++side){
            auto plate=side?socket.mirror:socket.plate;if(!plate)continue;
            auto world=EmitterMatrix(space,socket.frame,socket.fallback,side!=0);
            RwMatrix local;RwMatrixMultiply(&local,&world,&inverseRoot);
            RwMatrixCopy(RwFrameGetMatrix(plate),&local);RwMatrixUpdate(RwFrameGetMatrix(plate));RwFrameUpdateObjects(plate);
        }
    }
}
}
