#pragma once
#include <windows.h>
#if defined(REMIX_CORE_HOST) || defined(REMIXCORE_EMBEDDED_WORLDMESH)
#include "../core/CoreIni.h"
namespace worldmesh_ini {
inline constexpr auto readIntW = &coreini::readIntW;
inline constexpr auto readStringW = &coreini::readStringW;
}
#else
namespace worldmesh_ini {
inline constexpr auto readIntW = &::GetPrivateProfileIntW;
inline constexpr auto readStringW = &::GetPrivateProfileStringW;
}
#endif
