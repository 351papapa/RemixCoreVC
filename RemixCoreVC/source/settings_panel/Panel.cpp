#include "Panel.h"
#include "CoreIni.h"
#include "VcPluginConfigPath.h"
#include "CPad.h"
#include "PanelCursor.h"
#include "PanelRenderer.h"
#include "VcPluginParameters.h"
#include <commctrl.h>
#include <filesystem>
#include <fstream>
#pragma comment(lib, "comctl32.lib")
namespace {
PanelRenderer renderer;
PanelCursor cursor;
HWND owner = nullptr;
std::filesystem::path directory;
std::ofstream panelLog;
bool open = false, f10Held = false, firstDraw = false, ownsControlLock = false;
bool pendingToggle = false, pendingClose = false;
DWORD threadId = 0;
unsigned releaseMouseSamples = 0;
constexpr short panelControlFlag = 0x4000;
void note(const char *message) {
  if (panelLog) {
    panelLog << GetTickCount64() << " " << message << "\n";
    panelLog.flush();
  }
}
void closePanel() {
  if (!open)
    return;
  open = false;
  cursor.close(owner);
  releaseMouseSamples = 2;
  CPad::PCTempMouseControllerState = {};
  CPad::NewMouseControllerState = {};
  CPad::OldMouseControllerState = {};
  renderer.close();
  if (ownsControlLock) {
    if (auto *p = CPad::GetPad(0))
      p->DisablePlayerControls &= ~panelControlFlag;
  }
  ownsControlLock = false;
  note("HUD panel closed");
}
void toggle() {
  if (open) {
    closePanel();
    return;
  }
  if (GetForegroundWindow() != owner)
    return;
  HRESULT result = E_FAIL;
  if (!renderer.open(owner, directory.c_str(), result)) {
    char reason[96];
    sprintf_s(reason, "HUD renderer unavailable HRESULT=0x%08lx", static_cast<unsigned long>(result));
    note(reason);
    return;
  }
  open = true;
  cursor.open();
  note(cursor.controlsWarp() ? "Windows cursor: suspended VC warp" : "Windows cursor: preserved existing warp hook");
  releaseMouseSamples = 0;
  note("Windows cursor: draining native mouse samples before VC input mapping");
  firstDraw = false;
  if (auto *p = CPad::GetPad(0)) {
    ownsControlLock = (p->DisablePlayerControls & panelControlFlag) == 0;
    if (ownsControlLock)
      p->DisablePlayerControls |= panelControlFlag;
  }
  note("HUD panel opened; QI IDirect3DDevice9 and font texture OK");
}
bool modifier() {
  return (GetKeyState(VK_MENU) & 0x8000) || (GetKeyState(VK_CONTROL) & 0x8000) ||
         (GetKeyState(VK_SHIFT) & 0x8000);
}
LRESULT CALLBACK windowProc(HWND win, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
  const bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN, up = msg == WM_KEYUP || msg == WM_SYSKEYUP;
  if ((down || up) && wp == VK_F10 && !modifier()) {
    if (down && !f10Held && !(lp & (LPARAM(1) << 30))) {
      f10Held = true;
      pendingToggle = true;
    }
    if (up)
      f10Held = false;
    return 0;
  }
  if (msg == WM_KILLFOCUS || (msg == WM_ACTIVATEAPP && !wp)) {
    f10Held = false;
    pendingClose = true;
  }
  if (open && msg == WM_KEYDOWN && wp == VK_ESCAPE) {
    pendingClose = true;
    return 0;
  }
  if (open && (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_LBUTTONDBLCLK ||
               msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP || msg == WM_RBUTTONDBLCLK)) {
    const bool left = msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_LBUTTONDBLCLK;
    renderer.mouseButton(left ? 0 : 1, msg != WM_LBUTTONUP && msg != WM_RBUTTONUP);
    return 0;
  }
  if (open && msg == WM_MOUSEWHEEL) {
    renderer.wheel(static_cast<short>(HIWORD(wp)) / float(WHEEL_DELTA));
    return 0;
  }
  if (open && (msg == WM_CHAR || msg == WM_KEYDOWN || msg == WM_KEYUP)) {
    renderer.key(msg, wp, lp);
    return 0;
  }
  return DefSubclassProc(win, msg, wp, lp);
}
} // namespace
bool vc_settings::isOpen() { return open; }
void vc_settings::start(HWND window) {
  if (owner || !window)
    return;
  wchar_t exe[MAX_PATH]{};
  const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
  if (!n || n == MAX_PATH)
    return;
  directory = std::filesystem::path(exe).parent_path();
  if (coreini::readIntW(L"VCPluginSettings", L"EnableLog", 1,
                        vcconfig::path(directory,L"PluginLogging.ini").c_str())) {
    std::error_code error;
    std::filesystem::create_directory(directory / L"logs", error);
    panelLog.open(directory / L"logs" / L"VCPluginSettings.log", std::ios::app);
  }
  owner = window;
  threadId = GetCurrentThreadId();
  if (!SetWindowSubclass(owner, windowProc, 1, 0))
    note("window subclass failed; game-tick F10 fallback remains");
  note("HUD panel registered");
}
void vc_settings::pollInput() {
  if (!owner)
    return;
  const bool down = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
  if (!down)
    f10Held = false;
  else if (!f10Held && !modifier() && GetForegroundWindow() == owner) {
    f10Held = true;
    pendingToggle = true;
  }
  // WndProc can be re-entered by the bridge. Create/destroy only on a normal game tick.
  if (pendingClose || (open && GetForegroundWindow() != owner)) {
    closePanel();
    pendingToggle = false;
  } else if (pendingToggle)
    toggle();
  pendingToggle = pendingClose = false;
  if (VcPluginSettingsNeedsPump())
    PumpVcPluginSettings();
}
void vc_settings::consumeMouse() {
  if ((!open && !releaseMouseSamples) || GetCurrentThreadId() != threadId)
    return;
  // UpdateMouse has read DirectInput. Discard all three states, including X/Y,
  // before the game maps buttons or Classic Axis can consume a camera delta.
  CPad::PCTempMouseControllerState = {};
  CPad::NewMouseControllerState = {};
  CPad::OldMouseControllerState = {};
  if (!open && GetForegroundWindow() == owner) --releaseMouseSamples;
}
void vc_settings::consumePad() {
  if (!open || GetCurrentThreadId() != threadId) return;
  if (auto *p = CPad::GetPad(0))
    p->NewState = {};
}
void vc_settings::drawHud() {
  if (!open)
    return;
  bool visible = true;
  if (renderer.draw(visible) && !firstDraw) {
    note("HUD ImDrawData submitted after game HUD");
    firstDraw = true;
  }
  if (!visible)
    closePanel();
}
void vc_settings::invalidateDevice() {
  if (open)
    renderer.invalidate();
}
void vc_settings::resetDevice() {
  if (open)
    renderer.reset();
}
void vc_settings::stop() {
  if (!owner)
    return;
  pendingToggle = pendingClose = f10Held = false;
  closePanel();
  releaseMouseSamples = 0;
  RemoveWindowSubclass(owner, windowProc, 1);
  owner = nullptr;
  panelLog.close();
}
