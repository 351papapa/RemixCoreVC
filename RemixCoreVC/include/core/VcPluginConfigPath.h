#pragma once

#include <windows.h>
#include <filesystem>

namespace vcconfig {
// Resolve a logical filename for compatibility. For RemixCore-owned names,
// CoreIni subsequently routes reads and writes to VCRTXRemix\RemixCore.ini.
inline std::filesystem::path path(const std::filesystem::path& gameRoot, const wchar_t* fileName) {
    const auto preferred = gameRoot / L"VCRTXRemix" / fileName;
    if (GetFileAttributesW(preferred.c_str()) != INVALID_FILE_ATTRIBUTES) return preferred;
    const auto legacy = gameRoot / fileName;
    return GetFileAttributesW(legacy.c_str()) != INVALID_FILE_ATTRIBUTES ? legacy : preferred;
}
}
