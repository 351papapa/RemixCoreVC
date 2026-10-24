"""Compile the actual install() body against synthetic VC call sites (x86 MSVC).

Run from an x86 VS developer shell. No game process is opened or modified.
"""
from pathlib import Path
import argparse, subprocess, re

p=argparse.ArgumentParser()
p.add_argument('--source',type=Path,required=True)
p.add_argument('--out',type=Path,required=True)
p.add_argument('--repeat-only',action='store_true')
a=p.parse_args(); a.out.mkdir(parents=True,exist_ok=True)
source=a.source.read_text(encoding='utf-8')
start=source.index('bool install() {',source.index('WaterLab lab;'))
end=source.index('\n}\n}',start)+2
body=source[start:end]
harness=r'''
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <cstdio>
#include <cstdlib>
uintptr_t testBase=uintptr_t(VirtualAlloc(nullptr,0x20000,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
using SceneFn=void(__cdecl*)();
SceneFn originalScene=nullptr,originalFarWater=nullptr,originalNearWater=nullptr;
int sceneCalls=0,farCalls=0,nearCalls=0,protectCalls=0,failProtect=0;
void sceneTarget(){++sceneCalls;}
void farTarget(){++farCalls;}
void nearTarget(){++nearCalls;}
void renderScene(){originalScene();}
void farWater(){originalFarWater();}
void nearWater(){originalNearWater();}
template<class T>T& at(uintptr_t a){return *reinterpret_cast<T*>(a);}
bool readable(const void* p,size_t n){
  MEMORY_BASIC_INFORMATION m{};
  return VirtualQuery(p,&m,sizeof(m))&&m.State==MEM_COMMIT&&
    !(m.Protect&(PAGE_NOACCESS|PAGE_GUARD))&&
    uintptr_t(p)+n<=uintptr_t(m.BaseAddress)+m.RegionSize;
}
BOOL testProtect(void* p,SIZE_T n,DWORD flags,DWORD* old){
  if(++protectCalls==failProtect)return FALSE;
  return VirtualProtect(p,n,flags,old);
}
#define VirtualProtect testProtect
'''+body+r'''
#undef VirtualProtect
void require(bool ok,const char* why){if(!ok){fprintf(stderr,"FAIL: %s\n",why);exit(1);}}
uintptr_t sites[]={0x4A604A,0x4A6594,0x4A65AE};
SceneFn targets[]={sceneTarget,farTarget,nearTarget};
void writeCall(uintptr_t addr,SceneFn target){
  at<unsigned char>(addr)=0xE8;
  int32_t rel=int32_t(uintptr_t(target)-addr-5);memcpy((void*)(addr+1),&rel,4);
}
void verifyOriginals(){
  require(originalScene==sceneTarget,"scene original changed / recursion");
  require(originalFarWater==farTarget,"far water original changed / recursion");
  require(originalNearWater==nearTarget,"near water original changed / recursion");
}
void verifyProtection(){
  MEMORY_BASIC_INFORMATION m{};VirtualQuery((void*)sites[0],&m,sizeof(m));
  require(m.Protect==PAGE_EXECUTE_READ,"shared page protection not restored");
}
int main(int argc,char** argv){
  require(sizeof(void*)==4,"use x86 compiler");
  require(testBase!=0,"reserve synthetic game sites");
  unsigned char sig[]={0x53,0x56,0x57,0x55,0x81,0xEC,0xF0,0x03,0,0};
  memcpy((void*)0x4B1070,sig,sizeof(sig));
  for(int i=0;i<3;++i)writeCall(sites[i],targets[i]);
  const int scenario=argc>1?atoi(argv[1]):0;
  if(scenario==1)at<unsigned char>(0x4B1070)=0;
  if(scenario==2)at<unsigned char>(sites[2])=0x90;
  if(scenario==3)writeCall(sites[0],renderScene);
  if(scenario>=4)failProtect=scenario-3;
  unsigned char before[3][5];for(int i=0;i<3;++i)memcpy(before[i],(void*)sites[i],5);
  DWORD old;require(VirtualProtect((void*)0x4A0000,0x20000,PAGE_EXECUTE_READ,&old),"protect test pages");
  if(scenario){
    require(!install(),"invalid/failing install accepted");
    require(!originalScene&&!originalFarWater&&!originalNearWater,"failed install published originals");
    for(int i=0;i<3;++i)require(!memcmp(before[i],(void*)sites[i],5),"failed install changed call bytes");
    verifyProtection();
    require(VirtualProtect((void*)0x4A0000,0x20000,PAGE_READWRITE,&old),"unprotect repair");
    memcpy((void*)0x4B1070,sig,sizeof(sig));for(int i=0;i<3;++i)writeCall(sites[i],targets[i]);
    VirtualProtect((void*)0x4A0000,0x20000,PAGE_EXECUTE_READ,&old);failProtect=0;
  }
  require(install(),"valid install failed");verifyOriginals();verifyProtection();
  unsigned char hooked[3][5];for(int i=0;i<3;++i)memcpy(hooked[i],(void*)sites[i],5);
  for(int j=0;j<100;++j){
    require(install(),"repeat install failed");verifyOriginals();verifyProtection();
    for(int i=0;i<3;++i)require(!memcmp(hooked[i],(void*)sites[i],5),"repeat install changed hook bytes");
    renderScene();farWater();nearWater();
  }
  require(sceneCalls==100&&farCalls==100&&nearCalls==100,"callbacks not called exactly once");
  puts("PASS");return 0;
}
'''
# Relocate fixed VC addresses to a private allocation in the test process.
harness=re.sub(r'0x4[AB][0-9A-Fa-f]{4}u?',lambda m: '(testBase+0x%x)' % (int(m[0].rstrip('u'),16)-0x4A0000),harness)
cpp=(a.out/'water_hook_install.cpp').resolve();cpp.write_text(harness,encoding='utf-8')
exe=(a.out/'water_hooks_regression.exe').resolve()
subprocess.run(['cl','/nologo','/std:c++17','/EHsc','/O2',str(cpp),'/Fe:'+str(exe),'/Fo:'+str(a.out.resolve()/'water_hook_install.obj'),'/link','/BASE:0x20000000','/DYNAMICBASE:NO'],check=True)
for scenario in ([0] if a.repeat_only else range(7)):
    print(f'Scenario {scenario}:',flush=True)
    subprocess.run([str(exe),str(scenario)],check=True)
