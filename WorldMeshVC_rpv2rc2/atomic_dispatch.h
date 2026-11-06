#pragma once
#include <windows.h>
#include <cstdint>
#include <cstring>

namespace vcatomicdispatch {
using Native = void*(__cdecl*)(void*);
using Attempt = bool(__cdecl*)(void*,uintptr_t);
using Before = void(__cdecl*)(void*);
using Completed = void(__cdecl*)(void*,void*);
inline Native original=nullptr;
inline Attempt attempt=nullptr;
inline Before before=nullptr;
inline Completed completed=nullptr;
inline bool __cdecl Try(void* atomic,uintptr_t caller) noexcept {
  bool handled=false;
  try {handled=attempt && attempt(atomic,caller);}catch(...){}
  if(!handled)try {if(before)before(atomic);}catch(...){}
  return handled;
}
inline void __cdecl After(void* atomic,void* result) noexcept {
  try {if(completed)completed(atomic,result);}catch(...){}
}
// On rejection enter the actual MinHook trampoline with the original stack and
// register/FPU inputs. The caller address belongs to the game, not this thunk.
__declspec(naked) inline void* __cdecl Thunk(void*) {
  __asm {
    push ebp
    mov ebp,esp
    sub esp,4
    pushfd
    pushad
    mov eax,esp
    sub esp,544
    and esp,-16
    mov dword ptr [esp+512],eax
    fxsave [esp]
    push dword ptr [ebp+4]
    push dword ptr [ebp+8]
    call Try
    add esp,8
    movzx eax,al
    mov dword ptr [ebp-4],eax
    fxrstor [esp]
    mov esp,dword ptr [esp+512]
    popad
    popfd
    cmp dword ptr [ebp-4],0
    je fallback
    mov eax,dword ptr [ebp+8]
    mov esp,ebp
    pop ebp
    ret
  fallback:
    push dword ptr [ebp+8]
    call dword ptr [original]
    lea esp,[esp+4]
    pushfd
    pushad
    mov edx,eax
    mov eax,esp
    sub esp,544
    and esp,-16
    mov dword ptr [esp+512],eax
    fxsave [esp]
    push edx
    push dword ptr [ebp+8]
    call After
    add esp,8
    fxrstor [esp]
    mov esp,dword ptr [esp+512]
    popad
    popfd
    mov esp,ebp
    pop ebp
    ret
  }
}
inline constexpr unsigned char signature[]={0x56,0x8b,0x74,0x24,0x08,0x8b,0x46,0x6c,0x85,0xc0,0x75,0x0f};
// The original first two instructions occupy exactly five bytes. Verify both
// the installed jump and the relocated prefix/return; never waive code guards.
inline bool Intact() noexcept {
  const auto site=reinterpret_cast<const unsigned char*>(0x6405a0);
  const auto trampoline=reinterpret_cast<const unsigned char*>(original);
  if(!trampoline || site[0]!=0xe9 || trampoline[5]!=0xe9 ||
      std::memcmp(site+5,signature+5,sizeof(signature)-5) ||
      std::memcmp(trampoline,signature,5))return false;
  int32_t toHook=0,toGame=0;
  std::memcpy(&toHook,site+1,4);std::memcpy(&toGame,trampoline+6,4);
  return reinterpret_cast<uintptr_t>(site+5)+toHook==reinterpret_cast<uintptr_t>(&Thunk) &&
      reinterpret_cast<uintptr_t>(trampoline+10)+toGame==0x6405a5;
}
}
