#include "GameRootPath.h"
#include "Utils.h"
#include <cstdio>
#include <cstring>
#include <cmath>
#include <psapi.h>

#pragma comment(lib, "psapi.lib")

#define MY_MH_OK                    0
#define MY_MH_ERROR_ALREADY_INITIALIZED 1

// ============================================================
// Global State Definitions
// ============================================================
MH_Initialize_t   pMH_Initialize = nullptr;
MH_CreateHook_t   pMH_CreateHook = nullptr;
MH_EnableHook_t   pMH_EnableHook = nullptr;
MH_DisableHook_t  pMH_DisableHook = nullptr;
MH_Uninitialize_t pMH_Uninitialize = nullptr;
bool g_minHookLoaded = false;

std::vector<DatLight> g_additionalCoronas;
bool g_datLoaded = false;

std::vector<DiskPreset> g_diskPresets;
bool g_diskDumpHits = false;

std::vector<RectPreset> g_rectPresets;
bool g_rectDumpHits = false;
float g_rectMatchRadius = 3.0f;
int g_rectEmulationMode = 0;

std::vector<AdditionalCoronaEntry> g_additionalCoronaDB;
std::unordered_map<uint64_t, std::vector<int>> g_coronaSpatialGrid;
bool g_coronaGridBuilt = false;

uintptr_t g_2dfxModuleBase = 0, g_2dfxModuleEnd = 0;
bool g_2dfxModuleFound = false, g_2dfxModuleSearched = false;
bool  g_pending2DFX = false;
float g_pendingX = 0, g_pendingY = 0, g_pendingZ = 0;
bool  g_have2DFXWorldPos = false;
float g_2dfxWorldX = 0, g_2dfxWorldY = 0, g_2dfxWorldZ = 0;

std::vector<CollectedPointLight> g_collectedLights;
std::vector<CollectedCorona>     g_collectedCoronas;
std::vector<Collected2DFXCorona> g_collected2DFX;

// ============================================================
// MinHook
// ============================================================
bool LoadMinHook() {
    HMODULE hMH = GetModuleHandleA("MinHook.x86.dll");
    if (!hMH) hMH = LoadLibraryA("MinHook.x86.dll");
    if (!hMH) return false;
    pMH_Initialize = (MH_Initialize_t)GetProcAddress(hMH, "MH_Initialize");
    pMH_CreateHook = (MH_CreateHook_t)GetProcAddress(hMH, "MH_CreateHook");
    pMH_EnableHook = (MH_EnableHook_t)GetProcAddress(hMH, "MH_EnableHook");
    pMH_DisableHook = (MH_DisableHook_t)GetProcAddress(hMH, "MH_DisableHook");
    pMH_Uninitialize = (MH_Uninitialize_t)GetProcAddress(hMH, "MH_Uninitialize");
    if (!pMH_Initialize || !pMH_CreateHook || !pMH_EnableHook) return false;
    int result = pMH_Initialize();
    if (result != MY_MH_OK && result != MY_MH_ERROR_ALREADY_INITIALIZED) return false;
    g_minHookLoaded = true;
    return true;
}

bool CreateAndEnableHook(void* target, void* detour, void** original, const char* name) {
    if (!g_minHookLoaded) return false;
    if (pMH_CreateHook(target, detour, original) != MY_MH_OK) return false;
    if (pMH_EnableHook(target) != MY_MH_OK) return false;
    char buf[256];
    sprintf(buf, "[RemixLights] Hook OK: %s @ 0x%08X", name, (unsigned)(uintptr_t)target);
    OutputDebugStringA(buf);
    return true;
}

// ============================================================
// Hash
// ============================================================
uint64_t HashAddLight(int i, float x, float y, float z) {
    uint64_t h = 0x100000000ULL;
    h ^= (uint64_t)(uint32_t)(int32_t)(x * 10.f) * 73856093ULL;
    h ^= (uint64_t)(uint32_t)(int32_t)(y * 10.f) * 19349663ULL;
    h ^= (uint64_t)(uint32_t)(int32_t)(z * 10.f) * 83492791ULL;
    return h ? h : 1;
}

