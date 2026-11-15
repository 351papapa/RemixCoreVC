#include "NoIplPolicy.h"
#include "NoIplConfig.h"
#include "NoIplCatalog.h"
#include "settings_panel/HostIni.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
unsigned checks = 0;
void check(bool value, const char* message) { ++checks; if (!value) throw std::runtime_error(message); }
std::string key(const std::string& path, const std::string& root = {}) {
    std::string out, error;
    check(noipl::canonicalKey(path, root, out, error), path.c_str()); return out;
}
void write(const std::filesystem::path& path, const std::string& bytes) { std::ofstream out(path, std::ios::binary); out << bytes; out.close(); check(bool(out), "write fixture"); }
std::string bytes(const std::filesystem::path& path) { std::ifstream in(path, std::ios::binary); return {std::istreambuf_iterator<char>(in), {}}; }
}
int main(int argc, char** argv) {
    try {
        check(argc == 2, "Pass a dedicated writable fixture directory");
        const auto root = std::filesystem::path(argv[1]);
        std::filesystem::create_directories(root / "VCRTXRemix");
        std::filesystem::create_directories(root / "data" / "maps");
        const auto logical = root / "VCRTXRemix" / "NoIPL.ini";
        const auto physical = root / "VCRTXRemix" / "RemixCore.ini";
        auto haiti = key("DATA\\MAPS\\haiti\\haiti.IPL");
        check(haiti == key("data//maps/./haiti/haiti.ipl"), "canonical separators/case/dot");
        check(haiti == key("J:/Game/DATA/MAPS/haiti/haiti.ipl", "j:/game"), "absolute contained root");
        std::string out, error;
        check(!noipl::canonicalKey("J:/Games/a.ipl", "J:/Game", out, error), "root boundary");
        check(!noipl::canonicalKey("../../escape.ipl", {}, out, error), "root traversal");
        check(!noipl::canonicalKey("data/a.ipl.", {}, out, error), "Windows trailing-dot alias");
        check(!noipl::canonicalKey(std::string("data/\xC0\xAF.ipl"), {}, out, error), "invalid UTF8 rejected");
        auto unicode = key("data/地图/a%#;.ipl");
        check(noipl::decodeKey(noipl::encodeKey(unicode), out, error) && out == unicode, "UTF8 and delimiter roundtrip");
        check(!noipl::decodeKey("native:data/%GG", out, error), "bad escape rejected");
        check(!noipl::validKey("native:DATA/map.ipl", error), "stored identity requires canonical form");
        noipl::Policy policy;
        policy.enabled = true; policy.allowed.insert(haiti);
        check(policy.allows(haiti) && !policy.allows(key("data/maps/haitin/haitin.ipl")), "haiti independent");
        policy.allowed.insert(key("data/maps/nbeach/nbeach.ipl"));
        check(!policy.allows(key("data/maps/nbeachbt/nbeachbt.ipl")) && !policy.allows(key("data/maps/nbeachw/nbeachw.ipl")), "nbeach independent");
        check(!policy.allows(key("data/new.ipl")), "new native files denied");
        policy.enabled = false; check(policy.allows(key("data/new.ipl")), "OFF preserves native behavior");
        policy.enabled = true; policy.allowed.clear(); check(!policy.allows(haiti), "ON empty denies");
        auto migration = noipl::migrateLegacy({"haiti", "nbeach.ipl", "ND_Leftovers_B6", "shared"},
            {haiti, key("data/maps/haitin/haitin.ipl"), key("data/maps/nbeach/nbeach.ipl"), key("data/a/shared.ipl"), key("data/b/shared.ipl")});
        check(migration.allowed.size() == 2 && migration.unresolved.size() == 2, "unique migration and ambiguity");
        write(physical, "; keep comments\n[Other.Module]\nValue=unchanged\n");
        auto fresh = noipl::loadPolicy(logical);
        check(fresh.valid && !fresh.configured && !fresh.enabled, "fresh install default OFF");
        host_ini::beginSession();
        policy = {}; policy.enabled = true; policy.allowed = migration.allowed; policy.allowed.insert(unicode); policy.unresolved = migration.unresolved;
        for (int i = 0; i < 160; ++i) policy.allowed.insert(key("data/large/file" + std::to_string(i) + ".ipl"));
        check(noipl::stagePolicy(logical, policy, error), "stage complete policy");
        check(bytes(physical).find("NoIPL") == std::string::npos, "draft leaves disk untouched");
        const auto staged = noipl::loadPolicy(logical, false);
        check(staged.valid && staged.allowed == policy.allowed && staged.unresolved == policy.unresolved, "draft roundtrip over old capacity");
        check(!noipl::loadPolicy(logical).enabled, "saved disk policy reader bypasses the live draft");
        auto commit = host_ini::saveSession(); for (const auto& conflict : commit.conflicts) std::cerr << "Conflict " << conflict.section << "/" << conflict.key << "\n";
        check(commit.ok, "commit policy");
        auto stored = noipl::loadPolicy(logical);
        check(stored.valid && stored.allowed == policy.allowed && stored.unresolved == policy.unresolved, "disk roundtrip");
        check(bytes(physical).find("Value=unchanged") != std::string::npos && bytes(physical).find("; keep comments") != std::string::npos, "preserve unrelated bytes");
        stored.allowed = {haiti}; check(noipl::stagePolicy(logical, stored, error) && host_ini::saveSession().ok, "shrink allowlist");
        check(noipl::loadPolicy(logical).allowed.size() == 1, "Count ignores stale slots");
        auto baseline = noipl::loadPolicy(logical, false);
        auto changed = bytes(physical); const auto enabledPos = changed.find("Enabled=1");
        check(enabledPos != changed.npos, "find Enabled fixture"); changed.replace(enabledPos, 9, "Enabled=0"); write(physical, changed);
        const auto pending = host_ini::pendingCount(); baseline.allowed.clear();
        check(!noipl::stagePolicy(logical, baseline, error) && host_ini::pendingCount() == pending, "external change rejects whole draft transaction");
        baseline = noipl::loadPolicy(logical, false); baseline.allowed.clear();
        check(noipl::stagePolicy(logical, baseline, error), "stage refreshed policy");
        check(host_ini::revertSession().ok && noipl::loadPolicy(logical, false).allowed.size() == 1, "revert restores saved list");
        write(physical, "[NoIPL.Settings]\nSchemaVersion=2\nEnabled=1\n[NoIPL.AllowedIPL]\nCount=0\n");
        check(!noipl::loadPolicy(logical).valid, "unsupported schema fails open with explicit error");
        write(physical, "[NoIPL.Settings]\nSchemaVersion=1\nEnabled=1\n[NoIPL.AllowedIPL]\nCount=2\nFile0000=native:data/a.ipl\n");
        check(!noipl::loadPolicy(logical).valid, "truncated numbered policy rejected");
        write(root / "data" / "default.dat", "IDE data/generic.ide\n");
        write(root / "data" / "gta_vc.dat", "IPL data/map.zon\nIPL data/maps/empty.ipl\nIPL data/maps/inst.ipl\nIPL data/maps/missing.ipl\n");
        write(root / "data" / "map.zon", "zone\nTEST, 0, 1, 2, 3\nend\n");
        write(root / "data" / "maps" / "empty.ipl", "inst\nend\n");
        write(root / "data" / "maps" / "inst.ipl", "inst\n123, object, 0, 1, 2, 3\nend\n");
        noipl::seedCatalog(root);
        auto catalog = noipl::catalogSnapshot();
        check(catalog.size() == 4, "catalog preserves metadata, empty and missing sources");
        unsigned controlled = 0; for (const auto& e : catalog) if (e.controllable()) ++controlled;
        check(controlled == 2, "only metadata is noncontrollable; unknown is selectable");
        noipl::recordPlacement(key("data/map.zon"), true, true);
        catalog = noipl::catalogSnapshot();
        for (const auto& e : catalog) if (e.key == key("data/map.zon")) check(e.controllable() && e.dummyRejectedCount == 1, "actual inst overrides metadata disk inference");
        std::cout << "PASS " << checks << " checks\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << "FAIL after " << checks << ": " << e.what() << '\n'; return 1; }
}
