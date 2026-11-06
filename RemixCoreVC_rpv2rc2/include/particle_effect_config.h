#pragma once
#include "remix/remix_c.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace particlecfg {
inline std::string trim(std::string s) {
    const auto a=s.find_first_not_of(" \t\r\n"),b=s.find_last_not_of(" \t\r\n");
    return a==std::string::npos?std::string():s.substr(a,b-a+1);
}
inline std::string lower(std::string s){for(auto& c:s)if(c>='A'&&c<='Z')c+=32;return s;}
struct Ini {
    std::map<std::string,std::string> values;
    mutable std::set<std::string> warnings;
    void parse(std::string text, const std::string& sectionPrefix = {}) {
        values.clear();warnings.clear();
        if(text.compare(0,3,"\xef\xbb\xbf")==0)text.erase(0,3);
        std::istringstream input(text);std::string line,section;
        while(std::getline(input,line)){
            const auto comment=line.find_first_of(";#");if(comment!=std::string::npos)line.resize(comment);
            line=trim(line);if(line.empty())continue;
            if(line.front()=='[' && line.back()==']'){
                section=lower(trim(line.substr(1,line.size()-2)));
                if(section.compare(0,sectionPrefix.size(),sectionPrefix)==0) section.erase(0,sectionPrefix.size());
                else section.clear();
                continue;
            }
            const auto eq=line.find('=');if(eq==std::string::npos||section.empty())continue;
            values[section+"."+lower(trim(line.substr(0,eq)))]=trim(line.substr(eq+1));
        }
    }
    const std::string* get(const char* section,const char* key)const {
        const auto it=values.find(lower(section)+"."+lower(key));return it==values.end()?nullptr:&it->second;
    }
    void warn(const char* s,const char* k)const{warnings.insert(std::string(s)+"."+k+": invalid/out-of-range value ignored");}
    static bool number(const std::string& s,float& v){
        char* end=nullptr;errno=0;v=std::strtof(s.c_str(),&end);
        return end!=s.c_str() && trim(end).empty() && errno!=ERANGE && std::isfinite(v);
    }
    float value(const char* s,const char* k,float fallback,float lo,float hi)const{
        const auto* t=get(s,k);if(!t)return fallback;float v=0;
        if(!number(*t,v)||v<lo||v>hi){warn(s,k);return fallback;}return v;
    }
    unsigned integer(const char* s,const char* k,unsigned fallback,unsigned lo,unsigned hi)const{
        const float v=value(s,k,float(fallback),float(lo),float(hi));
        if(std::floor(v)!=v){warn(s,k);return fallback;}return unsigned(v);
    }
    bool boolean(const char* s,const char* k,bool fallback)const{
        const auto* t=get(s,k);if(!t)return fallback;const auto v=lower(*t);
        if(v=="1"||v=="true")return true;if(v=="0"||v=="false")return false;warn(s,k);return fallback;
    }
    bool list(const char* s,const char* k,unsigned width,std::vector<float>& out,float lo,float hi,bool curve=false)const{
        const auto* t=get(s,k);if(!t)return false;
        std::vector<float> parsed;std::istringstream groups(*t);std::string group;
        unsigned count=0;
        while(std::getline(groups,group,'|')){
            std::istringstream items(group);std::string item;unsigned n=0;
            while(std::getline(items,item,',')){float v=0;if(!number(trim(item),v)||v<lo||v>hi){warn(s,k);return false;}parsed.push_back(v);++n;}
            if(n!=width || (!group.empty()&&group.back()==',')){warn(s,k);return false;}++count;
        }
        if(count==0||count>64||(!curve&&count!=1)||(!t->empty()&&t->back()=='|')){warn(s,k);return false;}
        out=std::move(parsed);return true;
    }
};
struct Curves {
    std::vector<remixapi_Float4D> minColor,maxColor;
    std::vector<remixapi_Float2D> minSize,maxSize;
    std::vector<remixapi_Float3D> velocity;
    std::vector<float> minRotation,maxRotation;
};
template<class T> inline void copy(std::vector<T>& out,const T* ptr,uint32_t count){std::vector<T> tmp;if(ptr&&count)tmp.assign(ptr,ptr+count);out.swap(tmp);}
inline void color(const Ini& ini,const char* section,const char* key,remixapi_Float3D& value){
    std::vector<float> v;if(ini.list(section,key,3,v,0,1))value={v[0],v[1],v[2]};
}
inline void material(const Ini& ini,const char* section,remixapi_MaterialInfo& mat,remixapi_MaterialInfoOpaqueEXT& opaque,remixapi_Path emissionTexture,bool manualAtlas=false){
    const bool previouslyDark=mat.emissiveIntensity==0;
    mat.emissiveIntensity=ini.value(section,"EmissiveIntensity",mat.emissiveIntensity,0,10000);
    if(previouslyDark && mat.emissiveIntensity>0)mat.emissiveColorConstant={1,1,1};
    color(ini,section,"EmissiveColor",mat.emissiveColorConstant);
    if(mat.emissiveIntensity>0)mat.emissiveTexture=emissionTexture;
    else mat.emissiveTexture=nullptr;
    opaque.opacityConstant*=ini.value(section,"OpacityScale",1,0,1);
    color(ini,section,"Tint",opaque.albedoConstant);
    if(!manualAtlas){
        mat.spriteSheetCol=uint8_t(ini.integer(section,"SpriteColumns",mat.spriteSheetCol,1,64));
        mat.spriteSheetRow=uint8_t(ini.integer(section,"SpriteRows",mat.spriteSheetRow,1,64));
        mat.spriteSheetFps=uint8_t(ini.integer(section,"SpriteFPS",mat.spriteSheetFps,0,240));
    }
}
inline void particle(const Ini& ini,const char* s,remixapi_InstanceInfoParticleSystemEXT& d,Curves& c){
    copy(c.minColor,d.minColor.pData,d.minColor.numberElements);copy(c.maxColor,d.maxColor.pData,d.maxColor.numberElements);
    copy(c.minSize,d.minSize.pData,d.minSize.numberElements);copy(c.maxSize,d.maxSize.pData,d.maxSize.numberElements);
    copy(c.velocity,d.maxVelocity.pData,d.maxVelocity.numberElements);
    copy(c.minRotation,d.minRotationSpeed.pData,d.minRotationSpeed.numberElements);copy(c.maxRotation,d.maxRotationSpeed.pData,d.maxRotationSpeed.numberElements);
    d.maxNumParticles=ini.integer(s,"MaxParticles",d.maxNumParticles,2,65536);
    d.spawnRatePerSecond=ini.value(s,"SpawnRate",d.spawnRatePerSecond,0,65535);
    if(d.spawnRatePerSecond>=d.maxNumParticles){ini.warnings.insert(std::string(s)+".SpawnRate: capped below MaxParticles to avoid constant-count mode");d.spawnRatePerSecond=float(d.maxNumParticles-1);}
    const float oldMin=d.minTimeToLive,oldMax=d.maxTimeToLive;
    d.minTimeToLive=ini.value(s,"MinLifetime",oldMin,.01f,30);d.maxTimeToLive=ini.value(s,"MaxLifetime",oldMax,.01f,30);
    if(d.maxTimeToLive<d.minTimeToLive){ini.warn(s,"MinLifetime/MaxLifetime");d.minTimeToLive=oldMin;d.maxTimeToLive=oldMax;}
#define PARTICLE_FLOAT(key,field,lo,hi) d.field=ini.value(s,key,d.field,lo,hi)
    PARTICLE_FLOAT("SpeedCm",initialVelocityFromNormal,-100000,100000);
    PARTICLE_FLOAT("ConeDegrees",initialVelocityConeAngleDegrees,0,180);
    PARTICLE_FLOAT("MotionVelocity",initialVelocityFromMotion,-100,100);
    PARTICLE_FLOAT("GravityCm",gravityForce,-100000,100000);
    PARTICLE_FLOAT("Drag",dragCoefficient,0,1000);
    PARTICLE_FLOAT("TurbulenceForce",turbulenceForce,0,100000);
    PARTICLE_FLOAT("TurbulenceFrequency",turbulenceFrequency,0,10000);
    PARTICLE_FLOAT("MotionTrailScale",motionTrailMultiplier,.001f,100);
    PARTICLE_FLOAT("RotationDeviationDegrees",initialRotationDeviationDegrees,0,360);
    PARTICLE_FLOAT("BurstDuration",spawnBurstDuration,0,60);
    PARTICLE_FLOAT("CollisionThicknessCm",collisionThickness,0,10000);
    PARTICLE_FLOAT("CollisionRestitution",collisionRestitution,0,1);
    PARTICLE_FLOAT("AttractorForce",attractorForce,-100000,100000);
    PARTICLE_FLOAT("AttractorRadius",attractorRadius,0,100000);
#undef PARTICLE_FLOAT
#define PARTICLE_BOOL(key,field) d.field=ini.boolean(s,key,d.field!=0)
    PARTICLE_BOOL("HideEmitter",hideEmitter);PARTICLE_BOOL("Turbulence",useTurbulence);
    PARTICLE_BOOL("MotionTrail",enableMotionTrail);PARTICLE_BOOL("AlignToVelocity",alignParticlesToVelocity);
    PARTICLE_BOOL("UseSpawnTexcoords",useSpawnTexcoords);PARTICLE_BOOL("Collision",enableCollisionDetection);
    PARTICLE_BOOL("RestrictX",restrictVelocityX);PARTICLE_BOOL("RestrictY",restrictVelocityY);PARTICLE_BOOL("RestrictZ",restrictVelocityZ);
#undef PARTICLE_BOOL
    d.billboardType=uint8_t(ini.integer(s,"BillboardType",d.billboardType,0,3));
    d.spriteSheetMode=uint8_t(ini.integer(s,"SpriteMode",d.spriteSheetMode,0,2));
    d.collisionMode=uint8_t(ini.integer(s,"CollisionMode",d.collisionMode,0,2));
    d.randomFlipAxis=uint8_t(ini.integer(s,"RandomFlip",d.randomFlipAxis,0,3));
    std::vector<float> v;
    if(ini.list(s,"AttractorPosition",3,v,-100000,100000))d.attractorPosition={v[0],v[1],v[2]};
    for(unsigned i=0;i<2;++i){
        auto& col=i?c.maxColor:c.minColor;auto& size=i?c.maxSize:c.minSize;auto& rotation=i?c.maxRotation:c.minRotation;
        if(ini.list(s,i?"MaxColorCurve":"MinColorCurve",4,v,0,1,true)){col.clear();for(size_t n=0;n<v.size();n+=4)col.push_back({v[n],v[n+1],v[n+2],v[n+3]});}
        if(ini.list(s,i?"MaxSizeCurve":"MinSizeCurve",2,v,0,100000,true)){size.clear();for(size_t n=0;n<v.size();n+=2)size.push_back({v[n],v[n+1]});}
        if(ini.list(s,i?"MaxRotationCurve":"MinRotationCurve",1,v,-1000,1000,true))rotation=v;
    }
    if(ini.list(s,"MaxVelocityCurve",3,v,-100000,100000,true)){c.velocity.clear();for(size_t n=0;n<v.size();n+=3)c.velocity.push_back({v[n],v[n+1],v[n+2]});}
    // Uniform samples across lifetime; missing keys preserve every authored sample.
    const float scale=ini.value(s,"SizeScale",1,.001f,100);
    for(auto* curve:{&c.minSize,&c.maxSize})for(auto& p:*curve){p.x*=scale;p.y*=scale;}
    d.minColor={c.minColor.data(),uint32_t(c.minColor.size())};d.maxColor={c.maxColor.data(),uint32_t(c.maxColor.size())};
    d.minSize={c.minSize.data(),uint32_t(c.minSize.size())};d.maxSize={c.maxSize.data(),uint32_t(c.maxSize.size())};
    d.maxVelocity={c.velocity.data(),uint32_t(c.velocity.size())};
    d.minRotationSpeed={c.minRotation.data(),uint32_t(c.minRotation.size())};d.maxRotationSpeed={c.maxRotation.data(),uint32_t(c.maxRotation.size())};
}
}
