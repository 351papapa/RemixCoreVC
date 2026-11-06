#include <iostream>
#include "particles/particle_effect_settings.h"

// Run in either a legacy installation fixture or its migrated copy. The test
// harness compares the complete parsed map, including duplicate last-wins keys.
int main() {
    wchar_t exe[32768] = {};
    if (!GetModuleFileNameW(nullptr,exe,32768)) return 1;
    const auto game = std::filesystem::path(exe).parent_path();
    const auto lights = game / L"VCRTXRemix" / L"RTXLights.ini";
    const auto config = coreini::resolve(lights,L"Lights");
    if (!config.unified || config.path.filename()!=L"RemixCore.ini" ||
        config.section!=L"RTXLights.Lights") return 2;
    const auto shared=coreini::resolve(game/L"PluginLogging.ini",L"Logging");
    if (!shared.unified || shared.path!=game/L"VCRTXRemix"/L"RemixCore.ini" ||
        shared.section!=L"Logging.Logging") return 3;
    const auto legacy=coreini::resolveExisting(
        game/L"VCRTXRemix"/L"RTXLights.ini",L"Lights");
    if (legacy.unified != std::filesystem::exists(config.path) ||
        legacy.path!=(legacy.unified ? config.path : lights)) return 5;
    const auto data=particlecfg::settings().values;
    if (data.empty()) return 4;
    for (const auto& item : data) std::cout << item.first << "=" << item.second << "\n";
}
