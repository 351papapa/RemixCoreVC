#include "GameLogPath.h"
#include "CoreIni.h"
#include "config.h"
#include "VcPluginConfigPath.h"
#include "VegetationControl.h"
#include "VegetationCol.h"
#include "remix_queued_frame_state.h"
#include "settings_panel/VegetationParameters.h"
#include <plugin.h>
#include <windows.h>
#include <commctrl.h>
#include <wincodec.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <optional>

#include <CFileLoader.h>
#include <CModelInfo.h>
#include <CSimpleModelInfo.h>
#include <CWorld.h>
#include <CBuilding.h>
#include <CPools.h>
#include <cstdint>
#include <CColModel.h>
#include <CTheZones.h>
#include <CTxdStore.h>
#include <CVisibilityPlugins.h>
#include <CQuaternion.h>
#include <CCamera.h>
#include <CStreaming.h>
#include <common.h>

#include "rw/rwcore.h"
#include "rw/rpworld.h"

// DDS/PNG are decoded by WIC (WindowsCodecs). Its DDS decoder understands the
// DX10 header plus BC1/BC2/BC4/BC5/BC7, which is what VCRTXRemix\Textures
// stores. RenderWare itself is only used for the raster/texture wrapper.
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "comctl32.lib")

using namespace plugin;

