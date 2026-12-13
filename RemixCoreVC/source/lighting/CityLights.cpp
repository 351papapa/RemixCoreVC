#include "CityLights.h"
#include "Remix2DFXBridge.h"
#include "Original2DFXSize.h"
#include "CoreIni.h"
#include "Config.h"
#include "Utils.h"
#include "RemixLights.h"
#include "CoronaBoard.h"
#include "LocalStarburst.h"
#include "GameLogPath.h"
#include "ModuleLogSwitch.h"
#include "LightSourceLog.h"
#include "NativeIplLive.h"

#include "CGame.h"
#include "CClock.h"
#include "CTimer.h"
#include "CModelInfo.h"
#include "CBaseModelInfo.h"
#include "CVehicleModelInfo.h"
#include "CPools.h"
#include "CBuilding.h"
#include "CObject.h"
#include "CEntity.h"
#include "CVehicle.h"
#include "CAutomobile.h"
#include "CCamera.h"
#include "CScene.h"
#include "Stock2DFXTrafficMath.h"
#pragma comment(lib, "advapi32.lib")

#include <cstdio>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <cerrno>
#include <algorithm>
#include <new>
#include <cstdarg>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <string>
#include <wincrypt.h>

// BridgeClient.inc and Stock2DFXTraffic.inc are included below the shared
// state declarations and emit diagnostics during their inline functions.
// Declare the logger before those includes; its definition remains in the
// helper section below so the existing log throttling is preserved.
static void CityLog(const char* fmt, ...);

// ============================================================
// Config (loaded from [CityLights] in RTXLights.ini, see IniConfig.cpp)
// ============================================================

// Native coronas / pointlights only exist near the player; lamps beyond this
// distance can never collide with them, so we skip the dedup checks there.
static const float kCityDedupNearDist = 700.0f;
static const float kCityMaxWorldZ = 1100.0f;
// "oricoord=ox,oy,oz" relocation: an original light source within this
// distance of the marker position counts as present and is replaced by the
// dat line's own light (same radius as [RectLights] MatchRadius).
static const float kOricoorMatchRadius = 3.0f;

// ============================================================
// Structures
// ============================================================
struct CityLampDef {
    float offX, offY, offZ;
    uint8_t r, g, b, a;
    float customSize;
    float drawDist;
    int coronaShowMode;
    int noDistance;
    int drawSearchlight;
    // Per-model on/off hours (dat columns "TimeOn TimeOff", sourced from the
    // IDE tobj entries when the dat was generated). (19, 7) = default window,
    // which keeps the legacy 19:00-07:00 gate and its alpha ramp.
    int timeOn = 19;
    int timeOff = 7;
    // World area id from the trailing "area=<id>" marker. 0 = outdoor;
    // non-zero = interior: the lamp ignores its time window (always lit) and
    // only exists while the player's CGame::currArea matches this id.
    int areaId = 0;
};

struct CityLamp {
    uint64_t nativeIplRecord = 0;
    bool sourceIsProvider = false;
    bool fromBridge = false;
    float rawCorona = 0.0f, rawPoint = 0.0f;
    uintptr_t entity;
    uint16_t modelIndex;
    int defIndex;
    float x, y, z;
    bool facingEW;
    int frameSeen;
    uint8_t bridgeHasEffect = 0, bridgeLit = 1, bridgeState = 3, bridgeType = 0xFF;
    bool bridgeTraffic = false;
    uint32_t bridgeRgba = 0;
};

struct CityAddCorona {
    int sourceLine = 0;
    bool bridgeDuplicate = false;
    bool drawCorona = false;
    float x, y, z;
    uint8_t r, g, b, a;
    float customSize;
    float drawDist;
    int coronaShowMode;
    int noDistance;
    // Same per-model tobj window as CityLampDef (see there).
    int timeOn = 19;
    int timeOff = 7;
    // Same world area id semantics as CityLampDef::areaId (see there).
    int areaId = 0;
    // "oricoord=ox,oy,oz" relocation marker. When a light source (another dat
    // corona, a native corona, or a pointlight) exists within
    // kOricoorMatchRadius of the original position, that source is suppressed
    // for the frame and this line's light is emitted at its own X Y Z instead.
    bool hasOricoor = false;
    float oriX = 0.f, oriY = 0.f, oriZ = 0.f;
    // "rad=<float>" explicit radiance override for the brightest channel
    // (see CityMetaTokens). 0 = use legacy [CityLights] RadianceScale path.
    bool hasRad = false;
    float rad = 0.f;
    // Optional canonical-row comment tag. Absent/invalid keeps the shape's
    // existing default; explicit zero disables only this light's volumetrics.
    bool hasVolumetric = false;
    float volumetric = 0.f;
    // Optional canonical-row comment tag: @spot=dx,dy,dz,coneDeg[,coneSoft[,focusExp]]
    // emits a shaped sphere spotlight and bypasses near-corona dedup.
    bool hasSpot = false;
    float spotDirX = 0.f, spotDirY = 0.f, spotDirZ = -1.f;
    float spotConeDeg = 15.f, spotConeSoft = 0.f, spotFocusExp = 0.f;
    // Optional canonical-row comment tag: @clubspot=<model>,<effect>
    // assigns the club-spotlight Remix handle namespace (0x5643434c42000000 | model<<8 | effect)
    // so NUMOS finite additive beam rendering recognizes the fixture.
    bool hasClubSpot = false;
    uint16_t clubModel = 0;
    uint8_t clubEffect = 0;
    char section[48] = { 0 };
    bool streetFixture = false;
};

// ============================================================
// Global State
// ============================================================
static std::unordered_map<uint16_t, std::vector<CityLampDef>> g_cityDefs;
static std::vector<uint8_t> g_cityModelBits;                    // 1 bit per model id (fast reject)
static std::vector<CityAddCorona> g_cityAddCoronas;
// NoDistance=0 hysteresis: per-corona distance at which the light is allowed
// to reappear after the player approached it (see kCityNearFadeReappearDist).
static std::vector<float> g_cityAddCoronaHideDist;
static std::unordered_map<uintptr_t, std::vector<CityLamp>> g_cityLamps;
static std::vector<std::string> g_cityPendingNames;
static std::vector<std::vector<CityLampDef>> g_cityPendingDefs;
static int g_cityResolveAttempts = 0;
static int g_cityFrameStamp = 0;
static int s_cityLamppostEntities = 0;   // entities matched to a lamp model this frame
static int s_cityEmitted = 0;            // lamps actually submitted this frame
static int s_cityBuildings = 0;          // building-pool slots iterated
static int s_cityObjects = 0;            // object-pool slots iterated
static bool g_cityParsed = false;
static bool g_cityReady = false;
static bool g_cityFullWorldDat = false;
// Building/object lamp attachment is mostly static. Scanning both pools every
// render frame costs thousands of pool reads and matrix transforms; refresh on
// a bounded cadence or when the camera/area changes.
static int g_cityLastScanFrame = -100000;
static int g_cityLastScanArea = -999;
static RwV3d g_cityLastScanCam = { 0.f, 0.f, 0.f };
static bool g_cityHaveScan = false;
static constexpr int kCityScanIntervalFrames = 30;
static constexpr float kCityScanMoveSqr = 64.0f;

// oricoord= relocation state, rebuilt every frame by CityBuildOricoorState()
// and consumed by the additional-corona loop (dat lines) and by SubmitAll
// (native coronas / pointlights via CityLights_Suppresses*).
static std::unordered_set<unsigned int> g_oricoSuppressedCoronas;
static std::unordered_set<int>          g_oricoSuppressedPointLights;
static std::vector<uint8_t> g_oricoFound;          // line's original was found
static std::vector<uint8_t> g_oricoSuppressedAdd;  // dat corona replaced
static int s_oricoMatched = 0;                     // lines with original found

// ============================================================
// Disk-sentinel takeover state
// ============================================================
// Additional rows whose colour exactly matches a [DiskLights] sentinel act as
// implicit takeover rows: while a native corona exists within 3 m of such a
// row, the native is suppressed and the row's own (sentinel coloured) light
// is emitted instead - so lamp posts / billboards stay DiskLights near the
// player even when the engine registers their corona with the ORIGINAL IDE
// colour (unmodified IDEs) that no longer matches the sentinel.
static const float kDiskGridCell = 10.0f;
static std::unordered_map<uint64_t, std::vector<int>> s_diskRowGrid;
static bool s_diskGridBuilt = false;
static int s_diskSentinelRows = 0;
static std::vector<uint8_t> g_diskTakeover;         // per-row, rebuilt each frame

// Optional Project2DFX provider bridge. The DAT path remains authoritative when
// the provider is absent; when it is present, @2dfx rows and native duplicates
// are claimed only for records the provider actually supplies.
#include "Stock2DFXTraffic.inc"
#include "BridgeClient.inc"

// Provider-owned lamps still need to suppress the native source near the
// player.  Keep this state separate from the DAT pool cache so the provider
// snapshot can be refreshed without forcing a full building/object rescan.
static std::unordered_set<uint64_t> g_bridgeNativeTakeover;
static std::unordered_map<uint64_t, float> g_bridgeHideDistance;

// Read the original IDE 2DFX size for DAT model rows when the provider did not
// supply a raw snapshot.  This is the fallback used by the old RTXLights bridge
// and prevents a provider/DAT handoff from changing light radius unexpectedly.
static void CityReadOriginalSizes(CityLamp& lamp, const CityLampDef& def) {
    lamp.fromBridge = false;
    lamp.rawCorona = lamp.rawPoint = 0.0f;
    auto mi = CModelInfo::GetModelInfo(lamp.modelIndex);
    if (!mi) return;
    const unsigned char* match = nullptr;
    for (int j = 0; j < mi->m_nNum2dEffects; ++j) {
        auto bytes = reinterpret_cast<const unsigned char*>(mi->Get2dEffect(j));
        if (!bytes || bytes[0x10] != 0) continue;
        auto pos = reinterpret_cast<const float*>(bytes);
        const float x = pos[0] - def.offX;
        const float y = pos[1] - def.offY;
        const float z = pos[2] - def.offZ;
        if (x * x + y * y + z * z < 0.0025f) {
            if (match) return;
            match = bytes;
        }
    }
    if (!match) return;
    lamp.fromBridge = true;
    lamp.rawCorona = *reinterpret_cast<const uint32_t*>(match + 0x2c)
        ? *reinterpret_cast<const float*>(match + 0x1c) : 0.0f;
    lamp.rawPoint = *reinterpret_cast<const float*>(match + 0x18);
}

