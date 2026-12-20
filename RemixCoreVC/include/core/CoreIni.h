#pragma once

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#include "GameRootPath.h"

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

struct Source { const wchar_t* name; const wchar_t* prefix; };
inline constexpr Source sources[] = {
    {L"RTXLights.ini", L"RTXLights"},
    {L"VehLightsRTX.ini", L"VehLightsRTX"},
    {L"VehLights.ini", L"VehLights"},
    {L"SkyBrightness.ini", L"SkyBrightness"},
    {L"ParticleEffects.ini", L"ParticleEffects"},
    {L"ParticleAnchors.ini", L"ParticleAnchors"},
    {L"WaterLab.ini", L"WaterLab"},
    {L"WaterWaves.ini", L"WaterWaves"},
    {L"VegetationIPL.ini", L"VegetationIPL"},
    {L"NoIPL.ini", L"NoIPL"},
    {L"NoCull.ini", L"NoCull"},
    {L"GTAVC_NoCull_MVL.ini", L"NoCull"},
    {L"WorldMeshVC.ini", L"WorldMeshVC"},
    {L"DffCapture.ini", L"DffCapture"},
    {L"PluginLogging.ini", L"PluginLogging"},
};

// Logical module names share one physical file. Absolute paths keep their own
// directory (for isolated installations and tests); relative paths anchor to
// the game executable root so RemixCoreVC works from game root or modloader\.
inline Location resolve(const std::filesystem::path& legacy, const std::wstring& section) {
    std::filesystem::path anchored = legacy;
    if (!anchored.empty() && !anchored.is_absolute()) {
        const auto& root = gameroot::dirW();
        if (!root.empty())
            anchored = std::filesystem::path(root) / anchored.lexically_normal();
    }
    const auto filename = anchored.filename().wstring();
    for (const auto& source : sources) {
        if (_wcsicmp(filename.c_str(), source.name) != 0) continue;
        auto directory = anchored.parent_path();
        if (_wcsicmp(directory.filename().c_str(), L"VCRTXRemix") != 0)
            directory /= L"VCRTXRemix";
        return {directory / L"RemixCore.ini", std::wstring(source.prefix) + L"." + section, true};
    }
    return {anchored, section, false};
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
    const std::string logical(section ? section : "");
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
    if (!item.unified) return GetPrivateProfileStringA(section, key, fallback, out, size, item.path.string().c_str());
    const auto name = asciiSection(item.section);
    return GetPrivateProfileStringA(section ? name.c_str() : nullptr, key, fallback, out, size, item.path.string().c_str());
}

inline DWORD readStringW(LPCWSTR section, LPCWSTR key, LPCWSTR fallback, LPWSTR out, DWORD size, LPCWSTR path) {
    const auto item = resolve(path, section ? section : L"");
    if (auto read = previewReader.load(); read && section && key && out && size) {
        std::string value;
        if (read(item, asciiSection(key).c_str(), value)) {
            const auto length = (std::min)(value.size(), static_cast<size_t>(size - 1));
            for (size_t i = 0; i < length; ++i) out[i] = static_cast<unsigned char>(value[i]);
            out[length] = 0;
            return static_cast<DWORD>(length);
        }
    }
    return GetPrivateProfileStringW(section ? item.section.c_str() : nullptr, key, fallback, out, size, item.path.c_str());
}

inline UINT readIntA(LPCSTR section, LPCSTR key, INT fallback, LPCSTR path) {
    const std::string logical(section ? section : "");
    const auto item = resolve(path, std::wstring(logical.begin(), logical.end()));
    if (auto read = previewReader.load(); read && key) {
        std::string value;
        if (read(item, key, value)) return static_cast<UINT>(std::strtol(value.c_str(), nullptr, 10));
    }
    if (!item.unified) return GetPrivateProfileIntA(section, key, fallback, item.path.string().c_str());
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
