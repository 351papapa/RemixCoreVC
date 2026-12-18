#include <atomic>
#include "CoreIni.h"
#include "CoronaBoard.h"
#include <remix_local_coronas.h>
#include "CoronaBoardMath.h"
#include "LensFlareProfile.h"
#include "LocalStarburst.h"

#include <windows.h>

#include "Config.h"
#include "CDraw.h"
#include "CTimer.h"
#include "CScene.h"
#include "RemixLights.h"
#include "WorldMeshModule.h"
#include "GameLogPath.h"
#include "ModuleLogSwitch.h"

#include "rw/rwcore.h"
#include "remix/remix_c.h"
#include "xxhash.h"

#include <cstdio>
#include <cmath>

// NOTE: this file is compiled in the project's MBCS (GBK/936) code page, so the
// source is kept pure ASCII on purpose: a stray multi-byte sequence in a comment
// can swallow the following line. Do not add non-ASCII text here.
//
// Also note <minwindef.h> defines near and far as empty macros, so no identifier
// in this file may start with either word, and neither may be #undef'd (that
// breaks wincodec.h and friends).

namespace coronaboard {


// The VC SDK declares this getter but its library has no implementation.
// Read RW's pending cache rather than IDirect3DDevice8's stale, unflushed state.
// Verified in the shipped 1.0 executable: RwD3D8SetTextureStageState at 0x658310
// writes value at 0x7876F8 + ((stage * 32 + type) * 8), then marks it dirty.
static void FlareGetTextureStageState(RwUInt32 stage, RwUInt32 type, RwUInt32* value)
{
    *value = *reinterpret_cast<const RwUInt32*>(0x7876F8 + ((stage * 32 + type) * 8));
}

// Upper bound on boards submitted in one frame. The list is filled first-come-
// first-served, so an undersized cap does not drop a few: it drops whatever
// happened to be pushed last, which is why the producer applies the same distance
// gate before pushing (see CoronaBoard.h).
//
// Measured history, which is why this is now sized for the whole corpus rather
// than for a guess: 512 boards gave dropped=7545581 with boards=0 drawn; 1024 gave
// dropped=1544711; 2048 still gave dropped=1292367 once the group filter stopped
// blocking 3346 lamp rows. 4096 leaves headroom, and the largest index
// (4096*4-1 = 16383) still fits RwImVertexIndex.
static const int kMaxBoards = 4096;

// Fallback corona image for lamp-database boards. VCLodLights.dat carries no
// per-lamp texture, so all city lamps share this one: index 1 of gpCoronaTexture
// is "corona", the plain round glow the game uses for ordinary coronas.
static const int kCoronaTextureAddress = 0x695538;
static const int kFallbackCoronaIndex = 1;

static RwTexture* FallbackCoronaTexture()
{
    __try {
        RwTexture** gp = (RwTexture**)kCoronaTextureAddress;
        return gp[kFallbackCoronaIndex];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// ============================================================
// Per-frame board list.
//
// Filled by CityLights through PushLamp(), once per frame, immediately before it
// emits the matching RTX light. There used to be a second input here fed by the
// legacy 2DFX sprite capture; it was removed because that path cannot see the city
// lamp coronas (see CoronaBoard.h) and, worse, its records carried no position or
// colour, so any sprite draw would have injected zero-valued boards at the world
// origin and eaten the board budget.
// ============================================================
static LampRecord g_lamps[kMaxBoards];
static int g_lampCount = 0;
static unsigned int g_diagPushed = 0;
static unsigned int g_diagDropped = 0;
static unsigned int g_diagBeginCalls = 0;

// The position-based de-duplication ring that used to live here was removed; see
// the note in PushLampAt. These are the remaining rejection counters.
static unsigned int g_diagGated = 0;
static unsigned int g_diagSection = 0;     // rejected by the Sections list
static unsigned int g_diagDuplicate = 0;   // skipped as a provider duplicate

// Which producer supplied the boards, for attribution in the diagnostic line.
static unsigned int g_srcPushed[kSrcCount] = { 0 };
static unsigned int g_srcDrawn[kSrcCount] = { 0 };
// What the im3d path actually bound as the corona image. A null texture or raster
// means the boards draw untextured, which reads as a solid-colour card.
static bool g_texOk = false;

static int g_texW = 0, g_texH = 0, g_texDepth = 0;

static const int kMaxVehicleFlares = 512;
static LampRecord g_vehicleFlares[kMaxVehicleFlares];
static unsigned long long g_vehicleFlareIds[kMaxVehicleFlares];
static unsigned g_vehicleFlareFrame = ~0u;
static int g_vehicleFlareCount = 0;

void PushVehicleFlare(unsigned long long identity, float x, float y, float z,
    float dx, float dy, float dz, float coneDegrees,
    float r, float g, float b, float alpha, VehicleBulb bulb, float starRadius)
{
    const unsigned frame = CTimer::m_FrameCounter;
    if (g_vehicleFlareFrame != frame) {
        g_vehicleFlareFrame = frame;
        g_vehicleFlareCount = 0;
    }
    if (!Scene.m_pCamera) return;
    RwFrame* cameraFrame = RwCameraGetFrame(Scene.m_pCamera);
    RwMatrix* cameraMatrix = cameraFrame ? RwFrameGetLTM(cameraFrame) : nullptr;
    if (!cameraMatrix) return;
    const RwV3d& camera = cameraMatrix->pos;
    const float vx = camera.x-x, vy = camera.y-y, vz = camera.z-z;
    const float distance = sqrtf(vx*vx + vy*vy + vz*vz);
    const float directionLength = sqrtf(dx*dx + dy*dy + dz*dz);
    if (!(distance > 0.01f && distance < 200.f && directionLength > 0.001f && alpha > 0.f)) return;
    // Headlight glare drops away toward the side of the vehicle; rear lamps
    // retain their broader visible hemisphere. Correct outward direction is unchanged.
    const bool headlight = bulb == VehicleBulb::Head;
    const float angleLimit = headlight ? 65.f : 85.f;
    const float angle = (std::max)(5.f, (std::min)(angleLimit, coneDegrees)) * 0.01745329252f;
    const float cosine = (vx*dx + vy*dy + vz*dz) / (distance*directionLength);
    const float facing = SmoothBand(cosine, cosf(angle), cosf(angle*0.65f));
    const float gain = facing * (std::min)(1.f, alpha/255.f);
    if (!(gain > 0.002f) || !(r > 0.f || g > 0.f || b > 0.f)) return;
    LampRecord rec{};
    // The supplied direction points out from either bulb. Rear cards use the measured native clearance.
    const float offsetScale = (headlight ? 0.1f : 0.025f) / directionLength;
    rec.x=x+dx*offsetScale; rec.y=y+dy*offsetScale; rec.z=z+dz*offsetScale;
    rec.r=(unsigned char)((std::max)(0.f,(std::min)(255.f,r))*gain);
    rec.g=(unsigned char)((std::max)(0.f,(std::min)(255.f,g))*gain);
    rec.b=(unsigned char)((std::max)(0.f,(std::min)(255.f,b))*gain);
    rec.lit=1; rec.source=headlight?kSrcVehicleHead:kSrcVehicleTail;
    rec.starKind = headlight ? StarKind::Headlight : StarKind::TailLight;
    rec.starId = identity;
    rec.starRadius = starRadius;
    for (int i=0; i<g_vehicleFlareCount; ++i) {
        if (g_vehicleFlareIds[i]==identity) { g_vehicleFlares[i]=rec; return; }
    }
    if (g_vehicleFlareCount < kMaxVehicleFlares) {
        g_vehicleFlareIds[g_vehicleFlareCount]=identity;
        g_vehicleFlares[g_vehicleFlareCount++]=rec;
    }
}

void BeginLamps()
{
    ++g_diagBeginCalls;
    g_lampCount = 0;
}

void PushLamp(const LampRecord& rec)
{
    ++g_diagPushed;
    if (g_lampCount < kMaxBoards)
        g_lamps[g_lampCount++] = rec;
    else
        ++g_diagDropped;
}

// Config lives further down (it needs windows.h for the INI calls), but the push
// entry point above it needs the parsed limits, so it is forward declared here.
struct BoardConfig;
static BoardConfig& Cfg();
static void LoadConfig();


// Called by the producer at the end of its frame, so the count can be observed
// on the producer side too. If PushLamp ran and this reads non-zero while
// Render() reads zero, something clears the list in between.
void DiagProducerFrame()
{
    static unsigned int lastLog = 0;
    static unsigned int prevPushed = 0;
    static unsigned int prevBegin = 0;
    static unsigned int prevGated = 0;
    static unsigned int prevSection = 0;
    static unsigned int prevDuplicate = 0;
    const unsigned int now = GetTickCount();
    if (now - lastLog < 4000) return;
    lastLog = now;

    char dbg[256];
    _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
        "[CoronaBoard] producer begin=%u pushed=%u gated=%u sec=%u dup=%u | countNow=%d dropped=%u",
        g_diagBeginCalls - prevBegin, g_diagPushed - prevPushed,
        g_diagGated - prevGated, g_diagSection - prevSection, g_diagDuplicate - prevDuplicate,
        g_lampCount, g_diagDropped);
    OutputDebugStringA(dbg);
    FILE* cbLog = modulelog::open<modulelog::RtxLights>("CoronaBoard.log", "a");
    if (cbLog) { fprintf(cbLog, "%s\n", dbg); fclose(cbLog); }
    prevBegin = g_diagBeginCalls;
    prevPushed = g_diagPushed;
    prevGated = g_diagGated;
    prevSection = g_diagSection;
    prevDuplicate = g_diagDuplicate;
}

// ---- diagnostics ----
static unsigned int g_diagSpriteCalls = 0;
static unsigned int g_diagSpritePending = 0;
static unsigned int g_diagSpriteFrom2DFX = 0;
static unsigned int g_diagSpritePrev[3] = { 0, 0, 0 };

// Render() path accounting. Every early return has its own counter so a single
// run shows exactly which guard stopped the boards, instead of leaving a silent
// empty frame. Reported by DiagRenderPath().
enum {
    kExitDisabled = 0,
    kExitNoLamps,
    kExitNoCamera,
    kExitNoFrame,
    kExitNoMatrix,
    kExitBadBasis,
    kExitBadFov,
    kExitReached,        // ran to the end and reported
    kExitCount
};
static unsigned int g_diagEnter = 0;
static unsigned int g_diagExit[kExitCount] = { 0 };

void DiagRenderPath()
{
    static unsigned int lastLog = 0;
    static unsigned int prevEnter = 0;
    static unsigned int prevExit[kExitCount] = { 0 };

    const unsigned int now = GetTickCount();
    if (now - lastLog < 4000) return;
    lastLog = now;

    char dbg[320];
    _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
        "[CoronaBoard] path enter=%u disabled=%u noLamps=%u noCam=%u noFrame=%u noMat=%u badBasis=%u badFov=%u ok=%u lamps=%d cam=%d",
        g_diagEnter - prevEnter,
        g_diagExit[kExitDisabled] - prevExit[kExitDisabled],
        g_diagExit[kExitNoLamps] - prevExit[kExitNoLamps],
        g_diagExit[kExitNoCamera] - prevExit[kExitNoCamera],
        g_diagExit[kExitNoFrame] - prevExit[kExitNoFrame],
        g_diagExit[kExitNoMatrix] - prevExit[kExitNoMatrix],
        g_diagExit[kExitBadBasis] - prevExit[kExitBadBasis],
        g_diagExit[kExitBadFov] - prevExit[kExitBadFov],
        g_diagExit[kExitReached] - prevExit[kExitReached],
        g_lampCount,
        Scene.m_pCamera ? 1 : 0);
    OutputDebugStringA(dbg);
    FILE* cbLog = modulelog::open<modulelog::RtxLights>("CoronaBoard.log", "a");
    if (cbLog) { fprintf(cbLog, "%s\n", dbg); fclose(cbLog); }

    prevEnter = g_diagEnter;
    for (int i = 0; i < kExitCount; i++) prevExit[i] = g_diagExit[i];
}

void DiagSpriteCall(bool pendingCapture)
{
    ++g_diagSpriteCalls;
    if (pendingCapture) ++g_diagSpritePending;
}

// ============================================================
// Config: [CoronaBoard] in VCRTXRemix\RTXLights.ini
// ============================================================
struct BoardConfig {
    float renderBackend = 0; // 0 IM3D, 1 Remix mesh, 2 RTX filter.
    bool coreFallback = true;
    float coreFalloff = 6.0f;
    bool  enabled = false;
    float dIn0 = 40.0f;     // <= this distance: fully invisible
    float dIn1 = 80.0f;     // >= this distance: fade-in complete (full)
    float dOut0 = 400.0f;   // <= this distance: stays at full brightness
    float dOut1 = 700.0f;   // >= this distance: fully gone
    float dMax = 900.0f;    // hard distance cut (0 = use dOut1)
    float szScale = 1.0f;   // world size multiplier
    float minHalf = 0.02f;  // world-unit floor, avoids degenerate quads
    float maxHalf = 12.0f;  // world-unit ceiling on the grown board half size
    // Board half height as a fraction of the half-view height at that distance.
    // 0.02 means the glow spans about 4% of the screen height, at any distance.
    float angSize = 0.02f;
    // Distant-corona size growth, ported from Project2DFX (LODLights.ixx:856-857).
    // 1.0 disables it and gives a constant on-screen size.
    float growStart = 260.0f;
    float growEnd = 1000.0f;
    float growMax = 4.0f;
    // Which lamp groups may NOT draw a board. Empty = every group draws. The DAT mixes
    // street lamps with traffic signals, billboards, floodlights and interior
    // lights in one format, and drawing all of them is not what was asked for.
    char sections[512] = { 0 };
    // The DAT marks rows with "# @2dfx". That marks them as part of the
    // Project2DFX effect family, NOT as something already drawn: on this install
    // Project2DFX's own corona pool is empty (VCLodLights.ini has
    // MaxNumberOfLodLights=0), so nothing else renders them.
    //
    // Measured: 1071 of the 1283 street-lamp rows carry the marker, against 212
    // without. Skipping them removes 83% of the street lamps and is why the lamps
    // were invisible. Kept as a switch only because an install that does run
    // Project2DFX's own pool would otherwise double up.
    bool skipProviderDuplicates = false;
    // Diagnostic: export the bound vanilla raster to VCRTXRemix\Textures\corona_vanilla.dds.
    bool dumpTexture = false;
    unsigned char alphaBase = 255;
    // Overall glow brightness, applied on top of the distance band. The im3d
    // backend has no emissive material to scale (that is Backend=1's
    // EmissiveIntensity), so without this it has no intensity control at all:
    // its brightness comes from the vertex colour, which was only ever the fade.
    float brightness = 1.0f;
    bool lensFlare = true;
    float originalHalf = 0.0f; // 0: size at NearFadeStart; database has no native sprite size
    float flareBrightness = 0.55f;
    float flareAngular = 0.66f; // half width / view half height
    float flareAspect = 1.0f; // square profile: never stretch its circular core
    float flareCloseEnd = 1.0f;
    float flareCloseStart = 4.0f;