static void BridgeNativeTakeover(int area, bool outdoor) {
    g_bridgeNativeTakeover.clear();
    std::unordered_map<uint64_t, std::vector<size_t>> grid;
    for (size_t i = 0; i < g_bridgeLamps.size(); ++i) {
        if (g_bridgeClaimed.count(i)) continue;
        auto& lamp = g_bridgeLamps[i];
        if (nativeipl::live::isRecordSuppressed(lamp.nativeIplRecord)) continue;
        auto dit = g_cityDefs.find(lamp.modelIndex);
        if (dit == g_cityDefs.end() || lamp.defIndex < 0 ||
            static_cast<size_t>(lamp.defIndex) >= dit->second.size()) continue;
        auto& def = dit->second[lamp.defIndex];
        if (def.areaId == 0 ? !outdoor : area != def.areaId) continue;
        if (!CClock::GetIsTimeInRange(def.timeOn, def.timeOff)) continue;
        if (!FindDiskPresetPublic(def.r, def.g, def.b) && (def.r || def.g || def.b)) continue;
        grid[BridgeCell(static_cast<int>(floorf(lamp.x / 4.0f)),
                        static_cast<int>(floorf(lamp.y / 4.0f)))].push_back(i);
    }
    auto match = [&](float x, float y, float z, auto mark) {
        const int cx = static_cast<int>(floorf(x / 4.0f));
        const int cy = static_cast<int>(floorf(y / 4.0f));
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dy = -1; dy <= 1; ++dy) {
                auto it = grid.find(BridgeCell(cx + dx, cy + dy));
                if (it == grid.end()) continue;
                for (auto i : it->second) {
                    auto& lamp = g_bridgeLamps[i];
                    const float ax = x - lamp.x, ay = y - lamp.y, az = z - lamp.z;
                    if (ax * ax + ay * ay + az * az < 0.04f) {
                        mark();
                        g_bridgeNativeTakeover.insert(
                            BridgeKey(static_cast<uint32_t>(lamp.entity), lamp.modelIndex,
                                      static_cast<uint32_t>(lamp.defIndex)));
                    }
                }
            }
        }
    };
    for (auto& corona : g_collectedCoronas)
        if (corona.id > 2)
            match(corona.x, corona.y, corona.z,
                  [&]() { g_oricoSuppressedCoronas.insert(corona.id); });
    for (size_t i = 0; i < g_collectedLights.size(); ++i) {
        auto& light = g_collectedLights[i];
        match(light.x, light.y, light.z,
              [&]() { g_oricoSuppressedPointLights.insert(static_cast<int>(i)); });
    }
}

static uint64_t CityDiskGridKey(int gx, int gy) {
    return ((uint64_t)(uint32_t)gx << 32) | (uint32_t)gy;
}

// ============================================================
// Helpers
// ============================================================
// Diagnostic file log (CityLights.log in the game directory).
static void CityLog(const char* fmt, ...) {
    // Gate the two per-frame telemetry lines. They are useful during a short
    // audit, but opening and closing a file twice per frame caused measurable
    // stutter and produced multi-megabyte logs during a normal drive.
    static DWORD lastFrameLog = 0;
    const bool frameTelemetry =
        strncmp(fmt, "[CityLights] gate:", 19) == 0 ||
        strncmp(fmt, "[CityLights] emit:", 19) == 0;
    if (frameTelemetry) {
        const DWORD now = GetTickCount();
        if (now - lastFrameLog < 500)
            return;
        lastFrameLog = now;
    }
    va_list ap;
    va_start(ap, fmt);
    FILE* f = modulelog::open<modulelog::RtxLights>("CityLights.log", "a");
    if (f) {
        vfprintf(f, fmt, ap);
        fputc('\n', f);
        fclose(f);
    }
    va_end(ap);
}

static float Clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

// Time-of-day corona alpha, ported from LODLights::RegisterLODLights
// (evening ramp shifted to 19:00). 19:00 -> 30, 24:00 -> 255, 03:00 -> 255, 07:00 -> 30.
static float CityTimeAlpha(unsigned int nTime) {
    if (nTime >= 19 * 60)
        return 0.75f * (float)nTime - 825.0f;
    if (nTime < 3 * 60)
        return 255.0f;
    return (-15.0f / 16.0f) * (float)nTime + 424.0f;
}

// Blink patterns, ported from LamppostInfo::IsBlinkingNeeded.
// Mode 8 matches native club spotlight FLASH1 phase-staggered strobe.
static bool CityBlink(int type, unsigned int ms, unsigned int phase = 0u) {
    switch (type) {
        case 1: return (ms % 1000) < 500;      // RANDOM_FLASHING
        case 2: return (ms % 2000) < 1000;     // T_1S_ON_1S_OFF
        case 3: return (ms % 4000) < 2000;     // T_2S_ON_2S_OFF
        case 4: return (ms % 6000) < 3000;     // T_3S_ON_3S_OFF
        case 5: return (ms % 8000) < 4000;     // T_4S_ON_4S_OFF
        case 6: return (ms % 10000) < 5000;    // T_5S_ON_5S_OFF
        case 7: return (ms % 10000) < 6000;    // T_6S_ON_4S_OFF
        case 8: return ((ms + phase * 0x80u) & 0x200u) != 0; // CLUB_STROBE
        default: return true;
    }
}

// ============================================================
// DAT loading (mirrors LamppostInfo::LoadDatFile)
// ============================================================
static void CityResolveNames(bool force);
static std::string FindCityDatPath() {
    // Remix extension rows have their own format and must never use the provider DAT.
    const char* candidates[] = {
        "VCRTXRemix\\RemixLodLights.dat",
        "scripts\\RemixLodLights.dat", "RemixLodLights.dat",
        "data\\RemixLodLights.dat", "MODELS\\RemixLodLights.dat",
        nullptr
    };
    for (int i = 0; candidates[i]; i++) {
        const std::string resolved = gameroot::resolveA(candidates[i]);
        FILE* t = fopen(resolved.c_str(), "r");
        if (t) { fclose(t); return resolved; }
    }
    return "";
}

// ============================================================
// tobj time windows now live IN RemixLodLights.dat (trailing
// "TimeOn TimeOff" columns, sourced from data\maps IDE tobj
// entries by the dat generator; 19 7 = default night window).
// ============================================================

// Line metadata markers, extracted before the column dispatch:
//   area=<id>           world area id (0 = outdoor, non-zero = interior)
//   oricoord=ox,oy,oz   original light position to relocate from (see below)
//   oricoor=ox,oy,oz    alias accepted for the same marker
//   rad=<float>         explicit radiance override for the brightest channel.
//                       Emission radiance = (channel/max) * rad * radScale.
//                       Absent -> legacy intensity * [CityLights] RadianceScale.
struct CityMetaTokens {
    int area;
    bool hasOricoor;
    float oriX, oriY, oriZ;
    bool hasRad;
    float rad;
};

// Scan a dat line for metadata tokens. Matched tokens are blanked out so the
// legacy whitespace-separated column count and sscanf dispatch below are
// unaffected. Unknown tokens are left untouched.
static CityMetaTokens CityStripMetaTokens(char* line) {
    CityMetaTokens m = { 0, false, 0.f, 0.f, 0.f, false, 0.f };
    char* p = line;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        char* tok = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (_strnicmp(tok, "area=", 5) == 0) {
            m.area = atoi(tok + 5);
            if (m.area < 0) m.area = 0;
            for (char* q = tok; q < p; q++) *q = ' ';
            continue;
        }
        if (_strnicmp(tok, "oricoord=", 9) == 0 || _strnicmp(tok, "oricoor=", 8) == 0) {
            char* val = strchr(tok, '=');
            if (val && sscanf(val + 1, "%f,%f,%f", &m.oriX, &m.oriY, &m.oriZ) == 3)
                m.hasOricoor = true;
            for (char* q = tok; q < p; q++) *q = ' ';
            continue;
        }
        if (_strnicmp(tok, "rad=", 4) == 0) {
            m.rad = (float)atof(tok + 4);
            m.hasRad = true;
            if (m.rad < 0.f) m.rad = 0.f;
            for (char* q = tok; q < p; q++) *q = ' ';
            continue;
        }
    }
    return m;
}

// ============================================================
// canonical additional_coronas row (17 fixed columns):
//   R G B A  oriX oriY oriZ  outX outY outZ  SIZE BLINK AREA NODIST TIMEON TIMEOFF  RAD
// oriX/Y/Z = "-" sentinel -> brand-new light, emitted at out XYZ with no
//            original source to suppress.
// oriX/Y/Z = numbers       -> suppress any light source within 3 m of the
//            original position (native corona / pointlight / dat row) and
//            emit this light at out XYZ (relocation or in-place replace).
// AREA: 0 = outdoor, 13 = anywhere (AREA_EVERYWHERE), other = that interior.
// RAD: radiance of the brightest channel (max-channel = RAD * radScale).
//      Corona-derived rows: (maxC/255)*CoronaRadianceScale (40); pointlight-
//      derived rows: (maxC/255)*AddLightRadianceScale (10).
// Optional comment metadata: @volumetric=<decimal> overrides the emitted
// sphere/disk/rect volumetric scale. Runtime accepts [0, FLOAT16_MAX), not
// FLOAT16_MAX itself. Invalid or duplicate tags inherit the existing default.
// ============================================================
static bool CityParseVolumetricTag(const char* tag, float& result) {
    static const char prefix[] = "@volumetric=";
    if (strncmp(tag, prefix, sizeof(prefix) - 1) != 0) return false;
    const char* value = tag + sizeof(prefix) - 1;
    const char* p = value;
    if (*p == '+') ++p;
    bool digit = false;
    while (*p >= '0' && *p <= '9') { digit = true; ++p; }
    if (*p == '.') {
        ++p;
        while (*p >= '0' && *p <= '9') { digit = true; ++p; }
    }
    if (!digit) return false;
    if (*p == 'e' || *p == 'E') {
        ++p;
        if (*p == '+' || *p == '-') ++p;
        const char* exponent = p;
        while (*p >= '0' && *p <= '9') ++p;
        if (p == exponent) return false;
    }
    if (*p) return false; // No suffix, hex, NaN/Inf, locale comma or partial parse.
    char* end = nullptr;
    errno = 0;
    const double parsed = std::strtod(value, &end);
    if (errno == ERANGE || end == value || *end || !std::isfinite(parsed) ||
        parsed < 0.0 || parsed >= 65504.0) return false;
    const float scale = static_cast<float>(parsed);
    // Reject overflow-to-boundary and underflow-to-zero during float conversion.
    if (!std::isfinite(scale) || scale >= 65504.f || (parsed > 0.0 && scale == 0.f)) return false;
    result = scale;
    return true;
}

static bool CityParseDecimalToken(const char* value, double& out) {
    const char* p = value;
    if (*p == '+' || *p == '-') ++p;
    bool digit = false;
    while (*p >= '0' && *p <= '9') { digit = true; ++p; }
    if (*p == '.') {
        ++p;
        while (*p >= '0' && *p <= '9') { digit = true; ++p; }
    }
    if (!digit) return false;
    if (*p == 'e' || *p == 'E') {
        ++p;
        if (*p == '+' || *p == '-') ++p;
        const char* exponent = p;
        while (*p >= '0' && *p <= '9') ++p;
        if (p == exponent) return false;
    }
    if (*p) return false;
    char* end = nullptr;
    errno = 0;
    const double parsed = std::strtod(value, &end);
    if (errno == ERANGE || end == value || *end || !std::isfinite(parsed)) return false;
    out = parsed;
    return true;
}

