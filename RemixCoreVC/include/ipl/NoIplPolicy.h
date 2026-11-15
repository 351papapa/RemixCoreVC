#pragma once
#include <set>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace noipl {
struct Policy {
    bool enabled = false;
    bool configured = false;
    bool valid = true;
    std::set<std::string> allowed;
    std::vector<std::string> unresolved;
    std::string error;
    // Captured config tokens for optimistic multi-key editing; never matching identities.
    bool baselineCaptured = false;
    std::map<std::string, std::string> sourceValues;
    bool allows(std::string_view key) const;
};
// UTF-8 paths; ASCII case fold only. Absolute paths require a verified game root.
bool canonicalKey(std::string_view path, std::string_view gameRoot, std::string& key,
                  std::string& error, std::string_view provider = "native");
std::string encodeKey(std::string_view text);
bool decodeKey(std::string_view text, std::string& decoded, std::string& error);
bool validKey(std::string_view key, std::string& error);
struct Migration {
    std::set<std::string> allowed;
    std::vector<std::string> unresolved;
    std::vector<std::string> diagnostics;
};
Migration migrateLegacy(const std::vector<std::string>& tokens, const std::vector<std::string>& catalogKeys);
std::string foldAscii(std::string_view text);
} // namespace noipl
