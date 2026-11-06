#include "HostIni.h"
#include "CoreIni.h"
#include "VegetationControl.h"
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace fs = std::filesystem;
static void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
static std::string bytes(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(stream), {});
}
static std::string effective(const fs::path& file, const char* key, const char* fallback) {
    char value[1024]{};
    coreini::readStringA("Settings", key, fallback, value, sizeof(value), file.string().c_str());
    return value;
}

int wmain(int argc, wchar_t** argv) {
    try {
        expect(argc == 2, "expected fresh fixture directory");
        const fs::path directory = argv[1];
        expect(fs::create_directory(directory), "fixture must be new");
        const auto file = directory / L"VegetationIPL.ini";
        const std::string original = "; keep this comment\r\n[Settings]\r\nEnabled=on\r\n[Limits]\r\nMaxInstances=0\r\n";
        { std::ofstream stream(file, std::ios::binary); stream << original; expect(bool(stream), "write fixture"); }
        expect(coreini::migrateAll(directory), "migrate vegetation fixture");
        const auto unified = directory / L"VCRTXRemix" / L"RemixCore.ini";
        expect(bytes(file) == original && fs::exists(unified), "legacy remains while unified is created");
        const auto fragments = vegetation_ipl::density::canonical(" PALM;tree\nBush, palm ");
        expect(fragments == "palm,tree,bush", "INI-safe fragments");
        host_ini::beginSession();
        expect(host_ini::write(file, "Settings", "Enabled", {true, "on"}, "off"), "preview disable");
        expect(host_ini::write(file, "Settings", "Density", {}, "0.25"), "preview density");
        expect(host_ini::write(file, "Settings", "DensityExemptModels", {}, fragments), "preview fragments");
        expect(bytes(file) == original && host_ini::pendingCount() == 3, "preview leaves disk intact");
        expect(effective(file, "Enabled", "on") == "off" && effective(file, "Density", "1") == "0.25", "runtime reads live preview");
        expect(vegetation_ipl::density::exempt("miami_BUSH_01", vegetation_ipl::density::tokens(effective(file, "DensityExemptModels", ""))), "runtime reads every fragment");
        auto result = host_ini::revertSession();
        expect(result.ok && result.changed.size() == 3 && !result.pending, "revert reports all controls");
        expect(bytes(file) == original && effective(file, "Enabled", "on") == "on" && effective(file, "Density", "1") == "1" && effective(file, "DensityExemptModels", "").empty(), "revert restores runtime defaults");
        expect(host_ini::write(file, "Settings", "Density", {}, "0.25") && host_ini::write(file, "Settings", "DensityExemptModels", {}, fragments), "stage saved density and fragments");
        result = host_ini::saveSession();
        if (!result.ok || result.changed.size() != 2 || result.pending)
            std::cerr << "save ok=" << result.ok << " changed=" << result.changed.size() << " pending=" << result.pending
                      << " conflicts=" << result.conflicts.size() << " win32=" << GetLastError() << '\n';
        expect(result.ok && result.changed.size() == 2 && !result.pending, "save both controls");
        expect(bytes(file) == original, "legacy source is never edited");
        wchar_t maxInstances[16]{};
        GetPrivateProfileStringW(L"VegetationIPL.Limits", L"MaxInstances", L"",
                                 maxInstances, static_cast<DWORD>(std::size(maxInstances)),
                                 unified.c_str());
        expect(effective(file, "DensityExemptModels", "") == fragments &&
               std::wstring(maxInstances) == L"0",
               "saved fragments and unrelated section use unified file");
        host_ini::revertSession(true);
        expect(effective(file, "Density", "1") == "0.25" && effective(file, "DensityExemptModels", "") == fragments, "saved settings survive closing preview");
        std::cout << "Vegetation settings preview, revert and persistence checks passed.\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