// Optional comment metadata: @spot=dx,dy,dz,coneDeg[,coneSoft[,focusExp]]
// Emits a shaped sphere spotlight oriented along normalized (dx,dy,dz).
static bool CityParseSpotTag(const char* tag, CityAddCorona& c) {
    static const char prefix[] = "@spot=";
    if (strncmp(tag, prefix, sizeof(prefix) - 1) != 0) return false;
    const char* p = tag + sizeof(prefix) - 1;
    double vals[6] = { 0.0 };
    int count = 0;
    while (count < 6) {
        const char* comma = strchr(p, ',');
        char buf[64];
        size_t len = comma ? static_cast<size_t>(comma - p) : strlen(p);
        if (len == 0 || len >= sizeof(buf)) return false;
        memcpy(buf, p, len);
        buf[len] = 0;
        if (!CityParseDecimalToken(buf, vals[count])) return false;
        ++count;
        if (!comma) break;
        p = comma + 1;
    }
    if (count < 4 || strchr(p, ',') != nullptr) return false;
    const double dx = vals[0], dy = vals[1], dz = vals[2];
    const double lenSq = dx * dx + dy * dy + dz * dz;
    if (!std::isfinite(lenSq) || lenSq < 1e-6) return false;
    const double coneDeg = vals[3];
    if (coneDeg < 0.5 || coneDeg > 180.0) return false;
    constexpr double kDegToRad = 0.017453292519943295;
    double coneSoft = (count >= 5)
        ? vals[4]
        : (std::cos(coneDeg * 0.78 * kDegToRad) - std::cos(coneDeg * kDegToRad));
    double focusExp = (count >= 6) ? vals[5] : 0.0;
    if (coneSoft < 0.0 || coneSoft > 2.0 || focusExp < 0.0 || focusExp > 100.0) return false;
    const double invLen = 1.0 / std::sqrt(lenSq);
    c.spotDirX = static_cast<float>(dx * invLen);
    c.spotDirY = static_cast<float>(dy * invLen);
    c.spotDirZ = static_cast<float>(dz * invLen);
    c.spotConeDeg = static_cast<float>(coneDeg);
    c.spotConeSoft = static_cast<float>(coneSoft);
    c.spotFocusExp = static_cast<float>(focusExp);
    return true;
}

static bool CityParseClubSpotTag(const char* tag, uint16_t& modelOut, uint8_t& effectOut) {
    static const char prefix[] = "@clubspot=";
    if (strncmp(tag, prefix, sizeof(prefix) - 1) != 0) return false;
    const char* p = tag + sizeof(prefix) - 1;
    const char* comma = strchr(p, ',');
    if (!comma || strchr(comma + 1, ',') != nullptr) return false;
    char* end1 = nullptr;
    char* end2 = nullptr;
    const long m = std::strtol(p, &end1, 10);
    const long e = std::strtol(comma + 1, &end2, 10);
    if (end1 != comma || end2 == comma + 1 || *end2 != 0) return false;
    if (m <= 0 || m > 65535 || e < 0 || e > 255) return false;
    modelOut = static_cast<uint16_t>(m);
    effectOut = static_cast<uint8_t>(e);
    return true;
}

static float CityAdditionalVolumetric(const CityAddCorona& c, float inherited) {
    // Honor an explicit per-row @volumetric=<scale> tag even in interiors;
    // untagged rows keep area-aware default suppression.
    if (c.hasVolumetric) return c.volumetric;
    return RemixLights_AreaVolumetricScale(c.areaId, CGame::currArea, inherited);
}

static bool CityParseCanonicalRow(char* ln, CityAddCorona& c, bool usdGroup) {
    // A provider-owned row is tagged by the generator with "# @2dfx".  Keep
    // the marker out of the numeric parser but retain the ownership bit for
    // BridgeMapAdditional/CitySubmitAdditional de-duplication.
    c.bridgeDuplicate = strstr(ln, "# @2dfx") != nullptr;
    bool fromUsd = usdGroup;
    bool explicitCorona = false;
    c.hasVolumetric = false;
    c.volumetric = 0.f;
    c.hasSpot = false;
    c.spotDirX = 0.f; c.spotDirY = 0.f; c.spotDirZ = -1.f;
    c.spotConeDeg = 15.f; c.spotConeSoft = 0.f; c.spotFocusExp = 0.f;
    c.hasClubSpot = false;
    c.clubModel = 0;
    c.clubEffect = 0;
    unsigned volumetricTags = 0;
    bool validVolumetric = false;
    unsigned spotTags = 0;
    bool validSpot = false;
    unsigned clubSpotTags = 0;
    bool validClubSpot = false;
    if (char* comment = strchr(ln, '#')) {
        *comment = 0;
        // Explicit per-light provenance survives moving a row out of a generated block.
        char* context = nullptr;
        for (char* tag = strtok_s(comment + 1, " \t\r\n", &context); tag;
             tag = strtok_s(nullptr, " \t\r\n", &context)) {
            if (strcmp(tag, "@usd") == 0) fromUsd = true;
            if (strcmp(tag, "@corona") == 0) explicitCorona = true;
            if (strncmp(tag, "@volumetric=", 12) == 0) {
                ++volumetricTags;
                validVolumetric = CityParseVolumetricTag(tag, c.volumetric);
            }
            if (strncmp(tag, "@spot=", 6) == 0) {
                ++spotTags;
                validSpot = CityParseSpotTag(tag, c);
            }
            if (strncmp(tag, "@clubspot=", 10) == 0) {
                ++clubSpotTags;
                validClubSpot = CityParseClubSpotTag(tag, c.clubModel, c.clubEffect);
            }
        }
    }
    c.hasVolumetric = volumetricTags == 1 && validVolumetric;
    c.hasSpot = spotTags == 1 && validSpot;
    c.hasClubSpot = clubSpotTags == 1 && validClubSpot;
    char* tok[17];
    int n = 0;
    char* p = ln;
    while (n < 17) {
        while (*p == ' ' || *p == '\t' || *p == '\r') p++;
        if (!*p) break;
        tok[n++] = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r') p++;
        if (*p) { *p = 0; p++; }
    }
    if (n != 16 && n != 17) return false;
    c.r = (uint8_t)atoi(tok[0]);
    c.g = (uint8_t)atoi(tok[1]);
    c.b = (uint8_t)atoi(tok[2]);
    c.a = (uint8_t)atoi(tok[3]);
    // ori sentinel: three bare "-" tokens
    if (tok[4][0] == '-' && tok[4][1] == 0 &&
        tok[5][0] == '-' && tok[5][1] == 0 &&
        tok[6][0] == '-' && tok[6][1] == 0) {
        c.hasOricoor = false;
    } else {
        c.hasOricoor = true;
        c.oriX = (float)atof(tok[4]);
        c.oriY = (float)atof(tok[5]);
        c.oriZ = (float)atof(tok[6]);
    }
    c.x = (float)atof(tok[7]);
    c.y = (float)atof(tok[8]);
    c.z = (float)atof(tok[9]);
    c.customSize = (float)atof(tok[10]);
    c.coronaShowMode = atoi(tok[11]);
    c.areaId = atoi(tok[12]);
    c.noDistance = atoi(tok[13]);
    c.timeOn = atoi(tok[14]);
    c.timeOff = atoi(tok[15]);
    if (n == 17) {
        c.hasRad = true;
        c.rad = (float)atof(tok[16]);
        if (c.rad < 0.f) c.rad = 0.f;
    }
    // Only native 2DFX exports encode the sprite type through their 10/40 radiance scales.
    // USDA radiance is artistic input independent of a visible glow.
    const float intensity = (std::max)({c.r, c.g, c.b, uint8_t(1)}) / 255.f;
    const bool pointOnly = c.hasRad && c.rad > 0.f &&
        fabsf(c.rad - intensity * 10.f) < fabsf(c.rad - intensity * 40.f);
    c.drawCorona = explicitCorona || (!fromUsd && !pointOnly && !c.hasSpot);
    return true;
}

