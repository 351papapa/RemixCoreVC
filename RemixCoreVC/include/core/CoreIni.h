#pragma once

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cwchar>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <string>
#include <vector>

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

struct Source {
    const wchar_t* name;
    const wchar_t* prefix;
};

// RemixCore-owned configuration is always written to one file. The original
// filenames remain valid logical inputs so existing modules and installations
// can migrate without changing their user-facing paths.
inline constexpr Source sources[] = {
    {L"RTXLights.ini", L"RTXLights"},
    {L"VehLightsRTX.ini", L"VehLightsRTX"},
    {L"VehLights.ini", L"VehLights"},
    {L"SkyBrightness.ini", L"SkyBrightness"},
    {L"ParticleEffects.ini", L"ParticleEffects"},
    {L"ParticleAnchors.ini", L"ParticleAnchors"},
    {L"WaterLab.ini", L"WaterLab"},
    {L"WaterWaves.ini", L"WaterWaves"},
    {L"DffCapture.ini", L"DffCapture"},
    {L"WorldMeshVC.ini", L"WorldMeshVC"},
    {L"VegetationIPL.ini", L"VegetationIPL"},
    {L"GTAVC_NoCull_MVL.ini", L"NoCull"},
    {L"PluginLogging.ini", L"Logging"},
};

inline const Source* sourceFor(const std::filesystem::path& legacy) {
    const auto filename = legacy.filename().wstring();
    for (const auto& source : sources)
        if (_wcsicmp(filename.c_str(), source.name) == 0) return &source;
    return nullptr;
}