uint64_t HashCorona(unsigned int id) {
    return (0x200000000ULL ^ (uint64_t)id * 2654435761ULL) | 1;
}

// Different salt from HashCorona so sphere and disk cache entries for the same
// corona id never share the same hash slot in g_lightCache.
uint64_t HashCoronaDisk(unsigned int id) {
    return (0x400000000ULL ^ (uint64_t)id * 2654435761ULL) | 1;
}

uint64_t Hash2DFX(uint32_t id) {
    uint64_t h = 0x300000000ULL ^ (uint64_t)id * 2246822519ULL;
    h ^= ((uint64_t)id >> 16) * 73856093ULL;
    return h ? h : 3;
}

// City lights: entity pointer + def index. Separate salt namespace from the
// corona/2DFX hashes so a sphere and disk never share a cache slot.
uint64_t HashCityLight(uintptr_t ent, int idx) {
    uint64_t h = 0x500000000ULL ^ ((uint64_t)ent + (uint64_t)(uint32_t)idx * 0x9E3779B97F4A7C15ULL);
    return h ? h : 5;
}

uint64_t HashCityCorona(int idx) {
    uint64_t h = 0x600000000ULL ^ (uint64_t)(uint32_t)idx * 2246822519ULL;
    return h ? h : 6;
}

// Heli searchlight disk: heli entity pointer salt. Separate namespace from
// the city-light hashes so a disk light never shares a cache slot.
uint64_t HashSearchlight(uintptr_t ent) {
    uint64_t h = 0x700000000ULL ^ (uint64_t)ent * 0x9E3779B97F4A7C15ULL;
    return h ? h : 7;
}

// ============================================================
// Find ASI module (shared logic for DAT path + module range)
// ============================================================
static HMODULE FindLodLightsModule() {
    const char* names[] = {
        "VCLodLights.asi", "VCLodLights.dll", "VCLodLights.a1",
        "IIIVCSALodLights.asi", "2dfx.asi", nullptr
    };
    HMODULE hMod = nullptr;
    for (int i = 0; names[i]; i++) {
        hMod = GetModuleHandleA(names[i]);
        if (hMod) return hMod;
    }

    HMODULE mods[512]; DWORD cbNeeded;
    if (EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &cbNeeded)) {
        int n = cbNeeded / sizeof(HMODULE);
        for (int i = 0; i < n; i++) {
            char path[MAX_PATH];
            if (!GetModuleFileNameA(mods[i], path, MAX_PATH)) continue;
            char lower[MAX_PATH];
            strncpy(lower, path, MAX_PATH); lower[MAX_PATH - 1] = 0;
            _strlwr_s(lower);
            if (strstr(lower, "lodlights") || strstr(lower, "2dfx")) {
                char* ext = strrchr(lower, '.');
                if (ext && (!_stricmp(ext, ".asi") || !_stricmp(ext, ".dll") || !_stricmp(ext, ".a1")))
                    return mods[i];
            }
        }
    }
    return nullptr;
}

// ============================================================
// DAT file path + loading
// ============================================================
std::string FindDatPath() {
    HMODULE hMod = FindLodLightsModule();
    if (!hMod) return "";
    char asiPath[MAX_PATH];
    if (!GetModuleFileNameA(hMod, asiPath, MAX_PATH)) return "";
    std::string datPath(asiPath);
    size_t dotPos = datPath.rfind('.');
    if (dotPos != std::string::npos)
        datPath = datPath.substr(0, dotPos) + ".dat";
    else
        datPath += ".dat";
    return datPath;
}

