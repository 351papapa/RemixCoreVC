#pragma once

#include <windows.h>
#include <filesystem>

namespace vcconfig {
// The subdirectory owns the configuration whenever its file exists. Legacy
// installations keep using their existing root file until it is moved.
inline std::filesystem::path path(const std::filesystem::path& gameRoot, const wchar_t* fileName) {
    const auto preferred = gameRoot / L"VCRTXRemix" / fileName;
    if (GetFileAttributesW(preferred.c_str()) != INVALID_FILE_ATTRIBUTES) return preferred;
    const auto legacy = gameRoot / fileName;
    return GetFileAttributesW(legacy.c_str()) != INVALID_FILE_ATTRIBUTES ? legacy : preferred;
}
}
