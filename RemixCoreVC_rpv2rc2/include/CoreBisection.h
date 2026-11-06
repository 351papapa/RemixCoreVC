#pragma once
#include <windows.h>
#include <cstdio>
#include <cstdlib>

// Process-local diagnostic gates. An absent environment variable preserves normal play.
namespace corebench {
enum Feature : unsigned {
    City, NativeLights, Searchlight, Culling, Corona, WorldEffects, Vehicles,
    EngineParticles, PrecipitationBridge, WeatherBridge, SunMoon, SkyDome,
    SkyBrightness, Color, WetTags, WindowBridge, Water, Stadium, Roughness,
    Preload, Extra2DFX, Count
};
inline unsigned disabledMask() {
    static const unsigned mask = [] {
        char value[32]{};
        const DWORD size = GetEnvironmentVariableA("REMIXCORE_TEST_DISABLE", value, sizeof(value));
        if (!size || size >= sizeof(value)) return 0u;
        char* end = nullptr;
        const unsigned parsed = strtoul(value, &end, 0);
        if (!end || *end || (parsed >> Count)) return 0u;
        return parsed;
    }();
    return mask;
}
inline bool enabled(Feature feature) {
    return (disabledMask() & (1u << feature)) == 0;
}
inline void record() {
    char request[32]{};
    if (!GetEnvironmentVariableA("REMIXCORE_TEST_DISABLE", request, sizeof(request))) return;
    wchar_t path[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, path, MAX_PATH)) return;
    wchar_t* slash = wcsrchr(path, L'\\');
    if (!slash) return;
    slash[1] = 0;
    wcscat_s(path, L"logs\\RemixCoreBisection.log");
    FILE* file = nullptr;
    if (_wfopen_s(&file, path, L"a") || !file) return;
    fprintf(file, "pid=%lu disabledMask=0x%08X request=%s features=%u\n",
        GetCurrentProcessId(), disabledMask(), request, unsigned(Count));
    fclose(file);
}
}