    // Backend: 0 = im3d raster only (stock-like look, proven path),
    //          1 = Remix API mesh + emissive material (ray-traced, reflections).
    // Emissive strength for Backend=1, multiplied by Brightness.
    //
    // The chain is emissive = emissiveColorConstant * emissiveTexture.rgb * intensity,
    // and the exported texture's rgb IS the glow mask (255 at the centre, 0 at the
    // edge), so the mask supplies the falloff and this only sets the level.
    //
    // 1.0 is the ceiling that keeps the brightest possible lamp from clipping: a lamp
    // with max channel 255 gives 1.0 * 1.0 * 1.0. The value used to be 6.0, which put
    // the core at 6x white; anything that overexposed reads as a hard-edged disc,
    // because the saturated core swallows the falloff and bloom spreads what is left.
    float emissiveIntensity = 0.4f;
    // Diagnostic switch for Backend=1: when off, the material references no texture
    // at all, so anything still drawn comes from the constants alone. Comparing a run
    // with this on and off separates "the texture is not being sampled" from "the
    // texture is sampled but something else dominates", which cannot be told apart
    // from the picture alone.
    bool useTexture = true;
    // Optional emissive texture. Empty or missing -> procedural emissive
    // constant, so the feature works without shipping a new DDS asset.
    wchar_t texturePath[MAX_PATH] = { 0 };
};

static BoardConfig g_cfg;
static BoardConfig& Cfg() { return g_cfg; }
static bool g_cfgLoaded = false;

static void LoadConfig()
{
    if (g_cfgLoaded) return;
    g_cfgLoaded = true;

    char dllPath[MAX_PATH] = { 0 };
    gameroot::copyDirA(dllPath, sizeof(dllPath));

    char iniPath[MAX_PATH];
    _snprintf_s(iniPath, sizeof(iniPath), _TRUNCATE,
        "%sVCRTXRemix\\RTXLights.ini", dllPath);

    auto readCfg = [&](const char* key, float def) -> float {
        char buf[64], defStr[32];
        _snprintf_s(defStr, sizeof(defStr), _TRUNCATE, "%g", def);
        coreini::readStringA("CoronaBoard", key, defStr, buf, sizeof(buf), iniPath);
        return (float)atof(buf);
    };

    g_cfg.enabled   = coreini::readIntA("CoronaBoard", "Enable", 0, iniPath) != 0;
    const bool legacyPostFx = coreini::readIntA("CoronaBoard", "CorePostFx", 0, iniPath) != 0;
    const int legacyBackend = coreini::readIntA("CoronaBoard", "Backend", 0, iniPath);
    g_cfg.renderBackend = float(std::clamp(int(coreini::readIntA("CoronaBoard", "RenderBackend",
        legacyPostFx ? 2 : legacyBackend == 1 ? 1 : 0, iniPath)), 0, 2));
    g_cfg.coreFallback = coreini::readIntA("CoronaBoard", "CorePostFxFallback", 1, iniPath) != 0;
    g_cfg.coreFalloff = readCfg("CorePostFxFalloff", 6.0f);
    if (!std::isfinite(g_cfg.coreFalloff) || g_cfg.coreFalloff < 1.f || g_cfg.coreFalloff > 32.f) g_cfg.coreFalloff = 6.f;
    g_cfg.dIn0      = readCfg("NearFadeEnd", g_cfg.dIn0);
    g_cfg.dIn1      = readCfg("NearFadeStart", g_cfg.dIn1);
    g_cfg.dOut0     = readCfg("FarFadeStart", g_cfg.dOut0);
    g_cfg.dOut1     = readCfg("FarFadeEnd", g_cfg.dOut1);
    g_cfg.dMax      = readCfg("MaxDist", g_cfg.dMax);
    g_cfg.szScale   = readCfg("SizeScale", g_cfg.szScale);
    g_cfg.minHalf   = readCfg("MinHalfHeight", g_cfg.minHalf);
    g_cfg.maxHalf   = readCfg("MaxHalfHeight", g_cfg.maxHalf);
    g_cfg.brightness = readCfg("Brightness", g_cfg.brightness);
    g_cfg.lensFlare = coreini::readIntA("CoronaBoard", "LensFlareEnable", 1, iniPath) != 0;
    g_cfg.originalHalf = readCfg("OriginalHalfHeight", 0.0f);
    g_cfg.flareBrightness = readCfg("LensFlareBrightness", 0.55f);
    g_cfg.flareAngular = readCfg("LensFlareAngularSize", 0.66f);
    g_cfg.flareAspect = readCfg("LensFlareAspect", 1.0f);
    g_cfg.flareCloseEnd = readCfg("LensFlareCloseEnd", 1.0f);
    g_cfg.flareCloseStart = readCfg("LensFlareCloseStart", 4.0f);
    if (!std::isfinite(g_cfg.originalHalf) || g_cfg.originalHalf < 0.f || g_cfg.originalHalf > 12.f) g_cfg.originalHalf = 0.f;
    if (!(g_cfg.flareBrightness >= 0.f && g_cfg.flareBrightness <= 1.f)) g_cfg.flareBrightness = 0.55f;
    if (!(g_cfg.flareAngular > 0.f && g_cfg.flareAngular <= 1.0f)) g_cfg.flareAngular = 0.66f;
    if (!(g_cfg.flareAspect >= 0.8f && g_cfg.flareAspect <= 1.25f)) g_cfg.flareAspect = 1.f;
    if (!(g_cfg.flareCloseEnd >= 0.f && g_cfg.flareCloseEnd <= 10.f)) g_cfg.flareCloseEnd = 1.f;
    if (!(g_cfg.flareCloseStart > g_cfg.flareCloseEnd && g_cfg.flareCloseStart <= 20.f)) g_cfg.flareCloseStart = g_cfg.flareCloseEnd + 3.f;
    g_cfg.useTexture =
        coreini::readIntA("CoronaBoard", "UseTexture", 1, iniPath) != 0;
    g_cfg.dumpTexture =
        coreini::readIntA("CoronaBoard", "DumpTexture", 0, iniPath) != 0;
    g_cfg.angSize   = readCfg("AngularSize", g_cfg.angSize);
    g_cfg.growStart = readCfg("GrowStart", g_cfg.growStart);
    g_cfg.growEnd   = readCfg("GrowEnd", g_cfg.growEnd);
    g_cfg.growMax   = readCfg("GrowMax", g_cfg.growMax);
    g_cfg.skipProviderDuplicates =
        coreini::readIntA("CoronaBoard", "SkipProviderDuplicates", 0, iniPath) != 0;
    coreini::readStringA("CoronaBoard", "Sections",
        "MTraffic,BillBd",
        g_cfg.sections, sizeof(g_cfg.sections), iniPath);

    {
        char tex[64] = { 0 };
        coreini::readStringA("CoronaBoard", "EmissiveTexture", "",
            tex, sizeof(tex), iniPath);
        // Relative paths resolve against the game root (the directory holding
        // gta-vc.exe), which is what the rest of the plugin already assumes.
        if (tex[0]) {
            MultiByteToWideChar(CP_ACP, 0, tex, -1, g_cfg.texturePath, MAX_PATH);
        }
        g_cfg.emissiveIntensity = readCfg("EmissiveIntensity", g_cfg.emissiveIntensity);
        if (g_cfg.emissiveIntensity < 0.f) g_cfg.emissiveIntensity = 0.f;
    }

    // Sanity: dIn0 <= dIn1 <= dOut0 < dOut1. Shared with the offline test so the
    // tested clamping is the clamping that ships.
    BandConfig band{ g_cfg.dIn0, g_cfg.dIn1, g_cfg.dOut0, g_cfg.dOut1,
                     g_cfg.dMax, g_cfg.szScale, g_cfg.minHalf };
    SanitizeBand(band);
    g_cfg.dIn0 = band.inEnd;
    g_cfg.dIn1 = band.inStart;
    g_cfg.dOut0 = band.outStart;
    g_cfg.dOut1 = band.outEnd;
    g_cfg.dMax = band.maxDist;
    g_cfg.szScale = band.sizeScale;
    g_cfg.minHalf = band.minHalf;
    if (!(g_cfg.brightness >= 0.f)) g_cfg.brightness = 1.0f;
    if (g_cfg.brightness > 8.f) g_cfg.brightness = 8.f;
    if (!(g_cfg.angSize > 0.f)) g_cfg.angSize = 0.02f;
    if (g_cfg.angSize > 1.f) g_cfg.angSize = 1.f;
    if (!(g_cfg.growMax >= 1.f)) g_cfg.growMax = 1.f;
    if (g_cfg.growMax > 16.f) g_cfg.growMax = 16.f;
    if (!(g_cfg.growEnd > g_cfg.growStart)) g_cfg.growEnd = g_cfg.growStart + 1.f;
    if (g_cfg.emissiveIntensity < 0.f) g_cfg.emissiveIntensity = 0.f;

    char dbg[256];
    _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
        "[CoronaBoard] cfg enable=%d fadeIn=%.1f..%.1f fadeOut=%.1f..%.1f dMax=%.1f sizeScale=%.3f angSize=%.4f backend=%d",
        (int)g_cfg.enabled, g_cfg.dIn0, g_cfg.dIn1,
        g_cfg.dOut0, g_cfg.dOut1, g_cfg.dMax, g_cfg.szScale,
        g_cfg.angSize, int(g_cfg.renderBackend));
    OutputDebugStringA(dbg);
    FILE* cbLog = modulelog::open<modulelog::RtxLights>("CoronaBoard.log", "a");
    if (cbLog) { fprintf(cbLog, "%s\n", dbg); fclose(cbLog); }
}

bool Enabled() { LoadConfig(); return g_cfg.enabled; }

// ============================================================
// Vanilla texture export (diagnostic, off by default)
// ============================================================
// Purpose: the mesh backend cannot sample the game's texture dictionary, because
// remixapi_MaterialInfo references texture *files*. This writes the raster the im3d
// backend already binds, so both backends can show the same artwork.
//
// The dimensions come from RwRasterGetWidth/Height/Depth, never from struct fields:
// on this build the SDK header's RwRaster layout does not match the runtime object
// (raster->width read 1841271152 and raster->cFormat read 0 on a texture that binds
// and draws correctly). An earlier version of this code read those fields and could
// therefore never have produced a usable file; that version was deleted, and this
// one is built on the accessors instead.
//
// The channel layout cannot be read from any accessor, so it is decided by test:
// whatever 16-bit layout makes the alpha channel look like a radial glow is the
// right one. A wrong layout gives noise, which does not pass.
static void WriteDdsBgra(const wchar_t* path, int w, int h, const unsigned char* bgra)
{
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;

    const unsigned int pitch = (unsigned int)w * 4u;
    unsigned char hdr[128];
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, "DDS ", 4);
    auto put = [&](int off, unsigned int v) {
        hdr[off] = (unsigned char)(v & 0xFF);
        hdr[off + 1] = (unsigned char)((v >> 8) & 0xFF);
        hdr[off + 2] = (unsigned char)((v >> 16) & 0xFF);
        hdr[off + 3] = (unsigned char)((v >> 24) & 0xFF);
    };
    put(4, 124);
    // DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PIXELFORMAT | DDSD_PITCH.
    //
    // This used to set DDSD_LINEARSIZE (0x80000) instead of DDSD_PITCH (0x8).
    // LINEARSIZE means "dwPitchOrLinearSize is the total size of the top level" and
    // belongs to block-compressed formats; for an uncompressed BGRA8 surface the
    // loader is told to treat the data as compressed, so the surface comes back
    // wrong. The textures this project already ships and that render correctly
    // (vc_muzzle.dds, vc_sparks.dds) both set PITCH and neither sets LINEARSIZE,
    // which is how the difference was found.
    put(8, 0x1 | 0x2 | 0x4 | 0x1000 | 0x8);
    put(12, (unsigned)h); put(16, (unsigned)w); put(20, pitch);
    put(76, 32); put(80, 0x40 | 0x1); put(88, 32);
    put(92, 0x00FF0000); put(96, 0x0000FF00);
    put(100, 0x000000FF); put(104, 0xFF000000);
    put(108, 0x1000);

    DWORD wrote = 0;
    WriteFile(f, hdr, sizeof(hdr), &wrote, nullptr);
    // RenderWare rasters are bottom-up; DDS is top-down.
    for (int y = h - 1; y >= 0; y--) {
        WriteFile(f, bgra + (size_t)y * pitch, pitch, &wrote, nullptr);
    }
    CloseHandle(f);
}

