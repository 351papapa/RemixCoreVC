#include "CoreIni.h"
#include "CoreBisection.h"
#include "RemixLights.h"
#include "Utils.h"
#include "CityLights.h"
#include "CGame.h"
#include "CTimer.h"
#include "CScene.h"
#include "CCamera.h"
#include "CPad.h"
#include "CClock.h"
#include "CCutsceneMgr.h"
#include "CMenuManager.h"
#include "CWeather.h"
#include "CWorld.h"
#include "common.h"
#include "GameLogPath.h"
#include "ModuleLogSwitch.h"
#include "LightCulling.h"
#include "ClubSpotlightRows.h"
#include "rw/rwcore.h"
#include <algorithm>
#include <cstdio>
#include <cmath>
#include <fstream>
#include <unordered_set>

// ============================================================
// Global State Definitions
// ============================================================
remixapi_Interface g_remixInterface = { 0 };
bool g_remixInitialized = false;
bool g_remixInitAttempted = false;
static bool g_updateVisibleSpheres = false;

// bridge_initRemixApi can expose a function table before the runtime is ready.
// If an actual light call returns NOT_INITIALIZED, stop issuing per-frame
// requests until the next game lifecycle instead of treating the table as live.
static void DisableRemixApiOnFailure(remixapi_ErrorCode status) {
    if (status != REMIXAPI_ERROR_CODE_NOT_INITIALIZED) return;
    g_remixInitialized = false;
    memset(&g_remixInterface, 0, sizeof(g_remixInterface));
}

std::unordered_map<uint64_t, CachedLight> g_lightCache;
int g_frameCounter = 0;

#include "LightSourceLog.h"
#include "LightSourceLog.inc"
#include "LightTransitionLog.inc"

// Last frame in which a light was inside the frustum. This is separate from
// CachedLight::frameLastUsed so a grace-period keep cannot keep stale bridge
// entries alive forever.
static std::unordered_map<uint64_t, int> g_cullLastVisibleFrame;
// A source can still exist while its light is outside the current frustum.
// Keep that activity separate from frameLastUsed (which only means visible)
// so frustum rejection cannot make the cache dim/destroy/recreate the same
// handle every few frames.
static std::unordered_map<uint64_t, int> g_cullLastObservedFrame;
// A light that was forced visible by NearKeepRadius stays visible until it
// leaves NearExitRadius, even when the current camera frustum rejects it.
// Without this latch the NearExitRadius INI value was silently ignored and a
// light could pop as soon as it crossed the keep radius.
static std::unordered_set<uint64_t> g_cullNearLatched;
static unsigned int g_cullTested = 0;
static unsigned int g_cullRejected = 0;
static unsigned int g_cullGraceKept = 0;
static unsigned int g_cullAccepted = 0;

static bool LightVisible(uint64_t hash, float px, float py, float pz,
    CityLightKind kind, bool moving)
{
    if (!g_lightCullingEnabled || !Scene.m_pCamera) return true;
    if (!std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pz)) return true;

    ++g_cullTested;
    g_cullLastObservedFrame[hash] = g_frameCounter;
    const bool allowed = LightCulling_Allow(hash, px, py, pz, kind, moving);
#if REMIX_LIGHT_TRANSITION_TRACE
    LightTraceDecision(hash,px,py,pz,allowed,LightCulling_LastReason());
#endif
    if (allowed) {
        g_cullLastVisibleFrame[hash] = g_frameCounter;
        ++g_cullAccepted;
    } else {
        ++g_cullRejected;
    }
    return allowed;
}

static bool DrawLightInstanceTracked(remixapi_LightHandle handle,uint64_t hash)
{
    if (!handle) return false;
    const auto result=g_remixInterface.DrawLightInstance(handle);
    LightTraceDraw(hash,int(result));
    LightCulling_Submitted();
    return result == REMIXAPI_ERROR_CODE_SUCCESS;
}

static void LightCullingDiagnostics()
{
    if ((g_frameCounter % 300) != 0 || !g_lightCullingEnabled) return;
    char buf[160];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE,
        "[RemixLights] LightCulling tested=%u accepted=%u rejected=%u grace=%u cache=%u AL=%u Cor=%u\n",
        g_cullTested, g_cullAccepted, g_cullRejected, g_cullGraceKept, (unsigned)g_lightCache.size(),
        (unsigned)g_collectedLights.size(), (unsigned)g_collectedCoronas.size());
    OutputDebugStringA(buf);
    if (FILE* f = modulelog::open<modulelog::RtxLights>("RTXLights_LightCulling.log", "a")) {
        fprintf(f, "frame=%d tested=%u accepted=%u rejected=%u grace=%u cache=%u AL=%u Cor=%u\n",
            g_frameCounter, g_cullTested, g_cullAccepted, g_cullRejected, g_cullGraceKept,
            (unsigned)g_lightCache.size(), (unsigned)g_collectedLights.size(),
            (unsigned)g_collectedCoronas.size());
        fclose(f);
    }
    g_cullTested = 0;
    g_cullAccepted = 0;
    g_cullRejected = 0;
    g_cullGraceKept = 0;
}

// ============================================================
// Remix API Init
// ============================================================
bool InitRemixApi() {
    if (g_remixInitialized) return true;
    // The bridge DLL can appear after the first drawing callback. Retry at a
    // low cadence instead of permanently disabling all Remix features after a
    // single early bridge_initRemixApi failure.
    static DWORD nextAttemptTick = 0;
    const DWORD now = GetTickCount();
    if (g_remixInitAttempted && (LONG)(now - nextAttemptTick) < 0)
        return false;
    g_remixInitAttempted = true;
    nextAttemptTick = now + 5000;
    remixapi_ErrorCode s = remixapi::bridge_initRemixApi(&g_remixInterface);
    if (s != REMIXAPI_ERROR_CODE_SUCCESS) {
        char msg[128];
        _snprintf_s(msg, sizeof(msg), _TRUNCATE,
            "[RemixLights] Remix API init pending (status=%d); retrying", (int)s);
        OutputDebugStringA(msg);
        return false;
    }
    g_updateVisibleSpheres = g_remixInterface.UpdateLightDefinition &&
        coreini::readIntA("Lights", "UpdateVisibleSpheres", 1, ".\\VCRTXRemix\\RTXLights.ini") != 0;
    g_remixInitialized = true;
    OutputDebugStringA("[RemixLights] Remix API OK!");
    return true;
}

// ============================================================
// Light Creation & Cache
// ============================================================
struct SphereSubmission {
    remixapi_LightHandle handle;
    bool instanced;
};

// CreateLight queues a proxy handle before the server validates the descriptor.
// Only reuse a mapping when its original and replacement sphere are valid.
static bool CanUpdateSphere(float r, float g, float b, float radius, float volume)
{
    return r >= 0.f && g >= 0.f && b >= 0.f &&
        radius >= 0.f && radius < 65504.f && volume >= 0.f && volume < 65504.f;
}

static SphereSubmission SubmitSphereDefinition(uint64_t hash, float px, float py, float pz,
    float cr, float cg, float cb, float sr, float volumetricScale, const CachedLight* cached = nullptr)
{
    remixapi_LightInfoSphereEXT se; memset(&se, 0, sizeof(se));
    se.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_SPHERE_EXT;
    se.position.x = px; se.position.y = py; se.position.z = pz;
    se.radius = sr; se.volumetricRadianceScale = volumetricScale;

    remixapi_LightInfo li; memset(&li, 0, sizeof(li));
    li.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO;
    li.pNext = &se; li.hash = hash;
    li.radiance.x = cr; li.radiance.y = cg; li.radiance.z = cb;
    li.isDynamic = true;
    li.ignoreViewModel = false;

    if (cached && cached->handle && cached->shape == LIGHT_SHAPE_SPHERE && hash && g_remixInterface.UpdateLightDefinition &&
        CanUpdateSphere(cached->cr, cached->cg, cached->cb, cached->sphereRadius, cached->volumetricScale) &&
        CanUpdateSphere(cr, cg, cb, sr, volumetricScale)) {
        const auto status = g_remixInterface.UpdateLightDefinition(cached->handle, &li);
        if (status == REMIXAPI_ERROR_CODE_SUCCESS) {
            SourceLogApi(hash, "SPHERE", px, py, pz, cr, cg, cb, sr, int(status), true);
            LightTraceDraw(hash, int(status));
            LightCulling_Submitted();
            return {cached->handle, true};
        }
    }

    remixapi_LightHandle h = nullptr;
    auto sourceResult = g_remixInterface.CreateLight(&li, &h);
    SourceLogApi(hash, "SPHERE", px, py, pz, cr, cg, cb, sr, int(sourceResult));
    DisableRemixApiOnFailure(sourceResult);
    return {h, false};
}

static remixapi_LightHandle CreateDiskLight(uint64_t hash, float px, float py, float pz,
    float cr, float cg, float cb, const DiskPreset& preset, float volumetricScale)
{
    // Normalize the direction first: the Remix API requires a unit-length
    // direction (remix_c.h: "Must be normalized and orthogonal to the X and Y
    // axes"). A raw INI value like 0.5 would make both 'direction' and the
    // derived yAxis non-unit, and Remix rejects the light.
    float dirX = preset.dirX, dirY = preset.dirY, dirZ = preset.dirZ;
    float dirLen = sqrtf(dirX * dirX + dirY * dirY + dirZ * dirZ);
    if (dirLen < 1e-6f) { dirX = 0.f; dirY = 0.f; dirZ = -1.f; dirLen = 1.f; }
    else { dirX /= dirLen; dirY /= dirLen; dirZ /= dirLen; }

    // Build an orthonormal basis (xAxis, yAxis) perpendicular to direction.
    // Choose the world axis most perpendicular to the direction as 'up' so the
    // basis changes continuously with the direction (no 90-degree flip when
    // the direction passes through the vertical, which the old |dirZ|>=0.9
    // threshold caused). For the common (0,0,±1) directions this yields the
    // same basis as before.
    float ax = fabsf(dirX), ay = fabsf(dirY), az = fabsf(dirZ);
    float upX, upY, upZ;
    if (az > ax && az > ay) { upX = 1.f; upY = 0.f; upZ = 0.f; }
    else if (ay > ax) { upX = 0.f; upY = 0.f; upZ = 1.f; }
    else { upX = 0.f; upY = 1.f; upZ = 0.f; }

    // xAxis = normalize(cross(up, dir))
    float xX = upY * dirZ - upZ * dirY;
    float xY = upZ * dirX - upX * dirZ;
    float xZ = upX * dirY - upY * dirX;
    float xLen = sqrtf(xX * xX + xY * xY + xZ * xZ);
    if (xLen > 0.f) { xX /= xLen; xY /= xLen; xZ /= xLen; }

    // yAxis = cross(dir, xAxis)
    float yX = dirY * xZ - dirZ * xY;
    float yY = dirZ * xX - dirX * xZ;
    float yZ = dirX * xY - dirY * xX;

    // rollDeg: rotate xAxis/yAxis around the direction axis so the disk's
    // local X/Y alignment matches the toolkit roll (same convention as the
    // RectLight roll). x' = x*cos + y*sin ; y' = -x*sin + y*cos.
    if (preset.rollDeg != 0.f) {
        float roll = preset.rollDeg * (float)(3.14159265358979323846 / 180.0);
        float rc = cosf(roll), rs = sinf(roll);
        float nxX = xX * rc + yX * rs;
        float nxY = xY * rc + yY * rs;
        float nxZ = xZ * rc + yZ * rs;
        float nyX = -xX * rs + yX * rc;
        float nyY = -xY * rs + yY * rc;
        float nyZ = -xZ * rs + yZ * rc;
        xX = nxX; xY = nxY; xZ = nxZ;
        yX = nyX; yY = nyY; yZ = nyZ;
    }

    remixapi_LightInfoDiskEXT de; memset(&de, 0, sizeof(de));
    de.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_DISK_EXT;
    de.position.x = px; de.position.y = py; de.position.z = pz;
    de.xAxis.x = xX; de.xAxis.y = xY; de.xAxis.z = xZ;
    de.xRadius = preset.xRadius;
    de.yAxis.x = yX; de.yAxis.y = yY; de.yAxis.z = yZ;
    de.yRadius = preset.yRadius;
    de.direction.x = dirX; de.direction.y = dirY; de.direction.z = dirZ;
    de.shaping_hasvalue = 1;
    de.shaping_value.direction.x = dirX;
    de.shaping_value.direction.y = dirY;
    de.shaping_value.direction.z = dirZ;
    de.shaping_value.coneAngleDegrees = preset.coneDeg;
    de.shaping_value.coneSoftness = preset.coneSoft;
    de.shaping_value.focusExponent = preset.focusExp;
    de.volumetricRadianceScale = volumetricScale;

    remixapi_LightInfo li; memset(&li, 0, sizeof(li));
    li.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO;
    li.pNext = &de; li.hash = hash;
    li.radiance.x = cr; li.radiance.y = cg; li.radiance.z = cb;
    li.isDynamic = true;
    li.ignoreViewModel = false;

    remixapi_LightHandle h = nullptr;
    auto sourceResult = g_remixInterface.CreateLight(&li, &h);
    SourceLogApi(hash, "DISK", px, py, pz, cr, cg, cb, preset.xRadius, int(sourceResult));
    DisableRemixApiOnFailure(sourceResult);
    return h;
}

