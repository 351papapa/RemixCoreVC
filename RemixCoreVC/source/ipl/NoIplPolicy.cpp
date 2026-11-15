#include "NoIplPolicy.h"
#include <algorithm>
#include <cstdint>

namespace noipl {
namespace {
bool utf8(std::string_view text) {
    for (size_t i = 0; i < text.size();) {
        const auto c = static_cast<unsigned char>(text[i++]);
        if (c < 0x80) { if (c < 32 || c == 127) return false; continue; }
        int n = c >= 0xC2 && c <= 0xDF ? 1 : c >= 0xE0 && c <= 0xEF ? 2 : c >= 0xF0 && c <= 0xF4 ? 3 : -1;
        if (n < 0 || i + n > text.size()) return false;
        uint32_t value = c & ((1u << (6 - n)) - 1);
        for (int j = 0; j < n; ++j) {
            const auto d = static_cast<unsigned char>(text[i++]);
            if ((d & 0xC0) != 0x80) return false;
            value = (value << 6) | (d & 0x3F);
        }
        if ((n == 1 && value < 0x80) || (n == 2 && value < 0x800) ||
            (n == 3 && value < 0x10000) || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) return false;
    }
    return true;
}
bool normalize(std::string_view raw, std::string& result, std::string& error, bool absolute) {
    if (raw.empty() || raw.size() > 32767 || !utf8(raw)) { error = "Empty, overlong or invalid UTF-8 path"; return false; }
    std::string text = foldAscii(raw);
    std::replace(text.begin(), text.end(), '\\', '/');
    std::string prefix;
    if (text.size() >= 3 && text[1] == ':' && text[2] == '/' && text[0] >= 'a' && text[0] <= 'z') {
        if (!absolute) { error = "Absolute path needs the game root"; return false; }
        prefix = text.substr(0, 3); text.erase(0, 3);
    } else if (text.front() == '/' || text.find(':') != text.npos) { error = "Unsupported rooted or drive-relative path"; return false; }
    std::vector<std::string> parts;
    for (size_t p = 0; p <= text.size();) {
        auto end = text.find('/', p); if (end == text.npos) end = text.size();
        auto part = text.substr(p, end - p);
        if (part == "..") {
            if (parts.empty()) { error = "Path escapes its root"; return false; }
            parts.pop_back();
        } else if (!part.empty() && part != ".") {
            if (part.find_first_of(":*?\"<>|") != part.npos || part.back() == '.' || part.back() == ' ') {
                error = "Ambiguous or unsupported Windows path component"; return false;
            }
            parts.push_back(std::move(part));
        }
        if (end == text.size()) break;
        p = end + 1;
    }
    if (parts.empty() && prefix.empty()) { error = "Path has no file component"; return false; }
    result = prefix;
    for (const auto& part : parts) { if (!result.empty() && result.back() != '/') result += '/'; result += part; }
    return true;
}
std::string basename(std::string_view key) {
    const auto p = key.find_last_of("/:");
    auto name = foldAscii(key.substr(p == key.npos ? 0 : p + 1));
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ".ipl") == 0) name.resize(name.size() - 4);
    return name;
}
int hex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
}
std::string foldAscii(std::string_view text) {
    std::string result(text);
    for (auto& c : result) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return result;
}
bool canonicalKey(std::string_view path, std::string_view gameRoot, std::string& key, std::string& error, std::string_view provider) {
    key.clear(); error.clear();
    if (provider.empty() || !std::all_of(provider.begin(), provider.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    })) { error = "Invalid provider namespace"; return false; }
    std::string relative;
    if (!normalize(path, relative, error, true)) return false;
    if (relative.size() >= 2 && relative[1] == ':') {
        std::string root;
        if (!normalize(gameRoot, root, error, true)) return false;
        if (root.back() != '/') root += '/';
        if (relative.compare(0, root.size(), root) != 0) { error = "Absolute path is outside the game root"; return false; }
        relative.erase(0, root.size());
    }
    if (relative.empty()) { error = "Path has no file component"; return false; }
    key = std::string(provider) + ':' + relative;
    return true;
}
bool Policy::allows(std::string_view key) const { return !valid || !enabled || allowed.find(std::string(key)) != allowed.end(); }
std::string encodeKey(std::string_view text) {
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string out;
    for (const auto ch : text) {
        const auto c = static_cast<unsigned char>(ch);
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '/' || c == ':' || c == '.' || c == '_' || c == '-') out += c;
        else { out += '%'; out += digits[c >> 4]; out += digits[c & 15]; }
    }
    return out;
}
bool decodeKey(std::string_view text, std::string& decoded, std::string& error) {
    decoded.clear(); error.clear();
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%') {
            if (i + 2 >= text.size() || hex(text[i + 1]) < 0 || hex(text[i + 2]) < 0) { error = "Malformed percent encoding"; return false; }
            decoded += char((hex(text[i + 1]) << 4) | hex(text[i + 2])); i += 2;
        } else decoded += text[i];
    }
    if (encodeKey(decoded) != text) { error = "Noncanonical encoded value"; return false; }
    return true;
}
bool validKey(std::string_view key, std::string& error) {
    auto split = key.find(':');
    if (split == key.npos) { error = "Missing provider namespace"; return false; }
    std::string normalized;
    if (!canonicalKey(key.substr(split + 1), {}, normalized, error, key.substr(0, split))) return false;
    if (normalized != key) { error = "Stored identity is not canonical"; return false; }
    return true;
}
Migration migrateLegacy(const std::vector<std::string>& tokens, const std::vector<std::string>& catalogKeys) {
    Migration result;
    for (const auto& raw : tokens) {
        const auto begin = raw.find_first_not_of(" \t");
        const auto end = raw.find_last_not_of(" \t");
        const auto token = begin == raw.npos ? std::string{} : raw.substr(begin, end - begin + 1);
        if (token.empty()) continue;
        std::set<std::string> matches;
        std::string full, error;
        if (token.find_first_of("/\\:") != token.npos) {
            const bool isKey = validKey(token, error);
            if (isKey) full = token;
            else canonicalKey(token, {}, full, error);
            if (!full.empty() && std::find(catalogKeys.begin(), catalogKeys.end(), full) != catalogKeys.end()) matches.insert(full);
        } else for (const auto& key : catalogKeys) if (basename(key) == basename(token)) matches.insert(key);
        if (matches.size() == 1) result.allowed.insert(*matches.begin());
        else {
            result.unresolved.push_back(raw);
            result.diagnostics.push_back(token + (matches.empty() ? ": no source matched" : ": ambiguous source name"));
            for (const auto& match : matches) result.diagnostics.push_back("  " + match);
        }
    }
    return result;
}
} // namespace noipl
