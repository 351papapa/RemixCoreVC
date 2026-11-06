#include "PanelRenderer.h"
#include "GameVersion.h"
#include "VcPluginParameters.h"
#include "PanelFonts.h"
#include "imgui.h"
#include "imgui_impl_dx9.h"
#include <algorithm>
#include <iterator>
#include <string>

namespace {
bool readablePointer(const void *address) {
  MEMORY_BASIC_INFORMATION memory{};
  if (!address || !VirtualQuery(address, &memory, sizeof(memory)) || memory.State != MEM_COMMIT ||
      (memory.Protect & (PAGE_GUARD | PAGE_NOACCESS)))
    return false;
  const DWORD protection = memory.Protect & 0xff;
  return (protection == PAGE_READONLY || protection == PAGE_READWRITE || protection == PAGE_WRITECOPY ||
          protection == PAGE_EXECUTE_READ || protection == PAGE_EXECUTE_READWRITE ||
          protection == PAGE_EXECUTE_WRITECOPY) &&
         reinterpret_cast<UINT_PTR>(address) - reinterpret_cast<UINT_PTR>(memory.BaseAddress) <=
             memory.RegionSize - sizeof(void *);
}

HRESULT queryGameDevice(IDirect3DDevice9 **device) {
  // VC 1.0 EN's WorldMesh skin-material path uses this RenderWare device slot.
  // The SDK thunk named RwD3D8GetCurrentD3DDevice calls 0x65F140, a different routine in this EXE.
  static_assert(sizeof(void *) == 4);
  const HMODULE game = GetModuleHandleW(nullptr);
  auto **slot = reinterpret_cast<IUnknown **>(0x7897A8);
  MEMORY_BASIC_INFORMATION memory{};
  if (reinterpret_cast<UINT_PTR>(game) != 0x400000 || plugin::GetGameVersion() != GAME_10EN ||
      !readablePointer(slot) || !VirtualQuery(slot, &memory, sizeof(memory)) || memory.AllocationBase != game)
    return E_NOINTERFACE;
  IUnknown *native = *slot;
  if (!readablePointer(native))
    return E_POINTER;
  void **table = *reinterpret_cast<void ***>(native);
  if (!readablePointer(table) || !VirtualQuery(table[0], &memory, sizeof(memory)) || memory.State != MEM_COMMIT ||
      memory.Type != MEM_IMAGE || (memory.Protect & (PAGE_GUARD | PAGE_NOACCESS)) ||
      !(memory.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
    return E_NOINTERFACE;
  return native->QueryInterface(__uuidof(IDirect3DDevice9), reinterpret_cast<void **>(device));
}
}

bool PanelRenderer::open(HWND game, const wchar_t *folder, HRESULT &result) {
  result = queryGameDevice(&device_);
  if (FAILED(result) || !device_)
    return false;
  game_ = game;
  gameFolder_ = folder;
  IMGUI_CHECKVERSION();
  context_ = ImGui::CreateContext();
  auto &io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.LogFilename = nullptr;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.MouseDrawCursor = true;
  keyModifiers_ = 0;
  for (WPARAM modifier : {VK_LCONTROL, VK_RCONTROL, VK_LSHIFT, VK_RSHIFT, VK_LMENU, VK_RMENU}) {
    if (GetKeyState(static_cast<int>(modifier)) & 0x8000)
      key(WM_KEYDOWN, modifier, 0);
  }
  RECT client{};
  const int height = GetClientRect(game, &client) ? client.bottom - client.top : 0;
  ConfigureVcPanelFonts(height > 0 ? height : 1080);
  if (!ImGui_ImplDX9_Init(device_) || !ImGui_ImplDX9_CreateDeviceObjects()) {
    result = E_FAIL;
    close();
    return false;
  }
  OpenVcPluginSettings(folder);
  lost_ = false;
  last_ = GetTickCount64();
  return true;
}
void PanelRenderer::close() {
  if (context_) {
    ImGui::SetCurrentContext(context_);
    if (ImGui::GetIO().BackendRendererUserData)
      ImGui_ImplDX9_Shutdown();
    ImGui::DestroyContext(context_);
    context_ = nullptr;
  }
  if (device_) {
    device_->Release();
    device_ = nullptr;
  }
  game_ = nullptr;
  gameFolder_ = nullptr;
  keyModifiers_ = 0;
}
void PanelRenderer::invalidate() {
  if (!context_ || lost_)
    return;
  ImGui::SetCurrentContext(context_);
  ImGui_ImplDX9_InvalidateDeviceObjects();
  lost_ = true;
}
void PanelRenderer::reset() {
  lost_ = false;
}
void PanelRenderer::wheel(float delta) {
  if (!context_ || lost_) return;
  ImGui::SetCurrentContext(context_);
  ImGui::GetIO().AddMouseWheelEvent(0, delta);
}
void PanelRenderer::mouseButton(int button, bool down) {
  if (!context_) return;
  ImGui::SetCurrentContext(context_);
  ImGui::GetIO().AddMouseButtonEvent(button, down);
}
void PanelRenderer::key(UINT msg, WPARAM vk, LPARAM data) {
  if (!context_)
    return;
  ImGui::SetCurrentContext(context_);
  auto &io = ImGui::GetIO();
  if (msg == WM_CHAR) {
    if (vk > 0 && vk < 65536)
      io.AddInputCharacterUTF16(static_cast<ImWchar16>(vk));
    return;
  }
  if (msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN && msg != WM_KEYUP && msg != WM_SYSKEYUP)
    return;
  const bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
  if (vk == VK_CONTROL)
    vk = (data & (LPARAM(1) << 24)) ? VK_RCONTROL : VK_LCONTROL;
  else if (vk == VK_SHIFT)
    vk = ((data >> 16) & 0xff) == 0x36 ? VK_RSHIFT : VK_LSHIFT;
  else if (vk == VK_MENU)
    vk = (data & (LPARAM(1) << 24)) ? VK_RMENU : VK_LMENU;
  auto k = ImGuiKey_None;
  int modifierBit = -1;
  switch (vk) {
  case VK_LCONTROL:
    k = ImGuiKey_LeftCtrl; modifierBit = 0;
    break;
  case VK_RCONTROL:
    k = ImGuiKey_RightCtrl; modifierBit = 1;
    break;
  case VK_LSHIFT:
    k = ImGuiKey_LeftShift; modifierBit = 2;
    break;
  case VK_RSHIFT:
    k = ImGuiKey_RightShift; modifierBit = 3;
    break;
  case VK_LMENU:
    k = ImGuiKey_LeftAlt; modifierBit = 4;
    break;
  case VK_RMENU:
    k = ImGuiKey_RightAlt; modifierBit = 5;
    break;
  case VK_TAB:
    k = ImGuiKey_Tab;
    break;
  case VK_LEFT:
    k = ImGuiKey_LeftArrow;
    break;
  case VK_RIGHT:
    k = ImGuiKey_RightArrow;
    break;
  case VK_UP:
    k = ImGuiKey_UpArrow;
    break;
  case VK_DOWN:
    k = ImGuiKey_DownArrow;
    break;
  case VK_HOME:
    k = ImGuiKey_Home;
    break;
  case VK_END:
    k = ImGuiKey_End;
    break;
  case VK_PRIOR:
    k = ImGuiKey_PageUp;
    break;
  case VK_NEXT:
    k = ImGuiKey_PageDown;
    break;
  case VK_RETURN:
    k = ImGuiKey_Enter;
    break;
  case VK_SPACE:
    k = ImGuiKey_Space;
    break;
  case VK_ESCAPE:
    k = ImGuiKey_Escape;
    break;
  case VK_BACK:
    k = ImGuiKey_Backspace;
    break;
  case VK_DELETE:
    k = ImGuiKey_Delete;
    break;
  case VK_INSERT:
    k = ImGuiKey_Insert;
    break;
  default:
    if (vk >= '0' && vk <= '9')
      k = static_cast<ImGuiKey>(ImGuiKey_0 + vk - '0');
    else if (vk >= 'A' && vk <= 'Z')
      k = static_cast<ImGuiKey>(ImGuiKey_A + vk - 'A');
    break;
  }
  if (modifierBit >= 0) {
    const unsigned bit = 1u << modifierBit;
    keyModifiers_ = down ? keyModifiers_ | bit : keyModifiers_ & ~bit;
    // Queue modifier transitions with their keys, including chords between frames.
    io.AddKeyEvent(ImGuiMod_Ctrl, (keyModifiers_ & 0x03u) != 0);
    io.AddKeyEvent(ImGuiMod_Shift, (keyModifiers_ & 0x0cu) != 0);
    io.AddKeyEvent(ImGuiMod_Alt, (keyModifiers_ & 0x30u) != 0);
  }
  if (k != ImGuiKey_None)
    io.AddKeyEvent(k, down);
}
bool PanelRenderer::draw(bool &visible) {
  if (!context_ || lost_)
    return false;
  ImGui::SetCurrentContext(context_);
  RECT client{};
  if (!GetClientRect(game_, &client))
    return false;
  const auto width = float(client.right - client.left), height = float(client.bottom - client.top);
  if (width < 1 || height < 1)
    return false;
  auto &io = ImGui::GetIO();
  io.DisplaySize = {width, height};
  const auto now = GetTickCount64();
  io.DeltaTime = std::clamp(float(now - last_) * .001f, .001f, .1f);
  last_ = now;
  POINT cursor;
  if (GetCursorPos(&cursor) && ScreenToClient(game_, &cursor))
    io.AddMousePosEvent(float(cursor.x), float(cursor.y));
  io.AddMouseButtonEvent(0, (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0);
  io.AddMouseButtonEvent(1, (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0);
  ImGui_ImplDX9_NewFrame();
  ImGui::NewFrame();
  const float em = ImGui::GetFontSize();
  const float availableWidth = std::max(1.f, width - 12.f);
  const float availableHeight = std::max(1.f, height - 12.f);
  ImGui::SetNextWindowPos({width * .5f, height * .48f}, ImGuiCond_FirstUseEver, {.5f, .5f});
  ImGui::SetNextWindowSize({std::min(availableWidth, 48.f * em),
                            std::min(availableHeight, std::max(27.f * em, height * .70f))},
                           ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowSizeConstraints({std::min(availableWidth, 34.f * em), std::min(availableHeight, 17.f * em)},
                                      {width, height});
  if (ImGui::Begin("RemixCoreVC###VCPluginSettings", &visible, ImGuiWindowFlags_NoSavedSettings))
    DrawVcPluginSettings(gameFolder_);
  ImGui::End();
  ImGui::Render();
  ImDrawData *commands = ImGui::GetDrawData();
  if (!commands || commands->TotalIdxCount == 0)
    return false;
  // The official backend preserves device state, transforms, viewport and scissor.
  // No BeginScene/EndScene, Present, target clear or private swapchain.
  ImGui_ImplDX9_RenderDrawData(commands);
  return true;
}
