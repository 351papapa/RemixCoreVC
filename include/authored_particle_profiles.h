#pragma once
#include "remix/remix_c.h"
// Generated from the installed RTXVC mesh prims + installed USD schema defaults.
// No inheritance from the obsolete ExhaustSmoke INI or global particle preset.
namespace migrationfx {
struct AuthoredProfile {
    remixapi_InstanceInfoParticleSystemEXT desc{};
    remixapi_Float4D minColor[2]{},maxColor[2]{};
    remixapi_Float2D minSize[2]{},maxSize[2]{};
    remixapi_Float3D maxVelocity[2]{};
    float minRotation[2]{},maxRotation[2]{};
};
inline AuthoredProfile authoredExhaust,authoredJet;
inline void LoadAuthoredProfiles(){
    static bool loaded=false;if(loaded)return;loaded=true;
    {auto& p=authoredExhaust;auto& d=p.desc;
    d.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_PARTICLE_SYSTEM_EXT;
    d.maxNumParticles=1000;
    d.minTimeToLive=1.0f;
    d.maxTimeToLive=1.0f;
    d.initialVelocityFromNormal=100;
    d.initialVelocityConeAngleDegrees=0.0f;
    d.initialVelocityFromMotion=0.0f;
    d.turbulenceFrequency=0.05f;
    d.turbulenceForce=5.0f;
    d.motionTrailMultiplier=1.0f;
    d.spawnRatePerSecond=10;
    d.collisionThickness=5.0f;
    d.collisionRestitution=0.5f;
    d.gravityForce=15;
    d.hideEmitter=1;
    d.enableMotionTrail=false;
    d.useTurbulence=false;
    d.alignParticlesToVelocity=false;
    d.useSpawnTexcoords=false;
    d.enableCollisionDetection=false;
    d.dragCoefficient=0.0f;
    d.initialRotationDeviationDegrees=0.0f;
    d.spawnBurstDuration=0.0f;
    d.attractorRadius=0.0f;
    d.attractorForce=0.0f;
    d.restrictVelocityX=false;
    d.restrictVelocityY=false;
    d.restrictVelocityZ=false;
    d.billboardType=0;
    d.spriteSheetMode=0;
    d.collisionMode=0;
    d.randomFlipAxis=0;
    d.attractorPosition={0,0,0};
    p.minColor[0]={1,1,1,1};
    p.minColor[1]={0,0,0,1};
    d.minColor={p.minColor,2};
    p.minSize[0]={10,10};
    p.minSize[1]={30,30};
    d.minSize={p.minSize,2};
    p.minRotation[0]=0.0f;
    p.minRotation[1]=0.0f;
    d.minRotationSpeed={p.minRotation,2};
    p.maxColor[0]={1,1,1,1};
    p.maxColor[1]={0,0,0,1};
    d.maxColor={p.maxColor,2};
    p.maxSize[0]={20,20};
    p.maxSize[1]={40,40};
    d.maxSize={p.maxSize,2};
    p.maxRotation[0]=0.0f;
    p.maxRotation[1]=0.0f;
    d.maxRotationSpeed={p.maxRotation,2};
    p.maxVelocity[0]=p.maxVelocity[1]={0,0,0};
    d.maxVelocity={p.maxVelocity,2};
    }
    {auto& p=authoredJet;auto& d=p.desc;
    d.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_PARTICLE_SYSTEM_EXT;
    d.maxNumParticles=2000;
    d.minTimeToLive=1.0f;
    d.maxTimeToLive=1.0f;
    d.initialVelocityFromNormal=-2500;
    d.initialVelocityConeAngleDegrees=0.0f;
    d.initialVelocityFromMotion=0.0f;
    d.turbulenceFrequency=0.05f;
    d.turbulenceForce=5.0f;
    d.motionTrailMultiplier=1.0f;
    d.spawnRatePerSecond=100;
    d.collisionThickness=5.0f;
    d.collisionRestitution=0.5f;
    d.gravityForce=20;
    d.hideEmitter=0;
    d.enableMotionTrail=false;
    d.useTurbulence=false;
    d.alignParticlesToVelocity=false;
    d.useSpawnTexcoords=false;
    d.enableCollisionDetection=false;
    d.dragCoefficient=0.0f;
    d.initialRotationDeviationDegrees=0.0f;
    d.spawnBurstDuration=0.0f;
    d.attractorRadius=0.0f;
    d.attractorForce=0.0f;
    d.restrictVelocityX=false;
    d.restrictVelocityY=false;
    // The jet may be aimed above or below the horizon.  Restricting world-Z
    // would erase its vertical velocity on every evolve step and flatten the
    // particle stream after the first frame.
    d.restrictVelocityZ=false;
    d.billboardType=2;
    d.spriteSheetMode=0;
    d.collisionMode=0;
    d.randomFlipAxis=3;
    d.attractorPosition={0,0,0};
    p.minColor[0]={1,1,1,1};
    p.minColor[1]={1,1,1,0};
    d.minColor={p.minColor,2};
    p.minSize[0]={20,20};
    p.minSize[1]={100,100};
    d.minSize={p.minSize,2};
    p.minRotation[0]=0.0f;
    p.minRotation[1]=1;
    d.minRotationSpeed={p.minRotation,2};
    p.maxColor[0]={1,1,1,1};
    p.maxColor[1]={1,1,1,0};
    d.maxColor={p.maxColor,2};
    p.maxSize[0]={30,30};
    p.maxSize[1]={500,500};
    d.maxSize={p.maxSize,2};
    p.maxRotation[0]=0.0f;
    p.maxRotation[1]=2;
    d.maxRotationSpeed={p.maxRotation,2};
    p.maxVelocity[0]=p.maxVelocity[1]={0,0,0};
    d.maxVelocity={p.maxVelocity,2};
    }
}
}