void CityLights_LoadDat() {
    if (g_cityParsed) return;
    g_cityParsed = true;

    std::string path = FindCityDatPath();
    FILE* f = path.empty() ? nullptr : fopen(path.c_str(), "r");
    if (!f) {
        CityLog("[CityLights] RemixLodLights.dat NOT FOUND; city lights disabled");
        OutputDebugStringA("[CityLights] RemixLodLights.dat not found; city lights disabled");
        return;
    }
    CityLog("[CityLights] using dat: %s", path.c_str());

    char line[512];
    std::string curName;
    bool isAdditional = false;
    bool usdGroup = false;
    std::vector<CityLampDef> curDefs;

    auto FlushModelSection = [&]() {
        if (!isAdditional && !curName.empty() && !curDefs.empty()) {
            g_cityPendingNames.push_back(curName);
            g_cityPendingDefs.push_back(std::move(curDefs));
        }
        curDefs.clear();
    };

    // ============================================================
    // canonical additional_coronas row (16 fixed columns):
    //   R G B A  oriX oriY oriZ  outX outY outZ  SIZE BLINK AREA NODIST TIMEON TIMEOFF
    // oriX/Y/Z = "-" sentinel -> brand-new light, emitted at out XYZ with no
    //            original source to suppress.
    // oriX/Y/Z = numbers       -> suppress any light source within 3 m of the
    //            original position (native corona / pointlight / dat row) and
    //            emit this light at out XYZ (relocation or in-place replace).
    // AREA: 0 = outdoor, 13 = anywhere (AREA_EVERYWHERE), other = that interior.
    // ============================================================
    int sourceLine = 0;
    while (fgets(line, sizeof(line), f)) {
        ++sourceLine;
        char* nl = strchr(line, '\n'); if (nl) *nl = 0;
        nl = strchr(line, '\r'); if (nl) *nl = 0;
        if (strstr(line, "# @2dfx-full-dat")) g_cityFullWorldDat = true;
        if (line[0] == '#') {
            // In the canonical corpus, a bare comment names the group that
            // follows (Streetlamp1, MTraffic1, ...).  Preserve that label for
            // CoronaBoard filtering while still ignoring ordinary comments.
            if (isAdditional) {
                const char* g = line + 1;
                while (*g == ' ' || *g == '\t') ++g;
                if (*g && *g != '@') {
                    char name[48] = { 0 };
                    size_t n = 0;
                    while (g[n] && g[n] != ' ' && g[n] != '\t' && n + 1 < sizeof(name)) {
                        name[n] = g[n];
                        ++n;
                    }
                    if (n) {
                        curName.assign(name, n);
                        // Existing exports carry their source on the group header only.
                        constexpr char usdHeader[] = "--- generated from RTX Remix USDA lights (";
                        usdGroup = strncmp(g, usdHeader, sizeof(usdHeader) - 1) == 0;
                        continue;
                    }
                }
            }
            continue;
        }
        if (line[0] == 0) continue;

        if (line[0] == '%') {
            FlushModelSection();
            usdGroup = false;
            curName = line + 1;
            while (!curName.empty() &&
                (curName.back() == ' ' || curName.back() == '\t' || curName.back() == '\r'))
                curName.pop_back();
            isAdditional = (_stricmp(curName.c_str(), "additional_coronas") == 0);
            continue;
        }

        if (isAdditional) {
            CityAddCorona c;
            if (!CityParseCanonicalRow(line, c, usdGroup)) {
                static bool s_badRowLogged = false;
                if (!s_badRowLogged) {
                    s_badRowLogged = true;
                    CityLog("[CityLights] WARNING: skipping non-canonical additional row: %s", line);
                }
                continue;
            }
            if (c.r == 0 && c.g == 0 && c.b == 0 && c.a == 0) continue;  // 清零项（交通灯等）直接跳过
            c.sourceLine = sourceLine;
            strncpy_s(c.section, sizeof(c.section), curName.c_str(), _TRUNCATE);
            c.streetFixture = coronaboard::StreetLampGroup(c.section);
            g_cityAddCoronas.push_back(c);
            continue;
        }

        // ---- legacy model-section format (unchanged) ----
        unsigned int nR = 0, nG = 0, nB = 0, nA = 0;
        float fX = 0.f, fY = 0.f, fZ = 0.f, size = 1.f, draw = 0.f;
        int mode = 0, nod = 0, sl = 0;
        int tOn = 19, tOff = 7;   // tobj window; defaults = legacy night gate
        CityMetaTokens meta = CityStripMetaTokens(line);

        // Count whitespace-separated columns and dispatch:
        //   12-col (repo):   R G B A X Y Z CustomSize DrawDist BlinkType NoDist Searchlight
        //   11-col (orig):   R G B AX Y Z CustomSize BlinkType NoDist Searchlight
        //   10-col (new):    R G B A X Y Z CustomSize BlinkType NoDistance
        //   9-col  (new):    R G B A X Y Z CustomSize BlinkType
        // Optional trailing "TimeOn TimeOff" (tobj hours from the IDEs) extends
        // each format by 2 columns; absent columns keep the (19, 7) default.
        // Optional metadata markers anywhere on the line are stripped before
        // counting: "area=<id>" (0 = outdoor, non-zero = interior; indoor
        // lights ignore the time window and only exist while CGame::currArea
        // matches) and "oricoord=ox,oy,oz" (relocate this light: if a source
        // exists at the original position, delete it and output this line at
        // its own X Y Z).
        int nTok = 0;
        {
            const char* tp = line;
            while (*tp) { while (*tp == ' ' || *tp == '\t') tp++; if (!*tp) break; nTok++; while (*tp && *tp != ' ' && *tp != '\t') tp++; }
        }
        if (nTok >= 14) {
            sscanf(line, "%3d %3d %3d %3d %f %f %f %f %f %2d %1d %1d %2d %2d",
                &nR, &nG, &nB, &nA, &fX, &fY, &fZ, &size, &draw, &mode, &nod, &sl, &tOn, &tOff);
        }
        else if (nTok == 13) {
            sscanf(line, "%3d %3d %3d %3d %f %f %f %f %2d %1d %1d %2d %2d",
                &nR, &nG, &nB, &nA, &fX, &fY, &fZ, &size, &mode, &nod, &sl, &tOn, &tOff);
        }
        else if (nTok == 12 && isAdditional) {
            // additional_coronas 10-col + TimeOn TimeOff
            sscanf(line, "%3d %3d %3d %3d %f %f %f %f %2d %1d %2d %2d",
                &nR, &nG, &nB, &nA, &fX, &fY, &fZ, &size, &mode, &nod, &tOn, &tOff);
        }
        else if (nTok >= 12) {
            sscanf(line, "%3d %3d %3d %3d %f %f %f %f %f %2d %1d %1d",
                &nR, &nG, &nB, &nA, &fX, &fY, &fZ, &size, &draw, &mode, &nod, &sl);
        }
        else if (nTok == 11) {
            sscanf(line, "%3d %3d %3d %3d %f %f %f %f %2d %1d %1d",
                &nR, &nG, &nB, &nA, &fX, &fY, &fZ, &size, &mode, &nod, &sl);
        }
        else if (nTok == 10) {
            // 10-col (new): R G B A X Y Z CustomSize BlinkType NoDistance
            sscanf(line, "%3d %3d %3d %3d %f %f %f %f %2d %1d",
                &nR, &nG, &nB, &nA, &fX, &fY, &fZ, &size, &mode, &nod);
        }
        else if (nTok == 9) {
            sscanf(line, "%3d %3d %3d %3d %f %f %f %f %2d",
                &nR, &nG, &nB, &nA, &fX, &fY, &fZ, &size, &mode);
        }
        else {
            continue;
        }
        if (nR == 0 && nG == 0 && nB == 0 && nA == 0) continue;  // 清零项（交通灯等）直接跳过

        // model-section rows: model-relative offsets, legacy format
        {
            CityLampDef d;
            d.offX = fX; d.offY = fY; d.offZ = fZ;
            d.r = (uint8_t)nR; d.g = (uint8_t)nG; d.b = (uint8_t)nB; d.a = (uint8_t)nA;
            d.customSize = size; d.drawDist = draw;
            d.coronaShowMode = mode; d.noDistance = nod; d.drawSearchlight = sl;
            d.timeOn = tOn; d.timeOff = tOff;
            d.areaId = meta.area;
            if (meta.hasOricoor) {
                static bool s_oricoModelWarned = false;
                if (!s_oricoModelWarned) {
                    s_oricoModelWarned = true;
                    CityLog("[CityLights] WARNING: oricoord= only works on additional_coronas lines (world-anchored); ignored in model section '%s'", curName.c_str());
                }
            }
            curDefs.push_back(d);
        }
    }
    FlushModelSection();
    fclose(f);
    g_cityAddCoronaHideDist.assign(g_cityAddCoronas.size(), 0.f);

    char dbg[160];
    sprintf(dbg, "[CityLights] dat: %zu lamp models, %zu additional_coronas",
        g_cityPendingNames.size(), g_cityAddCoronas.size());
    OutputDebugStringA(dbg);

    // Nothing to resolve (no lamp models / no file): become ready immediately.
    if (g_cityPendingNames.empty())
        CityResolveNames(true);
}

// ============================================================
// Model name -> ID resolution (retried until the IDE files load)
// ============================================================
static void CityResolveNames(bool force) {
    if (g_cityReady) return;

    bool changed = false;

    if (!force && ++g_cityResolveAttempts > 7200) {
        // Give up on unresolved names after ~2 minutes; build the bitset from
        // whatever DID resolve so the working models still light up.
        g_cityReady = true;
        changed = true;
        CityLog("[CityLights] gave up on %zu unresolved names; first: %s",
            g_cityPendingNames.size(),
            g_cityPendingNames.empty() ? "none" : g_cityPendingNames[0].c_str());
    }

    for (size_t i = 0; i < g_cityPendingNames.size(); ) {
        int id = 0;
        CBaseModelInfo* mi = CModelInfo::GetModelInfo(g_cityPendingNames[i].c_str(), &id);
        if (mi && id >= 0 && id <= 0xFFFF) {
            uint16_t mid = (uint16_t)id;
            g_cityDefs[mid] = std::move(g_cityPendingDefs[i]);
            CityLog("[CityLights] model '%s' -> id %d", g_cityPendingNames[i].c_str(), id);
            g_cityPendingNames.erase(g_cityPendingNames.begin() + i);
            g_cityPendingDefs.erase(g_cityPendingDefs.begin() + i);
            changed = true;
        }
        else {
            i++;
        }
    }

    // Rebuild the model bitset whenever new models resolved. Previously this
    // only ran when ALL names resolved, so a single unresolved name left the
    // bitset empty and the per-model scan rejected every entity.
    if (changed) {
        g_cityModelBits.assign(4096, 0);
        for (auto& kv : g_cityDefs) {
            if (kv.first < 4096)
                g_cityModelBits[kv.first >> 3] |= (uint8_t)(1u << (kv.first & 7));
        }
    }

    if (g_cityPendingNames.empty()) {
        g_cityReady = true;
        CityLog("[CityLights] ready: %zu lamp models, takeover=%d",
            g_cityDefs.size(), (int)g_cityTakeOver);
    }
}

bool CityLights_Active() {
    return g_enableCityLights && g_cityParsed && g_cityReady && g_cityTakeOver;
}

int CityLights_Count() {
    int n = (int)g_cityAddCoronas.size();
    for (auto& kv : g_cityLamps)
        n += (int)kv.second.size();
    return n;
}

// ============================================================
// Pool scan: attach lamp defs to matching entities
// ============================================================
static void CityProcessEntity(CEntity* e, int stamp) {
    if (nativeipl::live::isSuppressed(e)) return;
    short m = e->m_nModelIndex;
    if (m < 0) return;
    if ((size_t)(m >> 3) >= g_cityModelBits.size()) return;
    if (!(g_cityModelBits[m >> 3] & (1u << (m & 7)))) return;

    auto it = g_cityDefs.find((uint16_t)m);
    if (it == g_cityDefs.end()) return;

    s_cityLamppostEntities++;

    auto& defs = it->second;
    auto& lamps = g_cityLamps[(uintptr_t)e];
    if (lamps.size() != defs.size()) lamps.resize(defs.size());

    const CMatrix& mat = e->GetMatrix();
    float heading = atan2f(-mat.right.y, mat.right.x);
    float cosH = cosf(heading), sinH = sinf(heading);

    for (size_t k = 0; k < defs.size(); k++) {
        if (g_bridgeOwned.count(BridgeKey(
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(e)),
                static_cast<uint16_t>(m), static_cast<uint32_t>(k)))) {
            // A live provider snapshot owns this model/effect.  The provider
            // lamp is emitted from g_bridgeLamps below; leave the DAT pool
            // fallback out of this frame to avoid a duplicate light.
            lamps[k].frameSeen = -1;
            continue;
        }
        const CityLampDef& def = defs[k];
        CVector w = mat * CVector(def.offX, def.offY, def.offZ);
        if (w.z < -100.f || w.z > kCityMaxWorldZ) continue;

        CityLamp& lamp = lamps[k];
        lamp.nativeIplRecord = nativeipl::live::recordId(e);
        lamp.entity = (uintptr_t)e;
        lamp.modelIndex = (uint16_t)m;
        lamp.defIndex = (int)k;
        CityReadOriginalSizes(lamp, def);
        lamp.x = w.x; lamp.y = w.y; lamp.z = w.z;
        // Traffic-light facing (which cardinal direction the bulb hangs toward).
        float wx = def.offX * cosH - def.offY * sinH;
        float wy = def.offX * sinH + def.offY * cosH;
        lamp.facingEW = fabsf(wx) > fabsf(wy);
        lamp.frameSeen = stamp;
    }
}