// Decodes one 16-bit pixel under a candidate layout into BGRA.
// kind: 0 = 4444, 1 = 1555, 2 = 565.
static void Decode16(unsigned int v, int kind, unsigned char* dst)
{
    if (kind == 2) {   // 565: no alpha
        const unsigned int r = (v >> 11) & 0x1F, g = (v >> 5) & 0x3F, b = v & 0x1F;
        dst[0] = (unsigned char)((b << 3) | (b >> 2));
        dst[1] = (unsigned char)((g << 2) | (g >> 4));
        dst[2] = (unsigned char)((r << 3) | (r >> 2));
        dst[3] = 255;
    } else if (kind == 1) {  // 1555
        dst[0] = (unsigned char)((v & 0x1F) * 255 / 31);
        dst[1] = (unsigned char)(((v >> 5) & 0x1F) * 255 / 31);
        dst[2] = (unsigned char)(((v >> 10) & 0x1F) * 255 / 31);
        dst[3] = (v & 0x8000) ? 255 : 0;
    } else {                 // 4444
        dst[0] = (unsigned char)((v & 0x0F) * 17);
        dst[1] = (unsigned char)(((v >> 4) & 0x0F) * 17);
        dst[2] = (unsigned char)(((v >> 8) & 0x0F) * 17);
        dst[3] = (unsigned char)(((v >> 12) & 0x0F) * 17);
    }
}

// Scores how much a decode looks like a glow: alpha high in the middle, low at the
// edges, averaged over four radial spokes so a single stray pixel cannot decide it.
static int GlowScore(const unsigned char* bgra, int w, int h, int kind,
    const unsigned char* raw, int stride)
{
    if (kind == 3) {   // 8888: alpha is already a byte
        (void)bgra;
        long sum = 0; int n = 0;
        const int steps = 16;
        for (int dir = 0; dir < 4; dir++) {
            for (int k = 0; k < steps; k++) {
                const int t = k * (w / 2 - 1) / (steps - 1 ? steps - 1 : 1);
                const int x = dir & 1 ? w / 2 + t : w / 2 - t;
                const int y = dir & 2 ? h / 2 + t : h / 2 - t;
                if (x < 0 || y < 0 || x >= w || y >= h) continue;
                sum += raw[(size_t)y * stride + (size_t)x * 4 + 3];
                n++;
            }
        }
        return n ? (int)(sum / n) : 0;
    }
    // For the 16-bit kinds the score is the spread between the centre alpha and the
    // mean of the outermost ring, which a wrong layout makes near zero.
    auto alphaAt = [&](int x, int y) -> int {
        if (x < 0 || y < 0 || x >= w || y >= h) return 0;
        const unsigned int v = (unsigned int)raw[(size_t)y * stride + (size_t)x * 2]
            | ((unsigned int)raw[(size_t)y * stride + (size_t)x * 2 + 1] << 8);
        unsigned char px[4];
        Decode16(v, kind, px);
        return px[3];
    };
    int centre = 0, corner = 0, cn = 0;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++)
            centre += alphaAt(w / 2 + dx, h / 2 + dy);
    centre /= 9;
    corner += alphaAt(0, 0); corner += alphaAt(w - 1, 0);
    corner += alphaAt(0, h - 1); corner += alphaAt(w - 1, h - 1);
    corner /= 4; cn = 1; (void)cn;
    return centre - corner;
}

// Decodes a DXT1 (BC1) image into BGRA.
//
// This is the actual layout of the corona raster. Evidence, in order of how it was
// found:
//   - raster->cFormat reads 0. That is rwRASTERFORMATDEFAULT, which is what a
//     raster with no fixed format reports -- i.e. a hardware-compressed one, not
//     "no format information".
//   - The locked bytes arrive in 4-byte groups separated by runs of 00, which is
//     the shape of DXT colour blocks, not of 16-bit pixels.
//   - The size matches exactly: (128/4)^2 * 8 = 8192 bytes, and the stride is
//     256 = 32 blocks * 8 bytes.
// Decoding the same memory as 4444 or 1555 -- both of which score well on a glow
// test, because a 2-bit index field can look like an alpha ramp -- is what produced
// the "alpha is right, RGB is noise" split.
static bool DecodeDxt1(const unsigned char* src, int stride, int w, int h,
    std::vector<unsigned char>& out)
{
    // A DXT1 row is (w/4) blocks of 8 bytes. If the stride cannot hold that, this
    // is not DXT1 and the caller should not use this path.
    const int blocksPerRow = (w + 3) / 4;
    if (stride < blocksPerRow * 8) return false;

    for (int by = 0; by < (h + 3) / 4; by++) {
        for (int bx = 0; bx < blocksPerRow; bx++) {
            const unsigned char* blk = src + (size_t)by * stride + (size_t)bx * 8;
            const unsigned int c0 = (unsigned int)blk[0] | ((unsigned int)blk[1] << 8);
            const unsigned int c1 = (unsigned int)blk[2] | ((unsigned int)blk[3] << 8);
            const unsigned int bits = (unsigned int)blk[4]
                | ((unsigned int)blk[5] << 8)
                | ((unsigned int)blk[6] << 16)
                | ((unsigned int)blk[7] << 24);

            // RGB565 -> 8 bits, expanding the low bits so 0x1F maps to 255.
            unsigned char pal[4][3];
            auto expand = [](unsigned int v, int shift, int mask, int maxv) {
                const unsigned int t = (v >> shift) & (unsigned int)mask;
                return (unsigned char)(t * 255u / (unsigned int)maxv);
            };
            pal[0][0] = expand(c0, 11, 0x1F, 31); pal[0][1] = expand(c0, 5, 0x3F, 63); pal[0][2] = expand(c0, 0, 0x1F, 31);
            pal[1][0] = expand(c1, 11, 0x1F, 31); pal[1][1] = expand(c1, 5, 0x3F, 63); pal[1][2] = expand(c1, 0, 0x1F, 31);
            if (c0 > c1) {
                // Four-colour block: two interpolated entries at 1/3 and 2/3.
                for (int k = 0; k < 3; k++) {
                    pal[2][k] = (unsigned char)((2 * pal[0][k] + pal[1][k]) / 3);
                    pal[3][k] = (unsigned char)((pal[0][k] + 2 * pal[1][k]) / 3);
                }
            } else {
                // Three-colour block: entry 2 is the midpoint, entry 3 is opaque black.
                for (int k = 0; k < 3; k++) pal[2][k] = (unsigned char)((pal[0][k] + pal[1][k]) / 2);
                pal[3][0] = pal[3][1] = pal[3][2] = 0;
            }

            for (int py = 0; py < 4; py++) {
                const int y = by * 4 + py;
                if (y >= h) break;
                for (int px = 0; px < 4; px++) {
                    const int x = bx * 4 + px;
                    if (x >= w) continue;
                    const unsigned int idx = (bits >> (2 * (py * 4 + px))) & 0x3u;
                    unsigned char* d = &out[((size_t)y * w + (size_t)x) * 4];
                    d[0] = pal[idx][2];   // B
                    d[1] = pal[idx][1];   // G
                    d[2] = pal[idx][0];   // R
                    // The corona stores its shape in the colour, not in an alpha
                    // channel: DXT1 has one bit of alpha and this block is the
                    // four-colour form, so every texel would be opaque and the glow
                    // would arrive as an opaque white square. Luminance is what the
                    // source uses to mean "how much glow here", so it becomes alpha.
                    d[3] = (unsigned char)((299u * d[2] + 587u * d[1] + 114u * d[0]) / 1000u);
                }
            }
        }
    }
    return true;
}

// One-shot export of the bound corona raster. Enabled by [CoronaBoard] DumpTexture.
static void DumpCoronaRasterOnce()
{
    static bool s_done = false;
    if (s_done) return;
    s_done = true;

    RwTexture* tex = FallbackCoronaTexture();
    if (!tex) { OutputDebugStringA("[CoronaBoard] dump: no texture"); return; }
    RwRaster* raster = RwTextureGetRaster(tex);
    if (!raster) { OutputDebugStringA("[CoronaBoard] dump: no raster"); return; }

    const int w = RwRasterGetWidth(raster);
    const int h = RwRasterGetHeight(raster);
    const int depth = RwRasterGetDepth(raster);
    if (w <= 0 || h <= 0 || w > 2048 || h > 2048) {
        OutputDebugStringA("[CoronaBoard] dump: implausible size"); return;
    }
    if (depth != 16 && depth != 32) {
        char m[96];
        _snprintf_s(m, sizeof(m), _TRUNCATE,
            "[CoronaBoard] dump: depth %d not handled", depth);
        OutputDebugStringA(m);
        return;
    }

    RwUInt8* raw = RwRasterLock(raster, 0, rwRASTERLOCKREAD);
    if (!raw) { OutputDebugStringA("[CoronaBoard] dump: lock failed"); return; }
    const int stride = RwRasterGetStride(raster);
    if (stride < w * (depth / 8)) {
        RwRasterUnlock(raster);
        OutputDebugStringA("[CoronaBoard] dump: stride too small");
        return;
    }

    // Choose the layout: for 32-bit there is only one; for 16-bit pick the layout
    // whose alpha has the largest centre-to-edge spread.
    int bestKind = 3, bestScore = -1;
    if (depth == 16) {
        for (int kind = 0; kind < 3; kind++) {
            const int sc = GlowScore(nullptr, w, h, kind, raw, stride);
            if (sc > bestScore) { bestScore = sc; bestKind = kind; }
        }
    }

    std::vector<unsigned char> out((size_t)w * h * 4, 0);
    // Try DXT1 first: it is the layout this raster actually uses, and the test is
    // exact rather than statistical (the stride has to be able to hold (w/4) blocks
    // of 8 bytes), so it cannot be picked by coincidence.
    const bool isDxt1 = DecodeDxt1(raw, stride, w, h, out);
    if (!isDxt1) {
        for (int y = 0; y < h; y++) {
            const unsigned char* s = raw + (size_t)y * stride;
            unsigned char* d = &out[(size_t)y * w * 4];
            for (int x = 0; x < w; x++) {
                if (depth == 32) {
                    d[0] = s[x * 4 + 0]; d[1] = s[x * 4 + 1];
                    d[2] = s[x * 4 + 2]; d[3] = s[x * 4 + 3];
                } else {
                    const unsigned int v = (unsigned int)s[x * 2]
                        | ((unsigned int)s[x * 2 + 1] << 8);
                    Decode16(v, bestKind, &d[x * 4]);
                }
            }
        }
    }

    RwRasterUnlock(raster);

    WriteDdsBgra(gameroot::resolveW(L"VCRTXRemix\\Textures\\corona_vanilla.dds").c_str(), w, h, out.data());

    char dbg[192];
    _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
        "[CoronaBoard] dump: wrote corona_vanilla.dds %dx%d d=%d stride=%d dxt1=%d kind=%d score=%d",
        w, h, depth, stride, (int)isDxt1, bestKind, bestScore);
    OutputDebugStringA(dbg);
    FILE* cbLog = modulelog::open<modulelog::RtxLights>("CoronaBoard.log", "a");
    if (cbLog) { fprintf(cbLog, "%s\n", dbg); fclose(cbLog); }
}