static remixapi_LightHandle CreateRectLight(uint64_t hash, float px, float py, float pz,
    float cr, float cg, float cb, const RectPreset& preset, float volumetricScale)
{
    // Same orthonormal-basis build as CreateDiskLight (Remix requires unit,
    // mutually-orthogonal xAxis / yAxis / direction).
    float dirX = preset.dirX, dirY = preset.dirY, dirZ = preset.dirZ;
    float dirLen = sqrtf(dirX * dirX + dirY * dirY + dirZ * dirZ);
    if (dirLen < 1e-6f) { dirX = 0.f; dirY = 0.f; dirZ = -1.f; dirLen = 1.f; }
    else { dirX /= dirLen; dirY /= dirLen; dirZ /= dirLen; }

    float upX, upY, upZ;
    if (fabsf(dirZ) < 0.9f) { upX = 0.f; upY = 0.f; upZ = 1.f; }
    else { upX = 1.f; upY = 0.f; upZ = 0.f; }

    float xX = upY * dirZ - upZ * dirY;
    float xY = upZ * dirX - upX * dirZ;
    float xZ = upX * dirY - upY * dirX;
    float xLen = sqrtf(xX * xX + xY * xY + xZ * xZ);
    if (xLen > 0.f) { xX /= xLen; xY /= xLen; xZ /= xLen; }

    float yX = dirY * xZ - dirZ * xY;
    float yY = dirZ * xX - dirX * xZ;
    float yZ = dirX * xY - dirY * xX;

    // rollDeg: rotate xAxis/yAxis around the direction axis so the rect's
    // local X/Y alignment matches the toolkit rotation (roll around the
    // light's own axis). x' = x*cos + y*sin ; y' = -x*sin + y*cos.
    if (preset.rollDeg != 0.f) {
        float roll = preset.rollDeg * (float)(3.14159265358979323846 / 180.0);
        float rc = cosf(roll), rs = sinf(roll);
        float nxX = xX * rc + yX * rs;
        float nxY = xY * rc + yY * rs;
        float nxZ = xZ * rc + yZ * rs;
        float nyX = -xX * rs + yX * rc;
        float nyY = -xY * rs + yY * rc;
        float nyZ = -xZ * rs + yZ * rc;
        xX = nxX; xY = nxY; xZ = nxZ;
        yX = nyX; yY = nyY; yZ = nyZ;
    }

    remixapi_LightInfoRectEXT re; memset(&re, 0, sizeof(re));
    re.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_RECT_EXT;
    re.position.x = px; re.position.y = py; re.position.z = pz;
    re.xAxis.x = xX; re.xAxis.y = xY; re.xAxis.z = xZ;
    re.xSize = preset.xSize;
    re.yAxis.x = yX; re.yAxis.y = yY; re.yAxis.z = yZ;
    re.ySize = preset.ySize;
    re.direction.x = dirX; re.direction.y = dirY; re.direction.z = dirZ;
    re.shaping_hasvalue = 1;
    re.shaping_value.direction.x = dirX;
    re.shaping_value.direction.y = dirY;
    re.shaping_value.direction.z = dirZ;
    re.shaping_value.coneAngleDegrees = preset.coneDeg;
    re.shaping_value.coneSoftness = preset.coneSoft;
    re.shaping_value.focusExponent = preset.focusExp;
    re.volumetricRadianceScale = volumetricScale;

    remixapi_LightInfo li; memset(&li, 0, sizeof(li));
    li.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO;
    li.pNext = &re; li.hash = hash;
    li.radiance.x = cr; li.radiance.y = cg; li.radiance.z = cb;
    // RectLight must be dynamic so the per-frame DrawLightInstance list can
    // actually cull it.  A static RectLight is kept active by the runtime even
    // when our frustum test rejects it, which makes the HUD light count ignore
    // culling entirely.
    li.isDynamic = true;
    li.ignoreViewModel = false;

    remixapi_LightHandle h = nullptr;
    auto sourceResult = g_remixInterface.CreateLight(&li, &h);
    SourceLogApi(hash, "RECT", px, py, pz, cr, cg, cb, preset.xSize, int(sourceResult));
    DisableRemixApiOnFailure(sourceResult);
    return h;
}

// ParamsChanged: returns true when the cached light needs to be recreated.
// volumetricScale is compared with tolerance 0.001f so INI hot-reloads are
// detected within a few frames without constant spurious rebuilds.
static bool ParamsChanged(const CachedLight& c, float px, float py, float pz,
    float cr, float cg, float cb, float sr, float volumetricScale)
{
    float dx = px - c.px, dy = py - c.py, dz = pz - c.pz;
    if (dx * dx + dy * dy + dz * dz > 0.0025f) return true;
    if (fabsf(cr - c.cr) > 0.05f || fabsf(cg - c.cg) > 0.05f || fabsf(cb - c.cb) > 0.05f) return true;
    if (fabsf(sr - c.sphereRadius) > 0.01f) return true;
    return fabsf(volumetricScale - c.volumetricScale) > 0.001f;
}

static void DimLight(CachedLight& c, uint64_t hash) {
    if (!c.handle) return;
    if (c.cr == 0.f && c.cg == 0.f && c.cb == 0.f) return;

    LightSourceScope sourceScope(hash);
    SourceLogLifecycle("CACHE_DIM", hash);

    if (c.shape == LIGHT_SHAPE_RECT) {
        // 静态矩形灯: 空闲时直接销毁(动态球灯替换无意义, 静态灯不复用球灯路径)
        SourceLogLifecycle("CACHE_DESTROY", hash);
        g_remixInterface.DestroyLight(c.handle);
        c.handle = nullptr;
        c.cr = 0.f; c.cg = 0.f; c.cb = 0.f; c.sphereRadius = 0.01f;
        c.volumetricScale = 0.f;
        return;
    }

    c.handle = SubmitSphereDefinition(hash, c.px, c.py, c.pz, 0.f, 0.f, 0.f, 0.01f, g_dimmedLightVolumetric).handle;
    c.cr = 0.f; c.cg = 0.f; c.cb = 0.f; c.sphereRadius = 0.01f;
    c.volumetricScale = g_dimmedLightVolumetric;
    c.shape = LIGHT_SHAPE_SPHERE;
}

static void EmitLight(uint64_t hash, float px, float py, float pz,
    float cr, float cg, float cb, float sr, float volumetricScale, bool moving = false,
    bool* passHasSphereDraw = nullptr)
{
    if (!LightVisible(hash, px, py, pz, CityLightKind::Sphere, moving)) return;
    SourceLogRequest(hash, "SPHERE", px, py, pz, cr, cg, cb, sr);
    SphereSubmission submission{};
    auto it = g_lightCache.find(hash);
    if (it != g_lightCache.end()) {
        auto& c = it->second;
        c.frameLastUsed = g_frameCounter;
        if (ParamsChanged(c, px, py, pz, cr, cg, cb, sr, volumetricScale)) {
            const bool canInstance = passHasSphereDraw && *passHasSphereDraw && g_updateVisibleSpheres;
            submission = SubmitSphereDefinition(hash, px, py, pz, cr, cg, cb, sr, volumetricScale,
                canInstance ? &c : nullptr);
            c.handle = submission.handle;
            c.px = px; c.py = py; c.pz = pz;
            c.cr = cr; c.cg = cg; c.cb = cb; c.sphereRadius = sr;
            c.volumetricScale = volumetricScale;
            c.shape = LIGHT_SHAPE_SPHERE;
        }
        submission.handle = c.handle;
    }
    else {
        CachedLight c;
        c.handle = SubmitSphereDefinition(hash, px, py, pz, cr, cg, cb, sr, volumetricScale).handle;
        c.frameLastUsed = g_frameCounter;
        c.px = px; c.py = py; c.pz = pz;
        c.cr = cr; c.cg = cg; c.cb = cb; c.sphereRadius = sr;
        c.volumetricScale = volumetricScale;
        c.shape = LIGHT_SHAPE_SPHERE;
        g_lightCache[hash] = c;
        submission.handle = c.handle;
    }
    if (!submission.instanced && DrawLightInstanceTracked(submission.handle, hash) && passHasSphereDraw)
        *passHasSphereDraw = true;
}

static void EmitDiskLight(uint64_t hash, float px, float py, float pz,
    float cr, float cg, float cb, const DiskPreset& preset, float volumetricScale)
{
    if (!LightVisible(hash, px, py, pz, CityLightKind::Disk, false)) return;
    SourceLogRequest(hash, "DISK", px, py, pz, cr, cg, cb, preset.xRadius);
    // xRadius is used as the sphereRadius placeholder in ParamsChanged; the disk
    // shape parameters are fixed by the preset and do not change per-frame.
    float srProxy = preset.xRadius;

    auto it = g_lightCache.find(hash);
    if (it != g_lightCache.end()) {
        auto& c = it->second;
        c.frameLastUsed = g_frameCounter;
        if (ParamsChanged(c, px, py, pz, cr, cg, cb, srProxy, volumetricScale)) {
            // Same-hash CreateLight on Remix Plus routes through addExternalLight ->
            // updateLightStaticSleep on the server, which updates the existing light
            // in place. Do NOT call DestroyLight here — both calls are EmitCs-queued
            // onto the render thread and can execute out of order, deleting the light
            // we just created.
            c.handle = CreateDiskLight(hash, px, py, pz, cr, cg, cb, preset, volumetricScale);
            c.px = px; c.py = py; c.pz = pz;
            c.cr = cr; c.cg = cg; c.cb = cb; c.sphereRadius = srProxy;
            c.volumetricScale = volumetricScale;
            c.shape = LIGHT_SHAPE_DISK;
        }
        DrawLightInstanceTracked(c.handle,hash);
    }
    else {
        CachedLight c;
        c.handle = CreateDiskLight(hash, px, py, pz, cr, cg, cb, preset, volumetricScale);
        c.frameLastUsed = g_frameCounter;
        c.px = px; c.py = py; c.pz = pz;
        c.cr = cr; c.cg = cg; c.cb = cb; c.sphereRadius = srProxy;
        c.volumetricScale = volumetricScale;
        c.shape = LIGHT_SHAPE_DISK;
        g_lightCache[hash] = c;
        DrawLightInstanceTracked(c.handle,hash);
    }
}