inline bool fileExists(const std::filesystem::path& file) {
    const DWORD attrs = GetFileAttributesW(file.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

inline std::filesystem::path configDirectory(const std::filesystem::path& legacy) {
    auto directory = legacy.parent_path();
    if (_wcsicmp(directory.filename().c_str(), L"VCRTXRemix") != 0)
        directory /= L"VCRTXRemix";
    return directory;
}

inline std::filesystem::path unifiedPath(const std::filesystem::path& legacy) {
    return configDirectory(legacy) / L"RemixCore.ini";
}

// Resolve relative to the source path so alternate installations and isolated
// setup tools never pick up a configuration from another game directory.
inline Location resolve(const std::filesystem::path& legacy, const std::wstring& section) {
    if (const auto* source = sourceFor(legacy))
        return {unifiedPath(legacy), std::wstring(source->prefix) + L"." + section, true};
    return {legacy, section, false};
}

// Configuration readers that parse a whole file need one concrete path. Prefer
// the unified file after migration, otherwise retain legacy-file parsing.
inline Location resolveExisting(const std::filesystem::path& legacy, const std::wstring& section) {
    auto item = resolve(legacy, section);
    if (!item.unified || fileExists(item.path)) return item;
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
    if (out && size > 1) {
        constexpr char marker = '\x1f';
        const char absent[] = {marker, 0};
        const DWORD length = GetPrivateProfileStringA(
            name.c_str(), key, absent, out, size, item.path.string().c_str());
        if (length && !(length == 1 && out[0] == marker)) return length;
    }
    return GetPrivateProfileStringA(section, key, fallback, out, size, path);
}

inline UINT readIntA(LPCSTR section, LPCSTR key, INT fallback, LPCSTR path) {
    char value[64]{};
    if (!readStringA(section, key, "", value, sizeof(value), path) || !value[0])
        return static_cast<UINT>(fallback);
    return static_cast<UINT>(std::strtol(value, nullptr, 10));
}

inline DWORD readStringW(LPCWSTR section, LPCWSTR key, LPCWSTR fallback, LPWSTR out, DWORD size, LPCWSTR path) {
    const auto item = resolve(path, section);
    if (auto read = previewReader.load(); read && key && out && size) {
        std::string value;
        if (read(item, asciiSection(key).c_str(), value)) {
            const int count = MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                                                  out, static_cast<int>(size - 1));
            const size_t length = count > 0 ? static_cast<size_t>(count) : 0;
            out[length] = 0;
            return static_cast<DWORD>(length);
        }
    }
    if (!item.unified) return GetPrivateProfileStringW(section, key, fallback, out, size, path);
    if (out && size > 1) {
        constexpr wchar_t marker = L'\x1f';
        const wchar_t absent[] = {marker, 0};
        const DWORD length = GetPrivateProfileStringW(
            item.section.c_str(), key, absent, out, size, item.path.c_str());
        if (length && !(length == 1 && out[0] == marker)) return length;
    }
    return GetPrivateProfileStringW(section, key, fallback, out, size, path);
}

inline UINT readIntW(LPCWSTR section, LPCWSTR key, INT fallback, LPCWSTR path) {
    wchar_t value[64]{};
    if (!readStringW(section, key, L"", value, static_cast<DWORD>(std::size(value)), path) || !value[0])
        return static_cast<UINT>(fallback);
    return static_cast<UINT>(std::wcstol(value, nullptr, 10));
}

inline bool profileHasValue(const std::wstring& section, const std::wstring& key,
                            const std::filesystem::path& file) {
    constexpr wchar_t marker = L'\x1f';
    wchar_t value[4]{};
    const wchar_t absent[] = {marker, 0};
    const DWORD length = GetPrivateProfileStringW(
        section.c_str(), key.c_str(), absent, value, static_cast<DWORD>(std::size(value)), file.c_str());
    return length && !(length == 1 && value[0] == marker);
}

inline bool migrateFile(const std::filesystem::path& legacy, const std::wstring& prefix,
                        const std::filesystem::path& target) {
    if (!fileExists(legacy) || _wcsicmp(legacy.c_str(), target.c_str()) == 0) return true;

    std::error_code error;
    std::filesystem::create_directories(target.parent_path(), error);
    if (error) return false;

    constexpr DWORD initial = 4096;
    constexpr DWORD maximum = 16 * 1024 * 1024;
    std::vector<wchar_t> sectionNames(initial);
    DWORD length = 0;
    for (;;) {
        length = GetPrivateProfileSectionNamesW(
            sectionNames.data(), static_cast<DWORD>(sectionNames.size()), legacy.c_str());
        if (length < sectionNames.size() - 2) break;
        if (sectionNames.size() >= maximum) return false;
        sectionNames.resize((std::min)(maximum, static_cast<DWORD>(sectionNames.size() * 2)));
    }

    bool wrote = false;
    for (const wchar_t* section = sectionNames.data(); *section; section += std::wcslen(section) + 1) {
        std::vector<wchar_t> pairs(initial);
        for (;;) {
            length = GetPrivateProfileSectionW(
                section, pairs.data(), static_cast<DWORD>(pairs.size()), legacy.c_str());
            if (length < pairs.size() - 2) break;
            if (pairs.size() >= maximum) return false;
            pairs.resize((std::min)(maximum, static_cast<DWORD>(pairs.size() * 2)));
        }

        const std::wstring physical = prefix + L"." + section;
        for (const wchar_t* line = pairs.data(); *line; line += std::wcslen(line) + 1) {
            const wchar_t* equals = std::wcschr(line, L'=');
            if (!equals || equals == line) continue;
            const std::wstring key(line, equals);
            if (profileHasValue(physical, key, target)) continue;
            const std::wstring value(equals + 1);
            if (!WritePrivateProfileStringW(
                    physical.c_str(), key.c_str(), value.c_str(), target.c_str()))
                return false;
            wrote = true;
        }
    }
    if (wrote)
        WritePrivateProfileStringW(L"RemixCore", L"MigratedLegacy", L"1", target.c_str());
    return true;
}

// Called once before modules start. Existing unified values always win; only
// missing keys and sections are copied from the legacy files.
inline bool migrateAll(const std::filesystem::path& gameRoot) {
    const auto target = gameRoot / L"VCRTXRemix" / L"RemixCore.ini";
    bool ok = true;
    for (const auto& source : sources) {
        const auto preferred = gameRoot / L"VCRTXRemix" / source.name;
        const auto root = gameRoot / source.name;
        const auto legacy = fileExists(preferred) ? preferred : root;
        ok = migrateFile(legacy, source.prefix, target) && ok;
    }
    return ok;
}

} // namespace coreini
