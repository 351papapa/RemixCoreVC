#include "NoIplConfig.h"
#include "CoreIni.h"
#include "settings_panel/HostIni.h"
#include <charconv>
#include <cstdio>
#include <vector>

namespace noipl {
namespace {
constexpr unsigned maxEntries = 65536;
std::string numbered(const char* prefix, unsigned index) {
    char number[24]{}; std::snprintf(number, sizeof(number), "%s%04u", prefix, index); return number;
}
bool number(const host_ini::Value& value, unsigned& out) {
    if (!value.present || value.text.empty()) return false;
    auto parsed = std::from_chars(value.text.data(), value.text.data() + value.text.size(), out);
    return parsed.ec == std::errc() && parsed.ptr == value.text.data() + value.text.size() && out <= maxEntries;
}
bool read(const std::filesystem::path& file, const char* section, const std::string& key, host_ini::Value& out, bool diskOnly) {
    if (!diskOnly) return host_ini::read(file, section, key, out);
    const auto physical = coreini::resolve(file, std::wstring(section, section + std::strlen(section)));
    std::error_code ec;
    const bool exists = std::filesystem::exists(physical.path, ec);
    if (ec) return false;
    if (!exists) { out = {}; return true; }
    HANDLE handle = CreateFileW(physical.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    const bool readable = GetFileSizeEx(handle, &size) && size.QuadPart <= 16 * 1024 * 1024;
    CloseHandle(handle);
    if (!readable) return false;
    // Win32 reads the physical file directly, bypassing CoreIni's live reader.
    std::vector<wchar_t> buffer(131072);
    const std::wstring wideKey(key.begin(), key.end());
    DWORD count = GetPrivateProfileStringW(physical.section.c_str(), wideKey.c_str(), L"\1", buffer.data(), static_cast<DWORD>(buffer.size()), physical.path.c_str());
    if (count == buffer.size() - 1) return false;
    if (count == 1 && buffer[0] == 1) { out = {}; return true; }
    out = {true, {}};
    for (DWORD i = 0; i < count; ++i) {
        if (buffer[i] < 32 || buffer[i] >= 127) return false;
        out.text.push_back(static_cast<char>(buffer[i]));
    }
    return true;
}
}
Policy loadPolicy(const std::filesystem::path& file, bool diskOnly) {
    Policy result;
    result.baselineCaptured = true;
    auto fail = [&](const std::string& error) { result.valid = false; result.error = error; result.allowed.clear(); return result; };
    host_ini::Value version, enabled, count, unresolvedCount;
    if (!read(file, "Settings", "SchemaVersion", version, diskOnly) || !read(file, "Settings", "Enabled", enabled, diskOnly) ||
        !read(file, "AllowedIPL", "Count", count, diskOnly) || !read(file, "Unresolved", "Count", unresolvedCount, diskOnly)) return fail("Cannot read NoIPL configuration");
    auto remember = [&](const std::string& name, const host_ini::Value& token) { if (token.present) result.sourceValues[name] = token.text; };
    remember("Settings/SchemaVersion", version); remember("Settings/Enabled", enabled);
    remember("AllowedIPL/Count", count); remember("Unresolved/Count", unresolvedCount);
    result.configured = version.present || enabled.present || count.present || unresolvedCount.present;
    if (!result.configured) return result;
    if (!version.present || version.text != "1") return fail("Missing or unsupported NoIPL schema version");
    const auto switchText = foldAscii(enabled.text);
    if (!enabled.present || (switchText != "1" && switchText != "0" && switchText != "on" && switchText != "off" && switchText != "true" && switchText != "false")) return fail("Invalid NoIPL Enabled value");
    result.enabled = switchText == "1" || switchText == "on" || switchText == "true";
    unsigned n = 0, unresolved = 0;
    if (!number(count, n) || (unresolvedCount.present && !number(unresolvedCount, unresolved))) return fail("Invalid NoIPL Count (maximum 65536)");
    for (unsigned i = 0; i < n + unresolved; ++i) {
        const bool isAllowed = i < n;
        const auto section = isAllowed ? "AllowedIPL" : "Unresolved";
        const auto key = numbered(isAllowed ? "File" : "Token", isAllowed ? i : i - n);
        host_ini::Value value;
        if (!read(file, section, key, value, diskOnly) || !value.present) return fail("Missing or unreadable " + key);
        remember(std::string(section) + '/' + key, value);
        std::string decoded, error;
        if (!decodeKey(value.text, decoded, error)) return fail(key + ": " + error);
        if (isAllowed) {
            if (!validKey(decoded, error)) return fail(key + ": " + error);
            if (!result.allowed.insert(decoded).second) return fail("Duplicate NoIPL identity: " + decoded);
        } else result.unresolved.push_back(std::move(decoded));
    }
    return result;
}
bool stagePolicy(const std::filesystem::path& file, const Policy& value, std::string& error) {
    error.clear();
    if (!value.valid || value.allowed.size() > maxEntries || value.unresolved.size() > maxEntries) { error = "Invalid policy or too many entries"; return false; }
    std::vector<host_ini::StagedWrite> writes;
    auto add = [&](const char* section, const std::string& key, const std::string& text) {
        writes.push_back({section, key, {}, text});
    };
    add("Settings", "SchemaVersion", "1"); add("Settings", "Enabled", value.enabled ? "1" : "0");
    add("AllowedIPL", "Count", std::to_string(value.allowed.size()));
    unsigned i = 0;
    for (const auto& key : value.allowed) {
        if (!validKey(key, error)) return false;
        add("AllowedIPL", numbered("File", i++), encodeKey(key));
    }
    add("Unresolved", "Count", std::to_string(value.unresolved.size()));
    i = 0;
    for (const auto& token : value.unresolved) add("Unresolved", numbered("Token", i++), encodeKey(token));
    std::vector<host_ini::Request> requests;
    for (const auto& w : writes) requests.push_back({w.section, w.key, {}, false});
    host_ini::readMany(file, requests.data(), requests.size());
    for (size_t j = 0; j < writes.size(); ++j) {
        if (!requests[j].readable) { error = "Cannot read policy baseline"; return false; }
        const auto identity = writes[j].section + '/' + writes[j].key;
        const auto original = value.sourceValues.find(identity);
        // Existing active tokens retain the baseline the UI actually showed.
        // Newly used numbered slots may contain ignored bytes beyond old Count.
        if (value.baselineCaptured && original != value.sourceValues.end()) writes[j].expected = {true, original->second};
        else if (value.baselineCaptured && (writes[j].key == "Count" || writes[j].section == "Settings")) writes[j].expected = {};
        else writes[j].expected = std::move(requests[j].value);
    }
    if (!host_ini::stageBatch(file, writes)) { error = "Policy changed externally or could not be staged; no part of this edit was staged"; return false; }
    return true;
}
} // namespace noipl
