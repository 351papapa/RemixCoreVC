#include "NoIplCatalog.h"
#include "NoIplPolicy.h"
#include <algorithm>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
namespace noipl {
namespace {
std::mutex catalogMutex;
std::map<std::string, CatalogEntry> entries;
std::filesystem::path root;
bool seeded = false;
std::string utf8Path(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}
std::string clean(std::string text) {
    text.erase(text.find_first_of("#;") == text.npos ? text.size() : text.find_first_of("#;"));
    const auto start = text.find_first_not_of(" \t\r\n");
    if (start == text.npos) return {};
    text = text.substr(start, text.find_last_not_of(" \t\r\n") - start + 1);
    return text;
}
CatalogEntry& entryFor(const std::string& key) {
    auto& entry = entries[key];
    if (entry.key.empty()) {
        entry.key = key;
        const auto colon = key.find(':');
        entry.provider = key.substr(0, colon);
        entry.path = key.substr(colon + 1);
    }
    return entry;
}
void parseDeclared(CatalogEntry& entry) {
    const auto physical = root / std::filesystem::u8path(entry.path);
    std::ifstream stream(physical);
    entry.physicalPath = utf8Path(physical); // Disk candidate, never claimed as Mod Loader's winning file.
    if (!stream) { entry.error = "Declared disk candidate could not be opened; redirected file may differ"; return; }
    std::string line, section;
    bool sawSection = false, valid = true;
    while (std::getline(stream, line)) {
        line = clean(line); if (line.empty()) continue;
        if (section.empty()) {
            section = foldAscii(line); sawSection = true;
            if (section != "inst" && section != "zone" && section != "cull" && section != "occl" && section != "pick" && section != "path") valid = false;
        } else if (foldAscii(line) == "end") section.clear();
        else if (section == "inst") ++entry.instCount;
    }
    entry.parsed = sawSection && valid && section.empty() && !stream.bad();
    entry.metadataOnly = entry.parsed && entry.instCount == 0;
    if (!entry.parsed) entry.error = "Disk section classification is unknown or incomplete";
}
void seedDat(const std::filesystem::path& file) {
    std::ifstream stream(file);
    std::string line;
    unsigned lineNumber = 0;
    while (std::getline(stream, line)) {
        ++lineNumber; line = clean(line);
        std::istringstream fields(line);
        std::string directive, path;
        fields >> directive;
        if (foldAscii(directive) != "ipl") continue;
        std::getline(fields, path); path = clean(path);
        if (path.size() >= 2 && path.front() == '"' && path.back() == '"') path = path.substr(1, path.size() - 2);
        std::string key, error;
        if (!canonicalKey(path, utf8Path(root), key, error)) {
            auto& invalid = entryFor("invalid:" + encodeKey(path));
            invalid.path = path;
            invalid.error = "Unidentified DAT source: " + error;
            invalid.declarations.push_back(utf8Path(file.filename()) + ':' + std::to_string(lineNumber));
            continue;
        }
        auto& entry = entryFor(key);
        entry.declarations.push_back(utf8Path(file.filename()) + ':' + std::to_string(lineNumber));
    }
}
}
void seedCatalog(const std::filesystem::path& gameRoot) {
    std::lock_guard<std::mutex> lock(catalogMutex);
    if (seeded) return;
    root = gameRoot;
    seedDat(root / L"data" / L"default.dat");
    seedDat(root / L"data" / L"gta_vc.dat");
    for (auto& item : entries) if (item.second.provider == "native") parseDeclared(item.second);
    seeded = true;
}
void observeScene(const std::string& key, const std::string& originalPath) {
    std::lock_guard<std::mutex> lock(catalogMutex);
    auto& entry = entryFor(key);
    entry.observed = true;
    // Actual input is evidence; no inferred physical winning provider.
    if (entry.declarations.empty()) entry.declarations.push_back("LoadScene input: " + originalPath);
}
void recordSceneReturn(const std::string& key) {
    std::lock_guard<std::mutex> lock(catalogMutex);
    entryFor(key).returned = true;
}
void recordPlacement(const std::string& key, bool dummy, bool rejected) {
    std::lock_guard<std::mutex> lock(catalogMutex);
    auto& entry = entryFor(key);
    ++entry.observedInstances;
    if (rejected) ++entry.rejectedCount; else ++entry.allowedCount;
    if (dummy && rejected) ++entry.dummyRejectedCount;
    // A redirected metadata-only disk candidate must become selectable once
    // the real native parser has observed an instance.
    entry.metadataOnly = false;
}
std::vector<CatalogEntry> catalogSnapshot() {
    std::lock_guard<std::mutex> lock(catalogMutex);
    std::vector<CatalogEntry> result;
    for (const auto& item : entries) result.push_back(item.second);
    return result;
}
} // namespace noipl