// Build the rect light's local orthonormal basis from a direction
// (+ optional rollDeg around it). Same construction as CreateRectLight.
static void RectBasisFromDir(float dirX, float dirY, float dirZ, float rollDeg,
    float& xX, float& xY, float& xZ, float& yX, float& yY, float& yZ)
{
    float dLen = sqrtf(dirX * dirX + dirY * dirY + dirZ * dirZ);
    if (dLen < 1e-6f) { dirX = 0.f; dirY = 0.f; dirZ = -1.f; }
    else { dirX /= dLen; dirY /= dLen; dirZ /= dLen; }

    float upX, upY, upZ;
    if (fabsf(dirZ) < 0.9f) { upX = 0.f; upY = 0.f; upZ = 1.f; }
    else { upX = 1.f; upY = 0.f; upZ = 0.f; }

    xX = upY * dirZ - upZ * dirY;
    xY = upZ * dirX - upX * dirZ;
    xZ = upX * dirY - upY * dirX;
    float xLen = sqrtf(xX * xX + xY * xY + xZ * xZ);
    if (xLen > 0.f) { xX /= xLen; xY /= xLen; xZ /= xLen; }

    yX = dirY * xZ - dirZ * xY;
    yY = dirZ * xX - dirX * xZ;
    yZ = dirX * xY - dirY * xX;

    if (rollDeg != 0.f) {
        float roll = rollDeg * (float)(3.14159265358979323846 / 180.0);
        float rc = cosf(roll), rs = sinf(roll);
        float nxX = xX * rc + yX * rs;
        float nxY = xY * rc + yY * rs;
        float nxZ = xZ * rc + yZ * rs;
        float nyX = -xX * rs + yX * rc;
        float nyY = -xY * rs + yY * rc;
        float nyZ = -xZ * rs + yZ * rc;
        xX = nxX; xY = nxY; xZ = nxZ;
        yX = nyX; yY = nyY; yZ = nyZ;
    }
}

static void EmitRectLight(uint64_t hash, float px, float py, float pz,
    float cr, float cg, float cb, const RectPreset& preset, float volumetricScale)
{
    if (!LightVisible(hash, px, py, pz, CityLightKind::Rect, false)) return;
    SourceLogRequest(hash, "RECT", px, py, pz, cr, cg, cb, preset.xSize);
    // xSize is used as the sphereRadius placeholder in ParamsChanged; the rect
    // shape parameters are fixed by the preset and do not change per-frame.
    float srProxy = preset.xSize;

    // ============================================================
    // 模拟模式 (g_rectEmulationMode):
    // 部分 Remix fork 对 API 创建的 RectLight (甚至 DiskLight) 求值为 0
    // (debug view 可见但无光照), 而 SphereLight 正常。矩形灯拆成 3 个同轴灯:
    //   位置 = 矩形位置 + xAxis * (-xSize/3, 0, +xSize/3)
    //   mode 1: 3 个椭圆盘 (xRadius=xSize/3, yRadius=ySize/2)
    //   mode 2: 3 个球 (半径=ySize/2)
    // ============================================================
    if (g_rectEmulationMode != 0) {
        float xX, xY, xZ, yX, yY, yZ;
        RectBasisFromDir(preset.dirX, preset.dirY, preset.dirZ, preset.rollDeg,
            xX, xY, xZ, yX, yY, yZ);

        float step = preset.xSize / 3.f;
        for (int i = -1; i <= 1; i++) {
            float off = (float)i * step;
            float sx = px + xX * off, sy = py + xY * off, sz = pz + xZ * off;
            uint64_t subHash = hash + (uint64_t)(i + 1) * 0x9E3779B97F4A7C15ULL;
            if (g_rectEmulationMode == 2) {
                float radius = preset.ySize / 2.f;
                if (radius < 0.05f) radius = 0.05f;
                EmitLight(subHash, sx, sy, sz, cr, cg, cb, radius, volumetricScale);
            }
            else {
                DiskPreset dp;
                dp.dirX = preset.dirX; dp.dirY = preset.dirY; dp.dirZ = preset.dirZ;
                dp.xRadius = preset.xSize / 3.f;
                dp.yRadius = preset.ySize / 2.f;
                dp.coneDeg = preset.coneDeg;
                dp.coneSoft = preset.coneSoft;
                dp.focusExp = preset.focusExp;
                dp.radScale = preset.radScale;
                dp.emitR = preset.emitR; dp.emitG = preset.emitG; dp.emitB = preset.emitB;
                dp.volScale = volumetricScale;
                dp.rollDeg = preset.rollDeg;   // keep the rect's roll on the sub-disks
                EmitDiskLight(subHash, sx, sy, sz, cr, cg, cb, dp, volumetricScale);
            }
        }
        return;
    }

    // [RectLights] DumpHits 诊断: 记录每次 RectLight 创建结果 (位置/辐射/handle),
    // 失败(null handle)说明 fork 拒绝了这个 RectLight, 游戏里必然全黑。
    static std::unordered_set<uint64_t> s_rectEmitLogged;
    auto LogRectEmit = [&](remixapi_LightHandle h) {
        if (!g_rectDumpHits || !s_rectEmitLogged.insert(hash).second) return;
        char dbg[256];
        _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
            "[RemixLights] RectEmit hash=0x%08X pos=%.2f,%.2f,%.2f rad=%.4g,%.4g,%.4g vol=%.4g handle=%s",
            (unsigned)hash, px, py, pz, cr, cg, cb, volumetricScale,
            h ? "OK" : "NULL(FAILED)");
        OutputDebugStringA(dbg);
    };

    auto it = g_lightCache.find(hash);
    if (it != g_lightCache.end()) {
        auto& c = it->second;
        c.frameLastUsed = g_frameCounter;
        if (ParamsChanged(c, px, py, pz, cr, cg, cb, srProxy, volumetricScale)) {
            c.handle = CreateRectLight(hash, px, py, pz, cr, cg, cb, preset, volumetricScale);
            c.px = px; c.py = py; c.pz = pz;
            c.cr = cr; c.cg = cg; c.cb = cb; c.sphereRadius = srProxy;
            c.volumetricScale = volumetricScale;
            c.shape = LIGHT_SHAPE_RECT;
            LogRectEmit(c.handle);
        }
        DrawLightInstanceTracked(c.handle,hash);
    }
    else {
        CachedLight c;
        c.handle = CreateRectLight(hash, px, py, pz, cr, cg, cb, preset, volumetricScale);
        c.frameLastUsed = g_frameCounter;
        c.px = px; c.py = py; c.pz = pz;
        c.cr = cr; c.cg = cg; c.cb = cb; c.sphereRadius = srProxy;
        c.volumetricScale = volumetricScale;
        c.shape = LIGHT_SHAPE_RECT;
        g_lightCache[hash] = c;
        LogRectEmit(c.handle);
        DrawLightInstanceTracked(c.handle,hash);
    }
}

// Byte-exact match: look up a DiskPreset by reconstructed original r,g,b bytes.
// CollectCorona normalises the colour to (r/mx, g/mx, b/mx) * (mx/255), so we
// recover the original byte as round(cc.r * cc.intensity * 255).
static const DiskPreset* FindDiskPreset(uint8_t r, uint8_t g, uint8_t b) {
    for (auto& p : g_diskPresets) {
        if (p.sentR == r && p.sentG == g && p.sentB == b) return &p;
    }
    return nullptr;
}

// Position-based lookup: the closest RectPreset within g_rectMatchRadius of
// the given world position wins (ties -> first in the INI list).
static const RectPreset* FindRectPresetNear(float x, float y, float z) {
    const RectPreset* best = nullptr;
    float bestDistSq = g_rectMatchRadius * g_rectMatchRadius;
    for (auto& p : g_rectPresets) {
        float dx = x - p.posX, dy = y - p.posY, dz = z - p.posZ;
        float dsq = dx * dx + dy * dy + dz * dz;
        if (dsq < bestDistSq) {
            bestDistSq = dsq;
            best = &p;
        }
    }
    return best;
}

// ============================================================
// [RectLights] DumpHits helper: writes the actual light positions
// to RectLights.log (game dir) so [RectLights] presets can be
// configured by copying coordinates. One entry per 0.5m cell,
// capped at 5000 unique positions.
// ============================================================
static FILE* g_rectLogFile = nullptr;

static void RectLogOpen() {
    if (!g_rectLogFile) {
        g_rectLogFile = fopen("RectLights.log", "w");
        if (g_rectLogFile)
            fprintf(g_rectLogFile, "# RectLights position dump - copy pos lines into [RectLights]\n");
    }
}

static void RectDumpCorona(float x, float y, float z, unsigned int id) {
    if (!g_rectDumpHits) return;
    static std::unordered_set<uint64_t> s_seen;
    if (s_seen.size() >= 5000) return;
    RectLogOpen();
    if (!g_rectLogFile) return;
    int qx = (int)(x * 2.0f), qy = (int)(y * 2.0f), qz = (int)(z * 2.0f);
    uint64_t key = ((uint64_t)(uint32_t)qx << 42) | ((uint64_t)(uint32_t)qy << 21) | (uint32_t)qz;
    if (!s_seen.insert(key).second) return;
    fprintf(g_rectLogFile, "id=0x%08X pos=%.3f, %.3f, %.3f\n", id, x, y, z);
    fflush(g_rectLogFile);
}

static void RectDumpMatch(int presetIdx, unsigned int id,
    float mx, float my, float mz, float ox, float oy, float oz) {
    if (!g_rectDumpHits) return;
    RectLogOpen();
    if (!g_rectLogFile) return;
    fprintf(g_rectLogFile, "RECTMATCH preset=%d id=0x%08X matched=%.3f,%.3f,%.3f output=%.3f,%.3f,%.3f\n",
        presetIdx, id, mx, my, mz, ox, oy, oz);
    fflush(g_rectLogFile);
}

// ============================================================
// Helicopter searchlight (shaped Gobo sphere or legacy disk)
// ============================================================
static remixapi_LightHandle SubmitSpotSphereDefinition(uint64_t hash, float px, float py, float pz,
    float cr, float cg, float cb, float sr,
    float dirX, float dirY, float dirZ, float coneDeg, float coneSoft, float focusExp,
    float volumetricScale, remixapi_LightHandle existing);

static uint64_t SearchlightApiHash(uint64_t cacheKey, bool useGobo) {
    if (!useGobo) return cacheKey;
    // Shared Gobo profile 0x07 -> over "light_4C47420700000000" in RemixCoreVC_Support/mod.usda
    constexpr uint64_t kSearchlightGoboTag = 0x4C47420700000000ULL;
    uint32_t inst = static_cast<uint32_t>(cacheKey ^ (cacheKey >> 32));
    if (inst == 0) inst = 1;
    return kSearchlightGoboTag | static_cast<uint64_t>(inst);
}

struct SearchlightLight {
    remixapi_LightHandle handle = nullptr;
    uint64_t apiHash = 0;
    float px = 0.f, py = 0.f, pz = 0.f;
    float dx = 0.f, dy = 0.f, dz = -1.f;
    float radiance = 0.f, size = 0.f, coneDeg = 0.f, volumetricScale = 0.f;
    bool useGobo = false;
    int frameLastUsed = 0;
};
static std::unordered_map<uint64_t, SearchlightLight> g_searchlightCache;