void LoadDatFile() {
    if (g_datLoaded) return;
    g_datLoaded = true;

    std::string datPath = FindDatPath();
    FILE* f = nullptr;
    if (!datPath.empty()) {
        f = fopen(datPath.c_str(), "r");
        if (f) {
            char buf[512];
            sprintf(buf, "[RemixLights] Loaded dat: %s", datPath.c_str());
            OutputDebugStringA(buf);
        }
    }
    if (!f) {
        const char* fallbacks[] = {
            "VCRTXRemix\\RemixLodLights.dat", "RemixLodLights.dat",
            "data\\RemixLodLights.dat", "scripts\\RemixLodLights.dat", nullptr
        };
        for (int i = 0; fallbacks[i] && !f; i++) {
            const std::string resolved = gameroot::resolveA(fallbacks[i]);
            f = fopen(resolved.c_str(), "r");
            if (f) {
                char buf[384];
                _snprintf_s(buf, sizeof(buf), _TRUNCATE, "[RemixLights] Loaded dat (fallback): %s", resolved.c_str());
                OutputDebugStringA(buf);
            }
        }
    }
    if (!f) {
        OutputDebugStringA("[RemixLights] WARNING: RemixLodLights.dat not found!");
        return;
    }

    char line[512];
    bool isAdditional = false;
    int totalAdditional = 0;

    while (fgets(line, sizeof(line), f)) {
        char* nl = strchr(line, '\n'); if (nl) *nl = 0;
        nl = strchr(line, '\r'); if (nl) *nl = 0;
        if (line[0] == 0 || line[0] == '#') continue;

        if (line[0] == '%') {
            char* name = line + 1;
            while (*name == ' ' || *name == '\t') name++;
            char* end = name + strlen(name) - 1;
            while (end > name && (*end == ' ' || *end == '\t')) { *end = 0; end--; }
            isAdditional = (_stricmp(name, "additional_coronas") == 0);
            continue;
        }

        if (!isAdditional) continue;

        unsigned int nR, nG, nB, nA;
        float fOffX, fOffY, fOffZ, fCustomSize = 1.0f, fDrawDist = 0.0f;
        int nCoronaShowMode = 0, nNoDistance = 0, nDrawSearchlight = 0;

        int parsed = sscanf(line, "%3d %3d %3d %3d %f %f %f %f %f %2d %1d %1d",
            &nR, &nG, &nB, &nA, &fOffX, &fOffY, &fOffZ, &fCustomSize,
            &fDrawDist, &nCoronaShowMode, &nNoDistance, &nDrawSearchlight);
        if (parsed != 12) {
            // 11-column layout used by released VCLodLights .dat (no DrawDistance).
            fDrawDist = 0.0f;
            nCoronaShowMode = 0; nNoDistance = 0; nDrawSearchlight = 0;
            parsed = sscanf(line, "%3d %3d %3d %3d %f %f %f %f %2d %1d %1d",
                &nR, &nG, &nB, &nA, &fOffX, &fOffY, &fOffZ, &fCustomSize,
                &nCoronaShowMode, &nNoDistance, &nDrawSearchlight);
        }
        if (parsed < 8) continue;

        DatLight dl;
        dl.offX = fOffX; dl.offY = fOffY; dl.offZ = fOffZ;
        dl.customSize = fCustomSize;
        dl.r = (unsigned char)nR; dl.g = (unsigned char)nG;
        dl.b = (unsigned char)nB; dl.a = (unsigned char)nA;
        dl.coronaShowMode = nCoronaShowMode;
        dl.noDistance = nNoDistance;
        dl.drawSearchlight = nDrawSearchlight;

        g_additionalCoronas.push_back(dl);
        totalAdditional++;
    }
    fclose(f);

    char buf[256];
    sprintf(buf, "[RemixLights] Dat: %d additional_coronas loaded", totalAdditional);
    OutputDebugStringA(buf);
}

// ============================================================
// 2DFX Module Range Detection
// ============================================================
void Find2DFXModuleRange() {
    if (g_2dfxModuleSearched) return;
    g_2dfxModuleSearched = true;

    HMODULE hMod = FindLodLightsModule();
    if (!hMod) return;

    MODULEINFO mi;
    if (GetModuleInformation(GetCurrentProcess(), hMod, &mi, sizeof(mi))) {
        g_2dfxModuleBase = (uintptr_t)mi.lpBaseOfDll;
        g_2dfxModuleEnd = g_2dfxModuleBase + mi.SizeOfImage;
        g_2dfxModuleFound = true;
        char buf[256];
        sprintf(buf, "[RemixLights] 2DFX module: 0x%08X-0x%08X",
            (unsigned)g_2dfxModuleBase, (unsigned)g_2dfxModuleEnd);
        OutputDebugStringA(buf);
    }
}