// ============================================================
// Corona texture hash -> emissive material
// ============================================================
// The im3d backend draws the game's own corona raster, which carries no emissive
// material of any kind: Remix renders it as a card, so it lights nothing and cannot be
// pushed past its 8-bit vertex colour. Remix can be told to rewrite such a material -
// see rtx.fork.emissiveTextures - but it keys that on the texture hash it computed for
// the texture, and that hash cannot be compiled in:
//
//   - it depends on the texture data, and the corona lives in the game's own archive
//     (particle.txd / particles.txd), which users replace;
//   - the archive is decoded at load time, so the bytes Remix hashes are whatever the
//     game uploaded, not anything on our disk.
//
// So compute it here, from the raster we are about to bind, and register the result at
// run time. Nothing in this file hard-codes a hash.
//
// Several candidate byte layouts are registered because the exact buffer Remix hashes is
// not visible from here: the raster is DXT1 on this build, so the staging data Remix sees
// may be the compressed blocks rather than the decoded RGBA we would write to a DDS, and
// RenderWare's row order is bottom-up while D3D's is top-down. Registering every plausible
// candidate costs a few extra entries in a hash set; registering only the wrong one costs
// a feature that silently does nothing. The match is confirmed by Remix logging the
// override, so the log says which candidate was right.
// ============================================================
// im3d corona texture from our own DDS
// ============================================================
// The im3d backend only needs *a* raster bound to rwRENDERSTATETEXTURERASTER - it does not
// care where the image came from. So build one from the configured DDS and hand it to the
// batch directly. That is the whole feature: the quad draws our artwork, and because the
// material Remix sees is built from that texture, it is our texture's albedo that reaches the
// ray tracer, on every install, regardless of what the player's particle archive contains.
//
// This is deliberately not the texture-hash route. Matching the game's own corona by hash
// means the material is only correct when the hash lines up, which cannot hold across
// installations because the archive is user-replaceable; owning the texture removes the
// question instead of answering it.
//
// Same construction the flame/smoke modules already use for their runtime-made textures
// (rtx_lights_module.cpp, veh_lights_module.cpp): RwRasterCreate + lock + fill + RwTextureCreate.
static RwTexture* BuildCoronaTextureFromDds(const char* path)
{
    if (!path || !path[0]) return nullptr;

    FILE* f = fopen(path, "rb");
    if (!f) return nullptr;

    unsigned char hdr[128];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || memcmp(hdr, "DDS ", 4) != 0) {
        fclose(f);
        return nullptr;
    }

    const int h = (int)(hdr[12] | (hdr[13] << 8) | (hdr[14] << 16) | (hdr[15] << 24));
    const int w = (int)(hdr[16] | (hdr[17] << 8) | (hdr[18] << 16) | (hdr[19] << 24));
    const unsigned int pfFlags = (unsigned int)(hdr[80] | (hdr[81] << 8) | (hdr[82] << 16) | (hdr[83] << 24));
    const unsigned int fourCC = (unsigned int)(hdr[84] | (hdr[85] << 8) | (hdr[86] << 16) | (hdr[87] << 24));
    const unsigned int bits = (unsigned int)(hdr[88] | (hdr[89] << 8));

    // Uncompressed 32-bit only: the dumped corona is 128x128 A8R8G8B8, and a compressed file
    // would need a decoder this module has no reason to grow.
    // DDPF_FOURCC is 0x4 - 0x40 is DDPF_RGB, which a valid uncompressed file always sets.
    constexpr unsigned int kDdpfFourCC = 0x4u;
    if (w <= 0 || h <= 0 || w > 2048 || h > 2048
        || (pfFlags & kDdpfFourCC) || fourCC != 0 || bits != 32) {
        fclose(f);
        return nullptr;
    }

    const size_t rowBytes = (size_t)w * 4;
    std::vector<unsigned char> pixels(rowBytes * (size_t)h);
    if (fread(pixels.data(), 1, pixels.size(), f) != pixels.size()) {
        fclose(f);
        return nullptr;
    }
    fclose(f);

    RwRaster* raster = RwRasterCreate(w, h, 32, rwRASTERTYPETEXTURE | rwRASTERFORMAT8888);
    if (!raster) return nullptr;

    void* mem = RwRasterLock(raster, 0, rwRASTERLOCKWRITE);
    if (!mem) {
        RwRasterDestroy(raster);
        return nullptr;
    }

    // Two conversions in one pass:
    //  - channel order: DDS stores BGRA in memory for this format, RenderWare 8888 wants RGBA
    //  - row order: DDS is top-down, RenderWare rasters are bottom-up. The DDS export path
    //    reverses rows on the way out, so reverse them again on the way in.
    unsigned char* dst = (unsigned char*)mem;
    for (int y = 0; y < h; y++) {
        const unsigned char* src = &pixels[(size_t)(h - 1 - y) * rowBytes];
        unsigned char* drow = dst + (size_t)y * rowBytes;
        for (int x = 0; x < w; x++) {
            drow[x * 4 + 0] = src[x * 4 + 2];
            drow[x * 4 + 1] = src[x * 4 + 1];
            drow[x * 4 + 2] = src[x * 4 + 0];
            drow[x * 4 + 3] = src[x * 4 + 3];
        }
    }
    RwRasterUnlock(raster);

    RwTexture* texture = RwTextureCreate(raster);
    if (!texture) {
        RwRasterDestroy(raster);
        return nullptr;
    }
    RwTextureSetFilterMode(texture, rwFILTERLINEAR);
    RwTextureSetAddressing(texture, rwTEXTUREADDRESSCLAMP);
    return texture;
}

// The runtime hashes this same independent DDS for the flare material profile.
// RwRasterGetStride is an SDK struct macro, not a runtime accessor on this build.
static RwTexture* LensFlareTexture()
{
    static RwTexture* texture = nullptr;
    static bool tried = false;
    if (tried) return texture;
    tried = true;
    char path[MAX_PATH] = { 0 };
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    char* slash = strrchr(path, '\\');
    if (slash) *(slash + 1) = '\0'; else path[0] = '\0';
    strcat_s(path, "VCRTXRemix\\Textures\\lens_flare_identity.dds");
    texture = BuildCoronaTextureFromDds(path);
    FILE* log = modulelog::open<modulelog::RtxLights>("CoronaBoard.log", "a");
    if (log) {
        fprintf(log, "[LensFlare] identity=%s texture=%s format=BGRA8 alpha=255 blend=ONE/ONE\n",
            path, texture ? "ready" : "FAILED");
        fclose(log);
    }
    return texture;
}

// Resolves the configured texture across the same bases the mesh backend tries, then builds
// the runtime texture once. A missing or unreadable file returns null so the caller keeps the
// game's own artwork instead of drawing untextured quads.
static RwTexture* CoronaTextureFromDds()
{
    static RwTexture* s_texture = nullptr;
    static bool s_tried = false;
    if (s_tried) return s_texture;
    s_tried = true;

    LoadConfig();
    if (!g_cfg.texturePath[0]) return nullptr;

    char narrow[MAX_PATH * 2] = { 0 };
    if (WideCharToMultiByte(CP_ACP, 0, g_cfg.texturePath, -1, narrow, sizeof(narrow), nullptr, nullptr) <= 0) {
        return nullptr;
    }

    s_texture = BuildCoronaTextureFromDds(narrow);

    if (!s_texture) {
        // Retry relative to the executable's own directory: the working directory a plugin
        // runs with is not guaranteed to be the game root.
        char exeDir[MAX_PATH] = { 0 };
        if (GetModuleFileNameA(nullptr, exeDir, MAX_PATH)) {
            char* slash = strrchr(exeDir, '\\');
            if (slash) {
                *(slash + 1) = '\0';
                char joined[MAX_PATH * 2];
                _snprintf_s(joined, sizeof(joined), _TRUNCATE, "%s%s", exeDir, narrow);
                s_texture = BuildCoronaTextureFromDds(joined);
            }
        }
    }

    FILE* log = modulelog::open<modulelog::RtxLights>("CoronaBoard.log", "a");
    if (log) {
        fprintf(log, "[CoronaBoard] im3d texture from DDS \"%s\": %s\n",
            narrow, s_texture ? "ok" : "FAILED, keeping the game's own corona");
        fclose(log);
    }
    return s_texture;
}

// Counted by the producer; reported in the diagnostic line below.
static unsigned int g_pointSkipped = 0;
void NotePointlightSkipped() { ++g_pointSkipped; }

float BoardMaxDist()
{
    LoadConfig();
    return g_cfg.dMax;
}

// Whether a lamp group may draw a board. `list` is an EXCLUDE list: a group draws
// unless it matches an entry, so the default is "everything is a light".
//
// This started as an include list holding the four street-lamp families, which was
// wrong by a wide margin. The corpus has 113 groups totalling 4630 rows and only
// 1283 of them are street lamps, so the include list silently blocked 3346 rows
// (106 groups): sub_floodlite with 134, hogans_alley with 442, and every custom
// group on the airport, the docks and the bridges. Measured `sec=150716` rejections
// in one reporting window. The lights were emitted by the RTX path the whole time;
// only their glow was missing, and the group filter was why.
//
// An exclude list is the right polarity because the data is overwhelmingly lights:
// the only groups confirmed unwanted are the 1626 traffic-signal rows and the
// billboards. A group with no name (the stock traffic path) is always allowed.
static bool SectionExcluded(const char* section)
{
    if (!g_cfg.sections[0]) return false;     // no exclusions configured
    if (!section || !section[0]) return false;

    const char* p = g_cfg.sections;
    while (*p) {
        while (*p == ' ' || *p == ',' || *p == '\t') ++p;
        if (!*p) break;
        const char* start = p;
        while (*p && *p != ',') ++p;
        size_t len = (size_t)(p - start);
        while (len && (start[len - 1] == ' ' || start[len - 1] == '\t')) --len;
        // Substring test in both directions, so "MTraffic" covers MTraffic1/2 and
        // "traffic" would too.
        if (len) {
            for (const char* q = section; *q; ++q) {
                if (_strnicmp(q, start, len) == 0) return true;
            }
        }
    }
    return false;
}

// Distance gate + de-duplication, then PushLamp. Producers call this instead of
// the raw push; see the header for why the gate has to happen on this side.
void PushLampAt(float x, float y, float z,
    unsigned char r, unsigned char g, unsigned char b, bool lit,
    BoardSource source, StarKind starKind, uint64_t starId, float starRadius, const char* section, bool providerDuplicate)
{
    LoadConfig();
    const BoardConfig& cfg = Cfg();

    // Group filter: an exclude list, so every light group draws unless it is named.
    if (SectionExcluded(section)) { ++g_diagSection; return; }

    // The DAT marks rows that the Project2DFX provider also supplies. Drawing a
    // board for those doubles up with the provider's own rendering.
    if (providerDuplicate && cfg.skipProviderDuplicates) { ++g_diagDuplicate; return; }

    // Distance gate. GetCameraPos() is the game's own camera position; it is the
    // same value the producers use, and it is already valid when they run.
    const RwV3d& cam = GetCameraPos();
    const float dx = x - cam.x, dy = y - cam.y, dz = z - cam.z;
    const float distSq = dx * dx + dy * dy + dz * dz;
    if (distSq > cfg.dMax * cfg.dMax) { ++g_diagGated; return; }

    // NOTE: there used to be a position-based de-duplication ring here, to stop the
    // same physical lamp arriving through two producers. It was removed: the lamp
    // group filter (Sections) now covers the only real overlap, and the ring was
    // keyed on a per-frame stamp, so any frame where the clear did not line up
    // exactly with the pushes silently dropped lamps and made the glow flicker.
    // A dropped lamp is worse than a doubled one.

    LampRecord rec{};
    rec.x = x; rec.y = y; rec.z = z;
    rec.r = r; rec.g = g; rec.b = b;
    rec.lit = lit ? 1 : 0;
    rec.source = (source > kSrcUnknown && source < kSrcCount) ? (unsigned char)source : 0;
    rec.starKind = starKind;
    rec.starId = starId;
    rec.starRadius = starRadius;
    if (rec.source) ++g_srcPushed[rec.source];
    PushLamp(rec);
}

// ============================================================
// Vertex buffers
// ============================================================
static RwIm3DVertex    g_verts[kMaxBoards * 4];
static RwImVertexIndex g_idx[kMaxBoards * 6];

// Distance attenuation lives in CoronaBoardMath.h so tools/test_coronaboard_alpha.cpp
// exercises the exact same code the plugin runs. The using-declaration keeps the
// call sites below readable.
using coronaboard::DistanceAlpha;
using coronaboard::SanitizeBand;

// ============================================================
// Collector interface -- superseded by the lamp sink above. Kept so the legacy
// sprite-capture path still compiles and still works for other 2DFX providers.
// ============================================================
// ============================================================
// Remix API mesh backend
//
// Backend 1 submits each board as a RemixAPI mesh instance instead of an
// immediate-mode quad, so the glow becomes real geometry: it is ray traced,
// appears in reflections and is covered by DLSS denoising.
//
// A single unit quad is created once and scaled per instance by the board's
// world half size. Per-board colour cannot ride on the instance (InstanceInfo
// has no colour field), so materials and meshes are cached per distinct RGB.
// RemixAPI materials can only sample texture files on disk, so the albedo and
// emissive texture are optional: without them the board is a solid emissive
// card, which still reads as a glow.
// ============================================================
struct MeshColorEntry {
    unsigned char r, g, b;   // base corona colour
    unsigned char fade;      // quantised distance fade, 0 = invisible, 255 = full
    remixapi_MaterialHandle material;
    remixapi_MeshHandle mesh;
};
// InstanceInfo carries no colour, so a board's tint has to live in a mesh. The
// obvious key is "the colour the board actually draws", but the distance fade is a
// continuous value, so that key never settles: measured colmiss was 3763 at 64
// slots, and 42535 after raising both the slot count and the quantisation
// precision, because finer quantisation makes *more* distinct keys, not fewer.
//
// The fix is to split the two: the material carries the lamp's **base** colour and
// the distance fade rides on the quad's **vertex colour**, which is per mesh. The
// key is then (base colour, coarse fade step).
//
// The slot count has to scale with how much of the corpus draws. 256 held while
// `Sections` was an include list covering four street-lamp families, and overflowed
// to colmiss=20342 the moment that became an exclude list and 106 light groups
// started drawing: many more distinct base colours. Each entry is a material plus a
// 4-vertex mesh, so 2048 is 8x the old ceiling for about 600 KB of static arrays.
static const int kMaxMeshColors = 2048;
static MeshColorEntry g_meshColors[kMaxMeshColors];
static int g_meshColorCount = 0;
static unsigned int g_meshColorMiss = 0;   // boards dropped because the cache was full

