#pragma once
#include <filesystem>
#include <vector>
#include <string>
#include <string_view>

namespace host_ini {
struct Value {
    bool present = false;
    std::string text;
};

// Numeric/text controls use ASCII identifiers and values. Existing bytes outside
// the edited token, including non-ASCII comments, are never transcoded.
bool read(const std::filesystem::path& file, std::string_view section, std::string_view key, Value& out);
struct Request {
    std::string_view section, key;
    Value value;
    bool readable = false;
};
// Opening a full panel page reads each physical file only once.
void readMany(const std::filesystem::path& file, Request* requests, size_t count);
bool write(const std::filesystem::path& file, std::string_view section, std::string_view key,
           const Value& expected, std::string_view newValue, bool livePreview = true);
struct StagedWrite { std::string section, key; Value expected; std::string value; };
// Restart-only multi-key policy updates are all-or-nothing drafts. Requires beginSession().
bool stageBatch(const std::filesystem::path& file, const std::vector<StagedWrite>& writes);
struct Key { std::filesystem::path file; std::string section, key; };
struct Result {
    bool ok = true;
    std::vector<Key> changed, conflicts;
    size_t pending = 0;
};
void beginSession();
size_t pendingCount();
Result saveSession();
Result revertSession(bool closing = false);
}
