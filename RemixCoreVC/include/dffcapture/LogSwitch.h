#pragma once
#include "../core/VcPluginConfigPath.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "ConfigIni.h"
#include <cstdio>
#include <cstring>
#include <cerrno>
namespace dff_capture_log {
inline bool PluginLogEnabled() {
  static const bool enabled=[] {
    wchar_t exe[MAX_PATH]{};
    DWORD n=GetModuleFileNameW(nullptr,exe,MAX_PATH);
    if(!n || n>=MAX_PATH)return true;
    const auto ini=vcconfig::path(std::filesystem::path(exe).parent_path(),L"PluginLogging.ini");
    return dff_capture_ini::readIntW(L"DffCapture",L"EnableLog",1,ini.c_str())!=0;
  }();
  return enabled;
}
inline FILE* PluginLogFopen(const char* path,const char* mode) {
  return PluginLogEnabled()?fopen(path,mode):nullptr;
}
inline errno_t PluginLogFopenS(FILE** file,const char* path,const char* mode) {
  if(!PluginLogEnabled()){if(file)*file=nullptr;return EACCES;}
  return fopen_s(file,path,mode);
}
inline errno_t PluginLogWFopenS(FILE** file,const wchar_t* path,const wchar_t* mode) {
  if(!PluginLogEnabled()){if(file)*file=nullptr;return EACCES;}
  return _wfopen_s(file,path,mode);
}
} // namespace dff_capture_log
