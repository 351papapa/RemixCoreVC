#pragma once
#include "config_ini.h"
#include "CCamera.h"
#include "CClock.h"
#include "CWeather.h"
#include "CStreaming.h"
#include "CTimer.h"
#include <cstdio>
// Explicit opt-in test camera. It never moves the player or writes a savegame.
class ValidationView {
  bool active=false;
  int id=0,hour=0,minute=0;unsigned short second=0;
  int testWeather=0,testHour=12;
  short oldWeather=0,newWeather=0,forcedWeather=0;
  CVector source{},target{};
public:
  void restore() {
    if(!active)return;
    TheCamera.RestoreWithJumpCut();CClock::SetGameClock(static_cast<unsigned char>(hour),static_cast<unsigned char>(minute));CClock::ms_nGameClockSeconds=second;
    CWeather::OldWeatherType=oldWeather;CWeather::NewWeatherType=newWeather;CWeather::ForcedWeatherType=forcedWeather;
    active=false;id=0;
  }
  void poll(const std::filesystem::path& ini) {
    testWeather=std::clamp(int(worldmesh_ini::readIntW(L"Validation",L"Weather",0,ini.c_str())),0,6);
    testHour=std::clamp(int(worldmesh_ini::readIntW(L"Validation",L"Hour",12,ini.c_str())),0,23);
    const int next=int(worldmesh_ini::readIntW(L"Validation",L"View",0,ini.c_str()));
    if(next<=0){restore();return;}
    if(next==id)return;
    wchar_t value[256]{};float sx,sy,sz,tx,ty,tz;
    worldmesh_ini::readStringW(L"Validation",L"Camera",L"",value,256,ini.c_str());
    if(swscanf_s(value,L"%f,%f,%f,%f,%f,%f",&sx,&sy,&sz,&tx,&ty,&tz)!=6)return;
    for(float v:{sx,sy,sz,tx,ty,tz})if(!std::isfinite(v) || std::abs(v)>100000)return;
    if(!active){hour=CClock::ms_nGameClockHours;minute=CClock::ms_nGameClockMinutes;second=CClock::ms_nGameClockSeconds;
      oldWeather=CWeather::OldWeatherType;newWeather=CWeather::NewWeatherType;forcedWeather=CWeather::ForcedWeatherType;}
    source=CVector(sx,sy,sz);target=CVector(tx,ty,tz);active=true;id=next;
    CStreaming::LoadScene(&source);
    TheCamera.SetCamPositionForFixedMode(source,CVector(0,0,0));TheCamera.TakeControlNoEntity(target,2,1);
  }
  void tick() {
    if(!active)return;
    CClock::SetGameClock(static_cast<unsigned char>(testHour),0);CClock::ms_nGameClockSeconds=0;
    CWeather::ForceWeatherNow(static_cast<short>(testWeather));
  }
};