static void CityScanBuildingPool(int stamp) {
    CPool<CBuilding>* pool = CPools::ms_pBuildingPool;
    if (!pool) return;
    s_cityBuildings = pool->m_nSize;
    for (int i = 0; i < pool->m_nSize; i++) {
        CBuilding* e = pool->GetAt(i);
        if (e) CityProcessEntity(e, stamp);
    }
}

static void CityScanObjectPool(int stamp) {
    CPool<CObject, CCutsceneObject>* pool = CPools::ms_pObjectPool;
    if (!pool) return;
    s_cityObjects = pool->m_nSize;
    for (int i = 0; i < pool->m_nSize; i++) {
        CObject* e = pool->GetAt(i);
        if (e) CityProcessEntity(e, stamp);
    }
}

static void CityPruneLamps(int stamp) {
    for (auto it = g_cityLamps.begin(); it != g_cityLamps.end(); ) {
        bool seen = false;
        for (auto& l : it->second)
            if (l.frameSeen == stamp) { seen = true; break; }
        if (!seen) it = g_cityLamps.erase(it);
        else ++it;
    }
}

// ============================================================
// Per-lamp emission
// ============================================================
static void CityEmitLamp(const CityLamp& lamp, const CityLampDef& def,
    const RwV3d& cam, float camDist, float farClip, float timeAlpha, unsigned int ms)
{
    if (nativeipl::live::isRecordSuppressed(lamp.nativeIplRecord)) return;
    // Whole-city takeover: no distance-band skip. Every lamp within farClip is
    // emitted; doubles with native coronas/pointlights are handled by the 3m
    // dedup in the caller. Alpha only fades out near farClip to avoid pop-in.
    float fAlphaMult = 1.0f;
    if (camDist > farClip - 150.f)
        fAlphaMult = Clampf((farClip - camDist) / 150.0f, 0.f, 1.f);

    float normAlpha = (timeAlpha / 255.0f) * (def.a / 255.0f) * fAlphaMult;
    if (normAlpha <= 0.003f) return;

    bool lit = true;
    if (def.coronaShowMode && g_cityBlinking && !CityBlink(def.coronaShowMode, ms))
        lit = false;

    if (def.customSize == 0.45f && g_cityTrafficLights) {
        // Simplified traffic-light phase (ported from LODLights).
        unsigned int curMin = CClock::ms_nGameClockMinutes;
        bool isYellowTime = (curMin % 10 == 9);
        bool isRedTime = (curMin % 20 < 9);
        bool isGreenTime = !isYellowTime && !isRedTime;
        if (lamp.facingEW) { bool t = isRedTime; isRedTime = isGreenTime; isGreenTime = t; }

        bool isYellow = (def.r >= 250 && def.g >= 100 && def.b <= 150);
        bool isRed = (def.r >= 250 && def.g < 100 && def.b == 0);
        bool isGreen = (def.r == 0 && def.g >= 250 && def.b == 0);
        bool shouldDraw = (isYellow && isYellowTime) || (isRed && isRedTime) || (isGreen && isGreenTime);
        if (!shouldDraw) lit = false;
    }

    float radScale = lit ? normAlpha : 0.0f;

    // Sphere radius = CustomSize * [CityLights] RadiusScale (meters, no extra
    // VCLodLights 1.75 corona-radius factor).  Provider-backed model rows use
    // the original corona/point range when available, preserving the old
    // bridge's radius and radiance split.
    float sr = def.customSize * kCityRadiusScale;
    if (sr < 0.02f) sr = 0.02f;

    float starRadius = sr;
    float cityRadiance = kCityRadianceScale;
    float cityVolumetric = g_cityVolumetric;
    if (lamp.fromBridge) {
        const auto size = original2dfx::Convert(
            lamp.rawCorona, lamp.rawPoint, kCoronaRadiusScale, kCoronaRadiusMin,
            kAddLightRadiusScale, camDist, g_bridgeGrow, g_bridgeGrowStart,
            g_bridgeGrowEnd, g_bridgeGrowMax);
        starRadius = size.baseRadius;
        if (size.kind == original2dfx::Kind::Corona) {
            sr = size.radius;
            cityRadiance = kCoronaRadianceScale;
            cityVolumetric = g_corona2DFXVolumetric;
        }
        else if (size.kind == original2dfx::Kind::Point) {
            sr = size.radius;
            cityRadiance = kAddLightRadianceScale;
            cityVolumetric = g_pointLightVolumetric;
        }
        else if (!FindDiskPresetPublic(def.r, def.g, def.b) &&
                 !FindRectPresetPublic(lamp.x, lamp.y, lamp.z)) {
            return;
        }
    }

    float mx = def.r;
    if (def.g > mx) mx = def.g;
    if (def.b > mx) mx = def.b;
    if (mx < 1.f) mx = 1.f;
    float normR = def.r / mx, normG = def.g / mx, normB = def.b / mx;
    float intensity = mx / 255.f;

    uint64_t hash = HashCityLight(lamp.entity, lamp.defIndex);
    LightSourceScope sourceScope(lamp.sourceIsProvider ? "3_PROJECT2DFX" : "2_REMIXLOD",
        lamp.sourceIsProvider ? "bridge_effect" : "model_pool_fallback",
        lamp.entity, lamp.modelIndex, lamp.defIndex);
    const DiskPreset* dp = FindDiskPresetPublic(def.r, def.g, def.b);
    const RectPreset* rp = FindRectPresetPublic(lamp.x, lamp.y, lamp.z);
    const auto* model = dp && !rp ? CModelInfo::GetModelInfo(lamp.modelIndex) : nullptr;
    const bool street = model && coronaboard::StreetLampGroup(
        std::string_view(model->m_szName, strnlen_s(model->m_szName, sizeof(model->m_szName))));
    coronaboard::PushLampAt(lamp.x, lamp.y, lamp.z, def.r, def.g, def.b, lit,
        coronaboard::kSrcDatEntity, coronaboard::CityStarKind(rp != nullptr, dp != nullptr, street), hash,
        dp ? coronaboard::StarDiskRadius(dp->xRadius, dp->yRadius) : starRadius);
    if (rp) {
        float er, eg, eb;
        if (rp->emitR == 0 && rp->emitG == 0 && rp->emitB == 0) {
            er = normR * intensity * rp->radScale * radScale;
            eg = normG * intensity * rp->radScale * radScale;
            eb = normB * intensity * rp->radScale * radScale;
        }
        else {
            er = rp->emitR / 255.f * intensity * rp->radScale * radScale;
            eg = rp->emitG / 255.f * intensity * rp->radScale * radScale;
            eb = rp->emitB / 255.f * intensity * rp->radScale * radScale;
        }
        // 位置匹配的 RectLight 按配置的输出坐标 (posX1/Y1/Z1) 重新输出
        SubmitCityRectLight(hash, rp->outX, rp->outY, rp->outZ, er, eg, eb, *rp,
            RemixLights_AreaVolumetricScale(def.areaId, CGame::currArea, rp->volScale));
    }
    else if (dp) {
        float er, eg, eb;
        if (dp->emitR == 0 && dp->emitG == 0 && dp->emitB == 0) {
            er = normR * intensity * dp->radScale * radScale;
            eg = normG * intensity * dp->radScale * radScale;
            eb = normB * intensity * dp->radScale * radScale;
        }
        else {
            er = dp->emitR / 255.f * intensity * dp->radScale * radScale;
            eg = dp->emitG / 255.f * intensity * dp->radScale * radScale;
            eb = dp->emitB / 255.f * intensity * dp->radScale * radScale;
        }
        DiskPreset grown = *dp;
        if (lamp.fromBridge && g_bridgeGrow) {
            float t = Clampf((camDist - g_bridgeGrowStart) /
                (g_bridgeGrowEnd - g_bridgeGrowStart), 0.f, 1.f);
            float scale = 1.f + t * (g_bridgeGrowMax - 1.f);
            grown.xRadius *= scale;
            grown.yRadius *= scale;
        }
        SubmitCityDiskLight(hash, lamp.x, lamp.y, lamp.z, er, eg, eb, grown,
            RemixLights_AreaVolumetricScale(def.areaId, CGame::currArea, grown.volScale));
    }
    else {
        SubmitCityLight(hash, lamp.x, lamp.y, lamp.z,
            normR * intensity * cityRadiance * radScale,
            normG * intensity * cityRadiance * radScale,
            normB * intensity * cityRadiance * radScale,
            sr, RemixLights_AreaVolumetricScale(def.areaId, CGame::currArea, cityVolumetric));
    }
}

// ============================================================
// oricoord= relocation: per-frame detection + suppression pass
// ============================================================
// For every dat line with an oricoord marker, look for a light source at the
// marker's original position (another dat corona, a native corona, or a
// pointlight). Matching sources are recorded so they are NOT emitted this
// frame, and the marker line itself is only emitted at its own X Y Z when the
// original was actually found.
static void CityBuildOricoorState() {
    g_oricoSuppressedCoronas.clear();
    g_oricoSuppressedPointLights.clear();
    g_oricoFound.assign(g_cityAddCoronas.size(), 0);
    g_oricoSuppressedAdd.assign(g_cityAddCoronas.size(), 0);
    s_oricoMatched = 0;
    if (g_cityAddCoronas.empty()) return;

    const float r2 = kOricoorMatchRadius * kOricoorMatchRadius;
    for (size_t i = 0; i < g_cityAddCoronas.size(); i++) {
        const CityAddCorona& c = g_cityAddCoronas[i];
        if (BridgeFiltersAdditional(i) || !c.hasOricoor) continue;

        bool hit = false;
        // 1) another world-anchored dat corona at the original position
        // Never suppress explicitly authored @spot rows (e.g. club fixtures near ambient lights).
        for (size_t j = 0; j < g_cityAddCoronas.size(); j++) {
            if (j == i || BridgeFiltersAdditional(j) || g_cityAddCoronas[j].hasSpot) continue;
            const CityAddCorona& d = g_cityAddCoronas[j];
            float dx = d.x - c.oriX, dy = d.y - c.oriY, dz = d.z - c.oriZ;
            if (dx * dx + dy * dy + dz * dz <= r2) {
                g_oricoSuppressedAdd[j] = 1;
                hit = true;
            }
        }
        // 2) native corona at the original position
        for (auto& cc : g_collectedCoronas) {
            if (cc.id <= 2) continue;
            float dx = cc.x - c.oriX, dy = cc.y - c.oriY, dz = cc.z - c.oriZ;
            if (dx * dx + dy * dy + dz * dz <= r2) {
                g_oricoSuppressedCoronas.insert(cc.id);
                hit = true;
            }
        }
        // 3) pointlight at the original position (tight radius, like NearAL)
        for (size_t k = 0; k < g_collectedLights.size(); k++) {
            const auto& cl = g_collectedLights[k];
            float dx = cl.x - c.oriX, dy = cl.y - c.oriY, dz = cl.z - c.oriZ;
            if (dx * dx + dy * dy + dz * dz <= 0.04f) {
                g_oricoSuppressedPointLights.insert((int)k);
                hit = true;
            }
        }
        for (const auto& lamp : g_bridgeLamps) {
            if (nativeipl::live::isRecordSuppressed(lamp.nativeIplRecord)) continue;
            const float dx = lamp.x - c.oriX, dy = lamp.y - c.oriY, dz = lamp.z - c.oriZ;
            if (dx * dx + dy * dy + dz * dz <= r2) {
                hit = true;
                break;
            }
        }
        g_oricoFound[i] = hit ? 1 : 0;
        if (hit) s_oricoMatched++;
    }
}