namespace vegetation_ipl {

static FILE* g_log = nullptr;
static void Log(const char* fmt, ...) {
    static const bool logging = [] {
        wchar_t exe[MAX_PATH]{};
        if (!GetModuleFileNameW(nullptr,exe,MAX_PATH)) return true;
        const auto ini=vcconfig::path(std::filesystem::path(exe).parent_path(),L"PluginLogging.ini");
        return coreini::readIntW(L"noipl",L"EnableLog",1,ini.c_str())!=0;
    }();
    if (!logging) return;
    if (!g_log) g_log=fopen(GameLogPath("VegetationIPL.log"),"w");
    if (!g_log) return;
    va_list ap; va_start(ap, fmt); vfprintf(g_log, fmt, ap); va_end(ap);
    fputc('\n', g_log); fflush(g_log);
}

static std::string Trim(std::string s) {
    const char* ws = " \t\r\n";
    size_t a = s.find_first_not_of(ws), b = s.find_last_not_of(ws);
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}
static bool IsTrue(const char* s, bool def = false) {
    if (!s || !*s) return def;
    return _stricmp(s, "on") == 0 || _stricmp(s, "true") == 0 || strcmp(s, "1") == 0 || _stricmp(s, "yes") == 0;
}
static void RootPath(char* out, size_t cap) {
    GetModuleFileNameA(nullptr, out, static_cast<DWORD>(cap));
    char* slash = strrchr(out, '\\');
    if (slash) *(slash + 1) = 0;
}
static std::string Join(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (a.back() == '\\' || a.back() == '/') return a + b;
    return a + "\\" + b;
}
static bool Exists(const std::string& p) {
    return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}
static std::string IniPath() {
    char root[MAX_PATH]{}; RootPath(root, sizeof(root));
    return vcconfig::path(root,L"VegetationIPL.ini").string();
}
static std::string ReadString(const std::string& ini, const char* section, const char* key, const char* def) {
    char value[1024]{};
    coreini::readStringA(section, key, def, value, sizeof(value), ini.c_str());
    return Trim(value);
}
static int ReadInt(const std::string& ini, const char* section, const char* key, int def) {
    std::string s = ReadString(ini, section, key, "");
    return s.empty() ? def : static_cast<int>(strtol(s.c_str(), nullptr, 0));
}
static float ReadFloat(const std::string& ini, const char* section, const char* key, float def) {
    std::string s = ReadString(ini, section, key, "");
    return s.empty() ? def : static_cast<float>(atof(s.c_str()));
}

// The physical DFF filename does not change the model's native identity.
static std::string ResolveMappedDff(const std::string& modelDir, const std::string& value) {
    if (value.find_first_of("<>:\"|?*") != std::string::npos ||
        std::any_of(value.begin(), value.end(), [](unsigned char ch) { return ch < 32; }))
        return {};
    const std::filesystem::path relative(value);
    if (relative.empty() || relative.has_root_path() ||
        _wcsicmp(relative.extension().c_str(), L".dff") != 0)
        return {};

    for (const auto& component : relative) {
        const auto& name = component.native();
        if (name.empty() || name.back() == L'.' || name.back() == L' ')
            return {};
    }

    std::error_code error;
    const auto root = std::filesystem::canonical(modelDir, error);
    if (error) return {};
    const auto file = std::filesystem::canonical(root / relative, error);
    if (error || !std::filesystem::is_regular_file(file, error) || error)
        return {};

    auto child = file.begin();
    for (const auto& parent : root) {
        if (child == file.end() || _wcsicmp(child->c_str(), parent.c_str()) != 0)
            return {};
        ++child;
    }
    if (child == file.end()) return {};
    return file.string();
}


// VegetationIPL-only IDE bit. The game's flags are mapped separately.
static constexpr unsigned kFixedRenderRange = 0x800;

struct ModelDef {
    std::string name;
    std::string txd;
    std::string txdName;             // resolved TXD name (TxdMap / IDE column / model name)
    std::string txdFile;             // resolved .txd path
    std::string texKey;              // [TextureMap] <model> = <prefix | full path>
    std::string texFile;             // resolved image path (optional fallback)
    std::vector<std::string> materialNames; // per-material texture names from the DFF
    RwTexture*  texture = nullptr;
    float ideDrawDistance = 500.0f;  // IDE near distance in world units
    float ideLodDistance = -1.0f;    // <LOD_draw_distance> column, <=0 = not given
    float lod = 500.0f;              // kept for the old accessor name
    unsigned flags = 0x20;
    bool UsesFixedRenderRange() const { return (flags & kFixedRenderRange) != 0; }
    int id = -1;
    int txdSlot = -1;                // TXD slot the model uses (shared with its LOD)
    float drawDistance = 200.0f;     // final draw distance written into the model info
    bool loaded = false;
    bool hasCollisionGeometry = false;
    CSimpleModelInfo* nativeInfo = nullptr;
    CSimpleModelInfo* lodInfo = nullptr;
    float maxScale = 1.0f;
    // optional LOD companion: <name>_lod.dff next to the main DFF
    std::string lodDff;
    std::string lodName;
    float lodDistanceUsed = 0.0f;    // the distance the LOD actually got (IDE column or fallback)
    int  lodId = -1;
    bool lodLoaded = false;
};

static constexpr std::string_view kDensityGroupField = "group=";

static std::string NormalizeDensityGroup(std::string_view name) {
    std::string key(name);
    std::transform(key.begin(), key.end(), key.begin(), density::lower);
    if (key.ends_with(".dff")) key.resize(key.size() - 4);
    if (key == "." || key == ".." ||
        key.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-") != std::string::npos) return {};
    return key;
}

static void ReadDensityExemptions(std::string_view text,
    std::vector<std::string>& models, std::vector<std::string>& groups) {
    models.clear();
    groups.clear();
    for (auto& token : density::tokens(text)) {
        const bool groupOnly = token.starts_with(kDensityGroupField);
        std::string_view name(token);
        if (groupOnly) name.remove_prefix(kDensityGroupField.size());
        std::string group = NormalizeDensityGroup(name);
        if (!group.empty() && std::find(groups.begin(), groups.end(), group) == groups.end()) {
            groups.push_back(std::move(group));
        }
        if (!groupOnly) models.push_back(std::move(token));
    }
}

struct Placement {
    std::string model;
    std::string densityGroup;
    int area = 0;
    float px = 0, py = 0, pz = 0;
    float sx = 1, sy = 1, sz = 1;
    float qx = 0, qy = 0, qz = 0, qw = 1;
    float densitySample = 0.0f;
    bool densityVisible = true;
};

struct BuildingRef {
    CPool<CBuilding>* pool = nullptr;
    CBuilding* objects = nullptr;
    tPoolObjectFlags* slots = nullptr;
    unsigned epoch = 0;
    int ref = -1;
    unsigned short model = 0;
    uintptr_t vtable = 0;

    static BuildingRef Capture(CBuilding* entity, unsigned epoch) {
        BuildingRef result;
        auto* pool = CPools::ms_pBuildingPool;
        if (!entity || !pool || !pool->m_pObjects || !pool->m_byteMap || pool->m_nSize <= 0) return result;
        const uintptr_t base = reinterpret_cast<uintptr_t>(pool->m_pObjects);
        const uintptr_t address = reinterpret_cast<uintptr_t>(entity);
        if (address < base || (address - base) % sizeof(CBuilding) != 0
            || (address - base) / sizeof(CBuilding) >= static_cast<size_t>(pool->m_nSize)) return result;
        const int index = static_cast<int>((address - base) / sizeof(CBuilding));
        if (pool->IsFreeSlotAtIndex(index)) return result;
        result.pool = pool;
        result.objects = pool->m_pObjects;
        result.slots = pool->m_byteMap;
        result.epoch = epoch;
        result.ref = pool->GetRef(entity);
        result.model = entity->m_nModelIndex;
        result.vtable = *reinterpret_cast<uintptr_t*>(entity);
        return result;
    }

    CBuilding* Resolve(unsigned currentEpoch) {
        if (ref < 0) return nullptr;
        auto* current = CPools::ms_pBuildingPool;
        CBuilding* entity = nullptr;
        if (epoch == currentEpoch && current && current == pool
            && current->m_pObjects == objects && current->m_byteMap == slots) {
            entity = current->GetAtRef(ref);
            if (entity && (!vtable || *reinterpret_cast<uintptr_t*>(entity) != vtable
                || entity->m_nModelIndex != model)) entity = nullptr;
        }
        if (!entity) {
            Log("Discarding stale building ref=%d model=%u epoch=%u currentEpoch=%u", ref, model, epoch, currentEpoch);
            ref = -1;
        }
        return entity;
    }
};

// Model flags are updated by the native renderer, so NoCull queries ownership directly.
static std::unordered_set<const void*> g_ownedModelInfos;
static std::vector<bool> g_smModelIds;
static std::vector<bool> g_fixedRenderRangeModelIds;

static void RegisterFixedRenderRangeModel(int id, const ModelDef& model) {
    if (!model.UsesFixedRenderRange()) return;
    if (static_cast<size_t>(id) >= g_fixedRenderRangeModelIds.size())
        g_fixedRenderRangeModelIds.resize(id + 1);
    g_fixedRenderRangeModelIds[id] = true;
}

bool uses_fixed_render_range(unsigned id) {
    return id < g_fixedRenderRangeModelIds.size() && g_fixedRenderRangeModelIds[id];
}

static void RegisterSmModel(int id, const std::string& name) {
    if (id < 0 || id > 65535 || _strnicmp(name.c_str(), "SM_", 3) != 0) return;
    if (static_cast<size_t>(id) >= g_smModelIds.size()) g_smModelIds.resize(id + 1);
    g_smModelIds[id] = true;
}

bool owns_sm_model(int id) {
    return static_cast<size_t>(id) < g_smModelIds.size() && g_smModelIds[id];
}

bool owns_model(const void* info) {
    return g_ownedModelInfos.contains(info);
}

struct LodVisibilityPair {
    BuildingRef nearEntity;
    BuildingRef lodEntity;
    float nearDistance = 0.0f;
    float farDistance = 0.0f;
    size_t placementIndex = 0;
    float candidateDistanceSquared = 0.0f;
    bool isDistanceCandidate = false;
    bool hasNearCollision = false;
    bool fixedRenderRange = false;
};

static constexpr float kVisibilityTravel = 32.0f;
static constexpr float kVisibilityPadding = kVisibilityTravel + 1.0f;

// ---------------------------------------------------------------------------
// DDS plumbing (no CTxdStore, no TXD anywhere)
// ---------------------------------------------------------------------------
struct TextureSlot {
    std::string file;
    RwTexture*  tex;
};
static std::vector<TextureSlot> g_textureCache;
static std::vector<std::string> g_texSuffixes;
static std::vector<std::string> g_texDirs;
static std::string g_texFallback;
static std::string g_ini;              // ini path for per-material lookups
static bool g_texEnabled = true;
// RW's rwRASTERFORMAT8888 raster memory follows the D3D A8R8G8B8 byte order
// (B,G,R,A) on this setup, which is exactly what WIC hands us: copy through.
// Set [Textures] SwapRedBlue=on only if a build ever needs R/B flipped.
static bool g_swapRB = false;
static int  g_texMaxSize = 4096;
// 0 = use the draw distance from the IDE row (matches the original VC vegetation
// values, which run 100..300); >0 clamps every model to that many metres.
static float g_maxDrawDistance = 0.0f;
// Diagnostics / performance bisect: 0 = create every placement. MaxInstances caps
// the total, InstanceRadius keeps only placements within that many metres of the
// player at load time.
static int   g_maxInstances = 0;
static float g_instanceRadius = 0.0f;
// Per-instance dumps are nice while setting a scene up but write hundreds of
// lines: off by default, enable with [Debug] Verbose=on.
static bool g_verbose = false;
// LOD: a model that also has <name>_lod.dff in the model folder is drawn with the
// near model up to its IDE draw distance and with the LOD model from there up to
// [Lod] Distance (one shared value for every LOD).
static bool  g_lodEnabled = true;
static float g_lodDistance = 300.0f;

static RwTexture* LoadTextureFile(const std::string& path, const char* name);
static RwTexture* CachedTexture(const std::string& path, const char* name);

static bool LooksLikePath(const std::string& s) {
    return s.find(':') != std::string::npos || s.find('\\') != std::string::npos || s.find('/') != std::string::npos;
}

// One key can map to several files. They are tried in order, so a game-loadable
// sibling (legacy DXT or PNG) wins over a Remix .rtex.dds that WIC cannot open.
// Every entry of g_texDirs is searched before moving on to the next suffix.
static void CollectCandidates(const std::string& key, std::vector<std::string>& out) {
    if (key.empty()) return;
    auto push = [&out](const std::string& p) {
        if (!Exists(p)) return;
        for (const std::string& e : out) if (_stricmp(e.c_str(), p.c_str()) == 0) return;
        out.push_back(p);
    };
    if (LooksLikePath(key)) { push(key); return; }
    for (const std::string& suffix : g_texSuffixes)
        for (const std::string& dir : g_texDirs) push(Join(dir, key + suffix));
    for (const std::string& dir : g_texDirs) push(Join(dir, key + ".dds"));
    for (const std::string& dir : g_texDirs) push(Join(dir, key + ".png"));
}

// ---------------------------------------------------------------------------
// RenderWare DFF chunk walk: recover the per-material texture names, so every
// material gets its own texture instead of one model-wide override.
// Chunk header = type, size, version; the version reads as 0xFFFFxxxx.
//   CLUMP(0x10)/ATOMIC holders -> GEOMETRY(0x0F) -> MATERIALLIST(0x08)
//     -> MATERIAL(0x07) -> TEXTURE(0x06) -> STRING(0x02) = texture name
// ---------------------------------------------------------------------------
static bool ChunkAt(const std::vector<unsigned char>& data, size_t off, size_t end,
                    unsigned& type, size_t& size, size_t& payload) {
    if (off + 12 > end) return false;
    unsigned ver = 0;
    memcpy(&type, &data[off], 4);
    memcpy(&size, &data[off + 4], 4);
    memcpy(&ver, &data[off + 8], 4);
    if ((ver & 0xFFFF) != 0xFFFF) return false;
    if (size > end - off - 12) return false;
    payload = off + 12;
    return true;
}

static std::string StringPayload(const std::vector<unsigned char>& data, size_t off, size_t size) {
    size_t len = 0;
    while (len < size && data[off + len]) ++len;
    return std::string(reinterpret_cast<const char*>(&data[off]), len);
}

static void WalkForMaterialNames(const std::vector<unsigned char>& data, size_t start, size_t end,
                                 std::vector<std::string>& out, int depth) {
    if (depth > 5) return;
    size_t off = start;
    while (off + 12 <= end) {
        unsigned type = 0; size_t size = 0, payload = 0;
        if (!ChunkAt(data, off, end, type, size, payload)) return;
        if (type == 0x0F) {            // GEOMETRY
            size_t g = payload;
            while (g + 12 <= payload + size) {
                unsigned gt = 0; size_t gs = 0, gp = 0;
                if (!ChunkAt(data, g, payload + size, gt, gs, gp)) break;
                if (gt == 0x08) {      // MATERIALLIST
                    size_t m = gp;
                    while (m + 12 <= gp + gs) {
                        unsigned mt = 0; size_t ms = 0, mp = 0;
                        if (!ChunkAt(data, m, gp + gs, mt, ms, mp)) break;
                        if (mt == 0x07) {          // MATERIAL
                            std::string name;
                            size_t x = mp;
                            while (x + 12 <= mp + ms) {
                                unsigned xt = 0; size_t xs = 0, xp = 0;
                                if (!ChunkAt(data, x, mp + ms, xt, xs, xp)) break;
                                if (xt == 0x06) {  // TEXTURE
                                    size_t y = xp;
                                    while (y + 12 <= xp + xs) {
                                        unsigned yt = 0; size_t ys = 0, yp = 0;
                                        if (!ChunkAt(data, y, xp + xs, yt, ys, yp)) break;
                                        if (yt == 0x02) { // first STRING = texture name
                                            name = StringPayload(data, yp, ys);
                                            break;
                                        }
                                        y += 12 + ys;
                                    }
                                    break;
                                }
                                x += 12 + xs;
                            }
                            out.push_back(name);
                        }
                        m += 12 + ms;
                    }
                }
                g += 12 + gs;
            }
        } else if (type == 0x10 || type == 0x1A || type == 0x14 || type == 0x13 ||
                   type == 0x09 || type == 0x16 || type == 0x18) {
            WalkForMaterialNames(data, payload, payload + size, out, depth + 1);
        }
        off += 12 + size;
    }
}

static void ReadDffMaterialNames(const std::string& path, std::vector<std::string>& out) {
    FILE* f = nullptr; fopen_s(&f, path.c_str(), "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len <= 12 || len > 64 * 1024 * 1024) { fclose(f); return; }
    std::vector<unsigned char> data(static_cast<size_t>(len));
    size_t got = fread(data.data(), 1, data.size(), f);
    fclose(f);
    if (got != data.size()) return;
    WalkForMaterialNames(data, 0, data.size(), out, 0);
}

static std::string MaterialTextureName(RpMaterial* material) {
    if (!material) return std::string();
    RwTexture* tex = RpMaterialGetTexture(material);
    if (!tex) return std::string();
    const char* name = RwTextureGetName(tex);
    return name ? std::string(name) : std::string();
}

// Diagnostics: after a TXD was pushed around the DFF read, every material should
// carry the texture the DFF asked for. This prints exactly what got resolved, so
// a missing entry in the TXD is visible without guessing.
struct TxdDiagCtx {
    unsigned index;
    unsigned withTexture;
    unsigned withoutTexture;
};

static RpMaterial* TxdDiagCallback(RpMaterial* material, void* data) {
    TxdDiagCtx* ctx = static_cast<TxdDiagCtx*>(data);
    if (!material || !ctx) return material;
    std::string name = MaterialTextureName(material);
    Log("  material[%u] texture '%s'", ctx->index, name.empty() ? "(none - not in this TXD)" : name.c_str());
    if (name.empty()) ++ctx->withoutTexture; else ++ctx->withTexture;
    ++ctx->index;
    return material;
}

// Per-material binding. Keys are tried in this order for every material:
//   [TextureMap] <model>#<index>   explicit per-material override
//   the DFF's own texture name for that material
//   the material's texture name at runtime, when it still carries one
//   [TextureMap] <model>           whole-model fallback
//   <model>                        the model name itself
// Each key expands to <key><suffix>, <key>.dds and <key>.png in every
// [Textures] Dir.
struct BindCtx {
    ModelDef* model;
    size_t   index;
    unsigned bound;
    unsigned missing;
};

static RpMaterial* BindMaterialTexture(RpMaterial* material, void* data) {
    BindCtx* ctx = static_cast<BindCtx*>(data);
    if (!material || !ctx) return material;
    const size_t i = ctx->index++;

    std::vector<std::string> keys;
    char perMat[160];
    sprintf_s(perMat, "%s#%zu", ctx->model->name.c_str(), i);
    std::string key = ReadString(g_ini, "TextureMap", perMat, "");
    if (!key.empty()) keys.push_back(key);
    if (i < ctx->model->materialNames.size() && !ctx->model->materialNames[i].empty())
        keys.push_back(ctx->model->materialNames[i]);
    std::string matName = MaterialTextureName(material);
    if (!matName.empty()) keys.push_back(matName);
    key = ReadString(g_ini, "TextureMap", ctx->model->name.c_str(), "");
    if (!key.empty()) keys.push_back(key);
    keys.push_back(ctx->model->name);

    for (const std::string& k : keys) {
        std::vector<std::string> candidates;
        CollectCandidates(k, candidates);
        for (const std::string& file : candidates) {
            RwTexture* tex = CachedTexture(file, k.c_str());
            if (!tex) continue;
            RpMaterialSetTexture(material, tex);
            if (ctx->model->texFile.empty()) ctx->model->texFile = file;
            ++ctx->bound;
            Log("Texture material[%zu] key '%s' -> %s", i, k.c_str(), file.c_str());
            return material;
        }
    }
    ++ctx->missing;
    Log("Texture material[%zu] unresolved (%zu key(s), material name '%s')",
        i, keys.size(), matName.empty() ? "-" : matName.c_str());
    return material;
}

class VegetationIPLPlugin {
    struct GrassTrailPoint {
        CVector pos;
        DWORD tick = 0;
    };

    std::string m_ini;
    std::string m_root;
    std::string m_mapDir;
    std::string m_modelDir;
    std::string m_txdDir;
    std::string m_textureDir;
    std::vector<ModelDef> m_models;
    std::vector<Placement> m_placements;
    std::vector<BuildingRef> m_entities;
    std::vector<BuildingRef> m_lodEntities;   // big-building entities of the LOD models
    std::vector<LodVisibilityPair> m_lodPairs;
    std::unordered_map<const CBuilding*, size_t> m_offscreenLodPairs;
    std::vector<size_t> m_distanceCandidates;
    std::vector<size_t> m_previousDistanceCandidates;
    CVector m_distanceCandidateCenter{0.0f, 0.0f, 0.0f};
    bool m_distanceCandidatesDirty = true;
    std::vector<CColModel*> m_colModels;
    std::map<std::string, int> m_txdSlots;   // TXD name -> slot, loaded once per run
    bool m_loaded = false;
    CdeclEvent<AddressList<0x4A4A8F, H_CALL>, PRIORITY_BEFORE, ArgPickNone, void()> m_modelShutdown;
    unsigned m_poolEpoch = 0;
    bool m_waitingForPools = false;
    bool m_restartPending = false;
    CPool<CBuilding>* m_buildingPool = nullptr;
    CBuilding* m_buildingObjects = nullptr;
    tPoolObjectFlags* m_buildingSlots = nullptr;
    unsigned m_frames = 0;
    bool m_vegetationEnabled = true;
    float m_density = 1.0f;
    std::vector<std::string> m_densityExemptModels;
    std::vector<std::string> m_densityExemptGroups;
    bool m_initialStateRead = false;
    HWND m_inputWindow = nullptr;
    bool m_pendingToggle = false;
    bool m_inputFailureLogged = false;
    bool m_visibilityDirty = false;
    bool m_setupComplete = false;
    bool m_modelsLoaded = false;
    float m_nativeDistanceScale = 1.0f;
    bool m_nearDistanceFade = false;
    bool m_offscreenLod = false;
    size_t m_createIndex = 0;
    size_t m_skippedRadius = 0;
    size_t m_skippedCap = 0;
    bool m_grassPushersEnabled = true;
    DWORD m_grassTrailIntervalMs = 120;
    float m_grassTrailLifeSeconds = 1.2f;
    GrassTrailPoint m_grassTrail[10] = {};
    size_t m_grassTrailCount = 0;
    DWORD m_grassTrailLastTick = 0;
    std::string m_lastPusherPacket;
    bool m_pusherPublishFailed = false;
    DWORD m_pusherFailureTick = 0;

    void ApplyVegetationVisibility() {
        for (Placement& p : m_placements) {
            const bool groupExempt = !p.densityGroup.empty()
                && std::find(m_densityExemptGroups.begin(), m_densityExemptGroups.end(), p.densityGroup) != m_densityExemptGroups.end();
            p.densityVisible = density::visible(m_vegetationEnabled, m_density, p.densitySample,
                groupExempt || density::exempt(p.model, m_densityExemptModels));
        }
        for (auto& pair : m_lodPairs) {
            if (!pair.hasNearCollision) continue;
            if (CBuilding* entity = pair.nearEntity.Resolve(m_poolEpoch))
                entity->bUsesCollision = m_placements[pair.placementIndex].densityVisible;
        }
        m_visibilityDirty = false;
        m_distanceCandidatesDirty = true;
        ApplyDistanceVisibility();
    }

    static LRESULT CALLBACK InputWindowProc(HWND window, UINT message, WPARAM key, LPARAM flags,
                                           UINT_PTR subclassId, DWORD_PTR reference) {
        auto* self = reinterpret_cast<VegetationIPLPlugin*>(reference);
        if (message == WM_NCDESTROY) {
            RemoveWindowSubclass(window, InputWindowProc, subclassId);
            self->m_inputWindow = nullptr;
            self->m_pendingToggle = false;
        } else if (message == WM_KILLFOCUS || (message == WM_ACTIVATEAPP && !key)) {
            self->m_pendingToggle = false;
        } else if (message == WM_KEYDOWN && key == VK_F5 && !(flags & (LPARAM(1) << 30))) {
            DWORD foregroundProcess = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &foregroundProcess);
            if (self->m_initialStateRead && foregroundProcess == GetCurrentProcessId())
                self->m_pendingToggle = !self->m_pendingToggle;
        }
        return DefSubclassProc(window, message, key, flags);
    }

    void PollToggleHotkey() {
        const HWND window = RsGlobal.ps ? RsGlobal.ps->window : nullptr;
        if (window && window != m_inputWindow) {
            DWORD process = 0;
            const DWORD thread = GetWindowThreadProcessId(window, &process);
            if (process != GetCurrentProcessId() || thread != GetCurrentThreadId()) {
                if (!m_inputFailureLogged) Log("F5 input registration requires the game's window thread");
                m_inputFailureLogged = true;
                return;
            }
            if (m_inputWindow) RemoveWindowSubclass(m_inputWindow, InputWindowProc, reinterpret_cast<UINT_PTR>(this));
            m_inputWindow = nullptr;
            m_pendingToggle = false;
            if (!SetWindowSubclass(window, InputWindowProc, reinterpret_cast<UINT_PTR>(this), reinterpret_cast<DWORD_PTR>(this))) {
                if (!m_inputFailureLogged) Log("F5 input registration failed: %lu", GetLastError());
                m_inputFailureLogged = true;
                return;
            }
            m_inputWindow = window;
            m_inputFailureLogged = false;
            Log("F5 input registered; short presses queued, autorepeat ignored");
        }
        if (m_pendingToggle) {
            m_pendingToggle = false;
            // F5 and the panel share one in-memory edit, including Save/Revert.
            const auto ini=IniPath();
            host_ini::Value token;
            host_ini::beginSession();
            if (!host_ini::read(ini,"Settings","Enabled",token) ||
                !host_ini::write(ini,"Settings","Enabled",token,m_vegetationEnabled ? "off" : "on")) return;
            ReloadEnabled();
            vc_vegetation_panel::reset();
            Log("F5: vegetation %s", m_vegetationEnabled ? "enabled" : "disabled");
        }
    }

    bool GateAllowsCreation() const { return m_vegetationEnabled; }

    void SendGrassPushers(const char* packet) {
        if (m_lastPusherPacket == packet) return;
        constexpr DWORD retryMs = 250;
        if (m_pusherPublishFailed && GetTickCount() - m_pusherFailureTick < retryMs) return;
        static RemixQueuedFrameState channel;

        if (channel.Send(g_remixInterface, "__vegetation.pushers_v1", packet) == REMIXAPI_ERROR_CODE_SUCCESS) {
            m_lastPusherPacket = packet;
            m_pusherPublishFailed = false;
            return;
        }

        m_lastPusherPacket.clear();
        if (!m_pusherPublishFailed) Log("Grass pusher bridge rejected by Remix runtime");
        m_pusherPublishFailed = true;
        m_pusherFailureTick = GetTickCount();
    }

    void PublishGrassPushers() {
        if (!g_remixInitialized || !g_remixInterface.SetGameValue) {
            m_lastPusherPacket.clear();
            return;
        }

        CPlayerPed* ped = FindPlayerPed();
        if (!m_grassPushersEnabled || !ped) {
            m_grassTrailCount = 0;
            SendGrassPushers("0;");
            return;
        }

        CVehicle* vehicle = FindPlayerVehicle();
        CEntity* source = vehicle ? static_cast<CEntity*>(vehicle) : static_cast<CEntity*>(ped);
        const CVector pos = source->GetPosition();
        const DWORD now = GetTickCount();
        const float radius = vehicle ? 1.4f : 0.25f;

        if (!m_grassTrailCount ||
            ((now - m_grassTrailLastTick) >= m_grassTrailIntervalMs &&
             (pos - m_grassTrail[0].pos).MagnitudeSqr() > (0.25f * 0.25f))) {
            for (size_t i = (std::min)(m_grassTrailCount, static_cast<size_t>(9)); i > 0; --i) {
                m_grassTrail[i] = m_grassTrail[i - 1];
            }
            m_grassTrail[0].pos = pos;
            m_grassTrail[0].tick = now;
            m_grassTrailCount = (std::min)(m_grassTrailCount + 1, static_cast<size_t>(10));
            m_grassTrailLastTick = now;
        }

        struct Pusher {
            CVector pos;
            float radius;
            float weight;
        };
        Pusher pushers[16] = {};
        size_t count = 0;
        pushers[count++] = { pos, radius, 1.0f };

        const float lifeMs = (std::max)(m_grassTrailLifeSeconds, 0.01f) * 1000.0f;
        for (size_t i = 0; i < m_grassTrailCount && count < 16; ++i) {
            const float weight = 1.0f - static_cast<float>(now - m_grassTrail[i].tick) / lifeMs;
            if (weight <= 0.0f) continue;
            pushers[count++] = { m_grassTrail[i].pos, radius, (std::min)(weight, 1.0f) };
        }

        char packet[2048] = {};
        int written = sprintf_s(packet, sizeof(packet), "%u", static_cast<unsigned>(count));
        for (size_t i = 0; i < count && written > 0 && written < static_cast<int>(sizeof(packet)); ++i) {
            written += sprintf_s(packet + written, sizeof(packet) - written, ";%.4f,%.4f,%.4f,%.4f,%.4f",
                pushers[i].pos.x, pushers[i].pos.y, pushers[i].pos.z, pushers[i].radius, pushers[i].weight);
        }
        if (written >= 0) SendGrassPushers(packet);
    }

    bool LoadReferencedModels() {
        if (m_modelsLoaded) return true;
        // Defer asset loading while vegetation is toggled off.
        if (!GateAllowsCreation()) return false;

        ReadCollisions();
        for (auto& m : m_models) if (IsReferenced(m)) LoadModel(m);
        m_collisions.clear();
        size_t lodModels = 0, loadedModels = 0;
        for (auto& m : m_models) { if (m.loaded) ++loadedModels; if (m.lodLoaded) ++lodModels; }
        Log("LOD summary: enabled=%d distance=%.1f, %zu of %zu loaded model(s) have a _lod companion",
            g_lodEnabled ? 1 : 0, g_lodDistance, lodModels, loadedModels);
        m_modelsLoaded = true;
        return true;
    }

    ModelDef* FindModel(const std::string& name) {
        for (auto& m : m_models) if (_stricmp(m.name.c_str(), name.c_str()) == 0) return &m;
        return nullptr;
    }
    bool IsReferenced(const ModelDef& model) const {
        for (const auto& p : m_placements)
            if (_stricmp(p.model.c_str(), model.name.c_str()) == 0) return true;
        return false;
    }
    ModelDef& EnsureModel(const std::string& name, const std::string& txd = "") {
        ModelDef* old = FindModel(name);
        if (old) { if (old->txd.empty() && !txd.empty()) old->txd = txd; return *old; }
        ModelDef m; m.name = name; m.txd = txd;
        // Fallback values for models that have no IDE row of their own. The key was
        // called LodDistance before, which collided with the [Lod] section: this is
        // the model's own draw distance, not the LOD range. The old name still works.
        m.lod = ReadFloat(m_ini, "Defaults", "DrawDistance", ReadFloat(m_ini, "Defaults", "LodDistance", 500.0f));
        m.flags = static_cast<unsigned>(ReadInt(m_ini, "Defaults", "Flags", 0x20));
        m.texKey = ReadString(m_ini, "TextureMap", name.c_str(), "");
        m_models.push_back(m);
        return m_models.back();
    }

    // Every file of one extension inside a folder (no recursion), sorted so the
    // load order is stable between runs.
    void ListFolder(const std::string& dir, const char* ext, std::vector<std::string>& out) {
        WIN32_FIND_DATAA fd{};
        std::string pattern = Join(dir, std::string("*") + ext);
        HANDLE h = FindFirstFileA(pattern.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            out.push_back(Join(dir, fd.cFileName));
        } while (FindNextFileA(h, &fd));
        FindClose(h);
        std::sort(out.begin(), out.end());
    }

    struct CollisionDefinition {
        col::Record record;
        std::string file;
    };
    std::map<std::string, std::optional<CollisionDefinition>> m_collisions;

    void ReadCollisions() {
        m_collisions.clear();
        std::vector<std::string> files;
        ListFolder(m_modelDir, ".col", files);
        for (const auto& path : files) {
            std::ifstream stream(path, std::ios::binary | std::ios::ate);
            const auto size = stream.tellg();
            if (size <= 0 || size > 64 * 1024 * 1024) {
                Log("COL cannot read %s", path.c_str());
                continue;
            }
            std::vector<unsigned char> bytes(static_cast<size_t>(size));
            stream.seekg(0);
            if (!stream.read(reinterpret_cast<char*>(bytes.data()), size)) {
                Log("COL read failed %s", path.c_str());
                continue;
            }
            std::vector<col::Record> records;
            col::ParseError error{};
            if (!col::Parse(bytes, records, &error)) {
                Log("COL rejected %s at byte %zu: %s", path.c_str(), error.offset, error.message);
                continue;
            }
            for (auto& record : records) {
                const std::string key = record.modelName;
                if (record.hasUnsupportedGeometry)
                    Log("COL %s: version %u geometry skipped; keeping bounds only", key.c_str(),
                        static_cast<unsigned>(record.version));
                auto [slot, inserted] = m_collisions.try_emplace(key);
                if (inserted) {
                    slot->second.emplace(CollisionDefinition{std::move(record), path});
                } else {
                    slot->second.reset();
                    Log("COL name '%s' duplicated; using DFF bounds", key.c_str());
                }
            }
        }
    }

    const CollisionDefinition* FindCollision(const std::string& name) const {
        std::string key = name;
        std::transform(key.begin(), key.end(), key.begin(), density::lower);
        const auto match = m_collisions.find(key);
        return match == m_collisions.end() || !match->second ? nullptr : &*match->second;
    }

    bool SetCollisionBounds(CColModel& model, float maxScale, const CollisionDefinition& definition, bool loadGeometry) {
        const auto& source = definition.record;
        const auto& bounds = source.bounds;
        if (loadGeometry && source.hasSolidPrimitives) {
            // The stock loader expects the classic payload following the 24-byte model name.
            auto payload = source.nativePayload;
            char name[25]{};
            strncpy_s(name, sizeof(name), source.modelName.c_str(), _TRUNCATE);
            CFileLoader::LoadCollisionModel(payload.data(), model, name);
        }
        float radius = bounds.radius;
        radius *= (std::max)(1.0f, maxScale);
        model.m_boundSphere.Set(radius, CVector(bounds.center.x, bounds.center.y, bounds.center.z), 0, 0);
        model.m_boundBox.m_vecMin = CVector(bounds.min.x, bounds.min.y, bounds.min.z);
        model.m_boundBox.m_vecMax = CVector(bounds.max.x, bounds.max.y, bounds.max.z);
        const bool solid = model.m_nNumSpheres || model.m_nNumBoxes || model.m_nNumTriangles;
        Log("COL bounds %s %s min=(%.6f,%.6f,%.6f) max=(%.6f,%.6f,%.6f) sphere=%.6f solid=%d file=%s",
            loadGeometry ? "near" : "LOD", source.modelName.c_str(),
            bounds.min.x, bounds.min.y, bounds.min.z, bounds.max.x, bounds.max.y, bounds.max.z,
            radius, solid ? 1 : 0, definition.file.c_str());
        return solid;
    }

    unsigned ParseIdeFile(const std::string& path) {
        FILE* f = nullptr; fopen_s(&f, path.c_str(), "rb");
        if (!f) { Log("IDE not found: %s", path.c_str()); return 0; }
        char line[1024]; bool objs = false; unsigned count = 0;
        while (fgets(line, sizeof(line), f)) {
            std::string s = Trim(line); if (s.empty() || s[0] == '#') continue;
            if (_stricmp(s.c_str(), "objs") == 0) { objs = true; continue; }
            if (_stricmp(s.c_str(), "end") == 0) { objs = false; continue; }
            if (!objs) continue;
            std::replace(s.begin(), s.end(), ',', ' ');
            std::vector<std::string> tok; char* ctx = nullptr; char raw[1024]{};
            strncpy_s(raw, s.c_str(), _TRUNCATE);
            for (char* t = strtok_s(raw, " \t", &ctx); t; t = strtok_s(nullptr, " \t", &ctx)) tok.emplace_back(t);
            if (tok.size() < 4) continue;
            char* end = nullptr; strtol(tok[0].c_str(), &end, 10);
            bool hasId = end && *end == 0;
            size_t modelIndex = hasId ? 1 : 0;
            size_t lodIndex = 0, flagsIndex = 0, lodIndex2 = SIZE_MAX;
            std::string txd;
            // Column layout, model name first (an optional leading numeric ID is
            // accepted too, which is what the stock VC IDE files use):
            //   model, txd, clump_count, draw_distance, LOD_draw_distance, flags
            //   model, txd, clump_count, draw_distance, flags
            //   model, clump_count, draw_distance, flags            (legacy)
            if (hasId) {
                // id model txd count drawDistance [lodDistance] flags
                if (tok.size() >= 7)      { txd = tok[2]; lodIndex = 4; lodIndex2 = 5; flagsIndex = 6; }
                else if (tok.size() >= 6) { txd = tok[2]; lodIndex = 4; flagsIndex = 5; }
                else if (tok.size() >= 5) { lodIndex = 3; flagsIndex = 4; }
                else continue;
            } else {
                if (tok.size() >= 6)      { txd = tok[1]; lodIndex = 3; lodIndex2 = 4; flagsIndex = 5; }
                else if (tok.size() >= 5) { txd = tok[1]; lodIndex = 3; flagsIndex = 4; }
                else if (tok.size() >= 4) { lodIndex = 2; flagsIndex = 3; }
                else continue;
            }
            if (tok.size() <= flagsIndex || modelIndex >= tok.size()) continue;
            const std::string& model = tok[modelIndex];
            float lod = static_cast<float>(atof(tok[lodIndex].c_str()));
            unsigned flags = static_cast<unsigned>(strtoul(tok[flagsIndex].c_str(), nullptr, 0));
            ModelDef& m = EnsureModel(model, txd);
            m.ideDrawDistance = lod;
            m.lod = lod;
            m.flags = flags;
            if (lodIndex2 != SIZE_MAX && lodIndex2 < tok.size())
                m.ideLodDistance = static_cast<float>(atof(tok[lodIndex2].c_str()));
            ++count;
        }
        fclose(f); Log("IDE loaded %u model definition(s): %s", count, path.c_str());
        return count;
    }

    // [Paths] IDE names one file; when it is empty every *.ide in MapDir is used.
    void ParseIDE() {
        std::string file = Trim(ReadString(m_ini, "Paths", "IDE", ""));
        std::vector<std::string> list;
        if (!file.empty()) list.push_back(Join(m_mapDir, file));
        else ListFolder(m_mapDir, ".ide", list);
        if (list.empty()) { Log("IDE: no *.ide in %s (model defaults will be used)", m_mapDir.c_str()); return; }
        unsigned total = 0;
        for (const std::string& p : list) total += ParseIdeFile(p);
        Log("IDE: %zu file(s), %u definition(s) in total", list.size(), total);
    }

    // 12 placement fields with an optional final group=<original DFF basename>.
    //   A: model area x y z sx sy sz qx qy qz qw     (stock VC / GTA III DAT)
    //   B: model x y z sx sy sz qx qy qz qw area     (the *.canon.dat variants)
    // The area id is an integer while the coordinates are floats, so the second
    // and the last token tell the two apart. Only A is used when both look like
    // integers (that is the stock layout).
    static bool IsIntToken(const std::string& t) {
        if (t.empty()) return false;
        char* end = nullptr; strtol(t.c_str(), &end, 10);
        return end && *end == 0;
    }

    bool ParsePlacementLine(std::string s, Placement& p, int& schemaOut) {
        size_t hash = s.find('#'); if (hash != std::string::npos) s.resize(hash);
        std::replace(s.begin(), s.end(), ',', ' '); s = Trim(s);
        if (s.empty()) return false;
        std::vector<std::string> tok; char* ctx = nullptr; char raw[1024]{};
        strncpy_s(raw, s.c_str(), _TRUNCATE);
        for (char* t = strtok_s(raw, " \t", &ctx); t; t = strtok_s(nullptr, " \t", &ctx)) tok.emplace_back(t);
        if (tok.size() != 12 && tok.size() != 13) return false;
        p.densityGroup.clear();
        if (tok.size() == 13) {
            const std::string& field = tok.back();
            if (_strnicmp(field.c_str(), kDensityGroupField.data(), kDensityGroupField.size()) != 0) return false;
            p.densityGroup = NormalizeDensityGroup(std::string_view(field).substr(kDensityGroupField.size()));
            if (p.densityGroup.empty()) return false;
        }
        const bool secondIsInt = IsIntToken(tok[1]);
        const bool lastIsInt = IsIntToken(tok[11]);
        int schema = 0;
        if (secondIsInt && !lastIsInt) schema = 1;          // area second
        else if (lastIsInt && !secondIsInt) schema = 2;     // area last
        else if (secondIsInt && lastIsInt) schema = 1;      // ambiguous: stock layout wins
        else return false;
        const size_t areaIdx = (schema == 1) ? 1 : 11;
        const size_t first = (schema == 1) ? 2 : 1;
        p.model = tok[0];
        p.area = static_cast<int>(strtol(tok[areaIdx].c_str(), nullptr, 10));
        float v[10]{};
        for (size_t i = 0; i < 10; ++i) v[i] = static_cast<float>(atof(tok[first + i].c_str()));
        p.px = v[0]; p.py = v[1]; p.pz = v[2];
        p.sx = v[3]; p.sy = v[4]; p.sz = v[5];
        p.qx = v[6]; p.qy = v[7]; p.qz = v[8]; p.qw = v[9];
        schemaOut = schema;
        return true;
    }

    void ParseDatFile(const std::string& path) {
        FILE* f = nullptr; fopen_s(&f, path.c_str(), "rb");
        if (!f) { Log("placement file missing: %s", path.c_str()); return; }
        char line[1024]; unsigned count = 0, rowsA = 0, rowsB = 0, skipped = 0, grouped = 0;
        while (fgets(line, sizeof(line), f)) {
            std::string probe = Trim(line);
            if (probe.empty() || probe[0] == '#') continue;
            Placement p; int schema = 0;
            if (ParsePlacementLine(line, p, schema)) {
                ModelDef& m = EnsureModel(p.model);
                m.maxScale = (std::max)(m.maxScale, (std::max)(fabsf(p.sx), (std::max)(fabsf(p.sy), fabsf(p.sz))));
                grouped += !p.densityGroup.empty();
                m_placements.push_back(std::move(p));
                ++count;
                if (schema == 1) ++rowsA; else ++rowsB;
            } else {
                ++skipped;
            }
        }
        fclose(f);
        Log("placements %u loaded (%u with the area field second, %u with it last, %u line(s) skipped): %s",
            count, rowsA, rowsB, skipped, path.c_str());
        if (grouped != 0) Log("placement groups %u tagged row(s): %s", grouped, path.c_str());
    }

    // [Paths] DAT lists files explicitly; when it is empty every *.dat and *.ipl in
    // MapDir is read, so a new or renamed file is picked up without editing the ini.
    void ParseDAT() {
        std::string files = Trim(ReadString(m_ini, "Paths", "DAT", ""));
        std::vector<std::string> list;
        if (!files.empty()) {
            char raw[1024]{}; strncpy_s(raw, files.c_str(), _TRUNCATE); char* ctx = nullptr;
            for (char* tok = strtok_s(raw, ",;", &ctx); tok; tok = strtok_s(nullptr, ",;", &ctx)) {
                std::string file = Trim(tok); if (!file.empty()) list.push_back(Join(m_mapDir, file));
            }
        } else {
            ListFolder(m_mapDir, ".dat", list);
            ListFolder(m_mapDir, ".ipl", list);
        }
        if (list.empty()) { Log("no *.dat / *.ipl in %s", m_mapDir.c_str()); return; }
        for (const std::string& p : list) ParseDatFile(p);
    }

    void AddTestPlacements() {
        std::string model = ReadString(m_ini, "Test", "Model", "test_bouy");
        EnsureModel(model, ReadString(m_ini, "Test", "Txd", "buoy"));
        float x = ReadFloat(m_ini, "Test", "X", 0.0f), y = ReadFloat(m_ini, "Test", "Y", 0.0f), z = ReadFloat(m_ini, "Test", "Z", 5.0f);
        const float scales[][3] = {{1.0f,1.0f,1.0f},{2.0f,1.0f,1.0f},{0.5f,0.5f,0.5f}};
        const float offsets[][3] = {{0.0f, 0.0f, 0.0f}, {8.0f, 0.0f, 0.0f}, {16.0f, 0.0f, 0.0f}};
        ModelDef& md = EnsureModel(model);
        for (int i = 0; i < 3; ++i) {
            Placement p; p.model=model; p.px=x+offsets[i][0]; p.py=y+offsets[i][1]; p.pz=z+offsets[i][2];
            p.sx=scales[i][0]; p.sy=scales[i][1]; p.sz=scales[i][2];
            md.maxScale = (std::max)(md.maxScale, (std::max)(fabsf(p.sx), (std::max)(fabsf(p.sy), fabsf(p.sz))));
            m_placements.push_back(p);
        }
        Log("TestMode: 3 instances of %s at offsets 0/8/16 with scales 1/1/1, 2/1/1, 0.5/0.5/0.5", model.c_str());
    }

    int AllocateId() {
        int count = CModelInfo::ms_modelInfoCount;
        int lo = ReadInt(m_ini, "Settings", "RuntimeIdFirst", 3500);
        // The plugin owns allocation. The active limit adjuster may extend the
        // model table; use its published CModelInfo count and the configured
        // range without calling an external MVL allocator.
        int hi = (std::min)(count - 1, ReadInt(m_ini, "Settings", "RuntimeIdLast", 5999));
        lo = (std::max)(0, lo);
        if (lo >= count) lo = (std::min)(3500, (std::max)(0, count - 1));
        hi = (std::min)(0x7fff, hi);
        for (int id = lo; id <= hi; ++id) {
            if (!CModelInfo::GetModelInfo(id)) {
                Log("Internal allocator selected model id %d", id);
                return id;
            }
        }
        return -1;
    }

    // The DFF is hand-loaded, so nothing ever told CStreaming that this model is
    // in memory: ms_aInfoForModel[id] stays LOADSTATE_NOT_LOADED. The world scan
    // (Update -> AddModelsToRequestList -> ProcessEntitiesInSectorList) then
    // calls RequestModel(id), which walks the "request the model and its TXD"
    // branch and computes RequestModel(m_nTxdIndex + 6500). With no TXD,
    // m_nTxdIndex is -1, so it asks for slot 6499 - still < 6500, therefore
    // treated as a model id - and dereferences the NULL
    // CModelInfo::ms_modelInfoPtrs[6499] at +0x26 (gta-vc.exe+0xE439).
    // LOADSTATE_LOADED makes RequestModel a no-op for this model, and
    // DONT_REMOVE|SCRIPTOWNED keeps every unload path (which reads GetTxdSlot)
    // away from it. m_nTxdIndex intentionally stays -1 forever.
    void RegisterStreamedModel(int id) {
        if (id < 0 || id > 7950) return;
        CStreamingInfo& info = CStreaming::ms_aInfoForModel[id];
        info.m_nLoadState = LOADSTATE_LOADED;
        info.m_nFlags |= 0x01 | 0x02; // DONT_REMOVE | SCRIPTOWNED
        Log("Streaming slot %d marked loaded without TXD (state=%u flags=0x%02X)",
            id, static_cast<unsigned>(info.m_nLoadState), static_cast<unsigned>(info.m_nFlags));
    }

    void ApplyModelTextures(ModelDef& m, CSimpleModelInfo* mi) {
        if (!g_texEnabled) return;
        unsigned bound = 0, missing = 0;
        size_t nextIndex = 0;   // material index continues across atomics
        for (int i = 0; i < 2; ++i) {
            if (!mi->m_apAtomics[i]) continue;
            RpGeometry* geo = RpAtomicGetGeometry(mi->m_apAtomics[i]);
            if (!geo) continue;
            BindCtx ctx{ &m, nextIndex, 0, 0 };
            RpGeometryForAllMaterials(geo, BindMaterialTexture, &ctx);
            nextIndex = ctx.index;
            bound += ctx.bound;
            missing += ctx.missing;
        }
        // Keep the first bound file for the diagnostics below.
        if (!m.texFile.empty()) m.texture = CachedTexture(m.texFile, m.name.c_str());
        Log("Model %s: textures bound=%u unresolved=%u first='%s'",
            m.name.c_str(), bound, missing, m.texFile.empty() ? "-" : m.texFile.c_str());
    }

    // Resolve and load this model's texture dictionary. Returns the TXD slot, or
    // -1 when no .txd could be found (the file fallback then has to cover it).
    int LoadModelTxd(ModelDef& m) {
        std::string name = ReadString(m_ini, "TxdMap", m.name.c_str(), "");
        if (name.empty()) name = m.txd;
        if (name.empty()) name = m.name;
        m.txdName = name;

        std::vector<std::string> candidates;
        const bool absolute = name.find(':') != std::string::npos || name.find('\\') != std::string::npos;
        if (absolute) {
            if (Exists(name)) candidates.push_back(name);
        } else {
            // [Test] TxdFile keeps the smoke test independent of any TXD folder.
            std::string externalTxd = ReadString(m_ini, "Test", "TxdFile", "");
            std::string testModel = ReadString(m_ini, "Test", "Model", "");
            if (!externalTxd.empty() && _stricmp(m.name.c_str(), testModel.c_str()) == 0 && Exists(externalTxd))
                candidates.push_back(externalTxd);
            // Project TXDs win over the originals: a vegetation.txd built from the
            // project's own textures lives in ModelDir / TextureDir, while TxdDir
            // normally points at a folder of stock VC TXDs used as a fallback.
            candidates.push_back(Join(m_modelDir, name + ".txd"));
            candidates.push_back(Join(m_textureDir, name + ".txd"));
            if (!m_txdDir.empty()) candidates.push_back(Join(m_txdDir, name + ".txd"));
            candidates.push_back(Join(m_root, "models\\" + name + ".txd"));
            candidates.push_back(Join(m_root, name + ".txd"));
        }
        for (const std::string& file : candidates) {
            if (!Exists(file)) continue;
            // Load each TXD once: calling LoadTxd again on the same slot would build
            // a second dictionary and drop the one the earlier models already use.
            auto cached = m_txdSlots.find(name);
            int slot = -1;
            if (cached != m_txdSlots.end()) {
                slot = cached->second;
                m.txdFile = file;
                Log("TXD '%s' reused from slot %d (already loaded this run)", name.c_str(), slot);
                return slot;
            }
            slot = CTxdStore::FindTxdSlot(name.c_str());
            if (slot < 0) slot = CTxdStore::AddTxdSlot(name.c_str());
            if (slot < 0) { Log("TXD slot allocation failed for '%s'", name.c_str()); return -1; }
            CTxdStore::LoadTxd(slot, file.c_str());
            CTxdStore::AddRef(slot);
            m_txdSlots[name] = slot;
            m.txdFile = file;
            Log("TXD '%s' loaded into slot %d from %s", name.c_str(), slot, file.c_str());
            return slot;
        }
        // No .txd file: still hand the model a VALID slot. The renderer calls
        // CTxdStore::SetCurrentTxd(m_nTxdIndex) for every entity it draws, and a -1
        // there indexes the TXD pool negatively -> garbage RwTexDictionary pointer
        // (visible as stalls/glitches on every frame with hundreds of instances).
        int empty = CTxdStore::FindTxdSlot(name.c_str());
        if (empty < 0) {
            empty = CTxdStore::AddTxdSlot(name.c_str());
            if (empty >= 0) CTxdStore::Create(empty);   // new slot: build an empty dictionary
        }
        if (empty >= 0) {
            // Protect the fallback dictionary through model teardown just like a loaded TXD.
            if (m_txdSlots.try_emplace(name, empty).second) CTxdStore::AddRef(empty);
            Log("No .txd file for %s (name '%s'); using EMPTY TXD slot %d so the renderer has a valid dictionary",
                m.name.c_str(), name.c_str(), empty);
            return empty;
        }
        Log("No .txd found for %s (name '%s', %zu candidate path(s))",
            m.name.c_str(), name.c_str(), candidates.size());
        return -1;
    }

    // An empty optional means no mapping. An empty path means an explicit
    // mapping could not be used and must not silently open another variant.
    std::optional<std::string> ReadMappedDff(const std::string& alias) const {
        char buffer[1024]{};
        const auto copied = coreini::readStringA("ModelFileMap", alias.c_str(), "", buffer, sizeof(buffer), m_ini.c_str());
        if (copied == 0) return std::nullopt;
        auto path = copied < sizeof(buffer) - 1 ? ResolveMappedDff(m_modelDir, Trim(buffer)) : std::string();
        if (path.empty())
            Log("Invalid or missing ModelFileMap DFF for %s: %s", alias.c_str(), buffer);
        return path;
    }

    bool LoadModel(ModelDef& m) {
        if (m.loaded) return true;
        // Do not reserve a model slot for an absent DFF.
        std::string dff;
        const auto testModel = ReadString(m_ini, "Test", "Model", "");
        if (_stricmp(m.name.c_str(), testModel.c_str()) == 0) {
            const auto externalDff = ReadString(m_ini, "Test", "Dff", "");
            if (!externalDff.empty() && Exists(externalDff)) dff = externalDff;
        }
        if (dff.empty()) {
            auto mapped = ReadMappedDff(m.name);
            if (mapped && mapped->empty()) return false;
            dff = mapped ? std::move(*mapped) : Join(m_modelDir, m.name + ".dff");
        }
        if (!Exists(dff)) { Log("DFF missing for %s: %s", m.name.c_str(), dff.c_str()); return false; }
        m.id = AllocateId(); if (m.id < 0) { Log("No free model ID for %s", m.name.c_str()); return false; }
        CSimpleModelInfo* mi = CModelInfo::AddSimpleModel(m.id);
        if (!mi) { Log("AddSimpleModel failed for %s id=%d", m.name.c_str(), m.id); return false; }
        strncpy_s(mi->m_szName, sizeof(mi->m_szName), m.name.c_str(), _TRUNCATE);
        mi->m_nNumAtomics = 1; mi->m_nVisibility = 255;
        // Pool memory is not zeroed: make sure the fields the renderer walks are
        // deterministic (a stale m_apAtomics[1] / m_pLodModelInfo / nMainAtomic
        // would feed RenderWare a garbage pointer on every frame).
        mi->m_apAtomics[0] = nullptr;
        mi->m_apAtomics[1] = nullptr;
        mi->m_pLodModelInfo = nullptr;
        mi->m_nFlags.nMainAtomic = 0;
        mi->m_nFlags.bIsBigBuilding = 0;
        float drawDistance = m.ideDrawDistance;
        if (g_maxDrawDistance > 0.0f && drawDistance > g_maxDrawDistance) {
            Log("Model %s draw distance clamped %.1f -> %.1f ([Limits] MaxDrawDistance)", m.name.c_str(), drawDistance, g_maxDrawDistance);
            drawDistance = g_maxDrawDistance;
        }
        m.drawDistance = drawDistance;
        // m_lodDistances[2] (SDK m_fLodModelDistance) is the near distance used by
        // CRenderer::SetupBigBuildingVisibility for a related-model pair: with no related
        // model it must stay 0 (reVC SimpleModelInfo.cpp uses NEAR_DRAW_DIST = 0), or the
        // entity is reported invisible whenever the camera is closer than it.
        mi->m_afLodDistances[0] = mi->m_afLodDistances[1] = drawDistance * m_nativeDistanceScale;
        mi->m_fLodModelDistance = 0.0f;
        // IDE flags and CSimpleModelInfo::m_nFlags use different bit layouts.
        mi->m_nFlags.bIsRoad = (m.flags & 0x01) != 0; // IDE wetRoadReflection bit
        mi->m_nFlags.bDoNotFade = (m.flags & 0x02) != 0;
        mi->m_nFlags.bDrawLast = (m.flags & 0x04) != 0 || (m.flags & 0x08) != 0;
        mi->m_nFlags.bAdditiveRender = (m.flags & 0x08) != 0;
        mi->m_nFlags.bIsSubway = (m.flags & 0x10) != 0;
        mi->m_nFlags.bIgnoreLighting = (m.flags & 0x20) != 0;
        mi->m_nFlags.bNoZbufferWrite = (m.flags & 0x40) != 0;
        mi->m_nFlags.bDoNotReceiveShadows = (m.flags & 0x80) != 0;
        mi->m_nFlags.bIgnoreDrawDistance = (m.flags & 0x100) != 0;
        mi->m_nFlags.nGlassType = (m.flags & 0x400) ? 2 : ((m.flags & 0x200) ? 1 : 0);
        CColModel* emptyCol = new CColModel();
        emptyCol->m_nNumSpheres = emptyCol->m_nNumBoxes = emptyCol->m_nNumTriangles = emptyCol->m_nNumLines = 0;
        emptyCol->m_bLoaded = true; mi->m_pColModel = emptyCol; mi->m_bDoWeOwnTheColModel = true; m_colModels.push_back(emptyCol);

        // Per-material texture names as stored in the DFF. Only needed by the
        // optional image-file fallback below; the TXD path resolves materials
        // through RenderWare itself.
        m.materialNames.clear();
        ReadDffMaterialNames(dff, m.materialNames);
        if (!m.materialNames.empty()) {
            std::string list;
            for (size_t i = 0; i < m.materialNames.size(); ++i)
                list += "[" + std::to_string(i) + "]'" + m.materialNames[i] + "' ";
            Log("DFF materials for %s (%zu): %s", m.name.c_str(), m.materialNames.size(), list.c_str());
        }

        // ---- texture dictionary (primary path) ------------------------------
        // The clump's materials resolve their textures from whatever TXD is
        // current while it is read, and m_nTxdIndex has to end up valid (>= 0):
        // CStreaming::RequestModel derives the TXD slot as m_nTxdIndex + 6500,
        // so a -1 (no TXD) would request model slot 6499 and crash at
        // gta-vc.exe+0xE439. RegisterStreamedModel() below covers the case where
        // no TXD could be found at all.
        int txdSlot = LoadModelTxd(m);
        m.txdSlot = txdSlot;
        if (txdSlot < 0) { Log("Model %s has no valid TXD slot; DFF load skipped", m.name.c_str()); return false; }
        // LoadAtomicFile calls SetAtomic, which takes its own reference using this index.
        mi->m_nTxdIndex = static_cast<short>(txdSlot);
        bool pushedTxd = false;
        if (txdSlot >= 0) { CTxdStore::PushCurrentTxd(); CTxdStore::SetCurrentTxd(txdSlot); pushedTxd = true; }
        RwStream* stream = RwStreamOpen(rwSTREAMFILENAME, rwSTREAMREAD, dff.c_str());
        bool loaded = stream && CFileLoader::LoadAtomicFile(stream, static_cast<unsigned>(m.id));
        if (stream) RwStreamClose(stream, nullptr);
        if (pushedTxd) CTxdStore::PopCurrentTxd();
        if (!loaded) { Log("DFF load failed: %s", dff.c_str()); return false; }
        if (txdSlot >= 0) {
            Log("Model %s m_nTxdIndex=%d (slot for '%s')", m.name.c_str(),
                static_cast<int>(mi->m_nTxdIndex), m.txdName.empty() ? m.name.c_str() : m.txdName.c_str());
            TxdDiagCtx diag{ 0, 0, 0 };
            for (int a = 0; a < 2; ++a) {
                if (!mi->m_apAtomics[a]) continue;
                RpGeometry* geo = RpAtomicGetGeometry(mi->m_apAtomics[a]);
                if (geo) RpGeometryForAllMaterials(geo, TxdDiagCallback, &diag);
            }
            Log("Model %s TXD resolution: %u material(s) textured, %u without texture",
                m.name.c_str(), diag.withTexture, diag.withoutTexture);
        } else {
            Log("Model %s has no TXD; textures come from the file fallback only", m.name.c_str());
        }
        ApplyModelTextures(m, mi);
        if (const auto* collision = FindCollision(m.name)) {
            m.hasCollisionGeometry = SetCollisionBounds(*emptyCol, m.maxScale, *collision, true);
        } else if (mi->m_apAtomics[0]) {
            RwSphere* bs = RpAtomicGetBoundingSphere(mi->m_apAtomics[0]);
            if (bs) {
                CVector c(bs->center.x, bs->center.y, bs->center.z);
                float r = (bs->radius > 0.01f) ? bs->radius : 1.0f;
                r *= (std::max)(1.0f, m.maxScale);
                r += 0.05f;
                emptyCol->m_boundSphere.Set(r, c, 0, 0);
                emptyCol->m_boundBox.m_vecMin = CVector(c.x-r, c.y-r, c.z-r);
                emptyCol->m_boundBox.m_vecMax = CVector(c.x+r, c.y+r, c.z+r);
            }
        }
        Log("Model state %s id=%d atomic=%p refCount=%u col=%p radius=%.3f", m.name.c_str(), m.id,
            mi->m_apAtomics[0], static_cast<unsigned>(mi->m_nRefCount), emptyCol, emptyCol->m_boundSphere.m_fRadius);
        // Own one model reference across streaming restarts; instance references are transient.
        mi->AddRef();
        m.nativeInfo = mi;
        g_ownedModelInfos.insert(mi);
        RegisterFixedRenderRangeModel(m.id, m);
        RegisterSmModel(m.id, m.name);
        RegisterStreamedModel(m.id);
        m.loaded = true; Log("Loaded model %s id=%d dff=%s lod=%.1f flags=0x%X", m.name.c_str(), m.id, dff.c_str(), m.lod, m.flags);
        LoadLodModel(m);
        return true;
    }

    // -----------------------------------------------------------------------
    // Optional LOD companion
    //   <name>_lod.dff (also _lod1/_lod2/_lod3) next to the main DFF. The near
    //   model is drawn up to its IDE draw distance, the LOD from there up to the
    //   single shared [Lod] Distance. Every placement with a LOD gets a second
    //   entity; Process() only flips the two bIsVisible flags each frame, which
    //   is far cheaper than swapping model indices (that would rebuild the RW
    //   object of the entity).
    // -----------------------------------------------------------------------
    bool LoadLodModel(ModelDef& m) {
        if (!g_lodEnabled) return false;
        static const char* kSuffixes[] = { "_lod", "_Lod", "_LOD", "_lod1", "_lod2", "_lod3" };
        std::string dff;
        if (auto mapped = ReadMappedDff(m.name + "_lod")) {
            if (mapped->empty()) return false;
            dff = std::move(*mapped);
        } else {
            for (const char* suffix : kSuffixes) {
                std::string probe = Join(m_modelDir, m.name + suffix + ".dff");
                if (Exists(probe)) { dff = std::move(probe); break; }
            }
        }
        if (dff.empty()) {
            Log("Model %s: no LOD companion (%s_lod.dff not found), draw distance %.1f only",
                m.name.c_str(), m.name.c_str(), m.drawDistance);
            return false;
        }
        // The IDE column wins; [Lod] Distance is only the fallback for rows that do
        // not carry a LOD_draw_distance column.
        const bool fromIde = (m.ideLodDistance > 0.0f);
        const float lodDistance = fromIde ? m.ideLodDistance : g_lodDistance;
        if (lodDistance <= m.drawDistance) {
            Log("Model %s: LOD '%s' ignored - LOD distance %.1f is not beyond the draw distance %.1f",
                m.name.c_str(), dff.c_str(), lodDistance, m.drawDistance);
            return false;
        }
        int id = AllocateId();
        if (id < 0) { Log("Model %s: no free model ID for the LOD", m.name.c_str()); return false; }
        CSimpleModelInfo* mi = CModelInfo::AddSimpleModel(id);
        if (!mi) { Log("Model %s: AddSimpleModel failed for the LOD id=%d", m.name.c_str(), id); return false; }
        const std::string lodName = m.name + "_lod";
        strncpy_s(mi->m_szName, sizeof(mi->m_szName), lodName.c_str(), _TRUNCATE);
        mi->m_nNumAtomics = 1; mi->m_nVisibility = 255;
        mi->m_apAtomics[0] = nullptr;
        mi->m_apAtomics[1] = nullptr;
        mi->m_nFlags.nMainAtomic = 0;
        // A LOD is opaque geometry: no alpha pass, no draw-distance override.
        mi->m_nFlags.bDrawLast = false;
        mi->m_nFlags.bAdditiveRender = false;
        mi->m_nFlags.bIgnoreDrawDistance = false;
        // The engine pair, as reVC implements it (Renderer.cpp SetupBigBuildingVisibility,
        // SimpleModelInfo.cpp SetupBigBuilding):
        //   m_lodDistances[0] (SDK m_afLodDistances[0])      = farthest distance of this model
        //   m_lodDistances[2] (SDK m_fLodModelDistance)      = near distance: below it the
        //                                                      LOD hides as soon as the near
        //                                                      model is fully faded in
        //   m_atomics[2]      (SDK m_pLodModelInfo)          = the related (= near) model info
        //   m_isBigBuilding                                  = routes the entity through the
        //                                                      LOD list instead of the normal
        //                                                      building pass (which stops at
        //                                                      LOD_DISTANCE = 300)
        // Retail VC multiplies these three model distances by its camera LOD scale.
        // Keep the engine's streaming reach at least as long as the authored range.
        // ApplyDistanceVisibility owns the exact world-space outer boundary.
        mi->m_afLodDistances[0] = mi->m_afLodDistances[1] =
            (std::max)(lodDistance, lodDistance * m_nativeDistanceScale);
        mi->m_fLodModelDistance = m.drawDistance * m_nativeDistanceScale;
        CBaseModelInfo* nearInfo = CModelInfo::GetModelInfo(m.id);
        mi->m_pLodModelInfo = (nearInfo && nearInfo->GetModelType() == MODEL_INFO_SIMPLE)
                              ? static_cast<CSimpleModelInfo*>(nearInfo) : nullptr;
        mi->m_nFlags.bIsBigBuilding = 1;
        mi->m_nFlags.bDoNotFade = false;
        mi->m_nFlags.bIsRoad = (m.flags & 0x01) != 0;
        mi->m_nFlags.bDoNotFade = (m.flags & 0x02) != 0;
        mi->m_nFlags.bIgnoreLighting = (m.flags & 0x20) != 0;
        mi->m_nFlags.bNoZbufferWrite = (m.flags & 0x40) != 0;

        CColModel* emptyCol = new CColModel();
        emptyCol->m_nNumSpheres = emptyCol->m_nNumBoxes = emptyCol->m_nNumTriangles = emptyCol->m_nNumLines = 0;
        emptyCol->m_bLoaded = true; mi->m_pColModel = emptyCol; mi->m_bDoWeOwnTheColModel = true; m_colModels.push_back(emptyCol);

        // The LOD shares the near model's texture dictionary, so the materials it
        // references have to live in the same TXD.
        if (m.txdSlot < 0) { Log("Model %s has no valid LOD TXD slot", m.name.c_str()); return false; }
        mi->m_nTxdIndex = static_cast<short>(m.txdSlot);
        bool pushedTxd = false;
        if (m.txdSlot >= 0) { CTxdStore::PushCurrentTxd(); CTxdStore::SetCurrentTxd(m.txdSlot); pushedTxd = true; }
        RwStream* stream = RwStreamOpen(rwSTREAMFILENAME, rwSTREAMREAD, dff.c_str());
        bool ok = stream && CFileLoader::LoadAtomicFile(stream, static_cast<unsigned>(id));
        if (stream) RwStreamClose(stream, nullptr);
        if (pushedTxd) CTxdStore::PopCurrentTxd();
        if (!ok) { Log("Model %s: LOD DFF load failed: %s", m.name.c_str(), dff.c_str()); return false; }
        if (const auto* collision = FindCollision(lodName)) {
            SetCollisionBounds(*emptyCol, m.maxScale, *collision, false);
        } else if (mi->m_apAtomics[0]) {
            RwSphere* bs = RpAtomicGetBoundingSphere(mi->m_apAtomics[0]);
            if (bs) {
                CVector c(bs->center.x, bs->center.y, bs->center.z);
                float r = (bs->radius > 0.01f) ? bs->radius : 1.0f;
                r *= (std::max)(1.0f, m.maxScale);
                r += 0.05f;
                emptyCol->m_boundSphere.Set(r, c, 0, 0);
                emptyCol->m_boundBox.m_vecMin = CVector(c.x-r, c.y-r, c.z-r);
                emptyCol->m_boundBox.m_vecMax = CVector(c.x+r, c.y+r, c.z+r);
            }
        }
        mi->AddRef();
        m.lodInfo = mi;
        g_ownedModelInfos.insert(mi);
        RegisterFixedRenderRangeModel(id, m);
        RegisterSmModel(id, m.name);
        RegisterStreamedModel(id);
        m.lodId = id; m.lodDff = dff; m.lodName = lodName; m.lodLoaded = true;
        m.lodDistanceUsed = lodDistance;
        Log("Model %s LOD loaded '%s' id=%d dff=%s", m.name.c_str(), lodName.c_str(), id, dff.c_str());
        Log("  LOD entity: %s shown from %.1f (the near model's own draw distance) up to %.1f (%s), related model = %s",
            lodName.c_str(), m.drawDistance, lodDistance,
            fromIde ? "IDE LOD_draw_distance column" : "[Lod] Distance fallback", m.name.c_str());
        return true;
    }

    static void QuaternionBasis(float x, float y, float z, float w, CVector& right, CVector& up, CVector& at) {
        // MAP IPL stores the conjugate of the object rotation.  Restore that
        // convention before asking the game quaternion code for a matrix.
        CQuaternion q;
        q.imag = CVector(x, y, z);
        q.real = -w;
        q.Normalise();
        RwMatrixTag matrix{};
        q.Get(&matrix);
        right = CVector(matrix.right.x, matrix.right.y, matrix.right.z);
        up = CVector(matrix.up.x, matrix.up.y, matrix.up.z);
        at = CVector(matrix.at.x, matrix.at.y, matrix.at.z);
    }

    // Create one building entity of `modelId` at the placement transform, mirroring
    // what the native IPL loader does: static, no collision. `visible` is what the
    // LOD switching flips every frame.
    //
    // bigBuilding: call SetupBigBuilding() *before* CWorld::Add, exactly like
    // CFileLoader::LoadObjectInstance does for mi->m_isBigBuilding models. That is
    // what puts the entity into the world's LOD list; the normal building pass is
    // limited by Renderer.h's LOD_DISTANCE (300) and would drop it there.
    CBuilding* SpawnEntity(const Placement& p, int modelId, bool visible, bool bigBuilding, bool collision = false) {
        auto* e = new CBuilding(); if (!e) return nullptr;
        e->SetModelIndexNoCreate(static_cast<unsigned>(modelId));
        QuaternionBasis(p.qx,p.qy,p.qz,p.qw,e->right,e->up,e->at);
        e->right *= p.sx; e->up *= p.sy; e->at *= p.sz;
        e->pos = CVector(p.px,p.py,p.pz);
        e->m_nAreaCode = static_cast<unsigned char>((std::max)(0, (std::min)(255, p.area)));
        e->m_nLevel = static_cast<char>(CTheZones::GetLevelFromPosition(&e->pos));
        // The bound model is used for visibility even without physical collision.
        e->bIsStatic = 1; e->bIsVisible = visible ? 1 : 0; e->bUsesCollision = collision && visible;
        if (bigBuilding) {
            // sets bIsBIGBuilding, bStreamingDontDelete, bUsesCollision = false and
            // m_level from the model's farthest distance (reVC Entity.cpp:626)
            try { e->SetupBigBuilding(); } catch (...) {}
        }
        CWorld::Add(e);
        return e;
    }

    void UpdateNativeLodDistances() {
        const float multiplier = TheCamera.m_fLODDistMultiplier;
        const float scale = std::isfinite(multiplier) && multiplier > 0.0f
            ? 1.0f / multiplier : 1.0f;
        if (!std::isfinite(scale) || scale == m_nativeDistanceScale) return;
        m_nativeDistanceScale = scale;
        for (const ModelDef& model : m_models) {
            if (model.nativeInfo && CModelInfo::GetModelInfo(model.id) == model.nativeInfo) {
                const float nativeNear = model.drawDistance * scale;
                model.nativeInfo->m_afLodDistances[0] = model.nativeInfo->m_afLodDistances[1] = nativeNear;
            }
            if (model.lodInfo && CModelInfo::GetModelInfo(model.lodId) == model.lodInfo) {
                const float nativeFar = (std::max)(model.lodDistanceUsed, model.lodDistanceUsed * scale);
                model.lodInfo->m_afLodDistances[0] = model.lodInfo->m_afLodDistances[1] = nativeFar;
                model.lodInfo->m_fLodModelDistance = model.drawDistance * scale;
            }
        }
    }

    static void SetLodVisibility(CBuilding* entity, bool visible) {
        if (entity && entity->bIsVisible != visible) {
            entity->bEntUFlag35 = true;
            entity->bIsVisible = visible;
        }
    }

    void ApplyPairVisibility(LodVisibilityPair& pair, const CVector& camera) {
        CBuilding* nearEntity = pair.nearEntity.Resolve(m_poolEpoch);
        CBuilding* lodEntity = pair.lodEntity.Resolve(m_poolEpoch);
        const CBuilding* anchor = nearEntity ? nearEntity : lodEntity;
        if (!anchor) return;

        const float distanceSquared = (camera - anchor->pos).MagnitudeSqr();
        const bool densityVisible = m_placements[pair.placementIndex].densityVisible;
        const bool withinNear = pair.nearDistance > 0.0f
            && distanceSquared < pair.nearDistance * pair.nearDistance;
        bool withinNearFade = false;
        if (!pair.fixedRenderRange && m_nearDistanceFade && densityVisible && !withinNear && nearEntity && lodEntity &&
            pair.nearDistance > 0.0f && pair.farDistance > pair.nearDistance &&
            owns_sm_model(nearEntity->m_nModelIndex) && owns_sm_model(lodEntity->m_nModelIndex)) {
            // Retail VC fades the near model for 20 m past the normal draw distance.
            constexpr float kNativeFadeDistance = 20.0f;
            const float end = (std::min)(pair.nearDistance + kNativeFadeDistance, pair.farDistance);
            withinNearFade = distanceSquared < end * end;
        }
        const bool showNear = densityVisible && (withinNear || withinNearFade);
        if (nearEntity && nearEntity->bIsVisible != showNear) nearEntity->bIsVisible = showNear;
        const bool showLod = densityVisible && (!withinNear || !nearEntity)
            && distanceSquared < pair.farDistance * pair.farDistance;
        SetLodVisibility(lodEntity, showLod);
    }

    void AddDistanceCandidate(size_t index) {
        LodVisibilityPair& pair = m_lodPairs[index];
        const Placement& placement = m_placements[pair.placementIndex];
        if (!placement.densityVisible) return;

        const CVector position(placement.px, placement.py, placement.pz);
        const float distanceSquared = (m_distanceCandidateCenter - position).MagnitudeSqr();
        if (std::isfinite(distanceSquared) && distanceSquared > pair.candidateDistanceSquared) return;
        pair.isDistanceCandidate = true;
        m_distanceCandidates.push_back(index);
    }

    void RebuildDistanceCandidates(const CVector& camera) {
        for (const size_t index : m_distanceCandidates) m_lodPairs[index].isDistanceCandidate = false;
        m_distanceCandidates.swap(m_previousDistanceCandidates);
        m_distanceCandidates.clear();
        m_distanceCandidateCenter = camera;
        m_distanceCandidatesDirty = false;
        if (m_vegetationEnabled) {
            for (size_t index = 0; index < m_lodPairs.size(); ++index) AddDistanceCandidate(index);
        }

        for (const size_t index : m_previousDistanceCandidates) {
            LodVisibilityPair& pair = m_lodPairs[index];
            if (pair.isDistanceCandidate) continue;
            if (CBuilding* nearEntity = pair.nearEntity.Resolve(m_poolEpoch)) nearEntity->bIsVisible = false;
            SetLodVisibility(pair.lodEntity.Resolve(m_poolEpoch), false);
        }
    }

    void ApplyDistanceVisibility() {
        if (!m_distanceCandidatesDirty && !m_vegetationEnabled) return;

        const CVector camera = TheCamera.GetPosition();
        const float travelSquared = (camera - m_distanceCandidateCenter).MagnitudeSqr();
        if (m_distanceCandidatesDirty || !(travelSquared < kVisibilityTravel * kVisibilityTravel)) {
            RebuildDistanceCandidates(camera);
        }
        for (const size_t index : m_distanceCandidates) ApplyPairVisibility(m_lodPairs[index], camera);
    }

    bool CreateInstancesBatch(size_t budget) {
        if (!GateAllowsCreation()) return false;
        CVector playerStart = FindPlayerCoors();
        const CVector camera = TheCamera.GetPosition();
        size_t processed = 0;
        while (m_createIndex < m_placements.size() && processed++ < budget) {
            const size_t placementIndex = m_createIndex++;
            const Placement& p = m_placements[placementIndex];
            const bool visible = p.densityVisible;
            ModelDef* m = FindModel(p.model); if (!m || !m->loaded) continue;
            if (g_instanceRadius > 0.0f) {
                CVector pos(p.px, p.py, p.pz);
                if ((pos - playerStart).Magnitude() > g_instanceRadius) { ++m_skippedRadius; continue; }
            }
            if (g_maxInstances > 0 && static_cast<int>(m_entities.size()) >= g_maxInstances) { ++m_skippedCap; continue; }
            // Native layout, same as a map that has both the model and its lod* twin:
            //   near entity: a plain building, culled by the engine at draw_distance
            //   LOD entity : a big building (its own entity, own model), which the
            //                engine shows from draw_distance up to LOD_draw_distance
            //                through SetupBigBuildingVisibility + the related model.
            // Vice City collision queries invert an orthonormal placement matrix.
            const bool hasCollision = m->hasCollisionGeometry &&
                std::abs(p.sx - 1.0f) < 0.0001f &&
                std::abs(p.sy - 1.0f) < 0.0001f &&
                std::abs(p.sz - 1.0f) < 0.0001f;
            CBuilding* e = SpawnEntity(p, m->id, visible, false, hasCollision);
            if (!e) continue;
            const BuildingRef nearRef = BuildingRef::Capture(e, m_poolEpoch);
            m_entities.push_back(nearRef);
            BuildingRef lodRef;
            if (m->lodLoaded) {
                if (CBuilding* lodEntity = SpawnEntity(p, m->lodId, visible, true)) {
                    lodRef = BuildingRef::Capture(lodEntity, m_poolEpoch);
                    m_lodEntities.push_back(lodRef);
                }
            }
            const float candidateDistance = (std::max)(m->drawDistance, std::abs(m->lodDistanceUsed))
                + kVisibilityPadding;
            m_lodPairs.push_back({nearRef, lodRef, m->drawDistance, m->lodDistanceUsed, placementIndex,
                candidateDistance * candidateDistance, false, hasCollision, m->UsesFixedRenderRange()});
            if (nearRef.ref >= 0 && lodRef.ref >= 0)
                m_offscreenLodPairs.insert_or_assign(e, m_lodPairs.size() - 1);
            ApplyPairVisibility(m_lodPairs.back(), camera);
            if (!m_distanceCandidatesDirty) AddDistanceCandidate(m_lodPairs.size() - 1);
            if (!g_verbose) continue;
            CVector cameraPos = TheCamera.GetPosition();
            CVector playerPos = FindPlayerCoors();
            Log("Instance model=%d pos=(%.2f,%.2f,%.2f) rw=%p visible=%d static=%d area=%u level=%d radius=%.3f",
                m->id, e->pos.x, e->pos.y, e->pos.z, e->m_pRwObject, e->bIsVisible ? 1 : 0,
                e->bIsStatic ? 1 : 0, e->m_nAreaCode, e->m_nLevel, e->GetBoundRadius());
            Log("Instance view model=%s camera=(%.2f,%.2f,%.2f) player=(%.2f,%.2f,%.2f) delta=(%.2f,%.2f,%.2f)",
                p.model.c_str(), cameraPos.x, cameraPos.y, cameraPos.z,
                playerPos.x, playerPos.y, playerPos.z,
                e->pos.x - cameraPos.x, e->pos.y - cameraPos.y, e->pos.z - cameraPos.z);
            CBaseModelInfo* mi = CModelInfo::GetModelInfo(m->id);
            CColModel* col = e->GetColModel();
            Log("Instance detail model=%s id=%d entity=%p rw=%p atomic=%p mi=%p miAtomic=%p col=%p bound=(%.3f,%.3f,%.3f)-(%.3f,%.3f,%.3f)",
                p.model.c_str(), m->id, static_cast<void*>(e), static_cast<void*>(e->m_pRwObject),
                static_cast<void*>(e->m_pRwAtomic), static_cast<void*>(mi),
                static_cast<void*>(mi ? static_cast<CSimpleModelInfo*>(mi)->m_apAtomics[0] : nullptr),
                static_cast<void*>(col), col ? col->m_boundBox.m_vecMin.x : 0.0f,
                col ? col->m_boundBox.m_vecMin.y : 0.0f, col ? col->m_boundBox.m_vecMin.z : 0.0f,
                col ? col->m_boundBox.m_vecMax.x : 0.0f, col ? col->m_boundBox.m_vecMax.y : 0.0f,
                col ? col->m_boundBox.m_vecMax.z : 0.0f);
            if (e->m_pRwObject) {
                Log("Instance visibility model=%s isVisible=%d onScreen=%d", p.model.c_str(),
                    e->IsVisible() ? 1 : 0, e->GetIsOnScreen() ? 1 : 0);
            }
        }
        if (m_createIndex >= m_placements.size()) {
            Log("Created %zu native building instance(s) + %zu LOD instance(s) (skipped: %zu outside radius, %zu over cap; limits: MaxInstances=%d InstanceRadius=%.1f)",
                m_entities.size(), m_lodEntities.size(), m_skippedRadius, m_skippedCap, g_maxInstances, g_instanceRadius);
            return true;
        }
        return false;
    }

    size_t LodModelCount() const {
        size_t n = 0;
        for (const ModelDef& m : m_models) if (m.lodLoaded) ++n;
        return n;
    }

    void ReleaseModelPins() {
        // VC 1.0 full shutdown: world is gone, model/TXD tables are still alive.
        m_waitingForPools = true;
        for (ModelDef& model : m_models) {
            if (model.nativeInfo && CModelInfo::GetModelInfo(model.id) == model.nativeInfo) model.nativeInfo->RemoveRef();
            if (model.lodInfo && CModelInfo::GetModelInfo(model.lodId) == model.lodInfo) model.lodInfo->RemoveRef();
            model.nativeInfo = nullptr;
            model.lodInfo = nullptr;
        }
        g_ownedModelInfos.clear();
        g_smModelIds.clear();
        g_fixedRenderRangeModelIds.clear();
        Log("Released external model pins before full model shutdown epoch=%u; held TXD pins=%zu",
            m_poolEpoch, m_txdSlots.size());
    }

    void ReleaseTxdPinsAfterModelShutdown() {
        // Each model's atomic releases a dictionary ref during CModelInfo::ShutDown.
        // Keep our refs until then to keep file-loaded dictionaries out of CStreaming.
        // The native CTxdStore::GameShutdown sweep owns destruction of zero-ref slots.
        const auto* const pool = CTxdStore::ms_pTxdPool;
        size_t released = 0, zeroRefs = 0;
        for (const auto& pin : m_txdSlots) {
            const int slot = pin.second;
            if (!pool || slot < 0 || slot >= pool->m_nSize ||
                pool->m_byteMap[slot].bEmpty) continue;
            const int refs = CTxdStore::GetNumRefs(slot);
            if (refs <= 0) continue;
            CTxdStore::RemoveRefWithoutDelete(slot);
            ++released;
            if (refs == 1) ++zeroRefs;
        }
        Log("Released external TXD pins after full model shutdown epoch=%u: %zu/%zu released, %zu zero-ref slots for TXD store cleanup",
            m_poolEpoch, released, m_txdSlots.size(), zeroRefs);
        m_txdSlots.clear();
    }

    void ResetWorldState(bool waitingForPools) {
        Log("World pool reset epoch=%u native=%zu lod=%zu waiting=%d", m_poolEpoch,
            m_entities.size(), m_lodEntities.size(), waitingForPools ? 1 : 0);
        m_grassTrailCount = 0;
        m_grassTrailLastTick = 0;
        m_lastPusherPacket.clear();
        ++m_poolEpoch;
        // Full shutdown already destroyed entities and model infos: never dereference or delete them here.
        m_entities.clear(); m_lodEntities.clear(); m_lodPairs.clear();
        m_offscreenLodPairs.clear();
        m_distanceCandidates.clear();
        m_previousDistanceCandidates.clear();
        m_distanceCandidatesDirty = true;
        m_models.clear(); m_placements.clear(); m_colModels.clear(); m_txdSlots.clear();
        g_ownedModelInfos.clear();
        g_smModelIds.clear();
        g_fixedRenderRangeModelIds.clear();
        // CachedTexture owns the creation reference; model-material references are independent.
        for (const TextureSlot& slot : g_textureCache) if (slot.tex) RwTextureDestroy(slot.tex);
        g_textureCache.clear();
        m_loaded = false; m_setupComplete = false; m_modelsLoaded = false;
        m_frames = 0; m_createIndex = 0; m_skippedRadius = 0; m_skippedCap = 0;
        m_visibilityDirty = false; m_restartPending = false;
        m_waitingForPools = waitingForPools;
        m_buildingPool = waitingForPools ? nullptr : CPools::ms_pBuildingPool;
        m_buildingObjects = m_buildingPool ? m_buildingPool->m_pObjects : nullptr;
        m_buildingSlots = m_buildingPool ? m_buildingPool->m_byteMap : nullptr;
    }

    void RefreshAfterRestart() {
        // restartGameEvent occurs before GenericLoad; perform game work only on the next process frame.
        m_restartPending = false;
        size_t kept = 0;
        for (BuildingRef& ref : m_entities) if (ref.Resolve(m_poolEpoch)) ++kept;
        for (BuildingRef& ref : m_lodEntities) if (ref.Resolve(m_poolEpoch)) ++kept;
        for (ModelDef& model : m_models) {
            if (model.loaded && CModelInfo::GetModelInfo(model.id) == model.nativeInfo
                && model.nativeInfo && model.nativeInfo->m_apAtomics[0]) RegisterStreamedModel(model.id);
            if (model.lodLoaded && CModelInfo::GetModelInfo(model.lodId) == model.lodInfo
                && model.lodInfo && model.lodInfo->m_apAtomics[0]) RegisterStreamedModel(model.lodId);
        }
        m_visibilityDirty = true;
        Log("Streaming restart epoch=%u retained=%zu: existing buildings reused", m_poolEpoch, kept);
    }

public:
    bool OffscreenLodEnabled() const { return g_lodEnabled && m_offscreenLod; }

    static bool OffscreenCameraReady(RwCamera* camera) {
        // The caller validates once for the scan and again after BeginUpdate for drawing.
        if (!camera || camera->projectionType != rwPERSPECTIVE || !camera->frameBuffer ||
            !RwCameraGetFrame(camera) || !std::isfinite(camera->nearPlane) ||
            !std::isfinite(camera->farPlane) ||
            !(camera->nearPlane > 0.0f && camera->farPlane > camera->nearPlane))
            return false;
        for (const auto& frustumPlane : camera->frustumPlanes) {
            const auto& normal = frustumPlane.plane.normal;
            const float lengthSquared = normal.x * normal.x + normal.y * normal.y + normal.z * normal.z;
            if (!(lengthSquared > 0.98f && lengthSquared < 1.02f) || !std::isfinite(frustumPlane.plane.distance))
                return false;
        }
        return true;
    }

    CBuilding* OffscreenLodFor(CBuilding* nearEntity, RwCamera* camera, size_t& pairIndex) {
        if (!CanChooseOffscreenLod(nearEntity, camera)) return nullptr;
        const auto found = m_offscreenLodPairs.find(nearEntity);
        if (found == m_offscreenLodPairs.end()) return nullptr;
        pairIndex = found->second;
        return CheckOffscreenLodPair(nearEntity, camera, m_lodPairs[pairIndex]);
    }

    bool OffscreenLodStillMatches(CBuilding* nearEntity, CBuilding* lod, RwCamera* camera, size_t pairIndex) {
        return CanChooseOffscreenLod(nearEntity, camera) && pairIndex < m_lodPairs.size() &&
            CheckOffscreenLodPair(nearEntity, camera, m_lodPairs[pairIndex]) == lod;
    }

private:
    bool CanChooseOffscreenLod(CBuilding* nearEntity, RwCamera* camera) const {
        return OffscreenLodEnabled() && m_vegetationEnabled && !m_visibilityDirty &&
            !m_waitingForPools && !m_restartPending && nearEntity &&
            camera && camera == TheCamera.m_pRwCamera;
    }

    static bool AtomicOutsideFrustum(RwCamera* camera, RwObject* object) {
        if (!object || object->type != rpATOMIC) return false;
        auto* atomic = reinterpret_cast<RpAtomic*>(object);
        if (!RpAtomicGetFrame(atomic)) return false;
        const auto* bound = RpAtomicGetWorldBoundingSphere(atomic);
        if (!bound || !std::isfinite(bound->center.x) || !std::isfinite(bound->center.y) ||
            !std::isfinite(bound->center.z) || !std::isfinite(bound->radius) || !(bound->radius > 0.0f))
            return false;
        constexpr float kFrustumPadding = 1.0f;
        RwSphere padded = *bound;
        padded.radius += kFrustumPadding;
        return RwCameraFrustumTestSphere(camera, &padded) == rwSPHEREOUTSIDE;
    }

    CBuilding* CheckOffscreenLodPair(CBuilding* nearEntity, RwCamera* camera, LodVisibilityPair& pair) {
        if (pair.nearEntity.Resolve(m_poolEpoch) != nearEntity || !nearEntity->bIsVisible ||
            nearEntity->bIsBigBuilding || !m_placements[pair.placementIndex].densityVisible)
            return nullptr;

        // Only replace the regular near representation, never either draw in the fade band.
        const float distanceSquared = (TheCamera.GetPosition() - nearEntity->pos).MagnitudeSqr();
        if (!(pair.nearDistance > 0.0f && distanceSquared < pair.nearDistance * pair.nearDistance))
            return nullptr;

        CBuilding* lod = pair.lodEntity.Resolve(m_poolEpoch);
        if (!lod || !lod->bIsBigBuilding || lod->m_nAreaCode != nearEntity->m_nAreaCode || lod->bIsVisible ||
            (lod->m_pRwObject && lod->m_pRwObject->type != rpATOMIC))
            return nullptr;
        CBaseModelInfo* info = CModelInfo::GetModelInfo(lod->m_nModelIndex);
        if (!info || !owns_model(info) || info->GetModelType() != MODEL_INFO_SIMPLE)
            return nullptr;
        const auto* model = static_cast<CSimpleModelInfo*>(info);
        if (!model->m_apAtomics[0] || !RpAtomicGetGeometry(model->m_apAtomics[0]) || model->m_nFlags.bDrawLast ||
            model->m_nFlags.bAdditiveRender || model->m_nFlags.bNoZbufferWrite)
            return nullptr;

        // The bounds use the live frustum, including any rotation since scanning.
        if (!AtomicOutsideFrustum(camera, nearEntity->m_pRwObject) ||
            (lod->m_pRwObject && !AtomicOutsideFrustum(camera, lod->m_pRwObject)))
            return nullptr;

        // The alternate submission omits the native PreRender pass for these entities.
        // Keep the original path for models that depend on its matrix or light effects.
        const auto* nearInfo = CModelInfo::GetModelInfo(nearEntity->m_nModelIndex);
        if (!nearInfo || nearInfo->m_nNum2dEffects || info->m_nNum2dEffects ||
            nearEntity->HasPreRenderEffects() || lod->HasPreRenderEffects())
            return nullptr;
        return lod;
    }

public:
    void VisitFixedRangeNear(bool (*visit)(CBuilding*)) {
        if (g_fixedRenderRangeModelIds.empty()) return;
        for (const size_t index : m_distanceCandidates) {
            LodVisibilityPair& pair = m_lodPairs[index];
            if (!pair.fixedRenderRange) continue;
            CBuilding* entity = pair.nearEntity.Resolve(m_poolEpoch);
            if (entity && entity->bIsVisible && !visit(entity)) return;
        }
    }

    static bool ReplaceIniKeyBytesPreservingEncoding(const std::filesystem::path& file,
                                                     std::string_view targetSection,
                                                     std::string_view key,
                                                     std::string_view newValue) {
        std::ifstream in(file, std::ios::binary);
        if (!in) return false;
        std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        if (content.empty()) return false;

        std::string currentSection;
        size_t pos = 0;
        bool replaced = false;
        while (pos < content.size()) {
            size_t eol = content.find('\n', pos);
            const size_t lineEnd = (eol == std::string::npos) ? content.size() : eol;
            size_t trimEnd = lineEnd;
            while (trimEnd > pos && content[trimEnd - 1] == '\r') --trimEnd;
            std::string_view line(content.data() + pos, trimEnd - pos);

            size_t first = 0;
            while (first < line.size() && (line[first] == ' ' || line[first] == '\t')) ++first;
            size_t last = line.size();
            while (last > first && (line[last - 1] == ' ' || line[last - 1] == '\t')) --last;
            std::string_view trimmed = line.substr(first, last - first);

            if (trimmed.size() >= 2 && trimmed.front() == '[' && trimmed.back() == ']') {
                currentSection.assign(trimmed.substr(1, trimmed.size() - 2));
                std::transform(currentSection.begin(), currentSection.end(), currentSection.begin(), density::lower);
            } else if (!trimmed.empty() && trimmed.front() != ';' && trimmed.front() != '#' &&
                       currentSection == targetSection) {
                const size_t eq = trimmed.find('=');
                if (eq != std::string_view::npos) {
                    std::string_view k = trimmed.substr(0, eq);
                    while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.remove_suffix(1);
                    if (k.size() == key.size() &&
                        std::equal(k.begin(), k.end(), key.begin(),
                                   [](char a, char b) { return density::lower(a) == density::lower(b); })) {
                        std::string replacement(key);
                        replacement += '=';
                        replacement.append(newValue);
                        content.replace(pos, trimEnd - pos, replacement);
                        replaced = true;
                        break;
                    }
                }
            }
            if (eol == std::string::npos) break;
            pos = eol + 1;
        }
        if (!replaced) return false;

        std::filesystem::path tmp = file;
        tmp += L".tmp";
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.close();
        if (!out) {
            DeleteFileW(tmp.c_str());
            return false;
        }
        if (!MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(tmp.c_str());
            return false;
        }
        return true;
    }

    static std::string MaybeUpgradeLegacyDensityExempt(const std::string& ini, std::string raw, bool initialLoad) {
        if (!initialLoad || coreini::previewReader.load() != nullptr) return raw;
        static constexpr std::string_view kLegacyV0 =
            "hedge,flower,ivy,group=intd_docks_podocarpus,group=haiti_pharmacy";
        static constexpr std::string_view kLegacyV1 =
            "hedge,flower,ivy,group=intd_docks_podocarpus,group=haiti_pharmacy,"
            "pharmacy_shelf,pharm_shelf,ph_shelf,displaycase,shop_disp1,"
            "jewelrydisplay,jewelrycurve,chaindisplay,manndisplay";
        static constexpr std::string_view kDefaultV2 =
            "hedge,flower,ivy,group=intd_docks_podocarpus,group=haiti_pharmacy,"
            "pharmacy_shelf,pharm_shelf,ph_shelf,displaycase,shop_disp1,"
            "jewelrydisplay,jewelrycurve,chaindisplay,manndisplay,"
            "ff_worktop,ff_cooker,ff_fryer,ff_stand02,pizza_oven,pizzawarm,pizza_dispf,"
            "prop_micro,ff_microw,fridge,donutcase,shelve,shlf2_cab,shlf3_cab,shlf4_cab,"
            "shlf5_till,vend_snak,vend_soda,gap_counter,gap_table,gap_stand,shoestand,"
            "venice_counter,man_sdr_tables,med_office5_de,ceilingsquare,gen_doorext,"
            "adam_v_door,petroldoor,cj_mlight,sconce2";
        const std::string canon = density::canonical(raw);
        if (canon != kLegacyV0 && canon != kLegacyV1) return raw;
        const auto loc = coreini::resolve(ini, L"Settings");
        std::string sec = coreini::asciiSection(loc.section);
        std::transform(sec.begin(), sec.end(), sec.begin(), density::lower);
        ReplaceIniKeyBytesPreservingEncoding(loc.path, sec, "DensityExemptModels", kDefaultV2);
        return std::string(kDefaultV2);
    }

    void ReloadEnabled() {
        const auto ini = IniPath();
        m_vegetationEnabled = IsTrue(ReadString(ini, "Settings", "Enabled", "on").c_str(), true);
        m_offscreenLod = IsTrue(ReadString(ini, "Lod", "OffscreenLod", "off").c_str());
        m_density = density::clamp(ReadFloat(ini, "Settings", "Density", 1.0f));
        const std::string exemptRaw = MaybeUpgradeLegacyDensityExempt(
            ini, ReadString(ini, "Settings", "DensityExemptModels", ""), !m_initialStateRead);
        ReadDensityExemptions(exemptRaw, m_densityExemptModels, m_densityExemptGroups);
        m_grassPushersEnabled = IsTrue(ReadString(ini, "Interaction", "Enabled", "on").c_str(), true);
        m_grassTrailIntervalMs = static_cast<DWORD>((std::max)(1, ReadInt(ini, "Interaction", "TrailIntervalMs", 120)));
        m_grassTrailLifeSeconds = (std::max)(0.05f, ReadFloat(ini, "Interaction", "TrailLifeSeconds", 1.2f));
        m_initialStateRead = true;
        m_visibilityDirty = true;
    }
    VegetationIPLPlugin() {
        m_modelShutdown.before += [this] { ReleaseModelPins(); };
        m_modelShutdown.after += [this] { ReleaseTxdPinsAfterModelShutdown(); };
        Events::shutdownPoolsEvent += [this] { ResetWorldState(true); };
        Events::initPoolsEvent += [this] { ResetWorldState(false); };
        Events::restartGameEvent += [this] { m_restartPending = true; };
        Events::gameProcessEvent += [this] { Process(); };
    }
    void Process() {
        PollToggleHotkey();
        auto* pool = CPools::ms_pBuildingPool;
        if (m_waitingForPools || !pool || !pool->m_pObjects || !pool->m_byteMap) return;
        if (pool != m_buildingPool || pool->m_pObjects != m_buildingObjects || pool->m_byteMap != m_buildingSlots) {
            ResetWorldState(false);
        }
        if (m_restartPending) RefreshAfterRestart();
        UpdateNativeLodDistances();
        if (m_visibilityDirty) ApplyVegetationVisibility();
        PublishGrassPushers();
        if (m_loaded) {
            ApplyDistanceVisibility();
            return;
        }
        if (m_setupComplete) {
            if (!m_modelsLoaded) LoadReferencedModels();
            if (m_modelsLoaded && CreateInstancesBatch(64)) m_loaded = true;
            ApplyDistanceVisibility();
            return;
        }
        if (++m_frames < 3) return;
        m_ini = IniPath(); m_root.assign(MAX_PATH, '\0'); char root[MAX_PATH]{}; RootPath(root, sizeof(root)); m_root = root;
        if (!m_initialStateRead) {
            ReloadEnabled();
            Log("F5 toggles vegetation; initial state=%s", m_vegetationEnabled ? "enabled" : "disabled");
        }
        m_mapDir = Join(m_root, ReadString(m_ini, "Paths", "MapDir", "VCRTXRemix\\Map IPL"));
        m_modelDir = Join(m_root, ReadString(m_ini, "Paths", "ModelDir", "VCRTXRemix\\Models"));
        m_txdDir = ReadString(m_ini, "Paths", "TxdDir", "");
        if (!m_txdDir.empty() && m_txdDir.find(':') == std::string::npos && m_txdDir[0] != '\\' && m_txdDir[0] != '/')
            m_txdDir = Join(m_root, m_txdDir);
        m_textureDir = Join(m_root, ReadString(m_ini, "Paths", "TextureDir", "VCRTXRemix\\Textures\\vegetation"));

        // [Textures] -- image files from disk, no TXD and no CTxdStore involvement.
        // Dir accepts a ';' separated search list; empty = [Paths] TextureDir.
        g_texDirs.clear();
        {
            std::string list = ReadString(m_ini, "Textures", "Dir", "");
            if (list.empty()) list = ReadString(m_ini, "Paths", "TextureDir", "VCRTXRemix\\Textures\\vegetation");
            char raw[2048]{}; strncpy_s(raw, list.c_str(), _TRUNCATE); char* ctx = nullptr;
            for (char* tok = strtok_s(raw, ";", &ctx); tok; tok = strtok_s(nullptr, ";", &ctx)) {
                std::string d = Trim(tok);
                if (d.empty()) continue;
                bool absolute = d.find(':') != std::string::npos || d[0] == '\\' || d[0] == '/';
                g_texDirs.push_back(absolute ? d : Join(m_root, d));
            }
        }
        m_textureDir = g_texDirs.empty() ? std::string() : g_texDirs[0];
        g_texEnabled = IsTrue(ReadString(m_ini, "Textures", "Enabled", "off").c_str(), false);
        g_texMaxSize = ReadInt(m_ini, "Textures", "MaxSize", 4096);
        g_texFallback = ReadString(m_ini, "Textures", "Fallback", "");
        g_swapRB = IsTrue(ReadString(m_ini, "Textures", "SwapRedBlue", "off").c_str(), false);
        g_maxDrawDistance = static_cast<float>(ReadFloat(m_ini, "Limits", "MaxDrawDistance", 0.0f));
        g_maxInstances = ReadInt(m_ini, "Limits", "MaxInstances", 0);
        g_instanceRadius = static_cast<float>(ReadFloat(m_ini, "Limits", "InstanceRadius", 0.0f));
        g_lodEnabled = IsTrue(ReadString(m_ini, "Lod", "Enabled", "on").c_str(), true);
        m_nearDistanceFade = g_lodEnabled && IsTrue(ReadString(m_ini, "Lod", "NearDistanceFade", "off").c_str(), false);
        Log("Near distance fade: %s", m_nearDistanceFade ? "native 20 m band" : "off");
        g_lodDistance = static_cast<float>(ReadFloat(m_ini, "Lod", "Distance", 300.0f));
        if (g_lodDistance < 1.0f) g_lodDistance = 1.0f;
        if (g_maxDrawDistance > 0.0f && g_lodDistance > g_maxDrawDistance) {
            Log("LOD distance clamped %.1f -> %.1f ([Limits] MaxDrawDistance)", g_lodDistance, g_maxDrawDistance);
            g_lodDistance = g_maxDrawDistance;
        }
        g_verbose = IsTrue(ReadString(m_ini, "Debug", "Verbose", "off").c_str(), false);
        g_ini = m_ini;
        g_texSuffixes.clear();
        {
            std::string list = ReadString(m_ini, "Textures", "Suffixes",
                "_basecolor.dds,_basecolor.a.rtex.dds,_transmit_basecolor.dds,_transmit_basecolor.a.rtex.dds");
            char raw[1024]{}; strncpy_s(raw, list.c_str(), _TRUNCATE); char* ctx = nullptr;
            for (char* tok = strtok_s(raw, ",;", &ctx); tok; tok = strtok_s(nullptr, ",;", &ctx)) {
                std::string s = Trim(tok); if (!s.empty()) g_texSuffixes.push_back(s);
            }
        }
        if (g_texSuffixes.empty()) g_texSuffixes.push_back("_basecolor.a.rtex.dds");
        {
            std::string dirs;
            for (const std::string& d : g_texDirs) dirs += "[" + d + "]";
            Log("TXD search dir: '%s'", m_txdDir.empty() ? "(models folder only)" : m_txdDir.c_str());
            Log("Image fallback: enabled=%d dirs=%s suffixes=%zu fallback='%s' maxSize=%d swapRedBlue=%d",
                g_texEnabled ? 1 : 0, dirs.c_str(), g_texSuffixes.size(), g_texFallback.c_str(),
                g_texMaxSize, g_swapRB ? 1 : 0);
        }

        // Prototype leftover: the single-model test mode must be opt-in, otherwise a
        // missing [Test] section would silently replace the whole DAT map.
        bool test = IsTrue(ReadString(m_ini, "Test", "Enabled", "off").c_str(), false);
        if (test) { ParseIDE(); AddTestPlacements(); } else { ParseIDE(); ParseDAT(); }
        for (Placement& p : m_placements) {
            const float transform[] = {p.px, p.py, p.pz, p.sx, p.sy, p.sz, p.qx, p.qy, p.qz, p.qw,
                static_cast<float>(p.area)};
            p.densitySample = density::sample(p.model, transform, sizeof(transform) / sizeof(transform[0]));
        }
        ApplyVegetationVisibility();
        m_setupComplete = true;
        // F5 may enable deferred model loading on a later process frame.
        LoadReferencedModels();
        if (m_modelsLoaded && CreateInstancesBatch(64)) m_loaded = true;
        ApplyDistanceVisibility();
    }
};

// ---------------------------------------------------------------------------
// WIC decode -> RwRaster(8888) -> RwTexture. Same path for DDS and PNG.
// ---------------------------------------------------------------------------
static RwTexture* LoadTextureFile(const std::string& path, const char* name) {
    // Windows' WIC DDS decoder refuses every DX10-header file (verified on the
    // Remix asset set: 308 of 380 fail with 0x88982F61 WINCODEC_ERR_COMPONENTNOTFOUND
    // while legacy DXT1/DXT3 load fine). Say so explicitly, then still try, so a
    // host that does support DX10 DDS is used when available.
    {
        FILE* probe = nullptr; fopen_s(&probe, path.c_str(), "rb");
        if (probe) {
            unsigned char hdr[148]{}; size_t got = fread(hdr, 1, sizeof(hdr), probe);
            fclose(probe);
            if (got >= 148 && memcmp(hdr + 84, "DX10", 4) == 0) {
                unsigned dxgi = 0; memcpy(&dxgi, hdr + 128, sizeof(dxgi));
                Log("Note: %s uses a DX10 header (dxgiFormat=%u); WIC cannot decode those here",
                    path.c_str(), dxgi);
            }
        }
    }

    WCHAR wpath[MAX_PATH]{};
    if (MultiByteToWideChar(CP_ACP, 0, path.c_str(), -1, wpath, MAX_PATH) == 0) return nullptr;

    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool needUninit = (hrCo == S_OK || hrCo == S_FALSE);

    RwTexture* result = nullptr;
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    do {
        if (CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                             IID_PPV_ARGS(&factory)) != S_OK) break;
        if (factory->CreateDecoderFromFilename(wpath, nullptr, GENERIC_READ,
                                               WICDecodeMetadataCacheOnLoad, &decoder) != S_OK) break;
        if (decoder->GetFrame(0, &frame) != S_OK) break;
        UINT w = 0, h = 0;
        if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0) break;
        if (w > (UINT)g_texMaxSize || h > (UINT)g_texMaxSize) {
            Log("Texture rejected (%ux%u > MaxSize %d): %s", w, h, g_texMaxSize, path.c_str());
            break;
        }
        if (factory->CreateFormatConverter(&conv) != S_OK) break;
        if (conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                             nullptr, 0.0, WICBitmapPaletteTypeCustom) != S_OK) break;
        std::vector<unsigned char> buf(static_cast<size_t>(w) * h * 4);
        if (conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(buf.size()), buf.data()) != S_OK) break;
        RwRaster* raster = RwRasterCreate(static_cast<RwInt32>(w), static_cast<RwInt32>(h), 32,
                                          rwRASTERTYPETEXTURE | rwRASTERFORMAT8888);
        if (!raster) break;
        unsigned char* mem = RwRasterLock(raster, 0, rwRASTERLOCKWRITE);
        if (!mem) { RwRasterDestroy(raster); break; }
        const unsigned char* src = buf.data();
        unsigned char* dst = mem;
        for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
            if (g_swapRB) {
                dst[0] = src[2]; dst[1] = src[1]; dst[2] = src[0];
            } else {
                dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; // BGRA straight through
            }
            dst[3] = src[3];
            src += 4; dst += 4;
        }
        RwRasterUnlock(raster);
        result = RwTextureCreate(raster);
        if (!result) RwRasterDestroy(raster);
    } while (0);

    if (conv) conv->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (factory) factory->Release();
    if (needUninit) CoUninitialize();

    if (result) {
        RwTextureSetName(result, name ? name : "");
        Log("Texture loaded %dx%d into RwTexture %p: %s",
            result->raster ? result->raster->width : 0,
            result->raster ? result->raster->height : 0,
            static_cast<void*>(result), path.c_str());
    }
    return result;
}

