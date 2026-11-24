#pragma once
#include "particle_effect_config.h"
#include "CoreIni.h"
#include "GameLogPath.h"
#include <filesystem>
#include <fstream>
#include <iterator>
namespace particlecfg {
inline const Ini& settings(){
    static const Ini config=[] {
        Ini ini;wchar_t exe[32768]{};const auto n=GetModuleFileNameW(nullptr,exe,32768);
        if(!n||n>=32768)return ini;
        const auto path=std::filesystem::path(exe).parent_path()/L"VCRTXRemix"/L"ParticleEffects.ini";
        const auto source=coreini::resolve(path,L"");
        std::ifstream file(source.path,std::ios::binary);
        if(!file)return ini;
        std::string bytes((std::istreambuf_iterator<char>(file)),{});
        // Notepad UTF-8 (with/without BOM) and UTF-16 LE/BE are supported.
        if(bytes.size()>=2 && ((uint8_t(bytes[0])==255&&uint8_t(bytes[1])==254)||(uint8_t(bytes[0])==254&&uint8_t(bytes[1])==255))){
            const bool little=uint8_t(bytes[0])==255;std::wstring wide;
            for(size_t i=2;i+1<bytes.size();i+=2)wide.push_back(wchar_t(little?(uint8_t(bytes[i])|(uint8_t(bytes[i+1])<<8)):((uint8_t(bytes[i])<<8)|uint8_t(bytes[i+1]))));
            const int count=WideCharToMultiByte(CP_UTF8,0,wide.data(),int(wide.size()),nullptr,0,nullptr,nullptr);
            bytes.resize(count);if(count)WideCharToMultiByte(CP_UTF8,0,wide.data(),int(wide.size()),bytes.data(),count,nullptr,nullptr);
        }
        ini.parse(bytes,source.unified ? "particleeffects." : "");
        if(!ini.boolean("General","Enabled",true))ini.values.clear();
        return ini;
    }();
    return config;
}
inline void report(){
    static std::set<std::string> reported;
    for(const auto& warning:settings().warnings)if(reported.insert(warning).second){
        FILE* f=nullptr;if(!fopen_s(&f,GameLogPath("ParticleEffects.log"),"a")&&f){fprintf(f,"%s\n",warning.c_str());fclose(f);}
    }
}
inline float value(const char* s,const char* k,float fallback,float low,float high){return settings().value(s,k,fallback,low,high);}
inline constexpr const char* engineSections[]={
    "EngineSteam","EngineSmoke","EngineSmoke2","TyreSmoke","BurningTyreSmoke","Sand","WheelDirt",
    "BoatSplash","HeliDust","HeliWaterMist","GunFlash","GunFlashNoAnim","GunSmoke","GunSmoke2","RocketSmoke",
    "ImpactSparks","ImpactDebris","WheelSpray","WakeSplash","Blood","BloodSmall","BloodSpurt","BloodMist","ChainsawSparks","FootSplash",
    "LiveFire","LiveFireSmoke","ExplosionMedium","ExplosionLarge","ExplosionMediumFast","ExplosionLargeFast",
    "VehicleExplosionFire","VehicleExplosionSmoke","VehicleExplosionSparks","FountainVertical","FountainHorizontal","SeawaysSplash","BurstTyreSparks","RotorCollisionSparks",
    "TearGas"
};
}
