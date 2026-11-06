#pragma once
#include <windows.h>

inline bool isF10(UINT message, WPARAM key) {
    return key == VK_F10 && (message == WM_KEYDOWN || message == WM_SYSKEYDOWN ||
        message == WM_KEYUP || message == WM_SYSKEYUP);
}
inline bool firstPress(UINT message, LPARAM bits) {
    return (message == WM_KEYDOWN || message == WM_SYSKEYDOWN) && !(bits & (1L << 30));
}
