#pragma once
#include <windows.h>
#if defined(REMIX_CORE_HOST) || defined(REMIXCORE_EMBEDDED)
#include "../core/CoreIni.h"
namespace nocull_ini {
inline constexpr auto readIntA = &coreini::readIntA;
inline constexpr auto readIntW = &coreini::readIntW;
inline constexpr auto readStringA = &coreini::readStringA;
}
#else
namespace nocull_ini {
inline constexpr auto readIntA = &::GetPrivateProfileIntA;
inline constexpr auto readIntW = &::GetPrivateProfileIntW;
inline constexpr auto readStringA = &::GetPrivateProfileStringA;
}
#endif