// ============================================================
// Additional Corona Spatial Index
// ============================================================
static const float CORONA_GRID_CELL = 10.0f;
static const float CORONA_LOOKUP_RADIUS_SQ = 5.0f * 5.0f;

static uint64_t CoronaGridKey(int gx, int gy) {
    return ((uint64_t)(uint32_t)gx << 32) | (uint32_t)gy;
}

void BuildAdditionalCoronaDB() {
    g_additionalCoronaDB.clear();
    g_coronaSpatialGrid.clear();

    for (auto& dl : g_additionalCoronas) {
        AdditionalCoronaEntry entry;
        entry.x = dl.offX;
        entry.y = dl.offY;
        entry.z = dl.offZ;
        entry.customSize = dl.customSize;

        int idx = (int)g_additionalCoronaDB.size();
        g_additionalCoronaDB.push_back(entry);

        int gx = (int)floorf(entry.x / CORONA_GRID_CELL);
        int gy = (int)floorf(entry.y / CORONA_GRID_CELL);
        g_coronaSpatialGrid[CoronaGridKey(gx, gy)].push_back(idx);
    }
    g_coronaGridBuilt = true;

    char buf[128];
    sprintf(buf, "[RemixLights] Additional corona DB built: %d entries",
        (int)g_additionalCoronaDB.size());
    OutputDebugStringA(buf);
}

float LookupAdditionalCoronaSize(float wx, float wy, float wz) {
    if (!g_coronaGridBuilt || g_additionalCoronaDB.empty()) return 0.0f;

    float bestDistSq = CORONA_LOOKUP_RADIUS_SQ;
    float bestSize = 0.0f;

    int gx = (int)floorf(wx / CORONA_GRID_CELL);
    int gy = (int)floorf(wy / CORONA_GRID_CELL);

    for (int dx = -1; dx <= 1; dx++) {
        for (int dy = -1; dy <= 1; dy++) {
            auto it = g_coronaSpatialGrid.find(CoronaGridKey(gx + dx, gy + dy));
            if (it == g_coronaSpatialGrid.end()) continue;
            for (int idx : it->second) {
                auto& e = g_additionalCoronaDB[idx];
                float ddx = wx - e.x, ddy = wy - e.y, ddz = wz - e.z;
                float dsq = ddx * ddx + ddy * ddy + ddz * ddz;
                if (dsq < bestDistSq) {
                    bestDistSq = dsq;
                    bestSize = e.customSize;
                }
            }
        }
    }
    return bestSize;
}

// ============================================================
// Dedup Helpers
// ============================================================
bool NearAL(float x, float y, float z) {
    for (auto& l : g_collectedLights) {
        float d = x - l.x, e = y - l.y, f = z - l.z;
        if (d * d + e * e + f * f < 0.04f) return true;
    }
    return false;
}

bool NearNativeCorona(float x, float y, float z) {
    for (auto& cc : g_collectedCoronas) {
        float d = x - cc.x, e = y - cc.y, f = z - cc.z;
        if (d * d + e * e + f * f < 9.0f) return true;
    }
    return false;
}

// Like NearNativeCorona but ignores coronas with radius <= 0.01 (placeholder
// coronas that carry no visual contribution).  Used in the pointlight loop so
// that a zero-radius placeholder corona does not suppress the pointlight.
bool NearValidNativeCorona(float x, float y, float z) {
    constexpr float kDistSq = 0.04f;   // same tight threshold as NearAL
    constexpr float kMinRadius = 0.01f;   // coronas at or below this are placeholders
    for (auto& cc : g_collectedCoronas) {
        if (cc.id <= 2) continue;
        if (cc.radius <= kMinRadius) continue;
        float dx = cc.x - x, dy = cc.y - y, dz = cc.z - z;
        if (dx * dx + dy * dy + dz * dz < kDistSq) return true;
    }
    return false;
}