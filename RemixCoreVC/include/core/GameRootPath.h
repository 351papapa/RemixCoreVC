#pragma once

#include <windows.h>
#include <cstring>
#include <filesystem>
#include <string>

namespace gameroot {

// Returns the game executable's parent directory with a trailing backslash.
// Anchoring to GetModuleFileName(nullptr) guarantees <game>\VCRTXRemix\... resolves
// identically whether RemixCoreVC.asi lives in the game root or inside modloader\.
inline const std::wstring& dirW() {
    static const std::wstring root = [] {
        wchar_t exe[MAX_PATH]{};
        const DWORD len = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        if (len == 0 || len >= MAX_PATH)
            return std::wstring();
        std::wstring s(exe, len);
        const size_t slash = s.find_last_of(L"\\/");
        return slash != std::wstring::npos ? s.substr(0, slash + 1) : std::wstring();
    }();
    return root;
}

inline const std::string& dirA() {
    static const std::string root = [] {
        char exe[MAX_PATH]{};
        const DWORD len = GetModuleFileNameA(nullptr, exe, MAX_PATH);
        if (len == 0 || len >= MAX_PATH)
            return std::string();
        std::string s(exe, len);
        const size_t slash = s.find_last_of("\\/");
        return slash != std::string::npos ? s.substr(0, slash + 1) : std::string();
    }();
    return root;
}

inline bool isAbsoluteA(const char* p) {
    if (!p || !p[0]) return false;
    return (p[0] && p[1] == ':') || (p[0] == '\\' && p[1] == '\\') || (p[0] == '/' && p[1] == '/');
}

inline bool isAbsoluteW(const wchar_t* p) {
    if (!p || !p[0]) return false;
    return (p[0] && p[1] == L':') || (p[0] == L'\\' && p[1] == L'\\') || (p[0] == L'/' && p[1] == L'/');
}

inline std::string resolveA(const char* rel) {
    if (!rel || !rel[0]) return dirA();
    if (isAbsoluteA(rel)) return rel;
    while (rel[0] == '.' && (rel[1] == '\\' || rel[1] == '/')) rel += 2;
    return dirA() + rel;
}

inline std::wstring resolveW(const wchar_t* rel) {
    if (!rel || !rel[0]) return dirW();
    if (isAbsoluteW(rel)) return rel;
    while (rel[0] == L'.' && (rel[1] == L'\\' || rel[1] == L'/')) rel += 2;
    return dirW() + rel;
}

inline void copyDirA(char* out, size_t size) {
    if (!out || size == 0) return;
    const auto& root = dirA();
    strncpy_s(out, size, root.c_str(), _TRUNCATE);
}

} // namespace gameroot
