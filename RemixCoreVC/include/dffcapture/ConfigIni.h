#pragma once
#include <windows.h>
#if defined(REMIX_CORE_HOST) || defined(DFF_CAPTURE_EMBEDDED)
#include "../core/CoreIni.h"
namespace dff_capture_ini {
inline constexpr auto readIntW = &coreini::readIntW;
}
#else
namespace dff_capture_ini {
inline constexpr auto readIntW = &::GetPrivateProfileIntW;
}
#endif