static remixapi_LightHandle SubmitSearchlightSphere(uint64_t apiHash, float px, float py, float pz,
    float dirX, float dirY, float dirZ, float radiance, float size, float coneDeg,
    float volumetricScale, remixapi_LightHandle existing = nullptr)
{
    float dLen = sqrtf(dirX * dirX + dirY * dirY + dirZ * dirZ);
    if (dLen < 1e-6f) { dirX = 0.f; dirY = 0.f; dirZ = -1.f; }
    else { dirX /= dLen; dirY /= dLen; dirZ /= dLen; }

    const float radius = std::clamp(size, 0.01f, 10.0f);
    const float clampedConeDeg = std::clamp(coneDeg, 1.0f, 89.0f);
    const float coneRad = clampedConeDeg * (3.14159265f / 180.0f);
    // Keep cosine softness proportional to (1 - cos(cone)) so the outer double ring of
    // vehiclelight_misc_searchlight2.dds stays crisp while softly feathering at the cone rim.
    const float coneSoft = std::clamp((1.0f - cosf(coneRad)) * 0.25f, 0.004f, 0.04f);
    const float focusExp = 0.0f;
    const float vol = std::max(0.0f, volumetricScale);
    // Crisp cool-white police Nightsun xenon tint
    const float cr = radiance * 0.97f;
    const float cg = radiance * 0.99f;
    const float cb = radiance * 1.00f;
    return SubmitSpotSphereDefinition(apiHash, px, py, pz, cr, cg, cb, radius,
        dirX, dirY, dirZ, clampedConeDeg, coneSoft, focusExp, vol, existing);
}

static remixapi_LightHandle CreateSearchlightDisk(uint64_t hash, float px, float py, float pz,
    float dirX, float dirY, float dirZ, float radiance, float size, float coneDeg,
    float volumetricScale)
{
    // Normalize direction (Remix API requires a unit-length direction
    // orthogonal to xAxis/yAxis).
    float dLen = sqrtf(dirX * dirX + dirY * dirY + dirZ * dirZ);
    if (dLen < 1e-6f) { dirX = 0.f; dirY = 0.f; dirZ = -1.f; }
    else { dirX /= dLen; dirY /= dLen; dirZ /= dLen; }

    // Build an orthonormal basis (xAxis, yAxis) perpendicular to direction.
    // Choose the world axis most perpendicular to the direction as 'up' so the
    // basis stays stable for near-vertical beams (the old |dirZ|>=0.9
    // heuristic flipped the axes when the heli flew directly overhead).
    float ax = fabsf(dirX), ay = fabsf(dirY), az = fabsf(dirZ);
    float upX, upY, upZ;
    if (az > ax && az > ay) { upX = 1.f; upY = 0.f; upZ = 0.f; }
    else if (ay > ax) { upX = 0.f; upY = 0.f; upZ = 1.f; }
    else { upX = 0.f; upY = 1.f; upZ = 0.f; }

    float xX = upY * dirZ - upZ * dirY;
    float xY = upZ * dirX - upX * dirZ;
    float xZ = upX * dirY - upY * dirX;
    float xLen = sqrtf(xX * xX + xY * xY + xZ * xZ);
    if (xLen > 0.f) { xX /= xLen; xY /= xLen; xZ /= xLen; }

    float yX = dirY * xZ - dirZ * xY;
    float yY = dirZ * xX - dirX * xZ;
    float yZ = dirX * xY - dirY * xX;

    remixapi_LightInfoDiskEXT de; memset(&de, 0, sizeof(de));
    de.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_DISK_EXT;
    de.position.x = px; de.position.y = py; de.position.z = pz;
    de.xAxis.x = xX; de.xAxis.y = xY; de.xAxis.z = xZ;
    de.xRadius = size;
    de.yAxis.x = yX; de.yAxis.y = yY; de.yAxis.z = yZ;
    de.yRadius = size;
    de.direction.x = dirX; de.direction.y = dirY; de.direction.z = dirZ;
    de.shaping_hasvalue = 1;
    de.shaping_value.direction.x = dirX;
    de.shaping_value.direction.y = dirY;
    de.shaping_value.direction.z = dirZ;
    de.shaping_value.coneAngleDegrees = coneDeg;
    de.shaping_value.coneSoftness = 0.3f;
    de.shaping_value.focusExponent = 1.0f;
    de.volumetricRadianceScale = volumetricScale;

    remixapi_LightInfo li; memset(&li, 0, sizeof(li));
    li.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO;
    li.pNext = &de; li.hash = hash;
    li.radiance.x = radiance; li.radiance.y = radiance; li.radiance.z = radiance;
    li.isDynamic = true;
    li.ignoreViewModel = false;

    remixapi_LightHandle h = nullptr;
    auto sourceResult = g_remixInterface.CreateLight(&li, &h);
    SourceLogApi(hash, "DISK", px, py, pz, radiance, radiance, radiance, size, int(sourceResult));
    DisableRemixApiOnFailure(sourceResult);
    return h;
}

// The hovering heli jitters every frame; feeding the raw beam position /
// direction straight into the recreate-vs-keep decision made the light
// destroy/recreate constantly (Remix debug view showed lights popping in and
// out with a new entry every frame, so no light ever rendered steadily).
// The beam is instead exponentially smoothed toward the live target and only
// recreated once the smoothed beam has moved beyond a visible threshold.
static const float kSearchlightSmooth = 0.15f;           // per-frame follow factor
static const float kSearchlightPosRecreateSq = 0.16f;    // 0.4 m of origin movement (legacy disk)
static const float kSearchlightDirRecreateDot = 0.994f;  // ~6.3 deg of rotation (legacy disk)
static const float kSearchlightSpherePosUpdateSq = 0.0025f; // 0.05 m smooth in-place update
static const float kSearchlightSphereDirUpdateDot = 0.99996f; // ~0.5 deg smooth in-place update

void SubmitSearchlightDisk(uint64_t hash, float px, float py, float pz,
    float dirX, float dirY, float dirZ, float radiance, float size,
    float coneDeg, float volumetricScale)
{
    if (!g_remixInitialized) return;
    if (!LightVisible(hash, px, py, pz, CityLightKind::Disk, true)) return;

    const bool useGobo = g_heliSearchlightGobo;
    const uint64_t apiHash = SearchlightApiHash(hash, useGobo);
    LightSourceScope sourceScope("OTHER", "heli_searchlight", apiHash);

    auto it = g_searchlightCache.find(hash);
    if (it == g_searchlightCache.end()) {
        // First frame: create directly with the raw beam.
        SearchlightLight s;
        s.apiHash = apiHash;
        s.useGobo = useGobo;
        s.handle = useGobo
            ? SubmitSearchlightSphere(apiHash, px, py, pz, dirX, dirY, dirZ,
                radiance, size, coneDeg, volumetricScale, nullptr)
            : CreateSearchlightDisk(apiHash, px, py, pz, dirX, dirY, dirZ,
                radiance, size, coneDeg, volumetricScale);
        s.px = px; s.py = py; s.pz = pz;
        s.dx = dirX; s.dy = dirY; s.dz = dirZ;
        s.radiance = radiance; s.size = size; s.coneDeg = coneDeg; s.volumetricScale = volumetricScale;
        s.frameLastUsed = g_frameCounter;
        g_searchlightCache[hash] = s;
        it = g_searchlightCache.find(hash);
    }
    else {
        SearchlightLight& s = it->second;

        // Smooth the beam origin and direction toward the live target.
        float spx = s.px + (px - s.px) * kSearchlightSmooth;
        float spy = s.py + (py - s.py) * kSearchlightSmooth;
        float spz = s.pz + (pz - s.pz) * kSearchlightSmooth;
        float sdx = s.dx + (dirX - s.dx) * kSearchlightSmooth;
        float sdy = s.dy + (dirY - s.dy) * kSearchlightSmooth;
        float sdz = s.dz + (dirZ - s.dz) * kSearchlightSmooth;
        float dLen = sqrtf(sdx * sdx + sdy * sdy + sdz * sdz);
        if (dLen < 1e-6f) { sdx = 0.f; sdy = 0.f; sdz = -1.f; }
        else { sdx /= dLen; sdy /= dLen; sdz /= dLen; }

        const bool modeChanged = (s.useGobo != useGobo || s.apiHash != apiHash);
        const bool paramsChanged =
            fabsf(radiance - s.radiance) > 0.05f ||
            fabsf(size - s.size) > 0.005f ||
            fabsf(coneDeg - s.coneDeg) > 0.05f ||
            fabsf(volumetricScale - s.volumetricScale) > 0.01f;

        float ddx = spx - s.px, ddy = spy - s.py, ddz = spz - s.pz;
        const float posSq = useGobo ? kSearchlightSpherePosUpdateSq : kSearchlightPosRecreateSq;
        const float dirDot = useGobo ? kSearchlightSphereDirUpdateDot : kSearchlightDirRecreateDot;
        bool update = modeChanged || paramsChanged || !s.handle ||
            (ddx * ddx + ddy * ddy + ddz * ddz > posSq);
        if (!update) {
            float dot = sdx * s.dx + sdy * s.dy + sdz * s.dz;
            if (dot < dirDot) update = true;
        }

        if (update) {
            if (modeChanged && s.handle) {
                LightTraceDestroy(s.apiHash, "searchlight-mode-switch");
                SourceLogLifecycle("CACHE_DESTROY", s.apiHash);
                g_remixInterface.DestroyLight(s.handle);
                s.handle = nullptr;
            }
            s.apiHash = apiHash;
            s.useGobo = useGobo;
            if (useGobo) {
                s.handle = SubmitSearchlightSphere(apiHash, spx, spy, spz, sdx, sdy, sdz,
                    radiance, size, coneDeg, volumetricScale, s.handle);
            } else {
                // Remix Plus: a same-hash CreateLight routes through addExternalLight ->
                // updateLightStaticSleep on the server, which updates the existing
                // disk light in place without DestroyLight flicker.
                s.handle = CreateSearchlightDisk(apiHash, spx, spy, spz, sdx, sdy, sdz,
                    radiance, size, coneDeg, volumetricScale);
            }
            s.px = spx; s.py = spy; s.pz = spz;
            s.dx = sdx; s.dy = sdy; s.dz = sdz;
            s.radiance = radiance; s.size = size; s.coneDeg = coneDeg; s.volumetricScale = volumetricScale;
        }
        s.frameLastUsed = g_frameCounter;
    }
    if (it != g_searchlightCache.end() && it->second.handle)
        DrawLightInstanceTracked(it->second.handle, it->second.apiHash);
}

// Shaped sphere spotlights authored via RemixLodLights.dat @spot=... tags.
struct SpotSphereLight {
    remixapi_LightHandle handle = nullptr;
    int frameLastUsed = 0;
    float px = 0.f, py = 0.f, pz = 0.f;
    float cr = 0.f, cg = 0.f, cb = 0.f;
    float radius = 0.f;
    float dx = 0.f, dy = 0.f, dz = -1.f;
    float coneDeg = 15.f, coneSoft = 0.f, focusExp = 0.f;
    float volumetricScale = 0.f;
};
static std::unordered_map<uint64_t, SpotSphereLight> g_spotSphereCache;

static constexpr uint64_t kAimSpotlightHash = 0x41494D53504F5401ULL;
static SpotSphereLight g_aimSpotlight;

static void DestroyAimSpotlight() {
    if (g_aimSpotlight.handle) {
        if (g_remixInitialized && g_remixInterface.DestroyLight) {
            LightTraceDestroy(kAimSpotlightHash, "aim-spot-off");
            SourceLogLifecycle("CACHE_DESTROY", kAimSpotlightHash);
            g_remixInterface.DestroyLight(g_aimSpotlight.handle);
        }
        g_aimSpotlight.handle = nullptr;
    }
}

static void ResetSpotSphereCache() {
    DestroyAimSpotlight();
    for (auto& entry : g_spotSphereCache) {
        if (entry.second.handle && g_remixInitialized && g_remixInterface.DestroyLight)
            g_remixInterface.DestroyLight(entry.second.handle);
        g_cullLastVisibleFrame.erase(entry.first);
        g_cullLastObservedFrame.erase(entry.first);
        g_cullNearLatched.erase(entry.first);
    }
    g_spotSphereCache.clear();
}

