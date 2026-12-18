#pragma once
#include "CoreIni.h"
#include "particle_effect_settings.h"
#include "enums/eWeaponType.h"
#include "CTimer.h"
#include "CWorld.h"
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

// GTA V-inspired high-speed emissive bullet tracers rendered through the
// Remix API. Replaces vanilla VC's static full-length expanding smoke quads
// while preserving vanilla CBulletTraces::AddTrace whiz-by audio and camera
// mode filtering.
namespace bullettracers {

enum TracerClass : unsigned {
    kClassLight = 0,    // Pistols, SMGs, default
    kClassShotgun = 1,  // Shotguns (short punchy fiery streaks)
    kClassHeavy = 2,    // Python, M4, Ruger, M60, Minigun, Helicannon
    kClassHot = 3,      // Hot red-orange military belt round (every Nth LMG/Minigun shot)
    kClassSniper = 4,   // Sniper / LaserScope (supersonic white-gold)
    kClassCount = 5
};

constexpr unsigned kClipBuckets = 8; // Quantized impact-clip UV buckets (vTop = b / 8)
constexpr unsigned kMaxTracers = 128;

struct Config {
    bool enabled = true;
    float speedScale = 1.0f;
    float lengthScale = 1.0f;
    float widthScale = 1.0f;
    float emissiveScale = 1.0f;
    float opacityScale = 1.0f;
    float maxDistance = 120.0f;
    float camRejectDist = 1.6f;
    unsigned rapidSpacing = 1; // 1 = every bullet, 2 = every 2nd rapid-fire bullet
};

struct ActiveTracer {
    CVector start{};
    CVector dir{};
    float totalLen{};
    float headDist{};
    float speed{};
    float streakLen{};
    float halfWidth{};
    float ageSec{};
    uint8_t cls{};
    bool active{};
    bool fresh{};
};

inline Config cfg{};
inline bool installed = false;
inline bool assetsReady = false;
inline bool assetsFailed = false;
inline uint32_t lastFrame = ~0u;
inline uint32_t lastTimeMs = 0;
inline unsigned nextSlot = 0;
inline uint32_t rapidShotCounter = 0;
inline uint32_t heavyShotCounter = 0;
inline uint32_t observedCount = 0;
inline uint32_t renderedCount = 0;
inline std::array<ActiveTracer, kMaxTracers> pool{};
inline std::array<remixapi_MaterialHandle, kClassCount> materials{};
inline std::array<std::array<remixapi_MeshHandle, kClipBuckets>, kClassCount> meshes{};

inline thread_local int tl_weaponType = -1;
inline thread_local CEntity* tl_shooter = nullptr;
inline thread_local bool tl_inAddTrace4 = false;

inline void (__cdecl* originalAddTrace4)(CVector*, CVector*, int, CEntity*) = nullptr;
inline void (__cdecl* originalAddTrace5)(CVector*, CVector*, float, uint32_t, uint8_t) = nullptr;
inline void (__cdecl* originalRender)() = nullptr;

inline float Dot3(const CVector& a, const CVector& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline CVector Cross3(const CVector& a, const CVector& b) {
    return CVector(
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x);
}

inline void LoadConfig() {
    static bool loaded = false;
    if (loaded) return;
    loaded = true;
    const auto anchorIni = engineparticles::Path(L"VCRTXRemix\\ParticleAnchors.ini");
    const bool anchorEnabled = coreini::readIntW(L"EngineParticles", L"BulletTracers", 1, anchorIni.c_str()) != 0;
    const auto& ini = particlecfg::settings();
    cfg.enabled = anchorEnabled && ini.boolean("BulletTracers", "Enabled", true);
    cfg.speedScale = ini.value("BulletTracers", "SpeedScale", 1.0f, 0.2f, 4.0f);
    cfg.lengthScale = ini.value("BulletTracers", "LengthScale", 1.0f, 0.2f, 4.0f);
    cfg.widthScale = ini.value("BulletTracers", "WidthScale", 1.0f, 0.25f, 4.0f);
    cfg.emissiveScale = ini.value("BulletTracers", "EmissiveScale", 1.0f, 0.1f, 10.0f);
    cfg.opacityScale = ini.value("BulletTracers", "OpacityScale", 1.0f, 0.05f, 1.0f);
    cfg.maxDistance = ini.value("BulletTracers", "Distance", 120.0f, 20.0f, 300.0f);
    cfg.camRejectDist = ini.value("BulletTracers", "CameraRejectDistance", 1.6f, 0.0f, 10.0f);
    cfg.rapidSpacing = ini.integer("BulletTracers", "RapidSpacing", 1u, 1u, 6u);
}

inline bool BuildAssets() {
    if (assetsReady) return true;
    if (!cfg.enabled || assetsFailed || !vehremix::IsReady()) return false;
    static const auto baseTexPath = engineparticles::Path(L"VCRTXRemix\\Textures\\vc_bullet_tracer.dds");
    if (baseTexPath.empty() || GetFileAttributesW(baseTexPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        assetsFailed = true;
        engineparticles::Log("BulletTracers: missing VCRTXRemix\\Textures\\vc_bullet_tracer.dds; native traces retained.");
        return false;
    }
    auto pickTex = [](const wchar_t* rel) -> std::wstring {
        auto p = engineparticles::Path(rel);
        if (!p.empty() && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return p;
        return baseTexPath;
    };
    static const auto hotTexPath = pickTex(L"VCRTXRemix\\Textures\\vc_bullet_tracer_hot.dds");
    static const auto sniperTexPath = pickTex(L"VCRTXRemix\\Textures\\vc_bullet_tracer_sniper.dds");

    // Per-class GTA V warm amber / fiery military red-orange / supersonic gold palettes.
    // Note: RTX Remix AperturePBR uses RGB baked in emissiveTexture directly, so each
    // class selects a color-graded DXT5 texture while emissiveColorConstant acts as fallback.
    struct Palette { remixapi_Float3D color; float emissive; const std::wstring* tex; };
    const Palette palettes[kClassCount] = {
        {{1.00f, 0.52f, 0.08f}, 11.0f, &baseTexPath},   // Light (pistol/SMG: warm gold-amber)
        {{1.00f, 0.32f, 0.04f}, 13.0f, &hotTexPath},    // Shotgun (fiery orange-red pellets)
        {{1.00f, 0.46f, 0.06f}, 13.0f, &baseTexPath},   // Heavy (rifle/LMG/minigun amber)
        {{1.00f, 0.20f, 0.02f}, 15.0f, &hotTexPath},    // Hot military tracer belt accent (red-orange)
        {{1.00f, 0.74f, 0.22f}, 15.0f, &sniperTexPath}, // Sniper (crisp hot champagne-gold)
    };

    const auto& ini = particlecfg::settings();
    remixapi_Float3D tintOverride{1.0f, 1.0f, 1.0f};
    std::vector<float> customColor;
    const bool hasCustomColor = ini.list("BulletTracers", "EmissiveColor", 3, customColor, 0.0f, 1.0f);
    if (hasCustomColor) tintOverride = {customColor[0], customColor[1], customColor[2]};

    for (unsigned c = 0; c < kClassCount; ++c) {
        if (!materials[c]) {
            const wchar_t* classTex = palettes[c].tex->c_str();
            remixapi_MaterialInfoOpaqueEXT opaque{};
            opaque.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
            opaque.albedoConstant = {1.0f, 1.0f, 1.0f};
            opaque.opacityConstant = cfg.opacityScale;
            opaque.roughnessConstant = 1.0f;
            opaque.useDrawCallAlphaState = false;
            opaque.blendType_hasvalue = true;
            opaque.blendType_value = 1; // AlphaEmissive (matches LiveFire/explosions)
            opaque.alphaTestType = 7;   // AlphaTestType::kAlways

            remixapi_MaterialInfo mat{};
            mat.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;
            mat.pNext = &opaque;
            mat.hash = 0x564342544D000000ULL + c;
            mat.albedoTexture = classTex;
            mat.emissiveTexture = classTex;
            mat.emissiveColorConstant = hasCustomColor ? tintOverride : palettes[c].color;
            mat.emissiveIntensity = palettes[c].emissive * cfg.emissiveScale;
            mat.spriteSheetCol = 1;
            mat.spriteSheetRow = 1;
            mat.spriteSheetFps = 0;

            materials[c] = vehremix::CreateMaterial(&mat);
            if (!materials[c]) return false;
        }

        for (unsigned b = 0; b < kClipBuckets; ++b) {
            if (meshes[c][b]) continue;
            // vTop slides from 0.0 (unclipped hot tip) toward 0.875 as the bullet
            // buries into the impact point, mimicking GTA V's FarClipDist UV clip.
            const float vTop = float(b) / float(kClipBuckets);
            remixapi_HardcodedVertex verts[4]{};
            // Local X in [-1, 1] maps to right * halfWidth.
            // Local Y in [-0.5, 0.5] maps to dir * visLen (+0.5 = leading tip, -0.5 = tail).
            verts[0].position[0] = -1.0f; verts[0].position[1] = -0.5f; verts[0].texcoord[0] = 0.0f; verts[0].texcoord[1] = 1.0f;
            verts[1].position[0] =  1.0f; verts[1].position[1] = -0.5f; verts[1].texcoord[0] = 1.0f; verts[1].texcoord[1] = 1.0f;
            verts[2].position[0] = -1.0f; verts[2].position[1] =  0.5f; verts[2].texcoord[0] = 0.0f; verts[2].texcoord[1] = vTop;
            verts[3].position[0] =  1.0f; verts[3].position[1] =  0.5f; verts[3].texcoord[0] = 1.0f; verts[3].texcoord[1] = vTop;
            for (auto& v : verts) {
                v.normal[2] = 1.0f;
                v.color = 0xffffffff;
            }
            static const uint32_t indices[6] = {0, 1, 2, 2, 1, 3};
            remixapi_MeshInfoSurfaceTriangles surf{};
            surf.vertices_values = verts;
            surf.vertices_count = 4;
            surf.indices_values = indices;
            surf.indices_count = 6;
            surf.material = materials[c];

            remixapi_MeshInfo mesh{};
            mesh.sType = REMIXAPI_STRUCT_TYPE_MESH_INFO;
            mesh.hash = 0x5643425447000000ULL + uint64_t(c) * 16ULL + b;
            mesh.surfaces_values = &surf;
            mesh.surfaces_count = 1;
            meshes[c][b] = vehremix::CreateMesh(&mesh);
            if (!meshes[c][b]) return false;
        }
    }

    assetsReady = true;
    engineparticles::Log("BulletTracers: GTA V emissive flying tracer assets ready (5 weapon classes x 8 UV clip buckets).");
    return true;
}

inline bool ShouldSuppressNative() {
    return installed && cfg.enabled && engineparticles::enabled && BuildAssets();
}

inline float SegmentDistSqToPoint(const CVector& a, const CVector& dir, float len, const CVector& p) {
    const CVector ap = p - a;
    const float t = (std::max)(0.0f, (std::min)(len, Dot3(ap, dir)));
    const CVector closest = a + dir * t;
    const CVector d = p - closest;
    return Dot3(d, d);
}

inline void Observe(const CVector* startPtr, const CVector* endPtr, int weaponType, CEntity* shooter) {
    if (!installed || !cfg.enabled || !engineparticles::enabled || !startPtr || !endPtr) return;
    if (CTimer::m_UserPause || CTimer::m_CodePause) return;

    const CVector rawStart = *startPtr;
    const CVector rawEnd = *endPtr;
    if (!std::isfinite(rawStart.x) || !std::isfinite(rawStart.y) || !std::isfinite(rawStart.z) ||
        !std::isfinite(rawEnd.x) || !std::isfinite(rawEnd.y) || !std::isfinite(rawEnd.z)) return;

    const CVector delta = rawEnd - rawStart;
    const float rawLen = delta.Magnitude();
    if (!std::isfinite(rawLen) || rawLen < 0.35f) return;
    const CVector dir = delta * (1.0f / rawLen);

    // Push start slightly past the muzzle so the tail never clips back into the gun/hand.
    const float muzzlePad = (std::min)(0.22f, rawLen * 0.18f);
    const CVector start = rawStart + dir * muzzlePad;
    const float totalLen = rawLen - muzzlePad;
    if (totalLen < 0.25f) return;

    const bool isPlayerShot = shooter && (shooter == static_cast<CEntity*>(FindPlayerPed()) ||
        (FindPlayerVehicle() && shooter == static_cast<CEntity*>(FindPlayerVehicle())));

    // GTA V camera-plane & distance filtering (VfxWeapon.cpp:1942-1988).
    if (Scene.m_pCamera) {
        if (auto* frame = RwCameraGetFrame(Scene.m_pCamera)) {
            const auto& view = *RwFrameGetLTM(frame);
            const CVector camPos(view.pos.x, view.pos.y, view.pos.z);
            const CVector camFwd(view.at.x, view.at.y, view.at.z);
            const float startFwd = Dot3(start - camPos, camFwd);
            const float endFwd = Dot3(rawEnd - camPos, camFwd);
            if (startFwd < 0.0f && endFwd < 0.0f) return;

            const float distSq = SegmentDistSqToPoint(start, dir, totalLen, camPos);
            if (!isPlayerShot && distSq > cfg.maxDistance * cfg.maxDistance) return;

            // Reject bullets straddling the camera plane at point-blank range (no lens flash).
            if ((startFwd < 0.0f) != (endFwd < 0.0f) && distSq < cfg.camRejectDist * cfg.camRejectDist) {
                return;
            }
        }
    }

    // Weapon-specific GTA V ballistic tracer profile.
    // vc_bullet_tracer.dds has a crisp hot core occupying ~15% of quad width
    // with a soft radial bloom halo across ~35%, so halfWidth sets the full
    // billboard half-extent while the glowing core stays thin and razor-sharp.
    uint8_t cls = kClassLight;
    float speed = 165.0f;
    float streakLen = 4.2f;
    float halfWidth = 0.056f;
    bool isRapid = false;

    switch (weaponType) {
    case WEAPONTYPE_SHOTGUN:
    case WEAPONTYPE_SPAS12_SHOTGUN:
    case WEAPONTYPE_STUBBY_SHOTGUN:
        cls = kClassShotgun;
        speed = 150.0f;
        streakLen = 2.6f;
        halfWidth = 0.048f;
        break;
    case WEAPONTYPE_PYTHON:
        cls = kClassHeavy;
        speed = 195.0f;
        streakLen = 5.2f;
        halfWidth = 0.072f;
        break;
    case WEAPONTYPE_TEC9:
    case WEAPONTYPE_UZI:
    case WEAPONTYPE_SILENCED_INGRAM:
    case WEAPONTYPE_MP5:
    case WEAPONTYPE_UZI_DRIVEBY:
        cls = kClassLight;
        speed = 175.0f;
        streakLen = 4.0f;
        halfWidth = 0.054f;
        isRapid = true;
        break;
    case WEAPONTYPE_M4:
    case WEAPONTYPE_RUGER:
        cls = kClassHeavy;
        speed = 210.0f;
        streakLen = 6.5f;
        halfWidth = 0.072f;
        isRapid = true;
        break;
    case WEAPONTYPE_M60:
    case WEAPONTYPE_MINIGUN:
    case WEAPONTYPE_HELICANNON:
        cls = (++heavyShotCounter % 3u == 0u) ? kClassHot : kClassHeavy;
        speed = weaponType == WEAPONTYPE_M60 ? 215.0f : 235.0f;
        streakLen = weaponType == WEAPONTYPE_M60 ? 7.2f : 8.2f;
        halfWidth = weaponType == WEAPONTYPE_M60 ? 0.080f : 0.095f;
        isRapid = true;
        break;
    case WEAPONTYPE_SNIPERRIFLE:
    case WEAPONTYPE_LASERSCOPE:
        cls = kClassSniper;
        speed = 320.0f;
        streakLen = 10.0f;
        halfWidth = 0.068f;
        break;
    default:
        break;
    }

    if (isRapid && cfg.rapidSpacing > 1u && (++rapidShotCounter % cfg.rapidSpacing) != 0u) {
        return;
    }

    speed *= cfg.speedScale;
    streakLen *= cfg.lengthScale;
    halfWidth *= cfg.widthScale;

    // Slight initial launch advance so the glowing head emerges cleanly on frame 0.
    const float initHead = (std::min)(totalLen, (std::max)(0.45f, (std::min)(totalLen * 0.40f, streakLen * 0.35f)));

    ActiveTracer& slot = pool[nextSlot++ % kMaxTracers];
    slot.start = start;
    slot.dir = dir;
    slot.totalLen = totalLen;
    slot.headDist = initHead;
    slot.speed = speed;
    slot.streakLen = streakLen;
    slot.halfWidth = halfWidth;
    slot.ageSec = 0.0f;
    slot.cls = cls;
    slot.active = true;
    slot.fresh = true;
    ++observedCount;
}

inline void __cdecl HookedAddTrace4(CVector* start, CVector* end, int weaponType, CEntity* shooter) {
    const int prevWeapon = tl_weaponType;
    CEntity* prevShooter = tl_shooter;
    const bool prevIn4 = tl_inAddTrace4;
    tl_weaponType = weaponType;
    tl_shooter = shooter;
    tl_inAddTrace4 = true;
    __try {
        originalAddTrace4(start, end, weaponType, shooter);
    } __finally {
        tl_weaponType = prevWeapon;
        tl_shooter = prevShooter;
        tl_inAddTrace4 = prevIn4;
    }
}

inline void __cdecl HookedAddTrace5(CVector* start, CVector* end, float radius, uint32_t lifeTime, uint8_t alpha) {
    // Runs only when AddTrace4 passed VC's whiz-by audio & stationary 1st-person checks (or on direct calls).
    Observe(start, end, tl_inAddTrace4 ? tl_weaponType : -1, tl_inAddTrace4 ? tl_shooter : nullptr);
    // Suppress both vanilla CBulletTraces slots and VCLodLights' ReplaceSmokeTrailWithBulletTrail hook.
    if (ShouldSuppressNative()) return;
    originalAddTrace5(start, end, radius, lifeTime, alpha);
}

inline void __cdecl HookedRender() {
    if (ShouldSuppressNative()) return;
    originalRender();
}

inline void Render() {
    if (!installed || !cfg.enabled || !engineparticles::enabled) return;
    if (CTimer::m_UserPause || CTimer::m_CodePause) return;
    if (!Scene.m_pCamera || !BuildAssets()) return;

    const uint32_t nowMs = uint32_t(CTimer::m_snTimeInMilliseconds);
    if (nowMs < lastTimeMs) {
        for (auto& t : pool) t.active = false;
    }
    lastTimeMs = nowMs;

    const uint32_t frame = CTimer::m_FrameCounter;
    const bool advance = (lastFrame != frame);
    lastFrame = frame;

    // Smooth sub-frame timestep from VC's time step (1.0 == 1/50s).
    float dt = CTimer::ms_fTimeStep / 50.0f;
    if (!std::isfinite(dt) || dt <= 0.0f) dt = 0.0166f;
    dt = (std::max)(0.001f, (std::min)(0.05f, dt));

    auto* camFrame = RwCameraGetFrame(Scene.m_pCamera);
    if (!camFrame) return;
    const auto& camLtm = *RwFrameGetLTM(camFrame);
    const CVector camPos(camLtm.pos.x, camLtm.pos.y, camLtm.pos.z);

    for (auto& t : pool) {
        if (!t.active) continue;
        if (advance) {
            if (t.fresh) {
                t.fresh = false;
            } else {
                t.ageSec += dt;
                t.headDist += t.speed * dt;
            }
        }

        const float rawTail = t.headDist - t.streakLen;
        if (rawTail >= t.totalLen || t.ageSec > 1.25f) {
            t.active = false;
            continue;
        }

        // GTA V OverrideFarClipDist equivalent: pin head at totalLen and slide tail in.
        const float visHead = (std::min)(t.headDist, t.totalLen);
        const float visTail = (std::max)(rawTail, 0.0f);
        const float visLen = visHead - visTail;
        if (visLen < 0.04f) continue;

        const CVector midPos = t.start + t.dir * ((visHead + visTail) * 0.5f);
        const CVector toCam = camPos - midPos;
        const float distToCam = toCam.Magnitude();
        if (!std::isfinite(distToCam) || distToCam < 0.15f) continue;
        const CVector viewDir = toCam * (1.0f / distToCam);

        // Camera-facing axis-aligned billboard along t.dir.
        // Do NOT cull or shrink near-axis player shots: third-person / ClassicAxis
        // aiming fires within 1-4 deg of the camera ray (absDot ~ 0.998-0.9998).
        CVector right = Cross3(t.dir, viewDir);
        float rightLen = right.Magnitude();
        if (!std::isfinite(rightLen) || rightLen < 1e-4f) {
            // Exact camera-collinear fallback: project camera right orthogonal to t.dir.
            const CVector camRight(camLtm.right.x, camLtm.right.y, camLtm.right.z);
            right = camRight - t.dir * Dot3(camRight, t.dir);
            rightLen = right.Magnitude();
            if (!std::isfinite(rightLen) || rightLen < 1e-4f) {
                const CVector camUp(camLtm.up.x, camLtm.up.y, camLtm.up.z);
                right = camUp - t.dir * Dot3(camUp, t.dir);
                rightLen = right.Magnitude();
                if (!std::isfinite(rightLen) || rightLen < 1e-4f) continue;
            }
        }
        right = right * (1.0f / rightLen);
        const CVector faceNormal = Cross3(right, t.dir);

        // Gentle distance floor keeps far tracers legible under DLSS/RR at 1440p/4K without bloating nearby.
        const float effectiveHalfWidth = (std::min)(t.halfWidth * 3.5f,
            (std::max)(t.halfWidth, distToCam * 0.0028f));

        // Pick UV clip bucket based on how far the head has buried past the impact surface.
        unsigned bucket = 0;
        if (t.headDist > t.totalLen && t.streakLen > 0.01f) {
            const float overFrac = (t.headDist - t.totalLen) / t.streakLen;
            bucket = (std::min)(kClipBuckets - 1u, unsigned((std::max)(0.0f, overFrac) * float(kClipBuckets)));
        }

        const unsigned cls = t.cls < kClassCount ? t.cls : 0u;
        remixapi_InstanceInfo inst{};
        inst.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
        inst.mesh = meshes[cls][bucket];
        inst.doubleSided = true;
        inst.categoryFlags = REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_MOTION_BLUR |
            REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_ANTI_CULLING |
            REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_OPACITY_MICROMAP;

        const CVector col0 = right * effectiveHalfWidth;
        const CVector col1 = t.dir * visLen;
        inst.transform.matrix[0][0] = col0.x; inst.transform.matrix[0][1] = col1.x; inst.transform.matrix[0][2] = faceNormal.x; inst.transform.matrix[0][3] = midPos.x;
        inst.transform.matrix[1][0] = col0.y; inst.transform.matrix[1][1] = col1.y; inst.transform.matrix[1][2] = faceNormal.y; inst.transform.matrix[1][3] = midPos.y;
        inst.transform.matrix[2][0] = col0.z; inst.transform.matrix[2][1] = col1.z; inst.transform.matrix[2][2] = faceNormal.z; inst.transform.matrix[2][3] = midPos.z;

        if (!vehremix::DrawInstance(&inst)) {
            return;
        }
        ++renderedCount;
    }
}

inline void Install(HMODULE mh) {
    static bool attempted = false;
    if (attempted) return;
    attempted = true;
    LoadConfig();
    if (!cfg.enabled || !mh) return;

    // Retail VC 1.0 signatures verified against gta-vc.exe.
    // Accept either the unmodified retail prologue OR an existing 5-byte relative JMP (0xE9)
    // installed by another ASI (e.g. VCLodLights' ReplaceSmokeTrailWithBulletTrail @ 0x573910)
    // as long as the untouched retail interior bytes right after the 5-byte hook site match.
    const unsigned char add4Head[]   = {0x53,0x56,0x55,0x83,0xec,0x18};
    const unsigned char add4Body[]   = {0x8b,0x6c,0x24,0x28,0x8b,0x74,0x24,0x34,0x8b,0x5c,0x24,0x2c};
    const unsigned char add5Head[]   = {0x53,0x56,0x55,0x31,0xed};
    const unsigned char add5Body[]   = {0xd9,0xee,0xd9,0xee,0xd9,0xee,0xd9,0xee,0xd9,0xee};
    const unsigned char renderHead[] = {0x53,0x56,0x57,0x55,0x81,0xec,0x18,0x01,0x00,0x00};
    const unsigned char renderBody[] = {0x31,0xed,0xc7,0x44,0x24,0x04,0x98,0x46,0x7e,0x00};

    const auto matchEntryOrJmp = [](uintptr_t addr, const unsigned char* head, size_t headLen,
                                    size_t bodyOff, const unsigned char* body, size_t bodyLen) -> bool {
        const auto* p = reinterpret_cast<const unsigned char*>(addr);
        const bool entryOk = (memcmp(p, head, headLen) == 0) || (p[0] == 0xE9);
        return entryOk && (memcmp(p + bodyOff, body, bodyLen) == 0);
    };

    const bool okAdd4   = matchEntryOrJmp(0x573D40, add4Head, sizeof(add4Head), 6, add4Body, sizeof(add4Body));
    const bool okAdd5   = matchEntryOrJmp(0x573910, add5Head, sizeof(add5Head), 5, add5Body, sizeof(add5Body));
    const bool okRender = matchEntryOrJmp(0x5729F0, renderHead, sizeof(renderHead), 10, renderBody, sizeof(renderBody));

    if (!okAdd4 || !okAdd5 || !okRender) {
        const auto* p4 = reinterpret_cast<const unsigned char*>(0x573D40);
        const auto* p5 = reinterpret_cast<const unsigned char*>(0x573910);
        const auto* pr = reinterpret_cast<const unsigned char*>(0x5729F0);
        char msg[256];
        snprintf(msg, sizeof(msg),
            "BulletTracers: unsupported VC binary signature (ok=%d/%d/%d add4=%02X%02X%02X%02X%02X add5=%02X%02X%02X%02X%02X ren=%02X%02X%02X%02X%02X); native traces retained.",
            int(okAdd4), int(okAdd5), int(okRender),
            p4[0], p4[1], p4[2], p4[3], p4[4],
            p5[0], p5[1], p5[2], p5[3], p5[4],
            pr[0], pr[1], pr[2], pr[3], pr[4]);
        engineparticles::Log(msg);
        return;
    }

    const bool add5PreHooked = (*reinterpret_cast<const unsigned char*>(0x573910) == 0xE9);

    auto create = reinterpret_cast<int(WINAPI*)(void*, void*, void**)>(GetProcAddress(mh, "MH_CreateHook"));
    auto enable = reinterpret_cast<int(WINAPI*)(void*)>(GetProcAddress(mh, "MH_EnableHook"));
    if (!create || !enable) return;

    const int c4 = create((void*)0x573D40, (void*)&HookedAddTrace4, (void**)&originalAddTrace4);
    const int c5 = create((void*)0x573910, (void*)&HookedAddTrace5, (void**)&originalAddTrace5);
    const int cr = create((void*)0x5729F0, (void*)&HookedRender, (void**)&originalRender);
    if (c4 != 0 || c5 != 0 || cr != 0) {
        char msg[160];
        snprintf(msg, sizeof(msg), "BulletTracers: MinHook create failed (status=%d/%d/%d); native traces retained.", c4, c5, cr);
        engineparticles::Log(msg);
        return;
    }

    const int e4 = enable((void*)0x573D40);
    const int e5 = enable((void*)0x573910);
    const int er = enable((void*)0x5729F0);
    if (e4 != 0 || e5 != 0 || er != 0) {
        char msg[160];
        snprintf(msg, sizeof(msg), "BulletTracers: MinHook enable failed (status=%d/%d/%d); native traces retained.", e4, e5, er);
        engineparticles::Log(msg);
        return;
    }

    installed = true;
    engineparticles::Log(add5PreHooked
        ? "BulletTracers: hooks installed at CBulletTraces::AddTrace(0x573D40/0x573910 [chained over existing JMP]) & Render(0x5729F0)."
        : "BulletTracers: hooks installed at CBulletTraces::AddTrace(0x573D40/0x573910) & Render(0x5729F0).");
}

} // namespace bullettracers
