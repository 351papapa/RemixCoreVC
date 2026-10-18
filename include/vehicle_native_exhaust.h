#pragma once
#include "CParticle.h"

// Extra sockets use VC's exhaust-fumes rules (Automobile/Bike::PreRender).
// The standard exhaust socket is still emitted exclusively by the game.
namespace vehnativeexhaust {
constexpr unsigned DoubleExhaust=0x100, NoExhaust=0x100000;
inline bool Enabled(bool engine,unsigned flags,float speed){
    return engine && !(flags&NoExhaust) && speed<130.0f;
}
inline bool SamePosition(const CVector& a,const CVector& b){
    return std::abs(a.x-b.x)<0.001f&&std::abs(a.y-b.y)<0.001f&&std::abs(a.z-b.z)<0.001f;
}
inline void AppendUnique(std::vector<CVector>& points,const CVector& p){
    for(const auto& q:points)if(SamePosition(p,q))return;
    points.push_back(p);
}
inline void AddSocket(std::vector<CVector>& points,CVector local,unsigned flags){
    if(flags&NoExhaust)return;
    AppendUnique(points,local);
    if(flags&DoubleExhaust){local.x=-local.x;AppendUnique(points,local);}
}
inline void FindSockets(RwFrame* frame,std::vector<RwFrame*>& result,int depth=0){
    if(!frame||depth>64)return;
    const char* name=GetFrameNodeName(frame);
    if(name&&(!_stricmp(name,"exhaust1")||!_stricmp(name,"exhaust2")))result.push_back(frame);
    for(auto child=frame->child;child;child=child->next)FindSockets(child,result,depth+1);
}
inline unsigned Random(){return plugin::CallAndReturn<unsigned,0x520FD0>()&0xffffu;}
inline float RandomRange(float low,float high){return low+(high-low)*(Random()/65536.0f);}
inline void Particle(tParticleType type,const CVector& p,const CVector& direction){
    CParticle::AddParticle(type,p,direction,nullptr,0.0f,0,0,0,0);
}
inline CVector World(CVehicle* v,const CVector& p){return v->GetPosition()+vehlight::LocalDirToWorld(v,p);}
inline void Emit(CVehicle* v,VehicleLightData& data,unsigned flags){
    const unsigned frame=CTimer::m_FrameCounter;
    if(data.lastNativeExhaustFrame==frame)return; // Mirrors/multiple render passes must not multiply smoke.
    data.lastNativeExhaustFrame=frame;
    const float speed=vehlight::Dot(v->m_vecMoveSpeed,v->GetForward())*180.0f;
    if(data.nativeExhaustFrames.empty()||!Enabled(v->bEngineOn,flags,speed))return;
    std::vector<CVector> points;
    // Reserve the game's existing sockets so an extra marker cannot double them.
    if(data.hasVanillaExhaustPos)AddSocket(points,data.vanillaExhaustLocalPos,flags);
    const size_t nativeCount=points.size();
    for(auto socket:data.nativeExhaustFrames){
        auto part=vehlight::FindAncestorPart(socket);
        if(part&&GetComponentDamageState(*v,part)==VehicleComponentState::Detached)continue;
        AddSocket(points,vehlight::ComputeLocalOffsetFromRoot(socket),flags);
    }
    if(points.size()==nativeCount)return;
    CVector dir{v->m_vecMoveSpeed.x,v->m_vecMoveSpeed.y,0.0f};
    if(speed<10.0f){
        const CVector steering{-std::sin(v->m_fSteerAngle),std::cos(v->m_fSteerAngle),0.0f};
        dir=vehlight::LocalDirToWorld(v,steering)*RandomRange(-0.06f,-0.03f);
        dir.z=0.0f;
    }
    if(RandomRange(1.0f,3.0f)*(v->m_fGasPedal+1.1f)<=2.0f)return;
    const bool bike=vehflags::IsBikeLightVehicleSafe(v);
    for(size_t i=nativeCount;i<points.size();++i)Particle(PARTICLE_EXHAUST_FUMES,World(v,points[i]),dir);
    if(!bike&&v->m_fGasPedal>0.5f&&v->m_nCurrentGear<3){
        // VC adds one extra puff to a random side under acceleration.
        const bool side=(Random()&1)!=0;
        for(size_t i=nativeCount;i<points.size();++i)
            if((flags&DoubleExhaust)?((points[i].x>=0)==side):side)
                Particle(PARTICLE_EXHAUST_FUMES,World(v,points[i]),dir);
    }
    // VC 1.0 CWeather::Rain, also read by the native exhaust block at 0x58BA9F.
    if(v->m_nState==0 && !(frame&3) && *reinterpret_cast<float*>(0x975340)==0.0f){
        const int look=TheCamera.GetLookDirection();
        const bool sideways=look==1||look==2;
        if(sideways||vehlight::Dot(v->GetForward(),v->GetPosition()-TheCamera.GetPosition())>0.0f){
            for(size_t i=nativeCount;i<points.size();++i){
                CVector local=points[i];
                if(bike&&(flags&DoubleExhaust)){
                    if(i>nativeCount&&SamePosition(points[i-1],CVector{-local.x,local.y,local.z}))continue;
                    local.x=0.0f;
                }
                CVector p=World(v,local);
                if(bike&&sideways)p-=v->GetForward()*0.2f;
                Particle(PARTICLE_HEATHAZE,p,CVector{0,0,0});
                if(!bike)Particle(PARTICLE_HEATHAZE,p,CVector{0,0,0});
            }
        }
    }
}
}
