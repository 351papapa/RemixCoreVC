#include <iostream>
#include <cassert>
#include "core/CoreIniMigration.h"
#include "particles/particle_effect_settings.h"

namespace {
void writeValue(const std::filesystem::path& path, const wchar_t* section, const wchar_t* key, const wchar_t* value) {
    assert(WritePrivateProfileStringW(section, key, value, path.c_str()));
}

std::wstring readValue(const std::filesystem::path& path, const wchar_t* section, const wchar_t* key) {
    wchar_t buffer[128]{};
    GetPrivateProfileStringW(section, key, L"(missing)", buffer, 128, path.c_str());
    return buffer;
}

void testMigration(const std::filesystem::path& root) {
    const auto folder = root / L"VCRTXRemix";
    const auto master = folder / L"RemixCore.ini";
    assert(!std::filesystem::exists(root));
    assert(coreini::migrateLegacyConfiguration(root));
    assert(!std::filesystem::exists(root));
    std::filesystem::create_directories(folder);

    const auto nocull = root / L"GTAVC_NoCull_MVL.ini";
    const auto lights = folder / L"RTXLights.ini";
    const auto vehicleLights = root / L"VehLights.ini";
    writeValue(master, L"GTAVC_NoCull_MVL.Culling", L"RearRadius", L"123");
    writeValue(master, L"PluginLogging.WaterLab", L"EnableLog", L"");
    writeValue(master, L"NoCull.Culling", L"RearRadius", L"111");
    writeValue(master, L"NoCull.Culling", L"SkylineLodRadius", L"222");
    writeValue(master, L"Logging.WaterLab", L"EnableLog", L"1");
    writeValue(master, L"Logging.DffCapture", L"EnableLog", L"0");
    writeValue(nocull, L"Culling", L"SkylineLodRadius", L"333");
    writeValue(nocull, L"Culling", L"BuildingRayBudget", L"16");
    writeValue(root / L"RTXLights.ini", L"Lights", L"Color", L"root");
    writeValue(lights, L"Lights", L"Color", L"preferred");
    writeValue(vehicleLights, L"NativeLights", L"MaxPointsPerFrame", L"9");

    assert(coreini::migrateLegacyConfiguration(root));
    assert(readValue(master, L"GTAVC_NoCull_MVL.Culling", L"RearRadius") == L"123");
    assert(readValue(master, L"GTAVC_NoCull_MVL.Culling", L"SkylineLodRadius") == L"222");
    assert(readValue(master, L"GTAVC_NoCull_MVL.Culling", L"BuildingRayBudget") == L"16");
    assert(readValue(master, L"PluginLogging.WaterLab", L"EnableLog").empty());
    assert(readValue(master, L"PluginLogging.DffCapture", L"EnableLog") == L"0");
    assert(readValue(master, L"RTXLights.Lights", L"Color") == L"preferred");
    assert(coreini::readIntW(L"NativeLights", L"MaxPointsPerFrame", 0, vehicleLights.c_str()) == 9);
    assert(readValue(nocull, L"Culling", L"SkylineLodRadius") == L"333");
    assert(readValue(master, L"RemixCore", L"LegacyMigrationVersion") == L"1");

    writeValue(nocull, L"Culling", L"NewLegacyKey", L"1");
    writeValue(master, L"Logging.NewAlias", L"EnableLog", L"1");
    assert(coreini::migrateLegacyConfiguration(root));
    assert(readValue(master, L"GTAVC_NoCull_MVL.Culling", L"NewLegacyKey") == L"(missing)");
    assert(readValue(master, L"PluginLogging.NewAlias", L"EnableLog") == L"(missing)");

    const auto fresh = root / L"StandaloneUpgrade";
    std::filesystem::create_directory(fresh);
    const auto legacy = fresh / L"WaterLab.ini";
    assert(coreini::ensureUnicodeProfile(legacy));
    writeValue(legacy, L"Profiles", L"DisplayName", L"\x6c34\x9762");
    assert(coreini::migrateLegacyConfiguration(fresh));
    assert(readValue(fresh / L"VCRTXRemix" / L"RemixCore.ini", L"WaterLab.Profiles", L"DisplayName") == L"\x6c34\x9762");
}
}

// Run in either a legacy installation fixture or its migrated copy. The test
// harness compares the complete parsed map, including duplicate last-wins keys.
int wmain(int argc, wchar_t** argv) {
    if (argc == 2) {
        testMigration(std::filesystem::absolute(argv[1]));
        std::cout << "Legacy Core INI migration fixtures passed.\n";
        return 0;
    }
    wchar_t exe[32768] = {};
    if (!GetModuleFileNameW(nullptr,exe,32768)) return 1;
    const auto game = std::filesystem::path(exe).parent_path();
    const auto lights = game / L"VCRTXRemix" / L"RTXLights.ini";
    const auto config = coreini::resolve(lights,L"Lights");
    if (!config.unified || config.path != game/L"VCRTXRemix"/L"RemixCore.ini" ||
        config.section != L"RTXLights.Lights") return 2;
    const auto shared=coreini::resolve(game/L"PluginLogging.ini",L"Logging");
    if (!shared.unified || shared.path != config.path || shared.section != L"PluginLogging.Logging") return 3;
    const auto data=particlecfg::settings().values;
    if (data.empty()) return 4;
    for (const auto& item : data) std::cout << item.first << "=" << item.second << "\n";
}