// 16 fade steps. The glow is additive and small, so step boundaries are not
// visible; they exist so the cache key is bounded rather than continuous.
static const int kFadeSteps = 16;

// Cached meshes are keyed on the base colour, which comes from the lamp database
// and holds ~94 distinct values, so no quantisation is needed there.
static inline unsigned char FadeStep(unsigned char fade)
{
    const unsigned int step = ((unsigned int)fade * kFadeSteps + 128u) / 255u;
    return (unsigned char)(step >= (unsigned int)kFadeSteps ? 255u
        : step * 255u / (unsigned int)kFadeSteps);
}

static bool RemixReady()
{
    return g_remixInitialized
        && g_remixInterface.CreateMaterial && g_remixInterface.CreateMesh
        && g_remixInterface.DrawInstance;
}

// ============================================================
// Vanilla texture export
// ============================================================
// The mesh backend cannot sample the game's texture dictionary: remixapi_MaterialInfo
// references texture *files*. The im3d backend has no such limit and reads the real
// corona raster, so this writes that same raster out as a DDS once, letting the mesh
// backend draw the vanilla artwork instead of the generated stand-in.
//
// Doing the conversion here, from RenderWare's own locked raster, is deliberate:
// RenderWare already decoded the texture dictionary, so there is no need to
// reimplement the TXD container. A hand-written TXD parser was tried first and
// mis-parsed particle.txd (its fields do not sit where the documented layout puts
// them); this route cannot drift from what the game actually loaded.
static void WriteBgraDds(const wchar_t* path, int w, int h, const unsigned char* bgra)
{
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;

    const unsigned int pitch = (unsigned int)w * 4u;
    unsigned char hdr[128];
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, "DDS ", 4);
    const unsigned int caps = 0x1 | 0x2 | 0x4 | 0x1000 | 0x80000;
    auto put = [&](int off, unsigned int v) {
        hdr[off] = (unsigned char)(v & 0xFF);
        hdr[off + 1] = (unsigned char)((v >> 8) & 0xFF);
        hdr[off + 2] = (unsigned char)((v >> 16) & 0xFF);
        hdr[off + 3] = (unsigned char)((v >> 24) & 0xFF);
    };
    put(4, 124); put(8, caps); put(12, (unsigned)h);
    put(16, (unsigned)w); put(20, pitch);
    put(76, 32); put(80, 0x40 | 0x1); put(88, 32);
    put(92, 0x00FF0000); put(96, 0x0000FF00);
    put(100, 0x000000FF); put(104, 0xFF000000);
    put(108, 0x1000);

    DWORD wrote = 0;
    WriteFile(f, hdr, sizeof(hdr), &wrote, nullptr);
    // RenderWare rasters are bottom-up; DDS is top-down, so rows are reversed.
    for (int y = h - 1; y >= 0; y--) {
        WriteFile(f, bgra + (size_t)y * pitch, pitch, &wrote, nullptr);
    }
    CloseHandle(f);
}

// ============================================================
// The vanilla texture export was removed. Do not re-add it blindly.
// ============================================================
// The goal was to get the game's own corona artwork into a DDS so Backend=1 could
// use it. Five attempts failed, and the reason is worth recording so the next
// person does not repeat the search:
//
//   - raster->cFormat reads 2, which is not a RenderWare format at all
//     (rwRASTERFORMAT4444 is 0x2000).
//   - RwRasterGetStride returns 256 for a 128-wide raster, i.e. 2 bytes per pixel,
//     and RwRasterLock succeeds and returns a non-null pointer of the right size
//     (32768 bytes for 128x128 at 2 bpp).
//   - But decoding that memory as 4444, 1555 or 8888 does not produce an image.
//     Rendering it as ASCII art shows horizontal banding and repeating blocks,
//     never a radial glow in any candidate format.
//
// So the RwRaster this plugin sees through the SDK header does not have the field
// layout the header describes, and the locked pointer is not the decoded artwork.
// Guessing the layout from the data was tried and does not converge: the
// radial-correlation test scored 0.085, i.e. no radial structure to find.
//
// What would actually work, in order of reliability:
//   1. Read the texture with RenderWare's own API (RwTextureRead on a TXD the game
//      can parse, as Main.cpp's CP_LoadTex does) and let RW decode it.
//   2. Convert particle.txd offline with an existing TXD tool. A hand-written
//      parser was tried in tools/txd_extract.py and mis-parsed the file (the
//      corona entry is DXT-compressed; its fields are not where the documented
//      RenderWare layout puts them), so it was deleted rather than kept broken.
//   3. Capture the bound texture from the GPU with an external tool.
//
// Backend=0 does not need any of this: it hands the game's own RwTexture to
// RwRenderStateSetTexture and draws the vanilla image directly. Only Backend=1
// needs a file, and it uses the generated VCRTXRemix\Textures\corona_glow.dds.

// Returns the mesh to draw for this base colour at this fade step, or nullptr if
// unavailable. One mesh+material pair per (base colour, fade step).
static remixapi_MeshHandle MeshForColor(unsigned char r, unsigned char g, unsigned char b,
    unsigned char fade)
{
    for (int i = 0; i < g_meshColorCount; i++) {
        const MeshColorEntry& e = g_meshColors[i];
        if (e.r == r && e.g == g && e.b == b && e.fade == fade) return e.mesh;
    }
    if (g_meshColorCount >= kMaxMeshColors) return nullptr;
    if (!RemixReady()) return nullptr;

    static remixapi_HardcodedVertex verts[4];
    static const uint32_t indices[6] = { 0, 1, 2, 2, 1, 3 };
    // Vertex colour is RGBA packed little-endian (R in the low byte), matching
    // REMIXAPI_FORMAT_R8G8B8A8_UNORM. The previous packing was
    // (fade<<24)|(fade<<16)|(fade<<8)|0xFF, which put 0xFF in R, so red was pinned at
    // full and the fade landed in alpha where nothing read it: the boards came out as
    // flat white with no falloff. It also carried no hue at all, only a grey level.
    //
    // Per-board colour belongs here rather than in a texture: InstanceInfo has no
    // colour field, but every board owns its mesh, so its vertex colour is free to
    // differ. That is what makes one shared corona texture enough -- no per-colour
    // texture needs to exist.
    const uint32_t vcol = ((uint32_t)fade << 24)      // A
        | ((uint32_t)b << 16)                          // B
        | ((uint32_t)g << 8)                           // G
        | (uint32_t)r;                                 // R
    for (int i = 0; i < 4; i++) {
        verts[i] = remixapi_HardcodedVertex{};
        verts[i].position[0] = (i & 1) ? 1.0f : -1.0f;
        verts[i].position[1] = (i & 2) ? 1.0f : -1.0f;
        verts[i].position[2] = 0.0f;
        verts[i].normal[2] = 1.0f;
        verts[i].texcoord[0] = (i & 1) ? 1.0f : 0.0f;
        verts[i].texcoord[1] = (i & 2) ? 0.0f : 1.0f;
        verts[i].color = vcol;
    }

    // Own hash namespace; VehLights uses 0x5643.. and traffic 0x54524146...
    uint64_t hash = 0x434F524F4E410000ULL;
    hash = hash * 131ULL + r;
    hash = hash * 131ULL + g;
    hash = hash * 131ULL + b;
    hash = hash * 131ULL + fade;

    remixapi_MaterialInfoOpaqueEXT opaque{};
    opaque.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
    // API sync 2026-10-19: the runtime now reads these (caller reports 0.1000.1).
    // Old callers fell back to 1/1/1 in the runtime, so keep that behaviour explicit.
    opaque.enableDlssControlMask = 1;
    opaque.dlssControlMaskIntensity = 1.0f;
    opaque.dlssControlMaskToneStrength = 1.0f;
    opaque.dlssControlMaskStructuralStrength = 1.0f;
    // Albedo must be the lamp's colour, not white.
    //
    // This was {1,1,1} from the first version and is the reason lowering
    // emissiveIntensity by a factor of 15 changed nothing on screen: if the visible
    // white were the emissive term, that would have dimmed it. The constant that was
    // never varied is this one, so the white is the albedo, and a white albedo under
    // any light is white regardless of what the texture holds.
    //
    // The fade rides on the mesh vertex colour, which multiplies this, so a board
    // still fades with distance.
    opaque.albedoConstant = {
        (float)r / 255.0f, (float)g / 255.0f, (float)b / 255.0f };
    opaque.opacityConstant = 1.0f;
    opaque.roughnessConstant = 1.0f;
    opaque.metallicConstant = 0.0f;
    opaque.useDrawCallAlphaState = 0;   // static material, not per draw call
    opaque.blendType_hasvalue = 1;
    opaque.blendType_value = 0;         // alpha blending
    opaque.alphaTestType = 7;           // always pass, no cutout

    remixapi_MaterialInfo mat{};
    mat.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;
    mat.pNext = &opaque;
    mat.hash = hash;
    mat.emissiveIntensity = g_cfg.emissiveIntensity * g_cfg.brightness;
    // Neutral, because the tint now rides on the mesh vertex colour (see above).
    // Keeping the lamp colour here as well would multiply it in twice.
    mat.emissiveColorConstant = { 1.0f, 1.0f, 1.0f };

    // Is the glow texture actually reachable?
    //
    // This matters more than it looks: if the path does not resolve, the material
    // falls back to albedoConstant alone, which draws exactly what a screenshot
    // showed -- hard-edged white discs with no colour and no falloff. So the result
    // is reported rather than silently swallowed, and the path is resolved to
    // absolute explicitly instead of relying on the working directory, which a
    // plugin cannot assume. remixapi_Path is UTF-16, so this stays wide throughout.
    wchar_t texFull[MAX_PATH] = { 0 };
    bool hasTex = false;
    if (g_cfg.texturePath[0]) {
        const DWORD n = GetFullPathNameW(g_cfg.texturePath, MAX_PATH, texFull, nullptr);
        if (n > 0 && n < MAX_PATH) {
            hasTex = GetFileAttributesW(texFull) != INVALID_FILE_ATTRIBUTES;
        }
        if (!hasTex) {
            // Retry relative to the executable's own directory.
            wchar_t exeDir[MAX_PATH] = { 0 };
            if (GetModuleFileNameW(nullptr, exeDir, MAX_PATH)) {
                wchar_t* slash = wcsrchr(exeDir, L'\\');
                if (slash) {
                    *(slash + 1) = 0;
                    wchar_t joined[MAX_PATH] = { 0 };
                    _snwprintf_s(joined, MAX_PATH, _TRUNCATE, L"%s%s", exeDir, g_cfg.texturePath);
                    if (GetFileAttributesW(joined) != INVALID_FILE_ATTRIBUTES) {
                        hasTex = true;
                        wcsncpy_s(texFull, MAX_PATH, joined, _TRUNCATE);
                    }
                }
            }
        }
    }

    static int s_texLogged = 0;
    if (s_texLogged < 2) {
        ++s_texLogged;
        char cfgA[MAX_PATH] = { 0 }, fullA[MAX_PATH] = { 0 };
        WideCharToMultiByte(CP_ACP, 0, g_cfg.texturePath, -1, cfgA, MAX_PATH, nullptr, nullptr);
        WideCharToMultiByte(CP_ACP, 0, texFull, -1, fullA, MAX_PATH, nullptr, nullptr);
        char m[720];
        _snprintf_s(m, sizeof(m), _TRUNCATE,
            "[CoronaBoard] mesh tex: cfg='%s' resolved='%s' found=%d emissive=%.2f rgb=%u,%u,%u",
            cfgA, fullA, (int)hasTex,
            (double)mat.emissiveIntensity, (unsigned)r, (unsigned)g, (unsigned)b);
        OutputDebugStringA(m);
    }

    if (hasTex && g_cfg.useTexture) {
        // RemixAPI materials can only sample texture files on disk. With one the
        // card gets the glow shape; without one it is a solid emissive card.
        mat.albedoTexture = texFull;
        mat.emissiveTexture = texFull;
    }

    remixapi_MaterialHandle material = nullptr;
    if (g_remixInterface.CreateMaterial(&mat, &material) != REMIXAPI_ERROR_CODE_SUCCESS
        || !material) {
        return nullptr;
    }

    remixapi_MeshInfoSurfaceTriangles surface{};
    surface.vertices_values = verts;
    surface.vertices_count = 4;
    surface.indices_values = indices;
    surface.indices_count = 6;
    surface.material = material;

    remixapi_MeshInfo mesh{};
    mesh.sType = REMIXAPI_STRUCT_TYPE_MESH_INFO;
    mesh.surfaces_values = &surface;
    mesh.surfaces_count = 1;
    mesh.hash = 0x434F524F4E420000ULL + (uint64_t)g_meshColorCount;

    remixapi_MeshHandle handle = nullptr;
    if (g_remixInterface.CreateMesh(&mesh, &handle) != REMIXAPI_ERROR_CODE_SUCCESS
        || !handle) {
        g_remixInterface.DestroyMaterial(material);
        return nullptr;
    }

    MeshColorEntry& e = g_meshColors[g_meshColorCount++];
    e.r = r; e.g = g; e.b = b; e.fade = fade;
    e.material = material; e.mesh = handle;
    return handle;
}

