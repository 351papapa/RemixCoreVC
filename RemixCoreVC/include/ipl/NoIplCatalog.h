#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>
namespace noipl {
struct CatalogEntry {
    std::string key, path, physicalPath, provider = "native";
    std::vector<std::string> declarations;
    uint64_t instCount = 0, observedInstances = 0, allowedCount = 0, rejectedCount = 0, dummyRejectedCount = 0;
    bool parsed = false, metadataOnly = false, observed = false, returned = false;
    std::string error;
    bool controllable() const { return provider == "native" && !metadataOnly; }
};
void seedCatalog(const std::filesystem::path& gameRoot);
void observeScene(const std::string& key, const std::string& originalPath);
void recordSceneReturn(const std::string& key);
void recordPlacement(const std::string& key, bool dummy, bool rejected);
std::vector<CatalogEntry> catalogSnapshot();
} // namespace noipl
