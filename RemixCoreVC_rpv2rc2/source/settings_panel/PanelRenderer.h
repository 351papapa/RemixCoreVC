#pragma once
#include <d3d9.h>
#include <windows.h>
struct ImGuiContext;

class PanelRenderer {
public:
  bool open(HWND game, const wchar_t *gameFolder, HRESULT &result);
  void close();
  void invalidate();
  void reset();
  bool draw(bool &visible);
  void wheel(float delta);
  void mouseButton(int button, bool down);
  void key(UINT message, WPARAM key, LPARAM detail);

private:
  IDirect3DDevice9 *device_ = nullptr;
  ImGuiContext *context_ = nullptr;
  const wchar_t *gameFolder_ = nullptr;
  HWND game_ = nullptr;
  bool lost_ = false;
  ULONGLONG last_ = 0;
  unsigned keyModifiers_ = 0;
};