// ============================================================
// Disk-sentinel takeover pass
// ============================================================
static void CityBuildDiskGrid() {
    s_diskRowGrid.clear();
    s_diskSentinelRows = 0;
    for (size_t i = 0; i < g_cityAddCoronas.size(); i++) {
        const CityAddCorona& c = g_cityAddCoronas[i];
        if (c.hasOricoor || c.hasSpot) continue;       // explicit takeover / @spot rows keep their own logic
        if (!FindDiskPresetPublic(c.r, c.g, c.b)) continue;   // not a DiskLights sentinel colour
        int gx = (int)floorf(c.x / kDiskGridCell);
        int gy = (int)floorf(c.y / kDiskGridCell);
        s_diskRowGrid[CityDiskGridKey(gx, gy)].push_back((int)i);
        s_diskSentinelRows++;
    }
    s_diskGridBuilt = true;
    CityLog("[CityLights] disk takeover grid built: %d sentinel rows",
        s_diskSentinelRows);
}

// Run after CityBuildOricoorState() (which clears the suppression sets).
// curArea/gateOutdoor guard so an indoor sentinel row never suppresses a
// native that it cannot replace this frame.
static void CityDiskTakeoverPass(int curArea, bool gateOutdoor) {
    if (!s_diskGridBuilt) CityBuildDiskGrid();
    g_diskTakeover.assign(g_cityAddCoronas.size(), 0);
    if (s_diskRowGrid.empty()) return;

    for (auto& cc : g_collectedCoronas) {
        if (cc.id <= 2) continue;
        int gx = (int)floorf(cc.x / kDiskGridCell);
        int gy = (int)floorf(cc.y / kDiskGridCell);
        for (int dx = -1; dx <= 1; dx++) {
            for (int dy = -1; dy <= 1; dy++) {
                auto it = s_diskRowGrid.find(CityDiskGridKey(gx + dx, gy + dy));
                if (it == s_diskRowGrid.end()) continue;
                for (int idx : it->second) {
                    if (idx < 0 || idx >= (int)g_diskTakeover.size()) continue;
                    const CityAddCorona& c = g_cityAddCoronas[idx];
                    if (BridgeFiltersAdditional(static_cast<size_t>(idx))) continue;
                    // area gate of the row must match the current location,
                    // otherwise suppressing the native would lose the light.
                    // (AREA_EVERYWHERE = 13 is always eligible.)
                    if (c.areaId != 13) {
                        if (c.areaId == 0) { if (!gateOutdoor) continue; }
                        else { if (curArea != c.areaId) continue; }
                    }
                    float ddx = cc.x - c.x, ddy = cc.y - c.y, ddz = cc.z - c.z;
                    if (ddx * ddx + ddy * ddy + ddz * ddz < 9.0f) {   // 3 m
                        g_diskTakeover[idx] = 1;
                        g_oricoSuppressedCoronas.insert(cc.id);
                    }
                }
            }
        }
    }
}

bool CityLights_SuppressesCorona(unsigned int id) {
    return g_oricoSuppressedCoronas.find(id) != g_oricoSuppressedCoronas.end();
}

bool CityLights_SuppressesPointLight(int index) {
    return index >= 0 && g_oricoSuppressedPointLights.find(index) != g_oricoSuppressedPointLights.end();
}

// ============================================================
// World-anchored additional_coronas
// ============================================================

namespace {
constexpr float kNativeCellSize = 4.0f;
constexpr std::size_t kMinIndexedLights = 128;

struct NativeLightCell {
    uint64_t cell;
    float x, y, z;
};
using NativeLightGrid = std::vector<NativeLightCell>;
NativeLightGrid g_cityPointGrid;
NativeLightGrid g_cityCoronaGrid;

bool gridCoordinate(float value) {
    return std::isfinite(value) && value >= -100000.0f && value <= 100000.0f;
}

int nativeCell(float value) {
    return int(std::floor(value / kNativeCellSize));
}

uint64_t nativeCellKey(int x, int y) {
    return (uint64_t(uint32_t(x)) << 32) | uint32_t(y);
}

template<class Lights>
void rebuildGrid(NativeLightGrid& grid, const Lights& lights) {
    grid.clear();
    if (lights.size() < kMinIndexedLights)
        return;
    try {
        grid.reserve(lights.size());
        for (const auto& light : lights) {
            if (!gridCoordinate(light.x) || !gridCoordinate(light.y)) {
                grid.clear();
                return;
            }
            grid.push_back({nativeCellKey(nativeCell(light.x), nativeCell(light.y)), light.x, light.y, light.z});
        }
        std::sort(grid.begin(), grid.end(),
            [](const auto& first, const auto& second) { return first.cell < second.cell; });
    } catch (const std::bad_alloc&) {
        grid.clear();
    }
}

void rebuildCityNativeGrids() {
    static const bool enabled = coreini::readIntA(
        "RTXLights.CityLights", "NativeDedupGrid", 0, ".\\VCRTXRemix\\RemixCore.ini") != 0;
    if (!enabled)
        return;
    rebuildGrid(g_cityPointGrid, g_collectedLights);
    rebuildGrid(g_cityCoronaGrid, g_collectedCoronas);
}

bool nearGrid(const NativeLightGrid& grid, float x, float y, float z,
              float radius, float limit, bool (*fallback)(float, float, float)) {
    if (grid.empty() || !gridCoordinate(x) || !gridCoordinate(y))
        return fallback(x, y, z);
    for (int cy = nativeCell(y - radius); cy <= nativeCell(y + radius); ++cy) {
        for (int cx = nativeCell(x - radius); cx <= nativeCell(x + radius); ++cx) {
            const uint64_t key = nativeCellKey(cx, cy);
            auto light = std::lower_bound(grid.begin(), grid.end(), key,
                [](const auto& item, uint64_t cell) { return item.cell < cell; });
            for (; light != grid.end() && light->cell == key; ++light) {
                const float dx = x - light->x, dy = y - light->y, dz = z - light->z;
                if (dx * dx + dy * dy + dz * dz < limit)
                    return true;
            }
        }
    }
    return false;
}

bool cityNearPoint(float x, float y, float z) {
    return nearGrid(g_cityPointGrid, x, y, z, 0.2f, 0.04f, NearAL);
}

bool cityNearCorona(float x, float y, float z) {
    return nearGrid(g_cityCoronaGrid, x, y, z, 3.0f, 9.0f, NearNativeCorona);
}
}

