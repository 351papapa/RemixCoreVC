#pragma once

#include "CoreIni.h"

#include <cwchar>
#include <vector>

namespace coreini {

inline bool legacyIniExists(const std::filesystem::path& file) {
    const DWORD attrs = GetFileAttributesW(file.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

inline bool readProfileList(const std::filesystem::path& file, const wchar_t* section,
                            std::vector<wchar_t>& values) {
    constexpr DWORD maximumSize = 16 * 1024 * 1024;
    values.resize(4096);
    for (;;) {
        const auto size = static_cast<DWORD>(values.size());
        values.front() = L'\0';
        const DWORD length = section
            ? GetPrivateProfileSectionW(section, values.data(), size, file.c_str())
            : GetPrivateProfileSectionNamesW(values.data(), size, file.c_str());
        if (length < size - 2) return true;
        if (size >= maximumSize) return false;
        values.resize((std::min)(maximumSize, size * 2));
    }
}

inline bool hasProfileValue(const std::filesystem::path& file, const wchar_t* section, const wchar_t* key) {
    constexpr wchar_t absent[] = L"\x1f";
    wchar_t value[4]{};
    const DWORD length = GetPrivateProfileStringW(section, key, absent, value, 4, file.c_str());
    return length != 1 || value[0] != absent[0];
}

inline bool ensureUnicodeProfile(const std::filesystem::path& target) {
    if (legacyIniExists(target)) return true;
    std::error_code error;
    std::filesystem::create_directories(target.parent_path(), error);
    if (error) return false;
    const HANDLE file = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    const wchar_t bom = L'\xfeff';
    DWORD length = 0;
    const bool ready = WriteFile(file, &bom, sizeof(bom), &length, nullptr) && length == sizeof(bom);
    CloseHandle(file);
    if (!ready) DeleteFileW(target.c_str());
    return ready;
}

inline bool migrateProfileSection(const std::filesystem::path& source, const wchar_t* section,
                                  const std::filesystem::path& target, const wchar_t* canonical) {
    std::vector<wchar_t> pairs;
    if (!readProfileList(source, section, pairs)) return false;
    for (const wchar_t* line = pairs.data(); *line; line += std::wcslen(line) + 1) {
        const wchar_t* equals = std::wcschr(line, L'=');
        if (!equals || equals == line) continue;
        const std::wstring key(line, equals);
        if (!ensureUnicodeProfile(target)) return false;
        if (!hasProfileValue(target, canonical, key.c_str()) &&
            !WritePrivateProfileStringW(canonical, key.c_str(), equals + 1, target.c_str()))
            return false;
    }
    return true;
}

// Fill only missing keys. Old unified aliases take priority over standalone
// inputs. Mark the migration complete only after every input succeeds.
inline bool migrateLegacyConfiguration(const std::filesystem::path& gameRoot) {
    const auto directory = gameRoot / L"VCRTXRemix";
    const auto target = directory / L"RemixCore.ini";
    constexpr wchar_t completionKey[] = L"LegacyMigrationVersion";
    constexpr int currentVersion = 2;
    const int version = GetPrivateProfileIntW(L"RemixCore", completionKey, 0, target.c_str());
    if (version >= currentVersion) return true;

    bool foundInput = false;
    std::vector<wchar_t> sections;
    if (legacyIniExists(target)) {
        if (!readProfileList(target, nullptr, sections)) return false;
        for (const wchar_t* section = sections.data(); *section; section += std::wcslen(section) + 1) {
            std::wstring canonical;
            if (_wcsnicmp(section, L"GTAVC_NoCull_MVL.", 17) == 0)
                canonical = std::wstring(L"NoCull.") + (section + 17);
            else if (_wcsicmp(section, L"PluginLogging.GTAVC_NoCull_MVL") == 0)
                canonical = L"PluginLogging.NoCull";
            else if (version < 1 && _wcsnicmp(section, L"Logging.", 8) == 0) {
                const wchar_t* suffix = section + 8;
                canonical = _wcsicmp(suffix, L"GTAVC_NoCull_MVL") == 0
                    ? std::wstring(L"PluginLogging.NoCull")
                    : std::wstring(L"PluginLogging.") + suffix;
            } else
                continue;
            foundInput = true;
            if (!migrateProfileSection(target, section, target, canonical.c_str())) return false;
        }
    }

    if (version < 1) {
        for (const auto& item : sources) {
            auto source = directory / item.name;
            if (!legacyIniExists(source)) source = gameRoot / item.name;
            if (!legacyIniExists(source)) continue;
            foundInput = true;
            if (!readProfileList(source, nullptr, sections)) return false;
            for (const wchar_t* section = sections.data(); *section; section += std::wcslen(section) + 1) {
                const std::wstring canonical =
                    (_wcsicmp(item.prefix, L"PluginLogging") == 0 && _wcsicmp(section, L"GTAVC_NoCull_MVL") == 0)
                        ? std::wstring(L"PluginLogging.NoCull")
                        : std::wstring(item.prefix) + L"." + section;
                if (!migrateProfileSection(source, section, target, canonical.c_str())) return false;
            }
        }
    }
    return !foundInput || !legacyIniExists(target) ||
        WritePrivateProfileStringW(L"RemixCore", completionKey, L"2", target.c_str());
}

} // namespace coreini