// ============================================================
// Render
// ============================================================
static bool SubmitStars(const remixapi_LocalStarburstSource* stars, uint32_t count)
{
    static HMODULE previous = nullptr;
    static PFN_remixapi_SubmitLocalStarbursts submit = nullptr;
    HMODULE current = GetModuleHandleA("d3d9.dll");
    if (current != previous) {
        previous = current;
        submit = current ? reinterpret_cast<PFN_remixapi_SubmitLocalStarbursts>(
            GetProcAddress(current, REMIXAPI_SUBMIT_LOCAL_STARBURSTS_NAME)) : nullptr;
    }
    return submit && submit(REMIXAPI_LOCAL_STARBURST_VERSION, sizeof(*stars), count, stars) == REMIXAPI_ERROR_CODE_SUCCESS;
}

static std::atomic<const char*> g_coreReason{"no frame submitted"};
static std::atomic<int> g_coreRequested{0}, g_coreActual{0}, g_coreCandidates{0}, g_coreAccepted{0};
static std::atomic<uint64_t> g_coreRuntimeStatus{0};

void CoreStatus(char* buffer, size_t capacity) {
    const char* backends[] = { "hidden", "IM3D", "Remix mesh", "RTX filter" };
    const uint64_t runtime = g_coreRuntimeStatus.load();
    snprintf(buffer, capacity, "Requested: %s | actual: %s | candidates: %d | accepted: %d\n%s\nRuntime frame %u: %s (count %u)",
        backends[std::clamp(g_coreRequested.load(), 0, 3)], backends[std::clamp(g_coreActual.load(), 0, 3)], g_coreCandidates.load(), g_coreAccepted.load(),
        g_coreReason.load(), uint32_t(runtime >> 32),
        remixapi::local_coronas::stateName(static_cast<remixapi::local_coronas::State>(runtime & 255)), uint32_t(runtime >> 8) & 0xffffffu);
}

// The capability handshake is essential: old runtimes accept arbitrary game
// keys as ordinary strings, which must never suppress a real raster draw.
static bool SubmitCores(const remixapi::local_coronas::Source* cores, uint32_t count)
{
    if (!g_remixInitialized || !g_remixInterface.GetGameValue || !g_remixInterface.SetGameValue) { g_coreReason = "runtime bridge unavailable"; return false; }
    static HMODULE checkedModule = nullptr;
    static DWORD lastProbe = 0;
    static bool supported = false;
    const HMODULE module = GetModuleHandleA("d3d9.dll");
    const DWORD now = GetTickCount();
    if (module != checkedModule) { checkedModule = module; supported = false; lastProbe = 0; }
    if (!supported) {
        if (lastProbe && DWORD(now - lastProbe) < 1000) return false;
        lastProbe = now;
        char version[8]{}; uint32_t actual = 0;
        supported = g_remixInterface.GetGameValue(remixapi::local_coronas::capabilityKeyV2,
            version, sizeof(version), &actual) == REMIXAPI_ERROR_CODE_SUCCESS && actual == 2 && version[0] == '2' && version[1] == 0;
        if (!supported) { g_coreReason = "runtime does not support corona filter v2"; return false; }
    }
    std::string packet;
    if (!remixapi::local_coronas::encode(cores, count, packet, true)) { g_coreReason = "invalid core record or duplicate source ID"; return false; }
    // The explicit fallback policy decides whether a rejected batch is drawn.
    static DWORD lastStatus = 0;
    if (DWORD(now - lastStatus) >= 500) {
        lastStatus = now;
        char status[80]{}; uint32_t length = 0;
        unsigned state = 0, frame = 0, countRead = 0;
        if (g_remixInterface.GetGameValue(remixapi::local_coronas::statusKey, status, sizeof(status), &length) == REMIXAPI_ERROR_CODE_SUCCESS
            && sscanf_s(status, "%u %u %u", &state, &frame, &countRead) == 3)
            g_coreRuntimeStatus = (uint64_t(frame) << 32) | (uint64_t(countRead) << 8) | state;
    }
    const bool accepted = g_remixInterface.SetGameValue(remixapi::local_coronas::submitKeyV2, packet.c_str()) == REMIXAPI_ERROR_CODE_SUCCESS;
    g_coreReason = accepted ? "runtime owns the batch; filter switch controls display" : "runtime rejected: RTX/shaders unavailable, late or duplicate frame";
    return accepted;
}