static void CitySubmitAdditional(const RwV3d& cam, float farClip, float timeAlpha, unsigned int ms,
    int curArea, bool gateOutdoor) {
    if (!g_cityAdditionalCoronas) return;

    for (size_t i = 0; i < g_cityAddCoronas.size(); i++) {
        const CityAddCorona& c = g_cityAddCoronas[i];
        if (BridgeFiltersAdditional(i)) continue;
        // oricoord=: lines replaced by another relocation are not emitted.
        if (i < g_oricoSuppressedAdd.size() && g_oricoSuppressedAdd[i]) continue;
        // oricoord=: relocation active only while the original light source
        // exists at the marker position. When it is NOT found (original gone,
        // or the game never registered it), the line degrades to a normal
        // world-anchored light at its own X Y Z instead of disappearing -
        // the near dedup below then guards against doubling with a native
        // light that might still be emitted at the new position.
        bool relocated = c.hasOricoor &&
            (i < g_oricoFound.size() && g_oricoFound[i]);
        // Disk-sentinel takeover: a native corona within 3 m of this row was
        // suppressed by CityDiskTakeoverPass(); emit the row (skipping the
        // near dedup) so the lamp/billboard keeps its DiskLight.
        bool diskTakeover = !c.hasOricoor &&
            (i < g_diskTakeover.size() && g_diskTakeover[i]);
        // World area gate: outdoor coronas only when the player is outdoors;
        // AREA_EVERYWHERE (13) passes anywhere; interiors only in their area.
        if (c.areaId != 13) {
            if (c.areaId == 0) {
                if (!gateOutdoor) continue;
            } else {
                if (curArea != c.areaId) continue;
            }
        }
        float dx = c.x - cam.x, dy = c.y - cam.y, dz = c.z - cam.z;
        float dist = sqrtf(dx * dx + dy * dy + dz * dz);
        if (dist > farClip) continue;
        // NoDistance=0 (destructible/clump>1 lamps): disappear when approached.
        // Hysteresis: once hidden, stay hidden until the player is much farther
        // (kCityNearFadeReappearDist) so the light doesn't pop back at the edge.
        // Disk takeover rows are exempt: their native corona is already
        // suppressed for the frame and this row must carry the light, so the
        // fade may only kick in once no takeover is active (e.g. the lamp was
        // knocked down and the native corona disappeared).
        bool takeoverActive = i < g_diskTakeover.size() && g_diskTakeover[i];
        if (c.noDistance == 0 && !takeoverActive) {
            if (dist < kCityNearFadeDist) {
                if (i < g_cityAddCoronaHideDist.size())
                    g_cityAddCoronaHideDist[i] = kCityNearFadeReappearDist;
                continue;
            }
            if (i < g_cityAddCoronaHideDist.size() && dist < g_cityAddCoronaHideDist[i])
                continue;
            if (i < g_cityAddCoronaHideDist.size())
                g_cityAddCoronaHideDist[i] = 0.0f;
        }
        // oricoord= relocation lines skip the near dedup while the relocation
        // is active: the original source at the marker position is already
        // suppressed, and the moved light is deliberately output at its new
        // position. Degraded (original-not-found) lines keep the dedup.
        if (!relocated && !diskTakeover && !c.hasSpot && dist < kCityDedupNearDist) {
            if (cityNearCorona(c.x, c.y, c.z)) continue;
            if (cityNearPoint(c.x, c.y, c.z)) continue;
        }

        // Per-corona tobj window from the dat. (19, 7) keeps the legacy
        // global alpha ramp; custom windows gate hard at their hours.
        // Interior coronas (area 1-12) are always lit UNLESS they carry a
        // non-default window (tobj dy/nt variants) — those follow their own
        // hours so day/night model copies never double up. AREA_EVERYWHERE
        // (13) follows the outdoor time rules.
        float coronaAlpha;
        if (c.areaId != 0 && c.areaId != 13) {
            if (c.timeOn != 19 || c.timeOff != 7) {
                if (!CClock::GetIsTimeInRange(c.timeOn, c.timeOff)) continue;
            }
            coronaAlpha = 255.0f;
        } else if (c.timeOn != 19 || c.timeOff != 7) {
            if (!CClock::GetIsTimeInRange(c.timeOn, c.timeOff)) continue;
            coronaAlpha = 255.0f;
        } else {
            coronaAlpha = timeAlpha;
        }

        float normAlpha = (coronaAlpha / 255.0f) * (c.a / 255.0f);
        if (normAlpha <= 0.003f) continue;

        bool lit = true;
        const unsigned int blinkPhase = c.hasClubSpot ? unsigned(c.clubEffect) : unsigned(i);
        if (c.coronaShowMode && g_cityBlinking && !CityBlink(c.coronaShowMode, ms, blinkPhase))
            lit = false;
        float radScale = lit ? normAlpha : 0.0f;

        float sr = c.customSize * kCityRadiusScale;
        if (sr < 0.02f) sr = 0.02f;

        float mx = c.r;
        if (c.g > mx) mx = c.g;
        if (c.b > mx) mx = c.b;
        if (mx < 1.f) mx = 1.f;
        float normR = c.r / mx, normG = c.g / mx, normB = c.b / mx;
        float intensity = mx / 255.f;

        // rad=<float>: explicit radiance for the brightest channel (emitted as
        // (channel/max)*rad). Absent: legacy intensity * [CityLights] scale.
        float lumScale = c.hasRad ? c.rad : intensity * kCityRadianceScale;

        constexpr uint64_t kClubSpotHashPrefix = 0x5643434c42000000ull;
        uint64_t hash = c.hasClubSpot
            ? (kClubSpotHashPrefix | (uint64_t(c.clubModel) << 8) | uint64_t(c.clubEffect))
            : HashCityCorona((int)i);
        LightSourceScope sourceScope("2_REMIXLOD", "additional_dat_row",
            uint64_t(i), -1, c.sourceLine);
        const DiskPreset* dp = FindDiskPresetPublic(c.r, c.g, c.b);
        const RectPreset* rp = FindRectPresetPublic(c.x, c.y, c.z);
        if (c.drawCorona) {
            coronaboard::PushLampAt(c.x, c.y, c.z, c.r, c.g, c.b, lit,
                coronaboard::kSrcDatLamp, coronaboard::CityStarKind(rp != nullptr, dp != nullptr, c.streetFixture), hash,
                dp ? coronaboard::StarDiskRadius(dp->xRadius, dp->yRadius) : sr);
        }
        if (c.hasSpot) {
            const float vol = lit ? CityAdditionalVolumetric(c, g_cityVolumetric) : 0.f;
            SubmitCitySpotSphere(hash, c.x, c.y, c.z,
                normR * lumScale * radScale,
                normG * lumScale * radScale,
                normB * lumScale * radScale,
                sr, c.spotDirX, c.spotDirY, c.spotDirZ,
                c.spotConeDeg, c.spotConeSoft, c.spotFocusExp, vol);
            s_cityEmitted++;
        }
        else if (rp) {
            float er, eg, eb;
            if (rp->emitR == 0 && rp->emitG == 0 && rp->emitB == 0) {
                er = normR * intensity * rp->radScale * radScale;
                eg = normG * intensity * rp->radScale * radScale;
                eb = normB * intensity * rp->radScale * radScale;
            }
            else {
                er = rp->emitR / 255.f * intensity * rp->radScale * radScale;
                eg = rp->emitG / 255.f * intensity * rp->radScale * radScale;
                eb = rp->emitB / 255.f * intensity * rp->radScale * radScale;
            }
            // 位置匹配的 RectLight 按配置的输出坐标 (posX1/Y1/Z1) 重新输出
            SubmitCityRectLight(hash, rp->outX, rp->outY, rp->outZ, er, eg, eb, *rp, CityAdditionalVolumetric(c, rp->volScale));
            s_cityEmitted++;
        }
        else if (dp) {
            float er, eg, eb;
            if (dp->emitR == 0 && dp->emitG == 0 && dp->emitB == 0) {
                er = normR * intensity * dp->radScale * radScale;
                eg = normG * intensity * dp->radScale * radScale;
                eb = normB * intensity * dp->radScale * radScale;
            }
            else {
                er = dp->emitR / 255.f * intensity * dp->radScale * radScale;
                eg = dp->emitG / 255.f * intensity * dp->radScale * radScale;
                eb = dp->emitB / 255.f * intensity * dp->radScale * radScale;
            }
            SubmitCityDiskLight(hash, c.x, c.y, c.z, er, eg, eb, *dp, CityAdditionalVolumetric(c, dp->volScale));
            s_cityEmitted++;
        }
        else {
            SubmitCityLight(hash, c.x, c.y, c.z,
                normR * lumScale * radScale,
                normG * lumScale * radScale,
                normB * lumScale * radScale,
                sr, CityAdditionalVolumetric(c, g_cityVolumetric));
            s_cityEmitted++;
        }
    }
}

