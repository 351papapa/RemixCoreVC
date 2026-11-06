#pragma once

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

namespace coreini {

struct Location {
    std::filesystem::path path;
    std::wstring section;
    bool unified;
};

// The panel installs a reader only while live previews exist. Other users of
// this header (standalone validators and startup code) keep the Win32 path.
using PreviewReader = bool (*)(const Location&, const char*, std::string&);
inline std::atomic<PreviewReader> previewReader{nullptr};

// Keep the original path and section for an installation that has not migrated.
// Resolve relative to the source path so alternate installations and isolated
// setup tools never pick up a configuration from another game directory.
inline Location resolve(const std::filesystem::path& legacy, const std::wstring& section) {
    const auto filename = legacy.filename().wstring();
    struct Source { const wchar_t* name; const wchar_t* prefix; bool inGameRoot; };
    static constexpr Source sources[] = {
        {L"RTXLights.ini", L"RTXLights", false},
        {L"VehLightsRTX.ini", L"VehLightsRTX", false},
        {L"SkyBrightness.ini", L"SkyBrightness", false},
        {L"ParticleEffects.ini", L"ParticleEffects", false},
        {L"ParticleAnchors.ini", L"ParticleAnchors", false},
        {L"WaterLab.ini", L"WaterLab", true},
    };
    for (const auto& source : sources) {
        if (_wcsicmp(filename.c_str(), source.name) != 0) continue;
        auto directory = legacy.parent_path();
        if (source.inGameRoot) directory /= L"VCRTXRemix";
        const auto target = directory / L"RemixCore.ini";
        const DWORD attrs = GetFileAttributesW(target.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY))
            return {target, std::wstring(source.prefix) + L"." + section, true};
        break;
    }
    return {legacy, section, false};
}

// The legacy Win32-A readers use ASCII section identifiers. Continue passing
// the original key, buffer, fallback and result count through Win32 itself.
inline std::string asciiSection(const std::wstring& section) {
    std::string result;
    result.reserve(section.size());
    for (wchar_t ch : section) result.push_back(static_cast<char>(ch));
    return result;
}

inline DWORD readStringA(LPCSTR section, LPCSTR key, LPCSTR fallback, LPSTR out, DWORD size, LPCSTR path) {
    const std::string logical(section);
    const auto item = resolve(path, std::wstring(logical.begin(), logical.end()));
    if (auto read = previewReader.load(); read && key && out && size) {
        std::string value;
        if (read(item, key, value)) {
            const auto length = (std::min)(value.size(), static_cast<size_t>(size - 1));
            std::memcpy(out, value.data(), length);
            out[length] = 0;
            return static_cast<DWORD>(length);
        }
    }
    if (!item.unified) return GetPrivateProfileStringA(section, key, fallback, out, size, path);
    const auto name = asciiSection(item.section);
    return GetPrivateProfileStringA(name.c_str(), key, fallback, out, size, item.path.string().c_str());
}

inline UINT readIntA(LPCSTR section, LPCSTR key, INT fallback, LPCSTR path) {
    const std::string logical(section);
    const auto item = resolve(path, std::wstring(logical.begin(), logical.end()));
    if (auto read = previewReader.load(); read && key) {
        std::string value;
        if (read(item, key, value)) return static_cast<UINT>(std::strtol(value.c_str(), nullptr, 10));
    }
    if (!item.unified) return GetPrivateProfileIntA(section, key, fallback, path);
    const auto name = asciiSection(item.section);
    return GetPrivateProfileIntA(name.c_str(), key, fallback, item.path.string().c_str());
}

inline UINT readIntW(LPCWSTR section, LPCWSTR key, INT fallback, LPCWSTR path) {
    const auto item = resolve(path, section);
    if (auto read = previewReader.load(); read && key) {
        std::string value;
        if (read(item, asciiSection(key).c_str(), value)) return static_cast<UINT>(std::strtol(value.c_str(), nullptr, 10));
    }
    return GetPrivateProfileIntW(item.section.c_str(), key, fallback, item.path.c_str());
}

} // namespace coreini
