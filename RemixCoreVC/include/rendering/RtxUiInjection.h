#pragma once

namespace rtx_ui_injection {

void install();
void resetFrame();
void onDeviceLost();
void onDeviceReset();
void ensureInjected();

} // namespace rtx_ui_injection

extern "C" __declspec(dllexport) void __cdecl VCRTX_EnsureRtxInjectedV1();