// ============================================================
// Per-frame submit (called from drawingEvent before SubmitAll)
// ============================================================
void CityLights_Submit() {
    // Reset even on disabled/early-return frames so boards cannot persist.
    coronaboard::BeginLamps();
    // Traffic snapshots are independent of the city DAT and must be submitted
    // even when CityLights is disabled or its model names are not resolved yet.
    BridgeConfigure();
    BridgeSubmitTrafficGuarded();
    if (!g_enableCityLights || !g_cityParsed) return;

    // Keep resolving model names even before takeover is live (so once the IDE
    // models load, CityLights becomes the active source without a gap).
    CityResolveNames(false);

    if (!CityLights_Active()) return;

    // The pool scan reads game memory (buildings/objects); guard it with SEH so
    // a transient pool/streaming state can never take the whole game down.
    __try {
        ++g_cityFrameStamp;
        int stamp = g_cityFrameStamp;
        s_cityEmitted = 0;

        const int scanArea = CGame::currArea;
        const RwV3d scanCam = GetCameraPos();
        const float scanDx = scanCam.x - g_cityLastScanCam.x;
        const float scanDy = scanCam.y - g_cityLastScanCam.y;
        const float scanDz = scanCam.z - g_cityLastScanCam.z;
        const bool rescanPools = !g_cityHaveScan ||
            stamp - g_cityLastScanFrame >= kCityScanIntervalFrames ||
            scanArea != g_cityLastScanArea ||
            (scanDx * scanDx + scanDy * scanDy + scanDz * scanDz) >= kCityScanMoveSqr;

        static bool s_poolLogged = false;
        if (!s_poolLogged) {
            s_poolLogged = true;
            CPool<CBuilding>* bp = CPools::ms_pBuildingPool;
            CPool<CObject, CCutsceneObject>* op = CPools::ms_pObjectPool;
            CityLog("[CityLights] building_pool=%p size=%d  object_pool=%p size=%d",
                (void*)bp, bp ? bp->m_nSize : -1, (void*)op, op ? op->m_nSize : -1);
        }

        if (rescanPools) {
            s_cityLamppostEntities = 0;
            s_cityBuildings = 0;
            s_cityObjects = 0;
            if (!g_cityFullWorldDat) {
                CityScanBuildingPool(stamp);
                CityScanObjectPool(stamp);
            }
            CityPruneLamps(stamp);
            g_cityLastScanFrame = stamp;
            g_cityLastScanArea = scanArea;
            g_cityLastScanCam = scanCam;
            g_cityHaveScan = true;
        }

        // Refresh the provider snapshot without forcing a full pool rescan.
        // BridgeRefresh also rebuilds g_bridgeOwned/g_bridgeClaimed used by the
        // DAT duplicate guards below.
        BridgeRefresh(stamp);

        // oricoord= pass: detect original light sources and build the
        // per-frame suppression lists (needs the collected coronas/pointlights
        // from this frame's hooks, so it must run before CitySubmitAdditional).
        CityBuildOricoorState();

        // ---- time/area gate ----
        int curArea = CGame::currArea;
        bool gateOutdoor = (curArea == 0);

        // Disk-sentinel takeover pass (needs this frame's native coronas and
        // the area gate; must run before CitySubmitAdditional).
        CityDiskTakeoverPass(curArea, gateOutdoor);
        BridgeNativeTakeover(curArea, gateOutdoor);
        rebuildCityNativeGrids();

        unsigned int nTime = (unsigned int)CClock::ms_nGameClockHours * 60u + (unsigned int)CClock::ms_nGameClockMinutes;
        bool gateNight = CClock::GetIsTimeInRange(19, 7);
        float timeAlpha = Clampf(CityTimeAlpha(nTime), 0.f, 255.f);
        bool gateAlpha = timeAlpha > 0.5f;

        static int s_cityDiagFrames = 0;
        bool diag = ((++s_cityDiagFrames & 0xFF) == 0);
        if (diag) {
            RwV3d c0 = GetCameraPos();
            CityLog("[CityLights] gate: area=%d outdoor=%d night=%d timeAlpha=%.1f cam=%.1f,%.1f,%.1f lamps=%d",
                curArea, (int)gateOutdoor, (int)gateNight, timeAlpha, c0.x, c0.y, c0.z, CityLights_Count());
        }

        // NOTE: no global area short-circuit. Outdoor lamps (area=0) only run
        // when the player is outside; interior lamps (area=N) only run while
        // the player is in that exact area and ignore the time window below.

        unsigned int ms = (unsigned int)CTimer::m_snTimeInMillisecondsPauseMode;
        RwV3d cam = GetCameraPos();
        float farClip = kCityMaxDist;

        // Per-lamp drop counters (which filter kills the lamps).
        int cStale = 0, cFar = 0, cNearCor = 0, cNearAL = 0, cNoDef = 0, cBadIdx = 0, cTimeWin = 0, cArea = 0;

        for (auto& kv : g_cityLamps) {
            auto& lamps = kv.second;
            for (auto& lamp : lamps) {
                if (nativeipl::live::isRecordSuppressed(lamp.nativeIplRecord)) { cStale++; continue; }
                // frameSeen is the pool-scan generation, not a per-frame
                // emission stamp.  Pool scans are intentionally throttled
                // while the camera is stationary; treating an unchanged
                // lamp as stale on every intervening frame made the whole
                // CityLights source disappear for the scan interval.  That
                // produced the visible #Lights oscillation (roughly 770 to
                // 970) even though the camera and source set were stable.
                if (rescanPools && lamp.frameSeen != stamp) { cStale++; continue; }

                float dx = lamp.x - cam.x, dy = lamp.y - cam.y, dz = lamp.z - cam.z;
                float dist = sqrtf(dx * dx + dy * dy + dz * dz);
                if (dist > farClip) { cFar++; continue; }

                // Skip lamps already covered by a native corona / pointlight near
                // the player to avoid doubling.
                if (dist < kCityDedupNearDist) {
                    if (cityNearCorona(lamp.x, lamp.y, lamp.z)) { cNearCor++; continue; }
                    if (cityNearPoint(lamp.x, lamp.y, lamp.z)) { cNearAL++; continue; }
                }

                auto dit = g_cityDefs.find(lamp.modelIndex);
                if (dit == g_cityDefs.end()) { cNoDef++; continue; }
                if (lamp.defIndex < 0 || (size_t)lamp.defIndex >= dit->second.size()) { cBadIdx++; continue; }

                // Per-lamp time window from the dat ("TimeOn TimeOff" columns,
                // sourced from IDE tobj entries). A window of (19, 7) keeps the
                // legacy night gate with its alpha ramp; any other window pops
                // in/out hard at its hours, matching vanilla tobj behavior.
                const CityLampDef& cdef = dit->second[lamp.defIndex];

                // World area gate: outdoor lamps (area=0) only when the player
                // is outdoors; interior lamps only inside their own area id.
                if (cdef.areaId == 0) {
                    if (!gateOutdoor) { cArea++; continue; }
                } else {
                    if (curArea != cdef.areaId) { cArea++; continue; }
                }

                bool lampIn;
                float lampAlpha;
                if (cdef.areaId != 0) {
                    // Interior lights are always lit EXCEPT when the dat line
                    // carries an explicit non-default time window: those come
                    // from tobj day/night model variants (dy/nt swap at their
                    // hours), so only the currently-active variant lights up
                    // and the two never double.
                    if (cdef.timeOn == 19 && cdef.timeOff == 7)
                        lampIn = true;
                    else
                        lampIn = CClock::GetIsTimeInRange(cdef.timeOn, cdef.timeOff);
                    lampAlpha = 255.0f;
                } else if (cdef.timeOn != 19 || cdef.timeOff != 7) {
                    lampIn = CClock::GetIsTimeInRange(cdef.timeOn, cdef.timeOff);
                    lampAlpha = 255.0f;
                } else {
                    lampIn = gateNight && gateAlpha;
                    lampAlpha = timeAlpha;
                }
                if (!lampIn) { cTimeWin++; continue; }

                CityEmitLamp(lamp, cdef, cam, dist, farClip, lampAlpha, ms);
                s_cityEmitted++;
            }
        }

        // Emit the live provider snapshot as a second source set.  The pool
        // scan above remains throttled; provider rows carry their own frame
        // stamp and therefore do not depend on a building/object rescan.
        for (auto index : g_bridgeClaimed)
            if (index < g_bridgeLamps.size()) g_bridgeLamps[index].frameSeen = -1;
        for (auto& lamp : g_bridgeLamps) {
            if (lamp.frameSeen != stamp) { cStale++; continue; }
            if (nativeipl::live::isRecordSuppressed(lamp.nativeIplRecord)) { cStale++; continue; }

            const float dx = lamp.x - cam.x, dy = lamp.y - cam.y, dz = lamp.z - cam.z;
            const float dist = sqrtf(dx * dx + dy * dy + dz * dz);
            if (dist > farClip) { cFar++; continue; }

            const bool nativeTakeover = g_bridgeNativeTakeover.count(
                BridgeKey(static_cast<uint32_t>(lamp.entity), lamp.modelIndex,
                          static_cast<uint32_t>(lamp.defIndex))) != 0;
            if (!nativeTakeover && dist < kCityDedupNearDist) {
                if (cityNearCorona(lamp.x, lamp.y, lamp.z)) { cNearCor++; continue; }
                if (cityNearPoint(lamp.x, lamp.y, lamp.z)) { cNearAL++; continue; }
            }

            auto dit = g_cityDefs.find(lamp.modelIndex);
            if (dit == g_cityDefs.end() || lamp.defIndex < 0 ||
                static_cast<size_t>(lamp.defIndex) >= dit->second.size()) {
                cNoDef++;
                continue;
            }
            CityLampDef cdef = dit->second[lamp.defIndex];
            if (lamp.bridgeTraffic) {
                cdef.r = static_cast<uint8_t>(lamp.bridgeRgba);
                cdef.g = static_cast<uint8_t>(lamp.bridgeRgba >> 8);
                cdef.b = static_cast<uint8_t>(lamp.bridgeRgba >> 16);
                cdef.a = static_cast<uint8_t>(lamp.bridgeRgba >> 24);
            }

            if (lamp.fromBridge && cdef.noDistance == 0 && !nativeTakeover) {
                auto& hide = g_bridgeHideDistance[BridgeKey(
                    static_cast<uint32_t>(lamp.entity), lamp.modelIndex,
                    static_cast<uint32_t>(lamp.defIndex))];
                if (dist < kCityNearFadeDist) {
                    hide = kCityNearFadeReappearDist;
                    continue;
                }
                if (dist < hide) continue;
                hide = 0.0f;
            }

            if (cdef.areaId == 0) {
                if (!gateOutdoor) { cArea++; continue; }
            }
            else if (curArea != cdef.areaId) {
                cArea++;
                continue;
            }

            bool lampIn = true;
            float lampAlpha = 255.0f;
            if (lamp.bridgeTraffic && cdef.timeOn == 19 && cdef.timeOff == 7) {
                // The provider's ABI v2 verdict already includes the real
                // traffic-light phase; do not apply the fallback clock gate.
                lampIn = lamp.bridgeHasEffect ? lamp.bridgeLit != 0 : true;
            }
            else if (cdef.areaId != 0) {
                lampIn = (cdef.timeOn == 19 && cdef.timeOff == 7)
                    ? true : CClock::GetIsTimeInRange(cdef.timeOn, cdef.timeOff);
            }
            else if (cdef.timeOn != 19 || cdef.timeOff != 7) {
                lampIn = CClock::GetIsTimeInRange(cdef.timeOn, cdef.timeOff);
            }
            else {
                lampIn = gateNight && gateAlpha;
                lampAlpha = timeAlpha;
            }
            if (!lampIn) { cTimeWin++; continue; }

            CityEmitLamp(lamp, cdef, cam, dist, farClip, lampAlpha, ms);
            s_cityEmitted++;
        }

        CitySubmitAdditional(cam, farClip, timeAlpha, ms, curArea, gateOutdoor);

        if (diag) {
            CityLog("[CityLights] emit: stale=%d far=%d nearCor=%d nearAL=%d nodef=%d badidx=%d timewin=%d area=%d orico=%d emitted=%d (lamps=%d)",
                cStale, cFar, cNearCor, cNearAL, cNoDef, cBadIdx, cTimeWin, cArea, s_oricoMatched, s_cityEmitted, CityLights_Count());
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        OutputDebugStringA("[CityLights] SEH: submit aborted");
    }
    coronaboard::DiagProducerFrame();
}

// ============================================================
// Heli searchlight -> RTX rotating disk light
// ============================================================
// The game's CHeli::ProcessControl tracks the searchlight spot on the ground
// (m_fSearchLightX/Y = smoothed player coords) and CHeli::PreRenderAlways
// draws the ground spot and the head corona at GetMatrix()*(0,7,0) (7m in
// front of the heli). Offsets below are CHeli members validated against the
// original VC exe by the plugin-sdk (CHeli.h).
//   m_fSearchLightX        0x2C4   float world X of the ground spot
//   m_fSearchLightY        0x2C8   float world Y of the ground spot
//   m_fSearchLightIntensity 0x2DC  float 0..1 (0 = searchlight off)
//   m_nVehicleType of CVehicleModelInfo @0x3C == VEHICLE_HELI identifies helis.
static const uintptr_t kHeliOffSearchLightX = 0x2C4;
static const uintptr_t kHeliOffSearchLightY = 0x2C8;
static const uintptr_t kHeliOffSearchLightIntensity = 0x2DC;
// The disk light hangs from the heli's front underside: heli centre plus
// HeadForward along its forward axis minus HeadBelow along its up axis
// (both tunable in [Searchlight]). The game's own head corona
// (matrix*(0,7,0)) sits 7m forward of the centre, and a nose-down hovering
// chopper points that head almost directly above the player — so the beam
// origin should hang near the heli instead of following the player.

static int s_searchlightHelis = 0;   // helis with an active searchlight this frame

void HeliSearchlight_Submit() {
    if (!g_heliSearchlightDisk) return;

    CPool<CVehicle, CAutomobile>* vp = CPools::ms_pVehiclePool;
    if (!vp) return;
    s_searchlightHelis = 0;

    __try {
        // Ground spot Z: the game projects the spot at the player's position,
        // so use the player ped's Z for the beam endpoint.
        float groundZ = GetCameraPos().z;
        if (CWorld::Players && CWorld::Players[0].m_pPed)
            groundZ = CWorld::Players[0].m_pPed->GetPosition().z;

        for (int i = 0; i < vp->m_nSize; i++) {
            CVehicle* v = vp->GetAt(i);
            if (!v) continue;
            short mid = v->m_nModelIndex;
            if (mid < 0) continue;
            CBaseModelInfo* mi = CModelInfo::GetModelInfo(mid);
            if (!mi) continue;
            if (mi->GetModelType() != MODEL_INFO_VEHICLE) continue;
            CVehicleModelInfo* vmi = (CVehicleModelInfo*)mi;
            if (vmi->m_nVehicleType != VEHICLE_HELI) continue;

            float slX = *(float*)((uintptr_t)v + kHeliOffSearchLightX);
            float slY = *(float*)((uintptr_t)v + kHeliOffSearchLightY);
            float slI = *(float*)((uintptr_t)v + kHeliOffSearchLightIntensity);
            if (slI < 0.02f || !_finite(slX) || !_finite(slY)) continue;

            // Searchlight beam origin: heli centre + HeadForward along its
            // forward axis - HeadBelow along its up axis (tunable in
            // [Searchlight]). NOT the game's head corona point (centre + 7m
            // forward), which ends up above the player when the chopper
            // hovers nose-down.
            const CMatrix& m = v->GetMatrix();
            float hx = m.GetPosition().x
                + m.GetForward().x * kSearchlightHeadForward
                - m.GetUp().x * kSearchlightHeadBelow;
            float hy = m.GetPosition().y
                + m.GetForward().y * kSearchlightHeadForward
                - m.GetUp().y * kSearchlightHeadBelow;
            float hz = m.GetPosition().z
                + m.GetForward().z * kSearchlightHeadForward
                - m.GetUp().z * kSearchlightHeadBelow;

            // Beam direction: origin -> ground spot (world coords).
            float dx = slX - hx, dy = slY - hy, dz = groundZ - hz;
            float len = sqrtf(dx * dx + dy * dy + dz * dz);
            if (len < 0.5f) continue;   // degenerate (spot on top of the head)
            dx /= len; dy /= len; dz /= len;

            if (slI > 1.0f) slI = 1.0f;
            float radiance = slI * kSearchlightRadiance;
            if (radiance < 0.05f) continue;

            SubmitSearchlightDisk(HashSearchlight((uintptr_t)v),
                hx, hy, hz, dx, dy, dz, radiance,
                kSearchlightDiskSize, kSearchlightConeDeg, kSearchlightVolumetric);
            s_searchlightHelis++;

            static bool s_slLogged = false;
            if (!s_slLogged) {
                s_slLogged = true;
                CityLog("[CityLights] searchlight: heli=%p mid=%d intensity=%.2f head=(%.1f,%.1f,%.1f) spot=(%.1f,%.1f)",
                    (void*)v, (int)mid, slI, hx, hy, hz, slX, slY);
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        OutputDebugStringA("[CityLights] SEH: searchlight submit aborted");
    }
}
