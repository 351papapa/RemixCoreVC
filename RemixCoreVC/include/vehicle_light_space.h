#pragma once
#ifndef VEHLIGHTS_SPACE_TEST
#include "CBike.h"
#endif

// VC bike chassis carries the visual lean that is absent from CVehicle's matrix.
// Never apply that lean twice to a node already parented beneath the chassis.
namespace vehremixcoords {
struct LightSpace {
    CVehicle* vehicle;
    RwFrame* chassis=nullptr;
    CVector origin,right,forward,up;
    explicit LightSpace(CVehicle* v):vehicle(v),origin(v->GetPosition()),right(v->GetRight()),forward(v->GetForward()),up(v->GetUp()){
        if(!vehflags::IsBikeLightVehicleSafe(v))return;
        chassis=reinterpret_cast<CBike*>(v)->m_aBikeNodes[BIKE_CHASSIS];
        if(!chassis)return;
        const auto m=RwFrameGetLTM(chassis);
        origin={m->pos.x,m->pos.y,m->pos.z};right={m->right.x,m->right.y,m->right.z};
        forward={m->up.x,m->up.y,m->up.z};up={m->at.x,m->at.y,m->at.z};
    }
    CVector Direction(const CVector& p)const{
        return {p.x*right.x+p.y*forward.x+p.z*up.x,p.x*right.y+p.y*forward.y+p.z*up.y,p.x*right.z+p.y*forward.z+p.z*up.z};
    }
    CVector Point(const CVector& p)const{auto d=Direction(p);return {origin.x+d.x,origin.y+d.y,origin.z+d.z};}
    bool UnderChassis(RwFrame* f)const{
        for(int depth=0;f&&depth<64;++depth,f=RwFrameGetParent(f))if(f==chassis)return true;
        return false;
    }
    CVector FramePosition(RwFrame* f)const{
        if(!chassis||UnderChassis(f))return vehlight::FrameWorldPos(f);
        return Point(vehlight::ComputeLocalOffsetFromRoot(f));
    }
    CVector FrameForward(RwFrame* f)const{
        if(!chassis||UnderChassis(f))return vehlight::FrameWorldForward(f);
        RwMatrix local;RwMatrixSetIdentity(&local);
        for(int depth=0;f&&RwFrameGetParent(f)&&depth<64;++depth,f=RwFrameGetParent(f)){
            RwMatrix next;RwMatrixMultiply(&next,&local,RwFrameGetMatrix(f));RwMatrixCopy(&local,&next);
        }
        return Direction({local.up.x,local.up.y,local.up.z});
    }
    CVector UnitRight()const{
        float length=std::sqrt(vehlight::Dot(right,right));
        return length>0.00001f?CVector{right.x/length,right.y/length,right.z/length}:CVector{1,0,0};
    }
    float Side(const CVector& p)const{return vehlight::Dot(p-origin,UnitRight());}
    bool IsCenter(const CVector& p)const{return std::abs(Side(p))<=0.02f;}
    bool RightSide(const CVector& p)const{return Side(p)>0;}
    CVector Mirror(const CVector& p)const{
        auto r=UnitRight();float d=2.0f*Side(p);return {p.x-d*r.x,p.y-d*r.y,p.z-d*r.z};
    }
};
}