static bool SpotSphereParamsChanged(const SpotSphereLight& s, float px, float py, float pz,
    float cr, float cg, float cb, float sr,
    float dirX, float dirY, float dirZ, float coneDeg, float coneSoft, float focusExp,
    float volumetricScale)
{
    const float ddx = px - s.px, ddy = py - s.py, ddz = pz - s.pz;
    if (ddx * ddx + ddy * ddy + ddz * ddz > 0.0025f) return true;
    if (fabsf(cr - s.cr) > 0.05f || fabsf(cg - s.cg) > 0.05f || fabsf(cb - s.cb) > 0.05f) return true;
    if (fabsf(sr - s.radius) > 0.005f) return true;
    if (fabsf(dirX - s.dx) > 0.001f || fabsf(dirY - s.dy) > 0.001f || fabsf(dirZ - s.dz) > 0.001f) return true;
    if (fabsf(coneDeg - s.coneDeg) > 0.05f || fabsf(coneSoft - s.coneSoft) > 0.001f || fabsf(focusExp - s.focusExp) > 0.01f) return true;
    return fabsf(volumetricScale - s.volumetricScale) > 0.001f;
}

static remixapi_LightHandle SubmitSpotSphereDefinition(uint64_t hash, float px, float py, float pz,
    float cr, float cg, float cb, float sr,
    float dirX, float dirY, float dirZ, float coneDeg, float coneSoft, float focusExp,
    float volumetricScale, remixapi_LightHandle existing = nullptr)
{
    remixapi_LightInfoSphereEXT se; memset(&se, 0, sizeof(se));
    se.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_SPHERE_EXT;
    se.position.x = px; se.position.y = py; se.position.z = pz;
    se.radius = sr;
    se.shaping_hasvalue = 1;
    se.shaping_value.direction.x = dirX;
    se.shaping_value.direction.y = dirY;
    se.shaping_value.direction.z = dirZ;
    se.shaping_value.coneAngleDegrees = coneDeg;
    se.shaping_value.coneSoftness = coneSoft;
    se.shaping_value.focusExponent = focusExp;
    se.volumetricRadianceScale = volumetricScale;

    remixapi_LightInfo li; memset(&li, 0, sizeof(li));
    li.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO;
    li.pNext = &se;
    li.hash = hash;
    li.radiance.x = cr; li.radiance.y = cg; li.radiance.z = cb;
    li.isDynamic = true;
    li.ignoreViewModel = false;

    if (existing && g_remixInterface.UpdateLightDefinition &&
        CanUpdateSphere(cr, cg, cb, sr, volumetricScale)) {
        const auto status = g_remixInterface.UpdateLightDefinition(existing, &li);
        if (status == REMIXAPI_ERROR_CODE_SUCCESS) {
            SourceLogApi(hash, "SPOT_SPHERE", px, py, pz, cr, cg, cb, sr, int(status), true);
            return existing;
        }
    }

    remixapi_LightHandle h = nullptr;
    auto sourceResult = g_remixInterface.CreateLight(&li, &h);
    SourceLogApi(hash, "SPOT_SPHERE", px, py, pz, cr, cg, cb, sr, int(sourceResult));
    DisableRemixApiOnFailure(sourceResult);
    return h;
}

// ============================================================
// Public wrappers (used by CityLights.cpp)
// ============================================================
void SubmitCityLight(uint64_t hash, float px, float py, float pz,
    float cr, float cg, float cb, float sr, float volumetricScale, bool moving)
{
    if (!g_remixInitialized) return;
    EmitLight(hash, px, py, pz, cr, cg, cb, sr, volumetricScale, moving);
}

void SubmitCitySpotSphere(uint64_t hash, float px, float py, float pz,
    float cr, float cg, float cb, float sr,
    float dirX, float dirY, float dirZ, float coneDeg, float coneSoft, float focusExp,
    float volumetricScale)
{
    if (!g_remixInitialized) return;
    if (!LightVisible(hash, px, py, pz, CityLightKind::Sphere, false)) return;
    SourceLogRequest(hash, "SPOT_SPHERE", px, py, pz, cr, cg, cb, sr);

    auto it = g_spotSphereCache.find(hash);
    if (it != g_spotSphereCache.end()) {
        auto& s = it->second;
        s.frameLastUsed = g_frameCounter;
        if (!s.handle || SpotSphereParamsChanged(s, px, py, pz, cr, cg, cb, sr,
                dirX, dirY, dirZ, coneDeg, coneSoft, focusExp, volumetricScale)) {
            s.handle = SubmitSpotSphereDefinition(hash, px, py, pz, cr, cg, cb, sr,
                dirX, dirY, dirZ, coneDeg, coneSoft, focusExp, volumetricScale, s.handle);
            s.px = px; s.py = py; s.pz = pz;
            s.cr = cr; s.cg = cg; s.cb = cb;
            s.radius = sr;
            s.dx = dirX; s.dy = dirY; s.dz = dirZ;
            s.coneDeg = coneDeg; s.coneSoft = coneSoft; s.focusExp = focusExp;
            s.volumetricScale = volumetricScale;
        }
        if (s.handle)
            DrawLightInstanceTracked(s.handle, hash);
        return;
    }

    SpotSphereLight s;
    s.handle = SubmitSpotSphereDefinition(hash, px, py, pz, cr, cg, cb, sr,
        dirX, dirY, dirZ, coneDeg, coneSoft, focusExp, volumetricScale);
    s.frameLastUsed = g_frameCounter;
    s.px = px; s.py = py; s.pz = pz;
    s.cr = cr; s.cg = cg; s.cb = cb;
    s.radius = sr;
    s.dx = dirX; s.dy = dirY; s.dz = dirZ;
    s.coneDeg = coneDeg; s.coneSoft = coneSoft; s.focusExp = focusExp;
    s.volumetricScale = volumetricScale;
    g_spotSphereCache[hash] = s;
    if (s.handle)
        DrawLightInstanceTracked(s.handle, hash);
}

// ============================================================
// Aiming spotlight (night / rain / fog only):
//  1) First-person aiming (Ruger / M4 / M60 / Heli Cannon)
//  2) ClassicAxis on-foot RMB precision aiming (all aimable firearms)
// ============================================================
static bool IsClassicAxisLoaded() {
    static bool s_checkedAfterLoad = false;
    static bool s_loaded = false;
    if (!s_loaded && !s_checkedAfterLoad) {
        if (GetModuleHandleA("ClassicAxisVC.asi") != nullptr ||
            GetModuleHandleA("ClassicAxis.asi") != nullptr) {
            s_loaded = true;
        }
        if (!FrontEndMenuManager.m_bGameNotLoaded) {
            s_checkedAfterLoad = true;
        }
    }
    return s_loaded;
}

static bool IsClassicAxisAimSpotlightWeapon(eWeaponType wep) {
    switch (wep) {
    case WEAPONTYPE_PISTOL:
    case WEAPONTYPE_PYTHON:
    case WEAPONTYPE_SHOTGUN:
    case WEAPONTYPE_SPAS12_SHOTGUN:
    case WEAPONTYPE_STUBBY_SHOTGUN:
    case WEAPONTYPE_TEC9:
    case WEAPONTYPE_UZI:
    case WEAPONTYPE_SILENCED_INGRAM:
    case WEAPONTYPE_MP5:
    case WEAPONTYPE_M4:
    case WEAPONTYPE_RUGER:
    case WEAPONTYPE_M60:
    case WEAPONTYPE_MINIGUN:
        return true;
    default:
        return false;
    }
}

static bool IsLongBarrelSpotlightWeapon(eWeaponType wep) {
    switch (wep) {
    case WEAPONTYPE_SHOTGUN:
    case WEAPONTYPE_SPAS12_SHOTGUN:
    case WEAPONTYPE_MP5:
    case WEAPONTYPE_M4:
    case WEAPONTYPE_RUGER:
    case WEAPONTYPE_M60:
    case WEAPONTYPE_MINIGUN:
        return true;
    default:
        return false;
    }
}

static bool ComputeCrosshairRay(const CCam& cam, CVector& outOrigin, CVector& outDir, CVector& outRight) {
    auto dot3 = [](const CVector& a, const CVector& b) {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    };
    auto cross3 = [](const CVector& a, const CVector& b) {
        return CVector(
            a.y * b.z - a.z * b.y,
            a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x);
    };
    auto norm3 = [&](CVector& v) {
        const float lenSq = dot3(v, v);
        if (!std::isfinite(lenSq) || lenSq < 1e-10f) return false;
        const float inv = 1.0f / sqrtf(lenSq);
        v.x *= inv; v.y *= inv; v.z *= inv;
        return true;
    };

    RwCamera* rwCam = Scene.m_pCamera ? Scene.m_pCamera : TheCamera.m_pRwCamera;
    RwFrame* frame = rwCam ? RwCameraGetFrame(rwCam) : nullptr;
    if (rwCam && frame) {
        const float vwX = rwCam->viewWindow.x;
        const float vwY = rwCam->viewWindow.y;
        const float voX = rwCam->viewOffset.x;
        const float voY = rwCam->viewOffset.y;
        const RwMatrix* ltm = RwFrameGetLTM(frame);
        if (ltm && std::isfinite(vwX) && std::isfinite(vwY) && vwX > 0.01f && vwY > 0.01f &&
            std::isfinite(voX) && std::isfinite(voY)) {
            CVector camPos(ltm->pos.x, ltm->pos.y, ltm->pos.z);
            CVector camFront(ltm->at.x, ltm->at.y, ltm->at.z);
            CVector camUp(ltm->up.x, ltm->up.y, ltm->up.z);
            if (std::isfinite(camPos.x) && std::isfinite(camPos.y) && std::isfinite(camPos.z) &&
                norm3(camFront)) {
                // RenderWare left-handed camera: Cross(front, up) == screen RIGHT.
                CVector camRight = cross3(camFront, camUp);
                if (norm3(camRight)) {
                    camUp = cross3(camRight, camFront);
                    if (norm3(camUp)) {
                        const float u = CCamera::m_f3rdPersonCHairMultX;
                        const float v = CCamera::m_f3rdPersonCHairMultY;
                        if (std::isfinite(u) && std::isfinite(v)) {
                            const float ndcX = 2.0f * u - 1.0f;
                            const float ndcY = 1.0f - 2.0f * v;
                            CVector rayDir(
                                camFront.x + camRight.x * (ndcX * vwX + voX) + camUp.x * (ndcY * vwY + voY),
                                camFront.y + camRight.y * (ndcX * vwX + voX) + camUp.y * (ndcY * vwY + voY),
                                camFront.z + camRight.z * (ndcX * vwX + voX) + camUp.z * (ndcY * vwY + voY));
                            if (norm3(rayDir)) {
                                outOrigin = camPos;
                                outDir = rayDir;
                                outRight = camRight;
                                return true;
                            }
                        }
                    }
                }
            }
        }
    }

    // Fallback to CCam vectors
    CVector fwd = cam.m_vecFront;
    if (!norm3(fwd)) return false;
    CVector right = cross3(fwd, CVector(0.0f, 0.0f, 1.0f));
    if (!norm3(right)) right = CVector(1.0f, 0.0f, 0.0f);
    outOrigin = cam.m_vecSource;
    outDir = fwd;
    outRight = right;
    return true;
}