// Return false until a snapshot (possibly empty) was processed for this draw.
static bool RenderBoards()
{
    ++g_diagEnter;

    LoadConfig();
    // Explicit settings reload can supply an arbitrary finite float.
    g_cfg.renderBackend = std::isfinite(g_cfg.renderBackend) ? std::clamp(g_cfg.renderBackend, 0.f, 2.f) : 0.f;
    g_coreRequested = g_cfg.enabled ? int(g_cfg.renderBackend) + 1 : 0;
    g_coreActual = 0; g_coreCandidates = 0; g_coreAccepted = 0;
    g_coreReason = g_cfg.enabled ? "no eligible cores or camera unavailable" : "host display disabled";
    if (!g_cfg.enabled) { ++g_diagExit[kExitDisabled]; return false; }

    // VehicleRender submits before the 2D drawing callback. City BeginLamps must
    // not erase those records; stale frames are deliberately never reused.
    if (g_vehicleFlareFrame == CTimer::m_FrameCounter && g_vehicleFlareCount > 0) {
        g_lampCount = (std::min)(g_lampCount, kMaxBoards-g_vehicleFlareCount);
        for (int i=0; i<g_vehicleFlareCount; ++i) g_lamps[g_lampCount++]=g_vehicleFlares[i];
    }
    if (g_lampCount <= 0) { ++g_diagExit[kExitNoLamps]; return false; }
    if (!Scene.m_pCamera) { ++g_diagExit[kExitNoCamera]; return false; }

    RwFrame* frame = RwCameraGetFrame(Scene.m_pCamera);
    if (!frame) { ++g_diagExit[kExitNoFrame]; return false; }
    RwMatrix* camMat = RwFrameGetMatrix(frame);
    RwMatrix* camLtm = RwFrameGetLTM(frame);
    if (!camMat || !camLtm) { ++g_diagExit[kExitNoMatrix]; return false; }

    const float rx = camLtm->right.x, ry = camLtm->right.y, rz = camLtm->right.z;
    const float ux = camLtm->up.x,    uy = camLtm->up.y,    uz = camLtm->up.z;
    const float fx = camLtm->at.x,    fy = camLtm->at.y,    fz = camLtm->at.z;
    const float cx = camLtm->pos.x,   cy = camLtm->pos.y,   cz = camLtm->pos.z;

    auto len2 = [](float a, float b, float c) { return a * a + b * b + c * c; };
    const float lr = len2(rx, ry, rz), lu = len2(ux, uy, uz), lf = len2(fx, fy, fz);
    if (!std::isfinite(lr) || !std::isfinite(lu) || !std::isfinite(lf)) { ++g_diagExit[kExitBadBasis]; return false; }
    if (lr < 0.25f || lr > 4.0f || lu < 0.25f || lu > 4.0f || lf < 0.25f || lf > 4.0f) { ++g_diagExit[kExitBadBasis]; return false; }

    // ---- world size ----
    // The lamp database stores the light source radius in metres, and the city
    // lamps use a small one (customSize * RadiusScale). That reads far too small
    // as a visible glow, so the board is sized by its angular size instead: a
    // constant fraction of the half-FOV. This keeps the glow the same on-screen
    // size at any distance, which is what a corona is supposed to look like.
    float fovDeg = CDraw::ms_fFOV;
    if (!(fovDeg > 1.0f) || fovDeg > 170.0f) fovDeg = 70.0f;
    const float tanHalf = tanf(fovDeg * 3.14159265f / 360.0f);
    if (!(tanHalf > 0.01f) || !std::isfinite(tanHalf)) { ++g_diagExit[kExitBadFov]; return false; }

    float aspect = CDraw::ms_fAspectRatio;
    if (!(aspect > 0.1f) || !std::isfinite(aspect)) aspect = 4.0f / 3.0f;

    // Half height of the view at unit distance, in world units.
    const float viewHalf = tanHalf / aspect;
    // Board half height at distance d = d * viewHalf * AngSizeScale, where
    // AngSizeScale is a fraction of the half-view. 0.02 puts a board at about 2%
    // of the half-height, which matches a street lamp glow at distance.
    const float angular = viewHalf * g_cfg.angSize;

    // ---- render state ----
    void* oTex = nullptr; void* oAddr = nullptr;
    void* oZW = nullptr;  void* oZT = nullptr;
    void* oVA = nullptr;  void* oSrc = nullptr; void* oDst = nullptr; void* oCull = nullptr;
    RwRenderStateGet(rwRENDERSTATETEXTURERASTER, &oTex);
    RwRenderStateGet(rwRENDERSTATETEXTUREADDRESS, &oAddr);
    RwRenderStateGet(rwRENDERSTATEZWRITEENABLE, &oZW);
    RwRenderStateGet(rwRENDERSTATEZTESTENABLE, &oZT);
    RwRenderStateGet(rwRENDERSTATEVERTEXALPHAENABLE, &oVA);
    RwRenderStateGet(rwRENDERSTATESRCBLEND, &oSrc);
    RwRenderStateGet(rwRENDERSTATEDESTBLEND, &oDst);
    RwRenderStateGet(rwRENDERSTATECULLMODE, &oCull);

    const bool corePostFx = int(g_cfg.renderBackend) == 2;
    const bool useMesh = int(g_cfg.renderBackend) == 1 && RemixReady();
    static remixapi::local_coronas::Source cores[remixapi::local_coronas::limit];
    uint32_t coreCount = 0;
    bool coreOverflow = false;

    RwRenderStateSet(rwRENDERSTATETEXTUREADDRESS, (void*)rwTEXTUREADDRESSCLAMP);
    RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)FALSE);
    RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)TRUE);
    RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
    RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDONE);   // stock corona additive blend
    RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDONE);
    RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)rwCULLMODECULLNONE);

    int boards = 0;
    int culledBehind = 0, culledDist = 0, culledFade = 0, culledDim = 0;
    int culledDark = 0, culledBad = 0, culledInside = 0, culledFrustum = 0;

    static const float su[4] = { -1.0f,  1.0f, -1.0f,  1.0f };
    static const float sv[4] = { -1.0f, -1.0f,  1.0f,  1.0f };
    static const float tu[4] = {  0.0f,  1.0f,  0.0f,  1.0f };
    static const float tv[4] = {  1.0f,  1.0f,  0.0f,  0.0f };

    const float dMaxSq = g_cfg.dMax * g_cfg.dMax;
    for (int i = 0; i < g_lampCount && boards < kMaxBoards; i++) {
        const LampRecord& L = g_lamps[i];
        if (L.source == kSrcVehicleHead || L.source == kSrcVehicleTail) continue;
        if (!L.lit) { culledDark++; continue; }
        if (!std::isfinite(L.x) || !std::isfinite(L.y) || !std::isfinite(L.z)) continue;

        // Guard against a bogus world position. The board half size grows with
        // distance, so a garbage position behind the camera or at the origin would
        // become a huge quad; the game's map is far smaller than this box.
        if (fabsf(L.x) > 6000.0f || fabsf(L.y) > 6000.0f
            || L.z < -500.0f || L.z > 2000.0f) { culledBad++; continue; }

        const float vx = L.x - cx, vy = L.y - cy, vz = L.z - cz;
        const float fwd = vx * fx + vy * fy + vz * fz;
        if (fwd <= 0.5f) { culledBehind++; continue; }   // Im3D does no clipping, so cull here

        // The producer already computed the camera distance; recompute defensively
        // so a bad record cannot skew the band.
        const float distSq = vx * vx + vy * vy + vz * vz;
        if (distSq > dMaxSq) { culledDist++; continue; }
        const float dist = sqrtf(distSq);

        const float a = SmoothBand(dist, g_cfg.dIn0, g_cfg.dIn1)
            * (1.f - SmoothBand(dist, g_cfg.dOut0, g_cfg.dOut1));
        if (a <= 0.002f) { culledFade++; continue; }

        // Overall brightness, independent of the distance band. The fade decides
        // where a board appears; this decides how bright it is where it does.
        float f = a * g_cfg.brightness;
        if (f <= 0.002f) { culledDim++; continue; }
        if (f > 1.0f) f = 1.0f;

        float hs = dist * angular * g_cfg.szScale;
        // Stop geometric shrinking at the restored size BEFORE opacity takes over.
        // An explicit size is optional because the DAT has no native corona radius.
        const float restoredHalf = g_cfg.originalHalf > 0.f ? g_cfg.originalHalf
            : g_cfg.dIn1 * angular * g_cfg.szScale;
        hs = restoredHalf + (std::max)(0.f, dist - g_cfg.dIn1) * angular * g_cfg.szScale;
        // Project2DFX grows distant coronas so they stay readable against a busy
        // skyline; a plain angular size is constant on screen and reads as too
        // small out at the draw distance.
        hs *= DistanceGrowFactor(dist, (std::max)(g_cfg.dIn1, g_cfg.growStart),
            (std::max)(g_cfg.dIn1 + 1.f, g_cfg.growEnd), g_cfg.growMax);
        // Hard ceiling on the world size. The growth is linear in distance, so
        // without this a lamp at the far edge of the band gets a quad tens of metres
        // across, and those are the ones that read as stretched sheets rather than
        // glows.
        if (hs > g_cfg.maxHalf) hs = g_cfg.maxHalf;
        if (hs < g_cfg.minHalf) hs = g_cfg.minHalf;

        // Im3D does not clip manually submitted vertices. Test the whole board
        // as a sphere before it enters the batch, so side/top/far plane misses do
        // not reach the immediate-mode transform at all.
        RwSphere boardSphere;
        boardSphere.center.x = L.x;
        boardSphere.center.y = L.y;
        boardSphere.center.z = L.z;
        boardSphere.radius = hs * 1.4143f;
        if (RwCameraFrustumTestSphere(Scene.m_pCamera, &boardSphere) == rwSPHEREOUTSIDE) {
            culledFrustum++;
            continue;
        }

        // Never let any part of the quad reach the camera plane.
        //
        // A quad's nearest vertex can be up to `hs` closer to the eye than its
        // centre, so the centre test alone is not enough: the vertices span a sphere
        // of radius `hs * sqrt(2)` around the lamp. librw's Im3D does not provide
        // near-plane clipping, so a quad that crosses the plane projects to garbage:
        // it stretches across the screen and flickers as the camera moves, which is
        // exactly the reported symptom. Culling on the centre's forward distance
        // minus the full diagonal keeps every vertex in front.
        const float reach = hs * 1.4143f;
        if (fwd <= reach) { culledInside++; continue; }

        const unsigned char r = (unsigned char)(L.r * f + 0.5f);
        const unsigned char g = (unsigned char)(L.g * f + 0.5f);
        const unsigned char b = (unsigned char)(L.b * f + 0.5f);

        if (corePostFx) {
            if (coreCount < remixapi::local_coronas::limit) {
                auto& core = cores[coreCount++];
                core = {};
                core.position[0] = L.x; core.position[1] = L.y; core.position[2] = L.z;
                core.halfWorldSize = hs;
                core.color[0] = r / 255.f; core.color[1] = g / 255.f; core.color[2] = b / 255.f;
                core.opacity = 1.f; // Existing ONE/ONE core ignores alphaBase.
                core.falloff = g_cfg.coreFalloff;
                const uint32_t kind = static_cast<uint32_t>(L.starKind);
                core.kind = kind <= 3 ? kind : 0;
                core.sourceId = L.starId;
            } else {
                coreOverflow = true;
            }
        }
        const int bi = boards++;
        ++g_srcDrawn[L.source < kSrcCount ? L.source : 0];

        if (useMesh) {
            // The material carries the lamp's own colour; the distance fade rides on
            // the mesh's vertex colour, which is why the cache key is
            // (base colour, fade step) and not the faded colour.
            const unsigned char fade = (unsigned char)(f * 255.0f + 0.5f);
            remixapi_MeshHandle mesh = MeshForColor(L.r, L.g, L.b, FadeStep(fade));
            if (!mesh) { boards--; g_meshColorMiss++; continue; }
            // Local axes are the camera's right/up, so the quad faces the camera.
            // Rows are the transformed basis vectors, translation in the last column.
            remixapi_InstanceInfo inst{};
            inst.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
            inst.mesh = mesh;
            inst.doubleSided = 1;
            inst.categoryFlags = REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_MOTION_BLUR;
            inst.transform.matrix[0][0] = rx * hs; inst.transform.matrix[0][1] = ry * hs;
            inst.transform.matrix[0][2] = rz * hs; inst.transform.matrix[0][3] = L.x;
            inst.transform.matrix[1][0] = ux * hs; inst.transform.matrix[1][1] = uy * hs;
            inst.transform.matrix[1][2] = uz * hs; inst.transform.matrix[1][3] = L.y;
            inst.transform.matrix[2][0] = 0.0f;    inst.transform.matrix[2][1] = 0.0f;
            inst.transform.matrix[2][2] = 0.0f;    inst.transform.matrix[2][3] = L.z;
            worldmesh::flushOrdered();
            g_remixInterface.DrawInstance(&inst);
            continue;
        }

        RwIm3DVertex* v = &g_verts[bi * 4];
        const int vb = bi * 4;
        for (int q = 0; q < 4; q++) {
            const float ox = su[q] * hs;
            const float oy = sv[q] * hs;
            RwIm3DVertexSetPos(&v[q],
                L.x + rx * ox + ux * oy,
                L.y + ry * ox + uy * oy,
                L.z + rz * ox + uz * oy);
            RwIm3DVertexSetRGBA(&v[q], r, g, b, g_cfg.alphaBase);
            RwIm3DVertexSetU(&v[q], tu[q]);
            RwIm3DVertexSetV(&v[q], tv[q]);
        }

        RwImVertexIndex* ix = &g_idx[bi * 6];
        ix[0] = (RwImVertexIndex)(vb + 0); ix[1] = (RwImVertexIndex)(vb + 1); ix[2] = (RwImVertexIndex)(vb + 2);
        ix[3] = (RwImVertexIndex)(vb + 2); ix[4] = (RwImVertexIndex)(vb + 1); ix[5] = (RwImVertexIndex)(vb + 3);
    }

    // ---- submit (im3d backend only; the mesh backend already drew above) ----
    const bool coreAccepted = corePostFx && !coreOverflow && coreCount == uint32_t(boards)
        && SubmitCores(cores, coreCount);
    const bool drawIm3d = !useMesh && boards > 0 && !coreAccepted && (!corePostFx || g_cfg.coreFallback);
    g_coreCandidates = boards; g_coreAccepted = coreAccepted ? int(coreCount) : 0;
    g_coreActual = coreAccepted ? 3 : useMesh ? 2 : drawIm3d ? 1 : 0;
    if (coreOverflow) g_coreReason = "whole batch exceeds protocol capacity";
    if (!corePostFx) g_coreReason = useMesh ? "mesh backend selected" : "IM3D backend selected or mesh unavailable";
    if (drawIm3d) {
        // Lamp-database boards carry no texture, so they all share the fallback
        // corona; the legacy sprite path supplies its own per-record texture.
        // All boards share one image: VCLodLights.dat carries no per-lamp texture,
        // so the whole batch draws with gpCoronaTexture[1]. Setting the raster once
        // also means no per-board render state churn.
        void* raster = nullptr;
        __try {
            // Prefer our own artwork: it is the point of the feature, and it makes the drawn
            // quad independent of whatever the player's particle archive happens to hold.
            RwTexture* tex = CoronaTextureFromDds();
            if (!tex) tex = FallbackCoronaTexture();
            raster = tex ? (void*)RwTextureGetRaster(tex) : nullptr;
            // Report only what can be read reliably: whether the texture and its
            // raster exist, and their size via the RenderWare accessors.
            //
            // The RwTexture/RwRaster field offsets in this plugin's SDK headers do
            // NOT match the runtime structures on this build: reading raster->width
            // returned 1841270032, raster->cFormat returned 0 and texture->name
            // returned null, all on a texture that binds and draws correctly. Those
            // false readings are why the diagnostic now uses accessor functions, and
            // why the abandoned texture-export code could never have worked.
            g_texOk = (tex != nullptr) && (raster != nullptr);
            if (raster) {
                g_texW = RwRasterGetWidth((RwRaster*)raster);
                g_texH = RwRasterGetHeight((RwRaster*)raster);
                g_texDepth = RwRasterGetDepth((RwRaster*)raster);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            raster = nullptr;
            g_texOk = false;
        }
        RwRenderStateSet(rwRENDERSTATETEXTURERASTER, raster);

        if (g_cfg.dumpTexture) DumpCoronaRasterOnce();

        // Submit the whole batch in ONE call.
        //
        // This is not an optimisation, it is required. `RwIm3DTransform` copies the
        // vertices into a shared immediate-mode buffer and records the vertex count
        // in global state (`num3DVertices` in librw's d3dimmed.cpp), so every call
        // replaces both. Calling it once per board means each call discards the
        // previous one's vertices, and anything else drawing through Im3D in the same
        // frame interleaves with it. The symptom is every quad deforming together
        // and the corruption persisting even when the camera is still.
        //
        // Im3D is designed for this: RwIm3DTransform once, then as many
        // RwIm3DRender* calls as needed against those vertices. The indices below
        // are therefore global (0 .. boards*4-1), not per board.
        worldmesh::flushOrdered();
        if (RwIm3DTransform(g_verts, (RwUInt32)(boards * 4), nullptr,
            rwIM3D_VERTEXRGBA | rwIM3D_VERTEXXYZ | rwIM3D_VERTEXUV)) {
            RwIm3DRenderIndexedPrimitive(rwPRIMTYPETRILIST, g_idx, boards * 6);
            RwIm3DEnd();
        }
    }

    StarBatch<REMIXAPI_LOCAL_STARBURST_LIMIT> batch;
    int flareEligible = 0, flareSubmitted = 0, flareTransform = 0;
    unsigned rejectedRect = 0, rejectedSpot = 0;
    unsigned flareTinted = 0;
    RwUInt32 flareColorOp = 0, flareColorArg1 = 0, flareColorArg2 = 0, flareLighting = 0;
    unsigned flareBySource[kSrcCount] = {};
    if (g_cfg.lensFlare) {
        // Extend only the flare distance band; the corona band and close fade stay unchanged.
        const float flareFadeStart = g_cfg.dIn0 * 2.f;
        const float flareFadeEnd = g_cfg.dIn1 * 2.f;
        const float flareMaxDist = (std::min)(g_cfg.dMax, flareFadeEnd);
        const float flareMaxDistSq = flareMaxDist * flareMaxDist;
        for (int i = 0; i < g_lampCount; ++i) {
            const LampRecord& L = g_lamps[i];
            if (!L.lit || (!L.starId && L.starKind != StarKind::Rectangle && L.starKind != StarKind::OtherSpot)) continue;
            if (!std::isfinite(L.x) || !std::isfinite(L.y) || !std::isfinite(L.z)) continue;
            if (fabsf(L.x) > 6000.f || fabsf(L.y) > 6000.f || L.z < -500.f || L.z > 2000.f) continue;
            const float vx = L.x-cx, vy = L.y-cy, vz = L.z-cz;
            const float fwd = vx*fx + vy*fy + vz*fz;
            if (fwd <= 0.5f) continue;
            const float distSq = vx*vx + vy*vy + vz*vz;
            if (distSq > flareMaxDistSq) continue;
            const float dist = sqrtf(distSq);
            if (dist > g_cfg.dMax || dist >= flareFadeEnd) continue;
            ++flareEligible;
            const float nx = (vx*rx + vy*ry + vz*rz) / (fwd*tanHalf);
            const float ny = (vx*ux + vy*uy + vz*uz) / (fwd*viewHalf);
            const float edge = (std::max)(fabsf(nx), fabsf(ny));
            // Smoothly disappear at the viewport edge and as the camera enters the lamp.
            const float edgeAlpha = 1.f - SmoothBand(edge, 0.80f, 1.f);
            const float intensity = LensFlareDistanceGain(dist, g_cfg.flareCloseEnd, g_cfg.flareCloseStart,
                flareFadeStart, flareFadeEnd)
                * edgeAlpha * g_cfg.flareBrightness * g_cfg.brightness;
            if (intensity <= 0.002f) continue;
            if (L.starKind == StarKind::Rectangle) { ++rejectedRect; continue; }
            if (L.starKind == StarKind::OtherSpot) { ++rejectedSpot; continue; }
            if (!L.starId) continue;
            const float screenFraction = StarScreenFraction(L.starKind, L.starRadius, g_cfg.flareAngular);
            if (!(screenFraction > 0.f)) continue;
            if (L.starKind == StarKind::Headlight) {
                const float halfW = fwd * viewHalf * screenFraction;
                const float halfH = halfW / g_cfg.flareAspect;
                if (fwd <= sqrtf(halfW*halfW + halfH*halfH) + 0.5f) continue;
            }
            const float gain = (std::min)(intensity, 1.f);
            const unsigned char peak = (std::max)(L.r, (std::max)(L.g, L.b));
            if (!peak) continue;
            // Alpha carries optical fade independently of baked vertex-lighting normalization.
            const unsigned char flareAlpha = (unsigned char)(peak * gain + 0.5f);
            if (!flareAlpha) continue;
            const unsigned char flareR = (unsigned char)((unsigned)L.r * 255 / peak);
            const unsigned char flareG = (unsigned char)((unsigned)L.g * 255 / peak);
            const unsigned char flareB = (unsigned char)((unsigned)L.b * 255 / peak);
            if (L.r != L.g || L.g != L.b) ++flareTinted;
            remixapi_LocalStarburstSource record{{L.x, L.y, L.z}, screenFraction,
                {flareR / 255.f, flareG / 255.f, flareB / 255.f}, flareAlpha / 255.f, g_cfg.flareAspect,
                static_cast<uint32_t>(L.starKind), L.starId};
            batch.add(record);
            ++flareBySource[L.source < kSrcCount ? L.source : 0];
        }
    }
    const int flares = static_cast<int>(batch.count);
    const bool runtimeStars = SubmitStars(batch.records, static_cast<uint32_t>(batch.count));
    RwTexture* flareTex = !runtimeStars && flares ? LensFlareTexture() : nullptr;
    if (flareTex) {
        for (int i = 0; i < flares; ++i) {
            const auto& star = batch.records[i];
            const float x = star.position[0], y = star.position[1], z = star.position[2];
            const float fwd = (x-cx)*fx + (y-cy)*fy + (z-cz)*fz;
            const float halfW = fwd * viewHalf * star.halfScreenHeight;
            const float halfH = halfW / star.aspect;
            const int vb = i*4;
            const auto byte = [](float v) { return static_cast<unsigned char>(v*255.f + 0.5f); };
            for (int q = 0; q < 4; ++q) {
                RwIm3DVertex* v = &g_verts[vb+q];
                const float ox = su[q]*halfW, oy = sv[q]*halfH;
                RwIm3DVertexSetPos(v, x+rx*ox+ux*oy, y+ry*ox+uy*oy, z+rz*ox+uz*oy);
                RwIm3DVertexSetRGBA(v, byte(star.color[0]), byte(star.color[1]), byte(star.color[2]), byte(star.opacity));
                RwIm3DVertexSetU(v, tu[q]); RwIm3DVertexSetV(v, tv[q]);
            }
            RwImVertexIndex* ix = &g_idx[i*6];
            ix[0]=vb; ix[1]=vb+1; ix[2]=vb+2; ix[3]=vb+2; ix[4]=vb+1; ix[5]=vb+3;
        }
        if (flares > 0) {
            RwRenderStateSet(rwRENDERSTATETEXTURERASTER, RwTextureGetRaster(flareTex));
            // D3D8 constants: LIGHTING=137, COLORVERTEX=141,
            // DIFFUSEMATERIALSOURCE=145; COLOROP/ARG1/ARG2=1/2/3.
            // Do not inherit the preceding vehicle material's diffuse source.
            const RwUInt32 renderKeys[] = {137, 141, 145};
            const RwUInt32 renderValues[] = {FALSE, TRUE, 1}; // COLOR1
            RwUInt32 savedRender[3], savedStage[6];
            for (int s=0; s<3; ++s) RwD3D8GetRenderState(renderKeys[s], &savedRender[s]);
            for (int s=0; s<6; ++s) FlareGetTextureStageState(0, s+1, &savedStage[s]);
            if (RwIm3DTransform(g_verts, flares*4, nullptr, rwIM3D_VERTEXRGBA | rwIM3D_VERTEXXYZ | rwIM3D_VERTEXUV)) {
                flareTransform = 1;
                for (int s=0; s<3; ++s) RwD3D8SetRenderState(renderKeys[s], renderValues[s]);
                RwD3D8SetTextureStageState(0, 1, 4); // MODULATE
                RwD3D8SetTextureStageState(0, 2, 2); // TEXTURE
                RwD3D8SetTextureStageState(0, 3, 0); // DIFFUSE (vertex COLOR1)
                RwD3D8SetTextureStageState(0, 4, 2); // ALPHAOP = SELECTARG1
                RwD3D8SetTextureStageState(0, 5, 0); // ALPHAARG1 = DIFFUSE
                RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDSRCALPHA);
                RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDONE);
                if (RwIm3DRenderIndexedPrimitive(rwPRIMTYPETRILIST, g_idx, flares*6)) flareSubmitted = flares;
                RwD3D8GetRenderState(137, &flareLighting);
                FlareGetTextureStageState(0, 1, &flareColorOp);
                FlareGetTextureStageState(0, 2, &flareColorArg1);
                FlareGetTextureStageState(0, 3, &flareColorArg2);
                RwIm3DEnd();
            }
            for (int s=0; s<3; ++s) RwD3D8SetRenderState(renderKeys[s], savedRender[s]);
            for (int s=0; s<6; ++s) RwD3D8SetTextureStageState(0, s+1, savedStage[s]);
        }
    }

    // ---- restore ----
    RwRenderStateSet(rwRENDERSTATECULLMODE, oCull);
    RwRenderStateSet(rwRENDERSTATETEXTURERASTER, oTex);
    RwRenderStateSet(rwRENDERSTATETEXTUREADDRESS, oAddr);
    RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, oZW);
    RwRenderStateSet(rwRENDERSTATEZTESTENABLE, oZT);
    RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, oVA);
    RwRenderStateSet(rwRENDERSTATESRCBLEND, oSrc);
    RwRenderStateSet(rwRENDERSTATEDESTBLEND, oDst);

    // Low-frequency diagnostics.
    ++g_diagExit[kExitReached];
    static unsigned int s_lastLog = 0;
    const unsigned int now = GetTickCount();
    if (now - s_lastLog > 4000) {
        s_lastLog = now;
        FILE* flareLog = modulelog::open<modulelog::RtxLights>("CoronaBoard.log", "a");
        if (flareLog) {
            fprintf(flareLog, "[LocalCores] requested=%d accepted=%d candidates=%u boards=%d overflow=%d frame=%u\n",
                int(corePostFx), int(coreAccepted), coreCount, boards, int(coreOverflow), CTimer::m_FrameCounter);
            unsigned types[4] = {};
            for (size_t i=0; i<batch.count; ++i) ++types[batch.records[i].kind];
            fprintf(flareLog, "[LocalStars] owner=%s submitted=%d legacyDrawn=%d point=%u streetSpot=%u head=%u tail=%u rejectedRect=%u rejectedSpot=%u duplicates=%u overflow=%u frame=%u\n",
                runtimeStars ? "postfx" : "legacy", runtimeStars ? flares : 0, flareSubmitted,
                types[0], types[1], types[2], types[3], rejectedRect, rejectedSpot, batch.duplicates, batch.overflow, CTimer::m_FrameCounter);
            fprintf(flareLog, "[LensFlare] enabled=%d texture=%d eligible=%d queued=%d transform=%d submitted=%d lamps=%d src(map=%u entity=%u distantBridgeVehicle=%u distantStockVehicle=%u realHead=%u realTail=%u) vehicleFrame=%u renderFrame=%u vehicleQueued=%d\n",
                (int)g_cfg.lensFlare, flareTex != nullptr, flareEligible, flares, flareTransform, flareSubmitted, g_lampCount,
                flareBySource[kSrcDatLamp], flareBySource[kSrcDatEntity], flareBySource[kSrcBridgeTraffic], flareBySource[kSrcStockTraffic],
                flareBySource[kSrcVehicleHead], flareBySource[kSrcVehicleTail], g_vehicleFlareFrame, CTimer::m_FrameCounter, g_vehicleFlareCount);
            fprintf(flareLog, "[LensFlareState] tinted=%u angular=%.3f aspect=%.2f lighting=%u colorOp=%u arg1=%u arg2=%u camera=rwLTM switches=resolvedBulbState direction=vehicleForward profile=star8-square\n",
                flareTinted, g_cfg.flareAngular, g_cfg.flareAspect, flareLighting, flareColorOp, flareColorArg1, flareColorArg2);
            fclose(flareLog);
        }

        // Sprite-capture health, as deltas over the reporting window. A large
        // pending count with a near-zero draw count means the 2DFX module inlines
        // its projection and the capture path cannot see its coronas.
        // Legacy sprite-capture health. The capture only works if the 2DFX module
        // calls CalcScreenCoors before each sprite draw, which Project2DFX does not
        // (it inlines the projection), so pending/from2dfx near zero is expected and
        // is the standing evidence for the data-source note in the header.
        const unsigned int dPending = g_diagSpritePending - g_diagSpritePrev[1];
        const unsigned int dFrom = g_diagSpriteFrom2DFX - g_diagSpritePrev[2];
        g_diagSpritePrev[0] = g_diagSpriteCalls;
        g_diagSpritePrev[1] = g_diagSpritePending;
        g_diagSpritePrev[2] = g_diagSpriteFrom2DFX;

        char dbg[320];
        _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
            "[CoronaBoard] boards=%d/%d src(lamp=%u ent=%u brTr=%u stTr=%u) backend=%s colmiss=%u "
            "behind=%d frustum=%d dist=%d fade=%d dim=%d dark=%d bad=%d inside=%d plskip=%u | %s | sprite pending=%u from2dfx=%u",
            boards, g_lampCount,
            g_srcDrawn[kSrcDatLamp], g_srcDrawn[kSrcDatEntity],
            g_srcDrawn[kSrcBridgeTraffic], g_srcDrawn[kSrcStockTraffic],
            coreAccepted ? "postfx-core" : useMesh ? "mesh" : drawIm3d ? "im3d" : "hidden", g_meshColorMiss,
            culledBehind, culledFrustum, culledDist, culledFade, culledDim, culledDark, culledBad, culledInside, g_pointSkipped,
            // The im3d parts of this string describe the raster the im3d path binds.
            // That path never runs under Backend=1, so reporting it there produced a
            // permanent "tex MISSING 0x0 d=0" that had nothing to do with the mesh
            // backend's own texture, and was twice mistaken for a real fault.
            useMesh ? "tex n/a (mesh backend uses a file)"
                    : (g_texOk ? "tex ok" : "tex MISSING"),
            dPending, dFrom);
        OutputDebugStringA(dbg);
    FILE* cbLog = modulelog::open<modulelog::RtxLights>("CoronaBoard.log", "a");
    if (cbLog) { fprintf(cbLog, "%s\n", dbg); fclose(cbLog); }
        for (int s = 0; s < kSrcCount; s++) g_srcDrawn[s] = 0;
    }
    return true;
}

