#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "../../core/CoreIni.h"
#include "../../core/VcPluginConfigPath.h"
#include <cstdio>
#include <cstring>
#include <cerrno>
inline bool WaterLabLogEnabled() {
  static const bool enabled=[] {
    wchar_t exe[MAX_PATH]{};
    DWORD n=GetModuleFileNameW(nullptr,exe,MAX_PATH);
    if(!n || n>=MAX_PATH)return true;
    const auto ini=vcconfig::path(std::filesystem::path(exe).parent_path(),L"PluginLogging.ini");
    return coreini::readIntW(L"WaterLab",L"EnableLog",1,ini.c_str())!=0;
  }();
  return enabled;
}
inline FILE* WaterLabLogFopen(const char* path,const char* mode) {
  return WaterLabLogEnabled()?fopen(path,mode):nullptr;
}
inline errno_t WaterLabLogFopenS(FILE** file,const char* path,const char* mode) {
  if(!WaterLabLogEnabled()){if(file)*file=nullptr;return EACCES;}
  return fopen_s(file,path,mode);
}
inline errno_t WaterLabLogWFopenS(FILE** file,const wchar_t* path,const wchar_t* mode) {
  if(!WaterLabLogEnabled()){if(file)*file=nullptr;return EACCES;}
  return _wfopen_s(file,path,mode);
}
