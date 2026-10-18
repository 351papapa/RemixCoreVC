#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cerrno>
inline bool PluginLogEnabled() {
  static const bool enabled=[] {
    char path[MAX_PATH]{};
    DWORD n=GetModuleFileNameA(nullptr,path,MAX_PATH);
    if(!n || n>=MAX_PATH)return true;
    char* slash=strrchr(path,'\\');if(!slash)return true;
    strcpy_s(slash+1,MAX_PATH-(slash+1-path),"PluginLogging.ini");
    return GetPrivateProfileIntA("RTXSphere","EnableLog",1,path)!=0;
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
