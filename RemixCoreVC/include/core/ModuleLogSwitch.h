#pragma once

#include "CoreIni.h"
#include "GameLogPath.h"

#include <cstdio>

namespace modulelog {

inline constexpr wchar_t RtxLights[] = L"RTXLights";
inline constexpr wchar_t ParticleAnchors[] = L"ParticleAnchors";
inline constexpr wchar_t Environment[] = L"Environment";
inline constexpr wchar_t RtxSphere[] = L"RTXSphere";
inline constexpr wchar_t NoIpl[] = L"noipl";

inline bool readEnabled(const wchar_t* group) {
    wchar_t exe[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!length || length >= MAX_PATH) return true;
    const auto location = coreini::resolve(std::filesystem::path(exe).parent_path() / L"PluginLogging.ini", group);
    return GetPrivateProfileIntW(location.section.c_str(), L"EnableLog", 1, location.path.c_str()) != 0;
}

template <const wchar_t* Group>
inline bool enabled() {
    static const bool value = readEnabled(Group);
    return value;
}

template <const wchar_t* Group>
inline FILE* open(const char* filename, const char* mode) {
    if (!enabled<Group>()) return nullptr;
    FILE* file = nullptr;
    return fopen_s(&file, GameLogPath(filename), mode) == 0 ? file : nullptr;
}

} // namespace modulelog
