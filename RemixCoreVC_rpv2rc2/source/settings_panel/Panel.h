#pragma once
#include <windows.h>
namespace vc_settings {
void start(HWND gameWindow);
bool isOpen();
void stop();
void pollInput();
void consumeMouse();
void consumePad();
void drawHud();
void invalidateDevice();
void resetDevice();
} // namespace vc_settings