void Render(bool drawBoards)
{
    if (!drawBoards) {
        g_coreActual = 0; g_coreCandidates = 0; g_coreAccepted = 0;
        g_coreReason = "host render phase suppressed";
        SubmitStars(nullptr, 0);
    } else if (!RenderBoards()) SubmitStars(nullptr, 0);
}

} // namespace coronaboard

#include "settings_panel/LightingBindings.h"

vc_lighting::List vc_lighting::coronas() {
    static const Control items[] = {
        {"CoronaBoard", "Enable", "启用灯芯光晕", "Enable corona boards", 0, 0, 1, &coronaboard::g_cfg.enabled},
        {"CoronaBoard", "RenderBackend", "灯芯绘制后端", "Core rendering backend", coronaboard::g_cfg.renderBackend, 0, 2, &coronaboard::g_cfg.renderBackend},
        {"CoronaBoard", "CorePostFxFallback", "RTX不可用时回退IM3D", "Allow IM3D fallback when RTX is unavailable", 1, 0, 1, &coronaboard::g_cfg.coreFallback},
        {"CoronaBoard", "CorePostFxFalloff", "后处理灯芯径向衰减", "PostFX core radial falloff", 6, 1, 32, &coronaboard::g_cfg.coreFalloff},
        {"CoronaBoard", "SizeScale", "灯芯尺寸倍率", "Corona core size scale", 1, .001f, 16, &coronaboard::g_cfg.szScale},
        {"CoronaBoard", "OriginalHalfHeight", "近处灯芯半高（零为自动）", "Close core half-height (zero = automatic)", 0, 0, 12, &coronaboard::g_cfg.originalHalf},
        {"CoronaBoard", "AngularSize", "灯芯角尺寸", "Corona core angular size", .02f, .0001f, 1, &coronaboard::g_cfg.angSize},
        {"CoronaBoard", "MaxHalfHeight", "灯芯最大半高", "Maximum core half-height", 12, .02f, 40, &coronaboard::g_cfg.maxHalf},
        {"CoronaBoard", "GrowMax", "远处灯芯最大放大倍率", "Maximum distant core growth", 4, 1, 16, &coronaboard::g_cfg.growMax},
        {"CoronaBoard", "SkipProviderDuplicates", "排除灯表中标注的重复来源", "Skip provider-marked duplicate rows", 0, 0, 1, &coronaboard::g_cfg.skipProviderDuplicates},
    };
    return items;
}