// One RwTexture per file, reused by every material/instance that asks for it.
static RwTexture* CachedTexture(const std::string& path, const char* name) {
    for (const TextureSlot& slot : g_textureCache)
        if (_stricmp(slot.file.c_str(), path.c_str()) == 0) return slot.tex;
    RwTexture* tex = LoadTextureFile(path, name);
    if (tex) g_textureCache.push_back(TextureSlot{ path, tex });
    return tex;
}

static VegetationIPLPlugin* embedded=nullptr;
void install() {
    // All startup ASIs are loaded by initRw. Register only a single owner of
    // model IDs, world entities, pool hooks and the F5 window subclass.
    if (GetModuleHandleW(L"VegetationIPL.asi")) return;
    static VegetationIPLPlugin plugin;
    embedded=&plugin;
}
bool available() { return embedded!=nullptr; }
bool offscreen_lod_enabled() { return embedded && embedded->OffscreenLodEnabled(); }
bool offscreen_lod_camera_ready(RwCamera* camera) {
    return VegetationIPLPlugin::OffscreenCameraReady(camera);
}
CBuilding* offscreen_lod_for(CBuilding* nearEntity, RwCamera* camera, size_t& pairIndex) {
    return embedded ? embedded->OffscreenLodFor(nearEntity, camera, pairIndex) : nullptr;
}
bool offscreen_lod_still_matches(CBuilding* nearEntity, CBuilding* lod, RwCamera* camera, size_t pairIndex) {
    return embedded && embedded->OffscreenLodStillMatches(nearEntity, lod, camera, pairIndex);
}
void visit_fixed_range_near(bool (*visit)(CBuilding*)) {
    if (embedded) embedded->VisitFixedRangeNear(visit);
}
void reloadSettings() { if (embedded) embedded->ReloadEnabled(); }
void reloadEnabled() { reloadSettings(); }
}
