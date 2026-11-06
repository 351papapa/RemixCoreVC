#include "vehicles/VehicleLightBasis.h"
#define REMIX_ALLOW_X86
#include <remix_c.h>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
// Captured pre-fix production assignment, retained only as a regression fixture.
inline remixapi_LightInfoDiskEXT OldBasis(float dirX,float dirY,float dirZ,float axX,float axY,float axZ) {
    remixapi_LightInfoDiskEXT disk{};
    float xRadius=0.2f;
        disk.direction.x = dirX;
        disk.direction.y = dirY;
        disk.direction.z = dirZ;
        disk.xAxis.x = axX;
        disk.xAxis.y = axY;
        disk.xAxis.z = axZ;
        disk.xRadius = xRadius;
        float yAxisX = dirY * axZ - dirZ * axY;
        float yAxisY = dirZ * axX - dirX * axZ;
        float yAxisZ = dirX * axY - dirY * axX;
        float yAxisLength = sqrtf(yAxisX * yAxisX + yAxisY * yAxisY + yAxisZ * yAxisZ);
        if (yAxisLength > 1e-6f) {
            yAxisX /= yAxisLength;
            yAxisY /= yAxisLength;
            yAxisZ /= yAxisLength;
        }
        else {
            yAxisX = 0.f;
            yAxisY = 1.f;
            yAxisZ = 0.f;
        }
        disk.yAxis.x = yAxisX;
        disk.yAxis.y = yAxisY;
        disk.yAxis.z = yAxisZ;
    return disk;
}

using namespace vehremix::lightbasis;
int main() {
    const auto old=OldBasis(0.f,1.f,0.f,-0.996751f,0.0805455f,0.f);
    const float oldDot=old.xAxis.x*old.direction.x+old.xAxis.y*old.direction.y+old.xAxis.z*old.direction.z;
    if(oldDot<0.08f)return 1;
    std::printf("Captured old payload rejects: x dot direction = %.8f\n",oldDot);
    unsigned checks=0;
    auto check=[&](Vector direction, Vector hint) {
        Basis b{};
        if(!Build(direction,hint,b))return false;
        Vector d=direction;Normalize(d);
        const float tol=2e-6f;
        if(std::fabs(Dot(b.direction,b.direction)-1.f)>tol || std::fabs(Dot(b.xAxis,b.xAxis)-1.f)>tol || std::fabs(Dot(b.yAxis,b.yAxis)-1.f)>tol)return false;
        if(std::fabs(Dot(b.direction,b.xAxis))>tol || std::fabs(Dot(b.direction,b.yAxis))>tol || std::fabs(Dot(b.xAxis,b.yAxis))>tol)return false;
        if(Dot(b.direction,d)<1.f-tol)return false;
        Vector cross{b.xAxis.y*b.yAxis.z-b.xAxis.z*b.yAxis.y,b.xAxis.z*b.yAxis.x-b.xAxis.x*b.yAxis.z,b.xAxis.x*b.yAxis.y-b.xAxis.y*b.yAxis.x};
        if(Dot(cross,d)<1.f-tol)return false;
        ++checks;return true;
    };
    if(!check({0,1,0},{-0.996751f,0.0805455f,0}))return 2;
    if(!check({-0.382803f,0.92383f,0},{-0.980773f,-0.195154f,0}))return 3;
    const float nan=std::numeric_limits<float>::quiet_NaN();
    for(Vector d: {Vector{1,0,0},Vector{0,1,0},Vector{0,0,1},Vector{0,0,-1},Vector{1,2,3}}) {
        for(Vector h:{d,Vector{-d.x,-d.y,-d.z},Vector{0,0,0},Vector{nan,0,0},Vector{1,0,0}})if(!check(d,h))return 4;
    }
    Basis invalid{};
    for(Vector d:{Vector{0,0,0},Vector{nan,1,0},Vector{1,std::numeric_limits<float>::infinity(),0}})if(Build(d,{1,0,0},invalid))return 5;
    if(!check({1e30f,-2e30f,3e30f},{-2e30f,1e30f,0}))return 6;
    if(!check({1e-30f,-2e-30f,3e-30f},{1e-30f,1e-30f,0}))return 7;
    std::mt19937 rng(0x71A5);std::uniform_real_distribution<float> value(-1.f,1.f);
    for(unsigned i=0;i<100000;++i) {
        Vector d{value(rng),value(rng),value(rng)};
        Vector h{value(rng),value(rng),value(rng)};
        if((i%3)==0)h={d.x+value(rng)*1e-4f,d.y+value(rng)*1e-4f,d.z+value(rng)*1e-4f};
        if(!check(d,h)){std::printf("Failed random case %u\n",i);return 8;}
    }
    Basis exact{};Build({0,0,1},{1,0,0},exact);
    if(exact.xAxis.x!=1.f || exact.yAxis.y!=1.f)return 9;
    std::printf("PASS %u orthonormal, right-handed, direction-preserving bases and invalid-input checks\n",checks);
    return 0;
}