static void SubmitFirstPersonAimSpotlight() {
    if (!g_remixInitialized || !g_aimSpotlightEnabled ||
        CCutsceneMgr::ms_running ||
        FrontEndMenuManager.m_bMenuActive ||
        FrontEndMenuManager.m_bGameNotLoaded) {
        DestroyAimSpotlight();
        return;
    }

    CPlayerPed* player = FindPlayerPed();
    if (!player || player->m_nCurrentWeapon >= 10) {
        DestroyAimSpotlight();
        return;
    }

    if (TheCamera.m_nActiveCam >= 3) {
        DestroyAimSpotlight();
        return;
    }
    const CCam& cam = TheCamera.m_asCams[TheCamera.m_nActiveCam];
    const bool isHeliCannon = (cam.m_nCamMode == MODE_HELI_CANNON_1ST_PERSON);
    const bool isFirstPersonAimCam = isHeliCannon ||
        cam.m_nCamMode == MODE_M16_1ST_PERSON ||
        cam.m_nCamMode == MODE_M16_1ST_PERSON_RUNABOUT;

    CWeapon& curWeapon = player->m_aWeapons[player->m_nCurrentWeapon];
    const eWeaponType wep = curWeapon.m_eWeaponType;

    // ClassicAxis defines MODE_AIMWEAPON = MODE_CAMERA + 1 for on-foot RMB precision aiming.
    static constexpr short kClassicAxisAimCamMode = static_cast<short>(MODE_CAMERA) + 1;
    CPad* pad = CPad::GetPad(0);
    const bool isClassicAxisAim =
        !isFirstPersonAimCam &&
        IsClassicAxisLoaded() &&
        !player->m_bInVehicle &&
        player->m_fHealth > 0.0f &&
        cam.m_nCamMode == kClassicAxisAimCamMode &&
        pad != nullptr &&
        !pad->DisablePlayerControls &&
        pad->GetTarget() &&
        !pad->GetSprint() &&
        !pad->GetLookBehindForPed() &&
        TheCamera.GetLookDirection() != 0 &&
        curWeapon.HasWeaponAmmoToBeUsed() &&
        IsClassicAxisAimSpotlightWeapon(wep);

    if (!isFirstPersonAimCam && !isClassicAxisAim) {
        DestroyAimSpotlight();
        return;
    }

    if (isFirstPersonAimCam) {
        const bool isAllowedWeapon =
            wep == WEAPONTYPE_RUGER ||
            wep == WEAPONTYPE_M4 ||
            wep == WEAPONTYPE_M60 ||
            wep == WEAPONTYPE_HELICANNON;
        if (!isAllowedWeapon) {
            DestroyAimSpotlight();
            return;
        }
    }

    // Only enable at night (19:00..06:59), or during rain/hurricane, or during fog.
    const bool isNight = CClock::GetIsTimeInRange(19, 7);
    const float rainLevel = *reinterpret_cast<const float*>(0x975340);
    const float fogLevel = *reinterpret_cast<const float*>(0x94DDC0);
    const bool isRain = (rainLevel > 0.05f) ||
        CWeather::OldWeatherType == 2 || CWeather::NewWeatherType == 2 ||
        CWeather::OldWeatherType == 5 || CWeather::NewWeatherType == 5;
    const bool isFog = (fogLevel > 0.05f) ||
        CWeather::OldWeatherType == 3 || CWeather::NewWeatherType == 3;
    if (!isNight && !isRain && !isFog) {
        DestroyAimSpotlight();
        return;
    }

    CVector lightPos;
    CVector dir;

    if (isClassicAxisAim) {
        CVector rayOrigin, aimDir, camRight;
        if (!ComputeCrosshairRay(cam, rayOrigin, aimDir, camRight)) {
            DestroyAimSpotlight();
            return;
        }

        const CVector playerPos = player->GetPosition();
        const float crouchZ = player->bIsDucking ? 0.12f : 0.46f;
        const CVector anchorPos(playerPos.x, playerPos.y, playerPos.z + crouchZ);

        // Find exact 3D world aim point along the live crosshair ray (starting past Tommy).
        const CVector relToCam(playerPos.x - rayOrigin.x, playerPos.y - rayOrigin.y, playerPos.z - rayOrigin.z);
        float playerProj = relToCam.x * aimDir.x + relToCam.y * aimDir.y + relToCam.z * aimDir.z;
        if (!std::isfinite(playerProj) || playerProj < 0.0f) playerProj = 0.0f;

        const CVector traceStart(
            rayOrigin.x + aimDir.x * (playerProj + 0.65f),
            rayOrigin.y + aimDir.y * (playerProj + 0.65f),
            rayOrigin.z + aimDir.z * (playerProj + 0.65f));
        const CVector traceEnd(
            traceStart.x + aimDir.x * 120.0f,
            traceStart.y + aimDir.y * 120.0f,
            traceStart.z + aimDir.z * 120.0f);

        CEntity* prevIgnore = CWorld::pIgnoreEntity;
        CWorld::pIgnoreEntity = player;

        CVector aimTarget(
            traceStart.x + aimDir.x * 80.0f,
            traceStart.y + aimDir.y * 80.0f,
            traceStart.z + aimDir.z * 80.0f);
        {
            CColPoint hitCol;
            CEntity* hitEntity = nullptr;
            if (CWorld::ProcessLineOfSight(traceStart, traceEnd, hitCol, hitEntity,
                    true, true, true, true, false, false, true)) {
                const float hx = hitCol.m_vecPoint.x - traceStart.x;
                const float hy = hitCol.m_vecPoint.y - traceStart.y;
                const float hz = hitCol.m_vecPoint.z - traceStart.z;
                const float hitDist = sqrtf(hx * hx + hy * hy + hz * hz);
                if (std::isfinite(hitDist) && hitDist >= 3.5f) {
                    aimTarget = hitCol.m_vecPoint;
                } else {
                    aimTarget = CVector(
                        traceStart.x + aimDir.x * 3.5f,
                        traceStart.y + aimDir.y * 3.5f,
                        traceStart.z + aimDir.z * 3.5f);
                }
            }
        }

        // Place emitter at Tommy's weapon hand/muzzle (pushed forward past barrel tip so
        // Tommy's own torso/arm never catches blowback or occludes the tactical beam).
        CVector gunBase(
            anchorPos.x + camRight.x * 0.20f,
            anchorPos.y + camRight.y * 0.20f,
            anchorPos.z + camRight.z * 0.20f);
        if (player->m_pCurWeaponAtomic) {
            if (RwFrame* wf = RpAtomicGetFrame(player->m_pCurWeaponAtomic)) {
                if (const RwMatrix* wl = RwFrameGetLTM(wf)) {
                    const CVector wp(wl->pos.x, wl->pos.y, wl->pos.z);
                    const float dx = wp.x - playerPos.x;
                    const float dy = wp.y - playerPos.y;
                    const float dz = wp.z - playerPos.z;
                    const float dSq = dx * dx + dy * dy + dz * dz;
                    if (std::isfinite(dSq) && dSq < 2.25f) {
                        gunBase = wp;
                    }
                }
            }
        }

        const float barrelForward = IsLongBarrelSpotlightWeapon(wep) ? 0.56f : 0.38f;
        lightPos = CVector(
            gunBase.x + aimDir.x * barrelForward,
            gunBase.y + aimDir.y * barrelForward,
            gunBase.z + aimDir.z * barrelForward);

        // Guarantee minimum forward clearance ahead of Tommy's torso even during aim-in blend frames.
        const float fwdClear =
            (lightPos.x - anchorPos.x) * aimDir.x +
            (lightPos.y - anchorPos.y) * aimDir.y +
            (lightPos.z - anchorPos.z) * aimDir.z;
        if (fwdClear < 0.52f) {
            const float push = 0.52f - fwdClear;
            lightPos.x += aimDir.x * push;
            lightPos.y += aimDir.y * push;
            lightPos.z += aimDir.z * push;
        }

        // Prevent the emitter from poking through a close wall or vehicle right in front of Tommy.
        {
            CColPoint wallCol;
            CEntity* wallEnt = nullptr;
            if (CWorld::ProcessLineOfSight(anchorPos, lightPos, wallCol, wallEnt,
                    true, true, false, true, false, false, true)) {
                lightPos.x = anchorPos.x + (wallCol.m_vecPoint.x - anchorPos.x) * 0.80f;
                lightPos.y = anchorPos.y + (wallCol.m_vecPoint.y - anchorPos.y) * 0.80f;
                lightPos.z = anchorPos.z + (wallCol.m_vecPoint.z - anchorPos.z) * 0.80f;
            }
        }

        CWorld::pIgnoreEntity = prevIgnore;

        dir = CVector(
            aimTarget.x - lightPos.x,
            aimTarget.y - lightPos.y,
            aimTarget.z - lightPos.z);
        const float dirLen = sqrtf(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
        if (std::isfinite(dirLen) && dirLen > 0.25f) {
            dir.x /= dirLen; dir.y /= dirLen; dir.z /= dirLen;
        } else {
            dir = aimDir;
        }
    } else {
        CVector fwd = cam.m_vecFront;
        const float fwdLen = sqrtf(fwd.x * fwd.x + fwd.y * fwd.y + fwd.z * fwd.z);
        if (fwdLen < 1e-4f || !std::isfinite(fwdLen)) {
            DestroyAimSpotlight();
            return;
        }
        fwd.x /= fwdLen; fwd.y /= fwdLen; fwd.z /= fwdLen;

        const CVector camPos = cam.m_vecSource;
        const float forwardOffset = isHeliCannon ? 1.40f : 0.70f;
        lightPos = CVector(
            camPos.x + fwd.x * forwardOffset,
            camPos.y + fwd.y * forwardOffset,
            camPos.z + fwd.z * forwardOffset);

        // Prevent the emitter from poking through a close wall or object in front of the player.
        CColPoint colPoint;
        CEntity* colEntity = nullptr;
        if (CWorld::ProcessLineOfSight(camPos, lightPos, colPoint, colEntity,
                true, !isHeliCannon, false, true, false, false, true)) {
            lightPos.x = camPos.x + (colPoint.m_vecPoint.x - camPos.x) * 0.8f;
            lightPos.y = camPos.y + (colPoint.m_vecPoint.y - camPos.y) * 0.8f;
            lightPos.z = camPos.z + (colPoint.m_vecPoint.z - camPos.z) * 0.8f;
        }

        dir = fwd;
    }

    const float radScale = isHeliCannon ? kAimSpotlightHeliRadiance : kAimSpotlightRadiance;
    if (radScale <= 0.0f) {
        DestroyAimSpotlight();
        return;
    }
    const float radius = isHeliCannon ? 0.20f : 0.07f;
    const float coneDeg = std::clamp(kAimSpotlightConeDeg, 2.0f, 60.0f);
    const float coneRad = coneDeg * (3.14159265f / 180.0f);
    // Keep cosine softness proportional to (1 - cos(cone)) so the outer gobo bezel ring
    // (torch.dds) stays crisp and uncrushed while preserving a soft outer cone edge.
    const float coneSoft = std::clamp((1.0f - cosf(coneRad)) * 0.25f, 0.004f, 0.04f);
    const float focusExp = 0.0f;
    const float volScale = RemixLights_AreaVolumetricScale(0, CGame::currArea,
        std::max(0.0f, kAimSpotlightVolumetric));
    // Neutral-warm tactical tint (torch.dds already carries its warm golden outer ring)
    const float cr = radScale * 1.00f;
    const float cg = radScale * 0.99f;
    const float cb = radScale * 0.97f;

    LightSourceScope sourceScope("1_NATIVE", "aim_spotlight", kAimSpotlightHash);
    SourceLogRequest(kAimSpotlightHash, "SPOT_SPHERE",
        lightPos.x, lightPos.y, lightPos.z, cr, cg, cb, radius);

    if (!g_aimSpotlight.handle || SpotSphereParamsChanged(g_aimSpotlight,
            lightPos.x, lightPos.y, lightPos.z, cr, cg, cb, radius,
            dir.x, dir.y, dir.z, coneDeg, coneSoft, focusExp, volScale)) {
        g_aimSpotlight.handle = SubmitSpotSphereDefinition(kAimSpotlightHash,
            lightPos.x, lightPos.y, lightPos.z, cr, cg, cb, radius,
            dir.x, dir.y, dir.z, coneDeg, coneSoft, focusExp, volScale,
            g_aimSpotlight.handle);
        g_aimSpotlight.px = lightPos.x; g_aimSpotlight.py = lightPos.y; g_aimSpotlight.pz = lightPos.z;
        g_aimSpotlight.cr = cr; g_aimSpotlight.cg = cg; g_aimSpotlight.cb = cb;
        g_aimSpotlight.radius = radius;
        g_aimSpotlight.dx = dir.x; g_aimSpotlight.dy = dir.y; g_aimSpotlight.dz = dir.z;
        g_aimSpotlight.coneDeg = coneDeg; g_aimSpotlight.coneSoft = coneSoft; g_aimSpotlight.focusExp = focusExp;
        g_aimSpotlight.volumetricScale = volScale;
    }
    g_aimSpotlight.frameLastUsed = g_frameCounter;
    if (g_aimSpotlight.handle)
        DrawLightInstanceTracked(g_aimSpotlight.handle, kAimSpotlightHash);
}

void SubmitTrafficSphere(bool& passHasSphereDraw, uint64_t hash, float px, float py, float pz,
    float cr, float cg, float cb, float radius, float volumetricScale)
{
    if (!g_remixInitialized) return;
    EmitLight(hash, px, py, pz, cr, cg, cb, radius, volumetricScale, true, &passHasSphereDraw);
}

void SubmitCityDiskLight(uint64_t hash, float px, float py, float pz,
    float cr, float cg, float cb, const DiskPreset& preset, float volumetricScale)
{
    if (!g_remixInitialized) return;
    EmitDiskLight(hash, px, py, pz, cr, cg, cb, preset, volumetricScale);
}

const DiskPreset* FindDiskPresetPublic(uint8_t r, uint8_t g, uint8_t b) {
    return FindDiskPreset(r, g, b);
}

void SubmitCityRectLight(uint64_t hash, float px, float py, float pz,
    float cr, float cg, float cb, const RectPreset& preset, float volumetricScale)
{
    if (!g_remixInitialized) return;
    EmitRectLight(hash, px, py, pz, cr, cg, cb, preset, volumetricScale);
}

const RectPreset* FindRectPresetPublic(float x, float y, float z) {
    return FindRectPresetNear(x, y, z);
}

#include "ClubSpotlights.inc"

// ============================================================
// Per-Frame Submit
// ============================================================
void SubmitAll() {
    if (!g_remixInitialized || !corebench::enabled(corebench::NativeLights)) {
        club_spotlights::LeaveArea();
        DestroyAimSpotlight();
        // Collection hooks and CityLights still run without the API. Discard
        // this frame's samples after CityLights consumes them so its scans
        // cannot grow with the length of the session.
        g_collectedLights.clear();
        g_collectedCoronas.clear();
        g_collected2DFX.clear();
        return;
    }

    g_frameCounter++;
    club_spotlights::BeginFrame(CGame::currArea);
    LightCullingDiagnostics();
    // Explicit DrawLightInstance delivers the runtime's begin-scene callback. Keep
    // the first successful sphere draw in every SubmitAll invocation on that path.
    bool passHasSphereDraw = false;

    // 1. AddLight (pointlights)
    // Corona wins: skip this pointlight when a valid (non-zero-radius) native
    // corona occupies the same map position. oricoord= relocated lights also
    // suppress the pointlight at their original position.
    for (size_t i = 0; i < g_collectedLights.size(); i++) {
        auto& cl = g_collectedLights[i];
        LightSourceScope sourceScope("1_NATIVE", "pointlight", uint64_t(i));
        if (CityLights_SuppressesPointLight((int)i)) continue;
        if (NearValidNativeCorona(cl.x, cl.y, cl.z)) continue;
        float sr = cl.range * kAddLightRadiusScale;
        if (sr < 0.05f) sr = 0.05f;

        float radR = cl.r * cl.intensity * kAddLightRadianceScale;
        float radG = cl.g * cl.intensity * kAddLightRadianceScale;
        float radB = cl.b * cl.intensity * kAddLightRadianceScale;

        // ★ RectLight 位置匹配: 不再输出球灯, 由 RectLight 代替
        const RectPreset* rpreset = FindRectPresetNear(cl.x, cl.y, cl.z);
        if (rpreset) {
            // 若附近已有 corona(含占位) 由 corona 路径输出 RectLight, 这里避免重复
            bool coronaNear = false;
            for (auto& cc : g_collectedCoronas) {
                float dx = cc.x - cl.x, dy = cc.y - cl.y, dz = cc.z - cl.z;
                if (dx * dx + dy * dy + dz * dz < 0.04f) { coronaNear = true; break; }
            }
            if (!coronaNear) {
                // 纯 pointlight: 由这里输出 RectLight (按预设输出坐标)
                float er, eg, eb;
                if (rpreset->emitR == 0 && rpreset->emitG == 0 && rpreset->emitB == 0) {
                    er = radR * rpreset->radScale;
                    eg = radG * rpreset->radScale;
                    eb = radB * rpreset->radScale;
                }
                else {
                    er = rpreset->emitR / 255.f * cl.intensity * rpreset->radScale;
                    eg = rpreset->emitG / 255.f * cl.intensity * rpreset->radScale;
                    eb = rpreset->emitB / 255.f * cl.intensity * rpreset->radScale;
                }
                EmitRectLight(HashAddLight((int)i, cl.x, cl.y, cl.z),
                    rpreset->outX, rpreset->outY, rpreset->outZ,
                    er, eg, eb, *rpreset,
                    RemixLights_AreaVolumetricScale(0, CGame::currArea, rpreset->volScale));
            }
            continue;   // 无论是否输出 RectLight, 都不再输出球灯
        }

        EmitLight(HashAddLight((int)i, cl.x, cl.y, cl.z),
            cl.x, cl.y, cl.z, radR, radG, radB, sr,
            RemixLights_AreaVolumetricScale(0, CGame::currArea, g_pointLightVolumetric), false, &passHasSphereDraw);
    }

    // 2. Native Coronas
    RwV3d cam = GetCameraPos();

    // Throttle debug dump to one log per unique corona id per session.
    static std::unordered_set<unsigned int> s_diskHitSeen;

    for (auto& cc : g_collectedCoronas) {
        if (cc.id <= 2) continue;
        LightSourceScope sourceScope("1_NATIVE", "corona", cc.id);
        // oricoord= relocated dat light already replaces this corona.
        if (CityLights_SuppressesCorona(cc.id)) continue;

        float dx = cc.x - cam.x, dy = cc.y - cam.y, dz = cc.z - cam.z;
        if (sqrtf(dx * dx + dy * dy + dz * dz) > kMaxCoronaDist) continue;

        RectDumpCorona(cc.x, cc.y, cc.z, cc.id);

        float af = (float)cc.alpha / 255.f;

        // Reconstruct original byte values (CollectCorona normalises them).
        uint8_t origR = (uint8_t)(cc.r * cc.intensity * 255.f + 0.5f);
        uint8_t origG = (uint8_t)(cc.g * cc.intensity * 255.f + 0.5f);
        uint8_t origB = (uint8_t)(cc.b * cc.intensity * 255.f + 0.5f);

        if (club_spotlights::Submit(cc, {origR, origG, origB}, passHasSphereDraw))
            continue;

        const DiskPreset* preset = FindDiskPreset(origR, origG, origB);
        if (preset) {
            // Sentinel colour matched: emit a DiskLight instead of a sphere.
            // Do NOT also emit a sphere corona at this position.
            float er, eg, eb;
            if (preset->emitR == 0 && preset->emitG == 0 && preset->emitB == 0) {
                // Reuse the corona's own colour.
                er = cc.r * cc.intensity * preset->radScale * af;
                eg = cc.g * cc.intensity * preset->radScale * af;
                eb = cc.b * cc.intensity * preset->radScale * af;
            }
            else {
                // Use the override colour (normalised from 0-255).
                er = preset->emitR / 255.f * cc.intensity * preset->radScale * af;
                eg = preset->emitG / 255.f * cc.intensity * preset->radScale * af;
                eb = preset->emitB / 255.f * cc.intensity * preset->radScale * af;
            }

            if (g_diskDumpHits && s_diskHitSeen.find(cc.id) == s_diskHitSeen.end()) {
                s_diskHitSeen.insert(cc.id);
                char dbg[256];
                int presetIdx = (int)(preset - g_diskPresets.data());
                _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
                    "[RemixLights] DiskHit id=0x%08X rgba=%u,%u,%u,%u pos=%.2f,%.2f,%.2f preset=%d",
                    cc.id, (unsigned)origR, (unsigned)origG, (unsigned)origB,
                    (unsigned)cc.alpha, cc.x, cc.y, cc.z, presetIdx);
                OutputDebugStringA(dbg);
            }

            EmitDiskLight(HashCoronaDisk(cc.id),
                cc.x, cc.y, cc.z, er, eg, eb, *preset,
                RemixLights_AreaVolumetricScale(0, CGame::currArea, preset->volScale));
            continue;
        }

        // Position-matched a RectLight preset: emit a RectLight instead of a
        // sphere, re-output at the preset's configured position.
        const RectPreset* rpreset = FindRectPresetNear(cc.x, cc.y, cc.z);
        if (rpreset) {
            float er, eg, eb;
            if (rpreset->emitR == 0 && rpreset->emitG == 0 && rpreset->emitB == 0) {
                er = cc.r * cc.intensity * rpreset->radScale * af;
                eg = cc.g * cc.intensity * rpreset->radScale * af;
                eb = cc.b * cc.intensity * rpreset->radScale * af;
            }
            else {
                er = rpreset->emitR / 255.f * cc.intensity * rpreset->radScale * af;
                eg = rpreset->emitG / 255.f * cc.intensity * rpreset->radScale * af;
                eb = rpreset->emitB / 255.f * cc.intensity * rpreset->radScale * af;
            }

            if (g_rectDumpHits && s_diskHitSeen.find(cc.id) == s_diskHitSeen.end()) {
                s_diskHitSeen.insert(cc.id);
                int presetIdx = (int)(rpreset - g_rectPresets.data());
                RectDumpMatch(presetIdx, cc.id, cc.x, cc.y, cc.z,
                    rpreset->outX, rpreset->outY, rpreset->outZ);
                char dbg[256];
                _snprintf_s(dbg, sizeof(dbg), _TRUNCATE,
                    "[RemixLights] RectHit id=0x%08X pos=%.2f,%.2f,%.2f preset=%d out=%.2f,%.2f,%.2f",
                    cc.id, cc.x, cc.y, cc.z, presetIdx,
                    rpreset->outX, rpreset->outY, rpreset->outZ);
                OutputDebugStringA(dbg);
            }

            EmitRectLight(HashCoronaDisk(cc.id),
                rpreset->outX, rpreset->outY, rpreset->outZ,
                er, eg, eb, *rpreset,
                RemixLights_AreaVolumetricScale(0, CGame::currArea, rpreset->volScale));
            continue;
        }

        // Zero-radius (placeholder) coronas are skipped only for the sphere
        // path. DiskLights don't use cc.radius (size comes from the preset's
        // xRadius/yRadius), so a sentinel corona with radius 0 still gets its disk.
        if (cc.radius <= 0.01f) continue;

        // Default: sphere corona path.
        float sr = cc.radius * kCoronaRadiusScale;
        if (sr < kCoronaRadiusMin) sr = kCoronaRadiusMin;

        EmitLight(HashCorona(cc.id), cc.x, cc.y, cc.z,
            cc.r * cc.intensity * kCoronaRadianceScale * af,
            cc.g * cc.intensity * kCoronaRadianceScale * af,
            cc.b * cc.intensity * kCoronaRadianceScale * af,
            sr, RemixLights_AreaVolumetricScale(0, CGame::currArea, g_corona2DFXVolumetric), false, &passHasSphereDraw);
    }

    club_spotlights::EndFrame();

    // 2b. First-person aiming spotlight (Ruger / M4 / M60, night/rain/fog only)
    SubmitFirstPersonAimSpotlight();

    // 3. 2DFX coronas
    // Suppressed when CityLights takes over the dat lamps (it emits the same
    // lights directly from the .dat, without sprite-capture artifacts).
    int n2dfx = 0;
    if (g_enable2DFX && !CityLights_Active()) {
        for (auto& c : g_collected2DFX) {
            LightSourceScope sourceScope("3_PROJECT2DFX", "legacy_sprite_capture", c.identifier);
            float dx = c.x - cam.x, dy = c.y - cam.y, dz = c.z - cam.z;
            float distSq = dx * dx + dy * dy + dz * dz;
            if (distSq > k2dfxMaxDist * k2dfxMaxDist) continue;
            if (NearAL(c.x, c.y, c.z)) continue;
            if (NearNativeCorona(c.x, c.y, c.z)) continue;

            float maxC = (float)c.red;
            if ((float)c.green > maxC) maxC = (float)c.green;
            if ((float)c.blue > maxC) maxC = (float)c.blue;
            if (maxC < 1.f) maxC = 1.f;

            float normR = c.red / maxC, normG = c.green / maxC, normB = c.blue / maxC;
            float intensityF = (float)c.intensity / 255.f;
            float radR = normR * (maxC / 255.f) * k2dfxRadianceScale * intensityF;
            float radG = normG * (maxC / 255.f) * k2dfxRadianceScale * intensityF;
            float radB = normB * (maxC / 255.f) * k2dfxRadianceScale * intensityF;
            float sphereRadius = (c.customSize > 0.001f)
                ? (c.customSize * k2dfxAdditionalRadiusMultiplier)
                : k2dfxFixedRadius;

            // ★ RectLight 位置匹配: 不再输出球灯, 由 RectLight 代替
            const RectPreset* rpreset = FindRectPresetNear(c.x, c.y, c.z);
            if (rpreset) {
                float er, eg, eb;
                if (rpreset->emitR == 0 && rpreset->emitG == 0 && rpreset->emitB == 0) {
                    er = normR * (maxC / 255.f) * rpreset->radScale * intensityF;
                    eg = normG * (maxC / 255.f) * rpreset->radScale * intensityF;
                    eb = normB * (maxC / 255.f) * rpreset->radScale * intensityF;
                }
                else {
                    er = rpreset->emitR / 255.f * intensityF * rpreset->radScale;
                    eg = rpreset->emitG / 255.f * intensityF * rpreset->radScale;
                    eb = rpreset->emitB / 255.f * intensityF * rpreset->radScale;
                }
                EmitRectLight(Hash2DFX(c.identifier),
                    rpreset->outX, rpreset->outY, rpreset->outZ,
                    er, eg, eb, *rpreset, rpreset->volScale);
                n2dfx++;
                continue;
            }

            EmitLight(Hash2DFX(c.identifier), c.x, c.y, c.z,
                radR, radG, radB, sphereRadius,
                RemixLights_AreaVolumetricScale(0, CGame::currArea, g_corona2DFXVolumetric), false, &passHasSphereDraw);
            n2dfx++;
        }
    }

    // Debug log
    static int fc = 0;
    if (++fc >= 300) {
        fc = 0; char b[256];
        sprintf(b, "[RemixLights] frame=%d AL=%d Cor=%d 2DFX=%d Cache=%d City=%d",
            g_frameCounter,
            (int)g_collectedLights.size(), (int)g_collectedCoronas.size(),
            n2dfx, (int)g_lightCache.size(), CityLights_Count());
        OutputDebugStringA(b);
    }

    // ============================================================
    // GC policy for Remix Plus variant:
    // Stage 1: unused > 5 frames -> dim to near-zero radiance, keep handle.
    // Stage 2: unused > LightKeepFrames (INI [Lights], floor 60) -> destroy
    //          light and erase cache.
    // The eviction window directly bounds how long a dimmed (black) light
    // stays in the runtime's persistent-active light list. The persistent
    // auto-instancing in Remix Plus re-activates every created light each
    // frame until DestroyLight, so a 60s window made the active list grow
    // with every lamp passed while roaming outdoors (progressive FPS drop).
    // Destroying an already-dimmed light is visually free; the window only
    // trades DestroyLight/CreateLight IPC churn for active-light count.
    // ============================================================
    static const int DIM_AFTER_FRAMES = 5;
    extern int kLightKeepFrames;  // INI [Lights] LightKeepFrames (was loaded but unused)
    const int evictAfterFrames = kLightKeepFrames > DIM_AFTER_FRAMES + 10
        ? kLightKeepFrames : (DIM_AFTER_FRAMES + 10);

    // Collection hooks can miss a render-list entry for a short interval even
    // while the world and camera are stationary.  Re-submit the last accepted
    // handle during the same temporal grace used by frustum hysteresis.  This
    // prevents a one-frame source gap from becoming a DestroyLight/CreateLight
    // cycle and keeps the runtime light count stable at the edge of visibility.
    const int instanceGraceFrames = (kCullExitGraceMs > 0)
        ? (kCullExitGraceMs * 60 + 999) / 1000 : 0;
    if (instanceGraceFrames > 0) {
        for (auto& entry : g_lightCache) {
            CachedLight& c = entry.second;
            if (!c.handle || c.frameLastUsed >= g_frameCounter) continue;
            if (g_frameCounter - c.frameLastUsed <= instanceGraceFrames)
                DrawLightInstanceTracked(c.handle,entry.first);
        }
        for (auto& entry : g_searchlightCache) {
            SearchlightLight& s = entry.second;
            if (!s.handle || s.frameLastUsed >= g_frameCounter) continue;
            if (g_frameCounter - s.frameLastUsed <= instanceGraceFrames)
                DrawLightInstanceTracked(s.handle,entry.first);
        }
        for (auto& entry : g_spotSphereCache) {
            SpotSphereLight& s = entry.second;
            if (!s.handle || s.frameLastUsed >= g_frameCounter) continue;
            if (g_frameCounter - s.frameLastUsed <= instanceGraceFrames)
                DrawLightInstanceTracked(s.handle, entry.first);
        }
    }

    LightTraceEndFrame();
    auto it = g_lightCache.begin();
    while (it != g_lightCache.end()) {
        // A rejected light was still observed in the source list this frame.
        // Use the newest visible/observed timestamp for GC so culling alone
        // never dims or destroys a live light handle.
        int lastActivity = it->second.frameLastUsed;
        auto observed = g_cullLastObservedFrame.find(it->first);
        if (observed != g_cullLastObservedFrame.end() && observed->second > lastActivity)
            lastActivity = observed->second;
        int unusedFrames = g_frameCounter - lastActivity;

        // A source can be observed every frame while remaining outside the
        // camera frustum.  Keeping its handle forever makes the runtime's
        // light-definition/HUD count look as if culling did nothing.  Once it
        // has stayed outside for a short hysteresis window, release it; the
        // normal source pass recreates it when the camera comes back.
        if (g_lightCullingEnabled) {
            auto visible = g_cullLastVisibleFrame.find(it->first);
            const int cullRetainFrames = 8; // ~133ms at 60 Hz
            if (visible != g_cullLastVisibleFrame.end() &&
                g_frameCounter - visible->second > cullRetainFrames) {
                if (it->second.handle) {
                    LightTraceDestroy(it->first,lastActivity>=g_frameCounter-1 ? "culled" : "source-absent");
                    SourceLogLifecycle("CACHE_DESTROY", it->first);
                    g_remixInterface.DestroyLight(it->second.handle);
                }
                g_cullLastVisibleFrame.erase(it->first);
                g_cullLastObservedFrame.erase(it->first);
                g_cullNearLatched.erase(it->first);
                it = g_lightCache.erase(it);
                continue;
            }
        }

        if (unusedFrames > evictAfterFrames) {
            if (it->second.handle) {
                LightTraceDestroy(it->first,"unused-expired");
                SourceLogLifecycle("CACHE_DESTROY", it->first);
                g_remixInterface.DestroyLight(it->second.handle);
            }
            g_cullLastVisibleFrame.erase(it->first);
            g_cullLastObservedFrame.erase(it->first);
            g_cullNearLatched.erase(it->first);
            it = g_lightCache.erase(it);
        }
        else if (unusedFrames > DIM_AFTER_FRAMES && !g_lightCullingEnabled) {
            DimLight(it->second, it->first);
            ++it;
        }
        else {
            ++it;
        }
    }

    // Heli searchlight cache: same eviction window (heli left the world /
    // searchlight turned off -> destroy the beam light).
    auto sit = g_searchlightCache.begin();
    while (sit != g_searchlightCache.end()) {
        if (g_frameCounter - sit->second.frameLastUsed > evictAfterFrames) {
            if (sit->second.handle) {
                const uint64_t logHash = sit->second.apiHash ? sit->second.apiHash : sit->first;
                LightTraceDestroy(logHash,"searchlight-expired");
                SourceLogLifecycle("CACHE_DESTROY", logHash);
                g_remixInterface.DestroyLight(sit->second.handle);
            }
            g_cullLastVisibleFrame.erase(sit->first);
            g_cullLastObservedFrame.erase(sit->first);
            g_cullNearLatched.erase(sit->first);
            sit = g_searchlightCache.erase(sit);
        }
        else {
            ++sit;
        }
    }

    // Shaped @spot sphere cache: evict cleanly when culled or after leaving area.
    auto spit = g_spotSphereCache.begin();
    while (spit != g_spotSphereCache.end()) {
        int lastActivity = spit->second.frameLastUsed;
        auto observed = g_cullLastObservedFrame.find(spit->first);
        if (observed != g_cullLastObservedFrame.end() && observed->second > lastActivity)
            lastActivity = observed->second;
        int unusedFrames = g_frameCounter - lastActivity;
        bool evict = unusedFrames > evictAfterFrames ||
            (!g_lightCullingEnabled && unusedFrames > DIM_AFTER_FRAMES);
        if (!evict && g_lightCullingEnabled) {
            auto visible = g_cullLastVisibleFrame.find(spit->first);
            const int cullRetainFrames = 8;
            if (visible != g_cullLastVisibleFrame.end() &&
                g_frameCounter - visible->second > cullRetainFrames) {
                evict = true;
            }
        }
        if (evict) {
            if (spit->second.handle) {
                LightTraceDestroy(spit->first, "spot-expired");
                SourceLogLifecycle("CACHE_DESTROY", spit->first);
                g_remixInterface.DestroyLight(spit->second.handle);
            }
            g_cullLastVisibleFrame.erase(spit->first);
            g_cullLastObservedFrame.erase(spit->first);
            g_cullNearLatched.erase(spit->first);
            spit = g_spotSphereCache.erase(spit);
        }
        else {
            ++spit;
        }
    }

    g_collectedLights.clear();
    g_collectedCoronas.clear();
    g_collected2DFX.clear();

    // AutoInstancePersistentLights is useful for uncullable integrations, but
    // it also re-adds every cached handle after our own frustum pass.  With
    // culling enabled that defeats the pass and leaves the runtime's internal
    // light list oscillating as its second frustum pass catches up.  The source
    // collectors above submit every currently observed visible light, so let
    // the runtime expire only the handles we intentionally did not instance.
    if (g_remixInterface.AutoInstancePersistentLights && !g_lightCullingEnabled) {
        g_remixInterface.AutoInstancePersistentLights();
    }
    SourceLogFlush();
}
