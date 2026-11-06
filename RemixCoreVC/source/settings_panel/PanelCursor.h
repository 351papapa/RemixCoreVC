#pragma once
#include <windows.h>
#include <cstring>

// VC 1.0 EN psSetMousePos. Leave DirectInput polling so menu movement never
// accumulates in the device. Only suspend the game's Windows cursor warp.
class PanelCursor {
  inline static constexpr unsigned char prologue[]={0x53,0x8b,0x15,0xf4,0x48,0x9b,0x00};
  bool owned_=false;
  static bool setEntry(unsigned char before,unsigned char after) {
    auto* code=reinterpret_cast<unsigned char*>(0x6020a0);
    if (code[0]!=before || std::memcmp(code+1,prologue+1,sizeof(prologue)-1)!=0) return false;
    DWORD protection=0, ignored=0;
    if (!VirtualProtect(code,1,PAGE_EXECUTE_READWRITE,&protection)) return false;
    *code=after;
    FlushInstructionCache(GetCurrentProcess(),code,1);
    VirtualProtect(code,1,protection,&ignored);
    return true;
  }
public:
  void open() { owned_=setEntry(prologue[0],0xc3); }
  void close(HWND game) {
    if (!owned_) return;
    owned_=false;
    if (!setEntry(0xc3,prologue[0]) || GetForegroundWindow()!=game) return;
    RECT client{};
    if (GetClientRect(game,&client) && client.right>0 && client.bottom>0) {
      struct Position { float x,y; } center{client.right*.5f,client.bottom*.5f};
      // The original routine also synchronizes RenderWare's last mouse position.
      reinterpret_cast<void(__cdecl*)(Position*)>(0x6020a0)(&center);
    }
  }
  bool controlsWarp() const { return owned_; }
};
