#pragma once
#include "CoreIni.h"
#include "CoreBisection.h"
#include "DiagnosticLog.h"
#include "ModuleLogSwitch.h"
#include "engine_particle_pool.h"
#include "particle_horizontal_spread.h"
#include "boat_particle_context.h"
#include "particle_effect_settings.h"
#include "fire_core_geometry.h"
#include "waterlab/WeaponWaterEffects.h"
#include "CParticle.h"
#include "CWeapon.h"
#include "CColPoint.h"
#include "CWorld.h"
#include "enums/eVehicleType.h"
#include <cstdio>

// Included after vehicle_remix_bridge.h. Reuses the existing bridge and the
// existing AddParticle hook; does not install a second creation hook.
namespace contactfx { inline void Install(HMODULE); inline void Render(); inline void ObserveNative(int,const CVector*); inline void Probe(const RwMatrix&); }
namespace wallblood { inline void Hit(const CVector&,const CVector&); inline bool Build(); inline void Render(); }
namespace bullettracers { inline void Install(HMODULE); inline bool BuildAssets(); inline void Render(); extern uint32_t observedCount; extern uint32_t renderedCount; }
namespace firehydrant { inline void Install(); inline void Render(); inline bool ShouldSuppressNative(int, uintptr_t); extern uint32_t activeCount; extern uint32_t suppressedNativeCount; }
namespace gtavexplosions { inline void Install(HMODULE); inline bool BuildAssets(); inline void Render(); inline void SubmitLights(); inline void TriggerBlast(const CVector&, int, uint32_t, float, bool); inline bool IsActive(); inline bool IsNearActiveBlast(const CVector&, float); extern uint32_t triggeredCount; extern uint32_t molotovRescuedCount; }
namespace molotovpuddle { inline bool BuildAssets(); inline void Render(); inline void SubmitLights(); inline bool IsPoolFireActive(); extern uint32_t spawnedCount; extern uint32_t activeCount; extern uint32_t drawCallsTotal; extern uint32_t drawFailCount; }

namespace engineparticles {
inline Pool pool;
inline TearGasSources tearGasSources;
inline bool tearGasDrawFailed = false;
inline thread_local bool chainsawContact=false;
inline bool (__thiscall* originalMelee)(CWeapon*,CEntity*,CVector&)=nullptr;
inline bool __fastcall Melee(CWeapon* weapon,void*,CEntity* firing,CVector& source) {
    const bool previous=chainsawContact;
    chainsawContact=weapon->m_eWeaponType==WEAPONTYPE_CHAINSAW;
    bool result=false;
    __try { result=originalMelee(weapon,firing,source); }
    __finally { chainsawContact=previous; }
    return result;
}
inline thread_local bool wheelContext=false;
inline thread_local CVector wheelPosition, wheelDirection;
inline thread_local bool bulletImpact = false;
inline void Observe(int type, const CVector* pos, const CVector* dir, uintptr_t caller=0);
inline void (__thiscall* originalBulletImpact)(CWeapon*, CEntity*, CEntity*, CVector*, CVector*, CColPoint*, CVector2D) = nullptr;
inline void __fastcall BulletImpact(CWeapon* weapon, void*, CEntity* firing, CEntity* hit,
    CVector* start, CVector* end, CColPoint* point, CVector2D ahead) {
    const bool previous = bulletImpact;
    bulletImpact = true;
    __try {
        // Only solid scene/vehicle impacts produce the extra debris layer.
        if (hit && point && hit->m_nType != ENTITY_TYPE_PED)
            Observe(9, &point->m_vecPoint, &point->m_vNormal);
        if(hit && point && start && end && hit->m_nType==ENTITY_TYPE_PED)
            wallblood::Hit(point->m_vecPoint,*end-*start);
        originalBulletImpact(weapon, firing, hit, start, end, point, ahead);
    } __finally { bulletImpact = previous; }
}
inline thread_local bool heliDownwash = false;
inline void (__cdecl* originalHeliDust)(CEntity*, float, float, int) = nullptr;
inline void __cdecl HeliDust(CEntity* heli, float radius, float ground, int count) {
    const bool previous = heliDownwash;
    heliDownwash = true;
    __try { originalHeliDust(heli, radius, ground, count); }
    __finally { heliDownwash = previous; }
}
inline bool enabled = false;
inline bool installed = false;
inline bool ready = false;
inline bool fountainSitesVerified = false;
inline bool seawaysSitesVerified = false;
inline bool liveFireProvider = false;
inline uint32_t liveFireDraws=0;
inline bool preview = false;
inline bool nativeProbe = false;
inline bool telemetry = false;
inline uint32_t telemetryIntervalMs = 250, telemetryLastMs = 0;
inline uint32_t nativeProbeDelay=5000, nativeProbeDuration=2000;
inline int onlyType = -1;
inline int previewType = -1;
struct RainBurnConfig {
    bool enabled = false;
    float wetRoadSplashSizeMultiplier = 1.5f;
    float puddleSplashSizeMultiplier = 2.0f;
    float smokeSizeMultiplier = 0.5f;
};
inline RainBurnConfig rainBurn;
struct BurnoutContact { CVector pos{}; uint32_t frame{}; };
inline std::array<BurnoutContact, 16> burnoutContacts{};
inline unsigned nextBurnoutContact = 0;
inline uint32_t observed[presetCount]{};
inline uint32_t submittedTotal[presetCount]{};
inline float distanceSq = 80.f * 80.f;
inline uint32_t lastFrame = ~0u;
inline void (__cdecl* originalRender)() = nullptr;
inline tParticleSystemData* systems = nullptr;
static_assert(sizeof(particlecfg::engineSections)/sizeof(particlecfg::engineSections[0])==presetCount,"Particle INI section map must match presets");
struct Preset {
    particlecfg::Curves configuredCurves;
    float range=80,meshScale=1,nativeSpeedScale=1,horizontalSpreadDegrees=0;
    bool useNativeSpeed=true;
    remixapi_MaterialHandle material{};
    remixapi_MeshHandle mesh{};
    std::array<remixapi_MeshHandle,16> flashMeshes{};
    remixapi_InstanceInfoParticleSystemEXT desc{};
    remixapi_Float4D color[9]{};
    remixapi_Float2D size[2]{};
    remixapi_Float3D velocity[1]{{-1, -1, -1}};
};
inline Preset presets[presetCount];
inline std::array<remixapi_MaterialHandle,fireAtlasFrames> flameMaterials{};
inline std::array<remixapi_MeshHandle,fireAtlasFrames> flameFrames{};
struct Burst { CVector pos{}; uint32_t time{}; bool active{}; };
inline std::array<Burst,32> bursts;
inline unsigned nextBurst=0;
inline bool QueueExplosion(const CVector& pos) {
    if(!enabled || !ready)return false;
    if(gtavexplosions::IsActive()) { gtavexplosions::TriggerBlast(pos, 3, 0, 1.0f, true); return true; }
    for(int k=0;k<presetCount;++k) if(specs[k].type==100 && !presets[k].mesh)return false;
    bursts[nextBurst++%bursts.size()]={pos,uint32_t(CTimer::m_snTimeInMilliseconds),true};
    return true;
}

inline void Log(const char* message) {
    if (FILE* f = modulelog::open<modulelog::ParticleAnchors>("EngineParticles.log", "a")) {
        fprintf(f, "%s\n", message); fclose(f);
    }
}
inline std::wstring Path(const wchar_t* leaf) {
    wchar_t buf[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (!n || n >= MAX_PATH) return {};
    auto* slash = wcsrchr(buf, L'\\');
    if (!slash) return {};
    slash[1] = 0;
    return std::wstring(buf) + leaf;
}
inline bool LoadEnabled() {
    if (!corebench::enabled(corebench::EngineParticles)) return false;
    static bool loaded = false;
    if (!loaded) {
        loaded = true;
        const auto ini = Path(L"VCRTXRemix\\ParticleAnchors.ini");
        // Opt in with the shipped config; missing assets/config leaves vanilla intact.
        enabled = coreini::readIntW(L"EngineParticles", L"Enable", 0, ini.c_str()) != 0;
        preview = coreini::readIntW(L"EngineParticles", L"Preview", 0, ini.c_str()) != 0;
        nativeProbe = coreini::readIntW(L"EngineParticles", L"NativeProbe", 0, ini.c_str()) != 0;
        telemetry = coreini::readIntW(L"EngineParticles", L"Telemetry", 0, ini.c_str()) != 0;
        telemetryIntervalMs = (std::max)(50u, (std::min)(2000u,
            coreini::readIntW(L"EngineParticles", L"TelemetryIntervalMs", 250, ini.c_str())));
        nativeProbeDelay=(std::min)(120000u,coreini::readIntW(L"EngineParticles",L"NativeProbeDelayMs",5000,ini.c_str()));
        nativeProbeDuration=(std::min)(15000u,coreini::readIntW(L"EngineParticles",L"NativeProbeDurationMs",2000,ini.c_str()));
        onlyType = int(coreini::readIntW(L"EngineParticles", L"OnlyType", -1, ini.c_str()));
        previewType = int(coreini::readIntW(L"EngineParticles", L"PreviewType", -1, ini.c_str()));
        const auto& rain = particlecfg::settings();
        rainBurn.enabled = rain.boolean("RainBurn", "Enabled", false);
        rainBurn.wetRoadSplashSizeMultiplier = rain.value("RainBurn", "WetRoadSplashSizeMultiplier", 1.5f, 1.f, 8.f);
        rainBurn.puddleSplashSizeMultiplier = rain.value("RainBurn", "PuddleSplashSizeMultiplier", 2.0f, 1.f, 8.f);
        rainBurn.smokeSizeMultiplier = rain.value("RainBurn", "SmokeSizeMultiplier", .5f, .05f, 1.f);
        const int distance = (std::max)(10, (std::min)(150,
            int(coreini::readIntW(L"EngineParticles", L"Distance", 80, ini.c_str()))));
        const float configuredDistance=particlecfg::value("General","DistanceLimit",float(distance),1,1000);
        distanceSq = configuredDistance*configuredDistance;
    }
    return enabled;
}
inline bool RainBurnActive() {
    if (!rainBurn.enabled || CGame::currArea != 0) return false;
    const int oldWeather = CWeather::OldWeatherType;
    const int newWeather = CWeather::NewWeatherType;
    return oldWeather == 2 || oldWeather == 5 || newWeather == 2 || newWeather == 5;
}
inline void RememberBurnout(const CVector& pos) {
    if (!RainBurnActive()) return;
    burnoutContacts[nextBurnoutContact++ % burnoutContacts.size()] = {pos, CTimer::m_FrameCounter};
}
inline bool IsBurnoutContact(const CVector& pos, uint32_t frame) {
    if (!RainBurnActive()) return false;
    for (const auto& c : burnoutContacts) {
        if (c.frame == frame) {
            const float dx = c.pos.x - pos.x, dy = c.pos.y - pos.y, dz = c.pos.z - pos.z;
            if (dx*dx + dy*dy + dz*dz <= .36f) return true;
        }
    }
    return false;
}
inline bool BuildAssets() {
    if (ready) return true;
    if (!vehremix::IsReady()) return false;
    static const auto texture = Path(L"VCRTXRemix\\Textures\\vc_engine_smoke.dds");
    if (texture.empty() || GetFileAttributesW(texture.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    static const auto tearGasTexture = Path(L"VCRTXRemix\\Textures\\vc_teargas_cloud.dds");
    static const auto waterTexture = Path(L"VCRTXRemix\\Textures\\vc_water_splash.dds");
    static const auto bloodTexture = Path(L"VCRTXRemix\\Textures\\vc_blood.dds");
    static const auto flashTexture = Path(L"VCRTXRemix\\Textures\\vc_muzzle.dds");
    static const auto sparkTexture = Path(L"VCRTXRemix\\Textures\\vc_sparks.dds");
    static const auto debrisTexture = Path(L"VCRTXRemix\\Textures\\vc_debris.dds");
    static const auto fireTexture = Path(L"VCRTXRemix\\Textures\\vc_fire.dds");
    static const auto explosionTexture = Path(L"VCRTXRemix\\Textures\\vc_explosion.dds");
    // Remix descriptor lengths use centimetres. VC sceneScale=.01 converts
    // these into world metres; emitter positions above remain game coordinates.
    for (int k = 0; k < presetCount; ++k) {
        auto& p = presets[k];
        const auto& spec = specs[k];
        const auto* section=particlecfg::engineSections[k];
        const auto& ini=particlecfg::settings();
        const bool tearGas = k == tearGasPreset;
        if (tearGas && !ini.boolean(section, "Enabled", false)) continue;
        p.range=ini.value(section,"Distance",spec.range,1,tearGas ? 60.f : 1000.f);
        p.meshScale=ini.value(section,"SizeScale",1,.001f,100);
        p.nativeSpeedScale=ini.value(section,"NativeSpeedScale",1,0,100);
        p.useNativeSpeed=ini.boolean(section,"UseNativeSpeed",true);
        p.horizontalSpreadDegrees=ini.value(section,"HorizontalSpreadDegrees",0,0,180);
        // Continuous fire is submitted by RTXLights' live source collector;
        // explosion sprites retain their native-event GPU emission path.
        const bool water = spec.type == 47 || spec.type == 39 || spec.type == 90 || spec.type == 92 || spec.type==105 || isFountain(spec.type);
        const bool blood = spec.type == 6 || spec.type == 7 || spec.type == 8;
        const bool fire=spec.type==27, explosion=(spec.type>=42 && spec.type<=45) || spec.type==100;
        const bool flash = isFlash(spec.type), spark = spec.type == 0 || spec.type == 1 || spec.type==102 || spec.type==106 || spec.type==107, debris = spec.type == 9;
        const auto& selectedTexture = tearGas ? tearGasTexture : fire ? fireTexture : explosion ? explosionTexture : blood ? bloodTexture : flash ? flashTexture : spark ? sparkTexture : debris ? debrisTexture : water ? waterTexture : texture;
        if (GetFileAttributesW(selectedTexture.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        if (water && GetFileAttributesW(waterTexture.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        if (!p.material) {
            remixapi_MaterialInfoOpaqueEXT opaque{};
            opaque.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
            opaque.albedoConstant = {1, 1, 1}; opaque.opacityConstant = 1;
            opaque.roughnessConstant = 1;
            opaque.useDrawCallAlphaState = false;
            opaque.blendType_hasvalue = true;
            opaque.blendType_value = fire || explosion ? 1 : 0; // AlphaEmissive fire; alpha-blended smoke.
            opaque.alphaTestType = 7; // AlphaTestType::kAlways: no alpha cutoff
            remixapi_MaterialInfo mat{};
            mat.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;
            mat.pNext = &opaque;
            mat.hash = 0x5643504152544D30ULL + k;
            mat.albedoTexture = selectedTexture.c_str();
            if (flash || spark || fire || explosion) {
                mat.emissiveTexture = selectedTexture.c_str();
                mat.emissiveIntensity = flash ? 8.f : fire || explosion ? 4.f : 3.f;
                mat.emissiveColorConstant = {1.f,.8f,.4f};
            }
            mat.spriteSheetRow = mat.spriteSheetCol = blood ? 7 : flash || debris ? 1 : water || spark ? 2 : 6; mat.spriteSheetFps = 18;
            // ptfx_fire_v3 is a 7-column, 7-row atlas (49 frames).
            if(fire) {mat.spriteSheetRow=fireAtlasSide;mat.spriteSheetCol=fireAtlasSide;}
            if(explosion) {mat.spriteSheetRow=4;mat.spriteSheetCol=8;}
            if (tearGas) {
                mat.spriteSheetRow = mat.spriteSheetCol = 4;
                mat.spriteSheetFps = 8;
            }
            particlecfg::material(ini,section,mat,opaque,selectedTexture.c_str(),flash);
            p.material = vehremix::CreateMaterial(&mat);
            if (!p.material) {
                if (tearGas) continue;
                return false;
            }
        }
        for (int tile = 0; tile < (flash ? 16 : isFountain(spec.type) ? 4 : 1); ++tile) {
            auto& meshHandle = flash || isFountain(spec.type) ? p.flashMeshes[tile] : p.mesh;
            if (meshHandle) continue;
            remixapi_HardcodedVertex vertices[4]{};
            for (int i = 0; i < 4; ++i) {
                vertices[i].position[0] = (i & 1) ? .025f : -.025f;
                vertices[i].position[1] = (i & 2) ? .025f : -.025f;
                vertices[i].normal[2] = 1;
                vertices[i].texcoord[0] = (i & 1) ? 1.f : 0.f;
                vertices[i].texcoord[1] = (i & 2) ? 1.f : 0.f;
                if(fire) vertices[i].texcoord[1]=1.f-vertices[i].texcoord[1];
                if (flash) {
                    // Half-texel inset avoids bleeding into neighbouring atlas cells.
                    vertices[i].texcoord[0] = float(tile%4)*.25f + 1.f/1024.f + vertices[i].texcoord[0]*(.25f-2.f/1024.f);
                    vertices[i].texcoord[1] = float(tile/4)*.25f + 1.f/1024.f + vertices[i].texcoord[1]*(.25f-2.f/1024.f);
                }
                vertices[i].color = 0xffffffff;
            }
            uint32_t indices[6] = {0,1,2,2,1,3};
            remixapi_MeshInfoSurfaceTriangles surf{};
            surf.vertices_values = vertices; surf.vertices_count = 4;
            surf.indices_values = indices; surf.indices_count = 6; surf.material = p.material;
            remixapi_MeshInfo mesh{};
            mesh.sType = REMIXAPI_STRUCT_TYPE_MESH_INFO;
            mesh.hash = flash ? 0x564350464C000000ULL + k*16 + tile : 0x5643504152544730ULL + k;
            if(isFountain(spec.type)) mesh.hash=0x5643464f55000000ULL+k*4+tile;
            mesh.surfaces_values = &surf; mesh.surfaces_count = 1;
            meshHandle = vehremix::CreateMesh(&mesh);
            if (!meshHandle && !tearGas) return false;
        }
        if (flash || isFountain(spec.type)) p.mesh = p.flashMeshes[0];
        for (int i = 0; i < 9; ++i) p.color[i] = {spec.tint[0], spec.tint[1], spec.tint[2], alphaEnvelope[i] * spec.opacity};
        p.size[0] = {spec.sizeCm[0], spec.sizeCm[0]}; p.size[1] = {spec.sizeCm[1], spec.sizeCm[1]};
        auto& d = p.desc;d={};
        d.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_PARTICLE_SYSTEM_EXT;
        d.maxNumParticles = explosion ? 128 : fire ? 256 : k < 3 ? 1024 : 512;
        d.hideEmitter = true;
        d.minColor = d.maxColor = {p.color, 9};
        d.minSize = d.maxSize = {p.size, 2};
        d.maxVelocity = {p.velocity, 1};
        d.minTimeToLive = spec.life[0]; d.maxTimeToLive = spec.life[1];
        d.initialVelocityFromNormal = spec.rise;
        d.initialVelocityConeAngleDegrees = spec.type==107 ? 20.f : spec.type==106 ? 12.f : isFountain(spec.type) ? 5.f : spec.type==105 ? 18.f : spec.type==102 ? 75.f : spec.type == 92 ? 55.f : spec.type == 47 ? 18.f :
            (spec.type == 4 || spec.type == 3 ? 40.f : 18.f);
        d.initialRotationDeviationDegrees = fire ? 0 : 180;
        d.gravityForce = spec.gravity;
        d.dragCoefficient = isFountain(spec.type)?.05f:.25f;
        d.spawnRatePerSecond = spec.rate;
        d.billboardType = 2; // FaceCamera_Position
        d.spriteSheetMode = 1; // OverrideMaterial_Lifetime
        d.randomFlipAxis = 1;
        if (tearGas) {
            // A broad cone keeps the expanding cloud low. Larger old puffs become diffuse.
            d.maxNumParticles = 144;
            d.initialVelocityConeAngleDegrees = 112.f;
            d.dragCoefficient = .14f;
            d.useTurbulence = true;
            d.turbulenceFrequency = .65f;
            d.turbulenceForce = 9.f;
            constexpr float opacityByAge[] = {0.f, .43f, .82f, 1.f, .86f, .70f, .48f, .22f, 0.f};
            for (int i = 0; i < 9; ++i) p.color[i].w = opacityByAge[i] * spec.opacity;
            p.size[0] = {spec.sizeCm[0], spec.sizeCm[0] * .8f};
            p.size[1] = {spec.sizeCm[1], spec.sizeCm[1] * .67f};
        }
        particlecfg::particle(ini,section,d,p.configuredCurves);
        if (tearGas) {
            // These canisters share one runtime descriptor. Bound transparent overdraw.
            d.maxNumParticles = (std::min)(d.maxNumParticles, 192u);
            d.spawnRatePerSecond = (std::min)(d.spawnRatePerSecond, float((std::min)(d.maxNumParticles - 1, 18u)));
            d.spawnBurstDuration = 0.f;
            d.maxTimeToLive = (std::min)(d.maxTimeToLive, 8.f);
            d.minTimeToLive = (std::min)(d.minTimeToLive, d.maxTimeToLive);
            d.enableCollisionDetection = false;
        }
    }
    // Immutable atlas-frame resources, shared by every source and layer.
    // Frame opacity supplies gradual birth/death without an alpha threshold.
    if(presets[25].mesh) for(unsigned tile=0;tile<fireAtlasFrames;++tile) {
        if(!flameMaterials[tile]) {
            remixapi_MaterialInfoOpaqueEXT opaque{};
            opaque.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
            opaque.albedoConstant={1,1,1};opaque.opacityConstant=fireFrameOpacity(tile);
            opaque.roughnessConstant=1;opaque.blendType_hasvalue=true;
            opaque.blendType_value=1;opaque.alphaTestType=7;
            remixapi_MaterialInfo mat{};
            mat.sType=REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;mat.pNext=&opaque;
            mat.hash=0x5643464c4d000000ULL+tile;
            mat.albedoTexture=mat.emissiveTexture=fireTexture.c_str();
            mat.emissiveIntensity=4;mat.emissiveColorConstant={1,.8f,.4f};
            mat.spriteSheetRow=mat.spriteSheetCol=1; // UVs already select a cell.
            particlecfg::material(particlecfg::settings(),"LiveFire",mat,opaque,fireTexture.c_str(),true);
            flameMaterials[tile]=vehremix::CreateMaterial(&mat);
            if(!flameMaterials[tile]) return false;
        }
        if(!flameFrames[tile]) {
            remixapi_HardcodedVertex vertices[4]{};
            const float inset=.5f/2048.f,cell=1.f/fireAtlasSide;
            for(unsigned i=0;i<4;++i) {
                vertices[i].position[0]=(i&1)?.025f:-.025f;
                vertices[i].position[1]=(i&2)?.025f:-.025f;
                vertices[i].normal[2]=1;vertices[i].color=0xffffffff;
                vertices[i].texcoord[0]=(tile%fireAtlasSide)*cell+inset+((i&1)?cell-2*inset:0);
                vertices[i].texcoord[1]=(tile/fireAtlasSide)*cell+inset+((i&2)?0:cell-2*inset);
            }
            uint32_t indices[6]={0,1,2,2,1,3};
            remixapi_MeshInfoSurfaceTriangles surf{};
            surf.vertices_values=vertices;surf.vertices_count=4;surf.indices_values=indices;surf.indices_count=6;
            surf.material=flameMaterials[tile];
            remixapi_MeshInfo mesh{};mesh.sType=REMIXAPI_STRUCT_TYPE_MESH_INFO;
            mesh.hash=0x5643464c47000000ULL+tile;mesh.surfaces_values=&surf;mesh.surfaces_count=1;
            flameFrames[tile]=vehremix::CreateMesh(&mesh);
            if(!flameFrames[tile]) return false;
        }
    }
    particlecfg::report();
    gtavexplosions::BuildAssets();
    molotovpuddle::BuildAssets();
    wallblood::Build();
    bullettracers::BuildAssets();
    ready = true;
    Log("Assets ready: vehicle and weapon presets; flashes use event-timed emissive meshes, smoke/impacts use GPU particles; missing optional textures retain native effects.");
    return true;
}
inline bool LiveFireReady() {
    liveFireProvider=LoadEnabled() && installed && !CTimer::m_UserPause &&
        !CTimer::m_CodePause && BuildAssets() && presets[25].mesh && presets[26].mesh;
    return liveFireProvider;
}
inline bool DrawLiveFire(float x,float y,float z,float strength,uint32_t source=0) {
    if(!liveFireProvider || !enabled || !Scene.m_pCamera) return false;
    if(!std::isfinite(x)||!std::isfinite(y)||!std::isfinite(z)||!std::isfinite(strength)) return false;
    auto* frame=RwCameraGetFrame(Scene.m_pCamera);
    if(!frame) return false;
    const auto& camera=RwFrameGetLTM(frame)->pos;
    const float dx=x-camera.x,dy=y-camera.y,dz=z-camera.z;
    if(dx*dx+dy*dy+dz*dz>(std::min)(distanceSq,presets[25].range*presets[25].range)) return true;
    const auto& view=*RwFrameGetLTM(frame);
    const float depth=dx*view.at.x+dy*view.at.y+dz*view.at.z;
    const float horizontal=dx*view.right.x+dy*view.right.y+dz*view.right.z;
    const float vertical=dx*view.up.x+dy*view.up.y+dz*view.up.z;
    // Generous margin contains the flame layers and smoke near the view edge.
    if(depth < -6.f || std::abs(horizontal)>(std::max)(0.f,depth)*Scene.m_pCamera->viewWindow.x+6.f ||
       std::abs(vertical)>(std::max)(0.f,depth)*Scene.m_pCamera->viewWindow.y+6.f) return true;
    // Attached layers have independent lifetimes/atlas phases, no world-space
    // velocity and no historical location interpolation between fire sources.
    const float scale=std::sqrt((std::max)(.1f,(std::min)(3.f,strength)));
    const float height=1.8f*scale*presets[25].meshScale;
    remixapi_InstanceInfo inst{};
    inst.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
    inst.doubleSided=true;
    const unsigned count=fireLayerCount(dx*dx+dy*dy+dz*dz);
    for(unsigned layer=0;layer<count;++layer) {
        auto sample=fireLayer(source,layer,uint32_t(CTimer::m_snTimeInMilliseconds),strength);
        sample.x*=presets[25].meshScale;sample.y*=presets[25].meshScale;sample.z*=presets[25].meshScale;sample.width*=presets[25].meshScale;sample.height*=presets[25].meshScale;
        inst.mesh=flameFrames[sample.tile];
        fireCoreTransform(inst.transform.matrix,x+sample.x,y+sample.y,z+sample.z,camera.x,camera.y,1);
        for(int axis=0;axis<3;++axis) {
            inst.transform.matrix[axis][0]*=sample.width/1.5f;
            inst.transform.matrix[axis][1]*=sample.height/1.8f;
        }
        inst.transform.matrix[2][3]=z+sample.z+sample.height*.5f;
        // A transient bridge/API submission failure must not disable the
        // provider for the rest of the process.  The native fire lists stay
        // available as a fail-open fallback, and the next source event can
        // retry the custom draw.
        if(!vehremix::DrawInstance(&inst)) return false;
    }
    // Separate upward GPU smoke; continuous rate, zero inherited motion and
    // no explosion ember cone. Only the flame core stays attached to the source.
    inst.mesh=presets[26].mesh;inst.pNext=&presets[26].desc;
    inst.transform={};
    inst.transform.matrix[0][0]=inst.transform.matrix[1][1]=inst.transform.matrix[2][2]=1;
    inst.transform.matrix[0][3]=x;inst.transform.matrix[1][3]=y;inst.transform.matrix[2][3]=z+height*.6f;
    vehremix::DrawInstance(&inst);
    ++liveFireDraws;
    return true;
}
inline bool DrawFireWave(float x,float y,float z,uint32_t ageMs) {
    if(!liveFireProvider || !enabled || !Scene.m_pCamera) return false;
    if(ageMs>=fireWaveDurationMs) return true;
    if(!std::isfinite(x)||!std::isfinite(y)||!std::isfinite(z)) return false;
    auto* frame=RwCameraGetFrame(Scene.m_pCamera);
    if(!frame) return false;
    const auto& camera=RwFrameGetLTM(frame)->pos;
    const float dx=x-camera.x,dy=y-camera.y,dz=z-camera.z;
    if(dx*dx+dy*dy+dz*dz>(std::min)(distanceSq,presets[25].range*presets[25].range)) return true;
    // One fixed impact centre and event-local clock. No emitter-history
    // interpolation, no replay at other live fire positions.
    for(unsigned sector=0;sector<12;++sector) {
        auto sample=fireWave(sector,ageMs);
        sample.width*=presets[25].meshScale;sample.height*=presets[25].meshScale;
        remixapi_InstanceInfo inst{};
        inst.sType=REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
        inst.mesh=flameFrames[sample.tile];inst.doubleSided=true;
        inst.categoryFlags=REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_ANTI_CULLING |
            REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_MOTION_BLUR;
        fireCoreTransform(inst.transform.matrix,x+sample.x,y+sample.y,z+sample.z,camera.x,camera.y,1);
        for(int axis=0;axis<3;++axis) {
            inst.transform.matrix[axis][0]*=sample.width/1.5f;
            inst.transform.matrix[axis][1]*=sample.height/1.8f;
        }
        inst.transform.matrix[2][3]=z+sample.z+sample.height*.5f;
        if(!vehremix::DrawInstance(&inst)) return false;
    }
    return true;
}
inline void Observe(int type, const CVector* pos, const CVector* dir, uintptr_t caller) {
    if (!enabled || !installed || !ready || !pos || CTimer::m_UserPause || CTimer::m_CodePause) return;
    if (type == specs[tearGasPreset].type) {
        const auto& preset = presets[tearGasPreset];
        if (!preset.mesh || tearGasDrawFailed || !Scene.m_pCamera) return;
        auto* frame = RwCameraGetFrame(Scene.m_pCamera);
        if (!frame) return;
        const auto& camera = RwFrameGetLTM(frame)->pos;
        const float dx = pos->x - camera.x, dy = pos->y - camera.y, dz = pos->z - camera.z;
        const float cameraDistanceSq = dx * dx + dy * dy + dz * dz;
        if (cameraDistanceSq <= (std::min)(distanceSq, preset.range * preset.range)) {
            tearGasSources.observe({pos->x, pos->y, pos->z, cameraDistanceSq}, CTimer::m_FrameCounter);
            ++observed[tearGasPreset];
        }
        return;
    }
    // Automobile contacts supply the exact tyre position and outward direction.
    // Bikes also emit WATERSPRAY without this hook; retain their native event
    // position/direction so hiding the shared native list has a GPU replacement.
    // The runtime projects this emitter onto water/puddles and owns wetness.
    if (type == 39 && wheelContext) {
        pos = &wheelPosition; dir = &wheelDirection;
    }
    if (!acceptsSource(type, heliDownwash) || !acceptsImpact(type,bulletImpact,chainsawContact)) return;
    // Suppress vanilla Molotov's rigid circular PARTICLE_EXPLOSION_MEDIUM ring when the
    // organic conformal Molotov pool fire is active (initial burst still plays via GtaVExplosions).
    // Suppress legacy explosion sprites (42..45) for non-Molotov blasts handled by GtaVExplosions.
    const bool isMolotovRing = (type == 42 && caller == 0x005C545Bu);
    if (isMolotovRing && molotovpuddle::IsPoolFireActive()) return;
    if (!isMolotovRing && (type >= 42 && type <= 45) && gtavexplosions::IsNearActiveBlast(*pos, 14.0f)) return;
    CVector hullDirection;
    const bool hullLocalAzimuth=boatparticles::redirect(type,caller,dir,hullDirection);
    if (hullLocalAzimuth) dir=&hullDirection;
    for (int k = 0; k < presetCount; ++k) if (type == specs[k].type && presets[k].mesh) {
        // Reject distant sources before they can consume the fixed source pool.
        if (Scene.m_pCamera) {
            auto* frame = RwCameraGetFrame(Scene.m_pCamera);
            if (frame) {
                const auto& camera = RwFrameGetLTM(frame)->pos;
                const float x=pos->x-camera.x, y=pos->y-camera.y, z=pos->z-camera.z;
                if (x*x+y*y+z*z > (std::min)(distanceSq, presets[k].range*presets[k].range)) return;
                if (type == 90 || type==105 || isFountain(type)) {
                    const auto& view = *RwFrameGetLTM(frame);
                    const float depth=x*view.at.x+y*view.at.y+z*view.at.z;
                    const float horizontal=x*view.right.x+y*view.right.y+z*view.right.z;
                    const float vertical=x*view.up.x+y*view.up.y+z*view.up.z;
                    const float margin=isFountain(type)?56.f:type==105?6.f:3.f;
                    if (depth < -margin || std::abs(horizontal) > (std::max)(0.f,depth)*Scene.m_pCamera->viewWindow.x+margin ||
                        std::abs(vertical) > (std::max)(0.f,depth)*Scene.m_pCamera->viewWindow.y+margin) return;
                }
            }
        }
        const bool terrain = type == 107 || type == 106 || type == 4 || type == 3 || type == 47 || type == 55 || type == 31 || type == 17 || type == 18 || type == 0 || type == 1 || type == 9 || type == 39 || type == 90 || type == 92 || type == 6 || type == 7 || type == 8 || type == 91;
        pool.observe(k, pos->x, pos->y, pos->z, uint32_t(CTimer::m_snTimeInMilliseconds), CTimer::m_FrameCounter,
            (terrain || type==105 || isFountain(type)) && dir ? dir->x : 0, (terrain || type==105 || isFountain(type)) && dir ? dir->y : 0, (terrain || type==105 || isFountain(type)) && dir ? dir->z : 1, hullLocalAzimuth);
        if (type == 69 && RainBurnActive()) {
            for (auto& e : pool.entries) {
                if (e.kind == k && e.frame == CTimer::m_FrameCounter &&
                    std::abs(e.x-pos->x) < .01f && std::abs(e.y-pos->y) < .01f && std::abs(e.z-pos->z) < .01f) {
                    e.sizeXScale = e.sizeYScale = rainBurn.smokeSizeMultiplier;
                    break;
                }
            }
        }
        ++observed[k];
        if (type == 6 || type == 8) Observe(91, pos, dir);
        break;
    }
}
inline void LogCameraTelemetry(uint32_t now, const RwMatrix& camera, const CVector& playerPos) {
    static DiagnosticLog log(GameLogPath("CameraTelemetry.log"));
    log.appendFormat("t=%u frame=%u player=(%.3f,%.3f,%.3f) camera=(%.3f,%.3f,%.3f) right=(%.5f,%.5f,%.5f) up=(%.5f,%.5f,%.5f) forward=(%.5f,%.5f,%.5f)\n",
        now, CTimer::m_FrameCounter, playerPos.x, playerPos.y, playerPos.z,
        camera.pos.x, camera.pos.y, camera.pos.z, camera.right.x, camera.right.y, camera.right.z,
        camera.up.x, camera.up.y, camera.up.z, camera.at.x, camera.at.y, camera.at.z);
}

inline void RenderWeaponWaterSprays() {
    std::array<waterlab::WeaponSpray,waterlab::kWeaponSprayCount> sprays{};
    const size_t count=waterlab::takeWeaponSprays(sprays);
    if(!count)return;
    constexpr int waterDroplets=7;
    static_assert(specs[waterDroplets].type==47);
    const auto& source=presets[waterDroplets];
    if (!source.mesh) {
        static bool reportedMissingSpray = false;
        if (!reportedMissingSpray) {
            reportedMissingSpray = true;
            Log("Weapon water spray asset is unavailable.");
        }
        return;
    }
    struct SprayStyle {
        uint32_t capacity;
        float rate, minLife, maxLife, speed, cone, gravity, drag, width, height;
    };
    constexpr SprayStyle bullet{32, 58.f, .28f, .55f, 390.f, 28.f, -940.f, .16f, 40.f, 64.f};
    constexpr SprayStyle entry{64, 96.f, .43f, .85f, 650.f, 39.f, -980.f, .15f, 55.f, 88.f};
    constexpr SprayStyle column{80, 145.f, 1.02f, 1.68f, 1520.f, 21.f, -980.f, .10f, 90.f, 152.f};
    constexpr SprayStyle crown{48, 105.f, .54f, 1.18f, 925.f, 68.f, -980.f, .22f, 44.f, 67.f};
    remixapi_Float4D sprayColor[] = {
        {0.93f, 0.98f, 1.f, 0.85f},
        {0.93f, 0.98f, 1.f, 0.95f},
        {0.93f, 0.98f, 1.f, 0.78f},
        {0.93f, 0.98f, 1.f, 0.40f},
        {0.93f, 0.98f, 1.f, 0.0f},
    };
    auto submit = [&](const waterlab::WeaponSpray& spray, const SprayStyle& style, float strength) {
        auto desc = source.desc;
        // Keep separate reusable GPU pools for the bounded impact slots.
        desc.maxNumParticles = style.capacity + spray.slot;
        desc.spawnRatePerSecond = style.rate;
        desc.spawnBurstDuration = .17f;
        desc.minTimeToLive = style.minLife * strength;
        desc.maxTimeToLive = style.maxLife * strength;
        desc.initialVelocityFromNormal = style.speed * strength;
        desc.initialVelocityConeAngleDegrees = style.cone;
        desc.gravityForce = style.gravity;
        desc.dragCoefficient = style.drag;
        remixapi_Float2D sizes[] = {
            {style.width * strength, style.height * strength},
            {style.width * .47f * strength, style.height * .50f * strength},
        };
        desc.minSize = desc.maxSize = {sizes, 2};
        desc.minColor = desc.maxColor = {sprayColor, 5};
        remixapi_InstanceInfo instance{};
        instance.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
        instance.pNext = &desc;
        instance.mesh = source.mesh;
        instance.doubleSided = true;
        instance.transform.matrix[0][0] = instance.transform.matrix[1][1] = instance.transform.matrix[2][2] = 1.f;
        instance.transform.matrix[0][3] = spray.x;
        instance.transform.matrix[1][3] = spray.y;
        instance.transform.matrix[2][3] = spray.z + .12f;
        return vehremix::DrawInstance(&instance);
    };
    for(size_t i=0;i<count;++i){
        const auto& spray=sprays[i];
        if(spray.kind==waterlab::WeaponWaterEvent::Explosion){
            const float strength = spray.gain >= .7f ? 1.f : spray.gain >= .35f ? .79f : .58f;
            // The column rises above a wider, shorter crown of water.
            if (submit(spray, column, strength) && submit(spray, crown, strength)) continue;
        }else{
            const auto& style = spray.kind==waterlab::WeaponWaterEvent::Projectile ? entry : bullet;
            if (submit(spray, style, 1.f)) continue;
        }
        static bool reportedFailedSpray = false;
        if (!reportedFailedSpray) {
            reportedFailedSpray = true;
            Log("Weapon water spray submission failed.");
        }
    }
}

inline void ObservePlayerSternWash(uint32_t now) {
    CPed* const ped=FindPlayerPed();
    CVehicle* const vehicle=ped&&ped->m_bInVehicle?ped->m_pVehicle:nullptr;
    if(!vehicle||vehicle->m_nVehicleClass!=VEHICLE_BOAT||vehicle->m_pDriver!=ped||vehicle->m_fGasPedal<=.08f)return;
    const auto* boat=static_cast<CBoat*>(vehicle);
    const auto& velocity=boat->m_vecMoveSpeed;
    if(velocity.x*velocity.x+velocity.y*velocity.y<.06f*.06f)return; // VC speed is in 50 Hz tick units.
    const auto* col=vehicle->GetColModel();
    const auto* handling=boat->m_pBoatHandling;
    if(!col||!handling)return;
    const auto& aft=col->m_boundBox.m_vecMin;
    // The vehicle's thrust point determines prop immersion; spray clears the aft hull.
    const CVector propeller=vehicle->TransformFromObjectSpace(
        CVector(0.f,aft.y*handling->m_fThrustY,aft.z*handling->m_fThrustZ));
    const CVector outlet=vehicle->TransformFromObjectSpace(CVector(0.f,aft.y-.12f,aft.z+.3f));
    float level=0.f;
    if(!waterlab::boatSternWashSurface(outlet.x,outlet.y,outlet.z,level))return;
    const float depth=level-propeller.z;
    if(!std::isfinite(depth)||depth<=-.42f||depth>=1.35f)return;
    const float immersion=std::clamp((depth+.42f)/.65f,0.f,1.f)*std::clamp((1.35f-depth)/.45f,0.f,1.f);
    const float load=std::clamp(boat->m_fGasPedal,0.f,1.f)*immersion;
    const float steering=std::clamp(boat->m_fSteerAngle,-.7f,.7f);
    const float aftThrow=.65f+.50f*load;
    const float side=-std::sin(steering)*aftThrow;
    constexpr int waterDroplets=7;
    static_assert(specs[waterDroplets].type==47);
    if(!presets[waterDroplets].mesh)return;
    pool.observe(waterDroplets,outlet.x,outlet.y,level+.07f,now,CTimer::m_FrameCounter,
        boat->right.x*side-boat->up.x*aftThrow,boat->right.y*side-boat->up.y*aftThrow,
        .48f+.50f*load,true,true);
}

inline void RenderTearGas(uint32_t frame) {
    if (tearGasSources.frame != frame || !tearGasSources.count || tearGasDrawFailed) return;
    auto& preset = presets[tearGasPreset];
    if (!preset.mesh) return;

    remixapi_InstanceInfo inst{};
    inst.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
    inst.pNext = &preset.desc;
    inst.mesh = preset.mesh;
    inst.doubleSided = true;
    inst.transform.matrix[0][0] = inst.transform.matrix[1][1] = inst.transform.matrix[2][2] = 1.f;
    for (unsigned i = 0; i < tearGasSources.count; ++i) {
        const auto& source = tearGasSources.entries[i];
        inst.transform.matrix[0][3] = source.x;
        inst.transform.matrix[1][3] = source.y;
        inst.transform.matrix[2][3] = source.z + .12f;
        if (!vehremix::DrawInstance(&inst)) {
            tearGasDrawFailed = true;
            Log("Teargas emitter submission failed; the native particle path remains active.");
            return;
        }
        ++submittedTotal[tearGasPreset];
    }
}

inline void __cdecl Render() {
    if (!enabled || CTimer::m_UserPause || CTimer::m_CodePause || !BuildAssets()) {
        pool.clear();
        tearGasSources.clear();
        screenlens::Render(originalRender, systems);
        return;
    }
    // Hide only these lists during drawing; retain the simulation, allocation,
    // return values and caller edits. Restore even on an SEH exception.
    CParticle* saved[presetCount]{};
    for (int k = 0; k < presetCount; ++k) { if (specs[k].type >= 90) continue; saved[k] = systems[specs[k].type].field_90; if (presets[k].mesh && hidesNative(specs[k].type)) systems[specs[k].type].field_90 = nullptr; }
    __try { screenlens::Render(originalRender, systems); }
    __finally { for (int k = 0; k < presetCount; ++k) if (specs[k].type < 90) systems[specs[k].type].field_90 = saved[k]; }
    if (lastFrame == CTimer::m_FrameCounter) return;
    lastFrame = CTimer::m_FrameCounter;
    if (!Scene.m_pCamera) return;
    auto* frame = RwCameraGetFrame(Scene.m_pCamera);
    if (!frame) return;
    const uint32_t now = uint32_t(CTimer::m_snTimeInMilliseconds);
    if (telemetry && uint32_t(now - telemetryLastMs) >= telemetryIntervalMs) {
        telemetryLastMs = now;
        const auto& camera = *RwFrameGetLTM(frame);
        const CVector playerPos = FindPlayerPed() ? FindPlayerPed()->GetPosition() : CVector(0, 0, 0);
        LogCameraTelemetry(now, camera, playerPos);
    }
    const auto& camera = RwFrameGetLTM(frame)->pos;
    RenderTearGas(CTimer::m_FrameCounter);
    RenderWeaponWaterSprays();
    ObservePlayerSternWash(now);
    for(auto& burst:bursts) if(burst.active) {
        const uint32_t age=now-burst.time;
        if(age<120) {Observe(100,&burst.pos,nullptr);Observe(102,&burst.pos,nullptr);}
        if(age>=350 && age<700)Observe(101,&burst.pos,nullptr);
        if(age>=700)burst.active=false;
    }
    // Explicit test option only: three fixed world sources, five seconds on,
    // five off. Capture their positions once, so turning the camera cannot drag
    // the clouds around. Normal operation never creates these preview sources.
    if (preview) {
        static uint32_t start = now;
        static RwMatrix anchor = *RwFrameGetLTM(frame);
        static float previewGround=anchor.pos.z-1.f;
        static uint32_t previousCycle = ~0u;
        const uint32_t cycle = uint32_t(now-start) / 10000;
        if (cycle != previousCycle) {
            previousCycle = cycle;
            anchor = *RwFrameGetLTM(frame);
            if(previewType==27) {
                bool found=false;
                const float ground=CWorld::FindGroundZFor3DCoord(anchor.pos.x+anchor.at.x*6.f,anchor.pos.y+anchor.at.y*6.f,anchor.pos.z,&found);
                previewGround=found?ground+.03f:anchor.pos.z-1.f;
            }
        }
        if (previewType >= 0 || (uint32_t(now-start) / 5000) % 2 == 0) {
            for (int k=0;k<presetCount;++k) {
                if (previewType >= 0 ? specs[k].type != previewType : k >= 3) continue;
                const float side = previewType >= 0 ? 0.f : float(k-1)*2.f;
                if(specs[k].type==27) {
                    DrawLiveFire(anchor.pos.x+anchor.at.x*6.f,anchor.pos.y+anchor.at.y*6.f,previewGround,1);
                    continue;
                }
                pool.observe(k, anchor.pos.x+anchor.at.x*6.f+anchor.right.x*side,
                    anchor.pos.y+anchor.at.y*6.f+anchor.right.y*side,
                    anchor.pos.z-1.f, now, CTimer::m_FrameCounter);
            }
        }
    }
    contactfx::Render();
    wallblood::Render();
    molotovpuddle::Render();
    firehydrant::Render();
    bullettracers::Render();
    gtavexplosions::Render();
    unsigned submitted = 0;
    for (auto& e : pool.entries) {
        if (e.kind < 0 || !presets[e.kind].mesh) continue;
        if (uint32_t(now-e.time) > 150) { e.kind = -1; continue; }
        const bool flash = isFlash(specs[e.kind].type);
        if (!shouldSubmit(e, now, CTimer::m_FrameCounter)) continue;
        if (onlyType >= 0 && specs[e.kind].type != onlyType) continue;
        const float x=e.x-camera.x, y=e.y-camera.y, z=e.z-camera.z;
        if (x*x+y*y+z*z > (std::min)(distanceSq, presets[e.kind].range*presets[e.kind].range)) continue;
        remixapi_InstanceInfo inst{};
        inst.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
        inst.pNext = flash ? nullptr : &presets[e.kind].desc;
        auto fountainDesc=presets[e.kind].desc;
        static remixapi_Float2D sternWashSizes[2]={{11.f,19.f},{29.f,42.f}};
        if(e.sternWash) {
            fountainDesc.maxNumParticles=80;
            fountainDesc.spawnRatePerSecond=42.f;
            fountainDesc.spawnBurstDuration=0.f;
            fountainDesc.minTimeToLive=.19f;
            fountainDesc.maxTimeToLive=.46f;
            fountainDesc.initialVelocityFromNormal=235.f;
            fountainDesc.initialVelocityConeAngleDegrees=28.f;
            fountainDesc.gravityForce=-620.f;
            fountainDesc.minSize=fountainDesc.maxSize={sternWashSizes,2};
            inst.pNext=&fountainDesc;
        }
        if(isFountain(specs[e.kind].type)) {
            if(presets[e.kind].useNativeSpeed)fountainDesc.initialVelocityFromNormal=e.launchSpeed*presets[e.kind].nativeSpeedScale;
            fountainDesc.spawnRatePerSecond*=.25f; // Split existing rate across four arms.

            inst.pNext=&fountainDesc;
        }
        inst.mesh = flash ? presets[e.kind].flashMeshes[e.variant] : presets[e.kind].mesh;
        inst.doubleSided = true;
        inst.transform.matrix[0][0] = inst.transform.matrix[1][1] = inst.transform.matrix[2][2] = 1;
        // Orthonormal basis: rotate the emitter normal into the native launch
        // direction without scaling the mesh or changing shared descriptors.
        const float horizontal = std::sqrt(e.nx*e.nx + e.ny*e.ny);
        const float rx = horizontal > .00001f ? -e.ny/horizontal : 1.f;
        const float ry = horizontal > .00001f ? e.nx/horizontal : 0.f;
        inst.transform.matrix[0][0] = rx; inst.transform.matrix[1][0] = ry;
        inst.transform.matrix[2][0] = 0;
        inst.transform.matrix[0][1] = -e.nz*ry; inst.transform.matrix[1][1] = e.nz*rx;
        inst.transform.matrix[2][1] = e.nx*ry-e.ny*rx;
        inst.transform.matrix[0][2] = e.nx; inst.transform.matrix[1][2] = e.ny;
        inst.transform.matrix[2][2] = e.nz;
        inst.transform.matrix[0][3] = e.x; inst.transform.matrix[1][3] = e.y; inst.transform.matrix[2][3] = e.z;
        if (flash) {
            // Route muzzle-flash billboards into the unordered TLAS instead of Tlas::Opaque
            // (and skip OMM/motion blur) so each 45 ms flash avoids opaque TLAS churn.
            inst.categoryFlags = REMIXAPI_INSTANCE_CATEGORY_BIT_PARTICLE |
                                 REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_OPACITY_MICROMAP |
                                 REMIXAPI_INSTANCE_CATEGORY_BIT_IGNORE_MOTION_BLUR;
            const auto& view = *RwFrameGetLTM(frame);
            const float scale = specs[e.kind].sizeCm[0] * presets[e.kind].meshScale * .01f / .05f;
            inst.transform.matrix[0][0]=view.right.x*scale; inst.transform.matrix[1][0]=view.right.y*scale; inst.transform.matrix[2][0]=view.right.z*scale;
            inst.transform.matrix[0][1]=view.up.x*scale; inst.transform.matrix[1][1]=view.up.y*scale; inst.transform.matrix[2][1]=view.up.z*scale;
            inst.transform.matrix[0][2]=view.at.x; inst.transform.matrix[1][2]=view.at.y; inst.transform.matrix[2][2]=view.at.z;
        } else {
            float scale = e.sizeXScale;
            float scaleY = e.sizeYScale;
            if (RainBurnActive() && (specs[e.kind].type == 39 || specs[e.kind].type == 90) &&
                IsBurnoutContact(CVector(e.x,e.y,e.z), e.frame)) {
                const float waterScale = specs[e.kind].type == 90 ? rainBurn.puddleSplashSizeMultiplier : rainBurn.wetRoadSplashSizeMultiplier;
                scale *= waterScale;
                scaleY *= waterScale;
            }
            for (int axis = 0; axis < 3; ++axis) {
                inst.transform.matrix[axis][0] *= scale;
                inst.transform.matrix[axis][1] *= scaleY;
            }
        }
        const unsigned arms=isFountain(specs[e.kind].type)?4:1;
        for(unsigned arm=0;arm<arms;++arm) {
        if(arms==4) {
            inst.mesh=presets[e.kind].flashMeshes[arm];
            const auto n=fountainDirection(specs[e.kind].type,arm,e.nx,e.ny,e.nz);
            const float h=std::sqrt(n.x*n.x+n.y*n.y);
            const float rightX=h>.00001f?-n.y/h:1.f,rightY=h>.00001f?n.x/h:0.f;
            inst.transform.matrix[0][0]=rightX;inst.transform.matrix[1][0]=rightY;inst.transform.matrix[2][0]=0;
            inst.transform.matrix[0][1]=-n.z*rightY;inst.transform.matrix[1][1]=n.z*rightX;
            inst.transform.matrix[2][1]=n.x*rightY-n.y*rightX;
            inst.transform.matrix[0][2]=n.x;inst.transform.matrix[1][2]=n.y;inst.transform.matrix[2][2]=n.z;
        }
        if (!flash && !e.hullLocalAzimuth && presets[e.kind].horizontalSpreadDegrees > 0.f) {
            // Stable per source slot: widen only world-XY azimuth, without new
            // sources, per-frame jitter, vertical motion or particle count changes.
            const auto yaw = horizontalSpreadRotation(presets[e.kind].horizontalSpreadDegrees,
                uint32_t(&e - pool.entries.data()));
            for (int axis = 0; axis < 3; ++axis) {
                const float x = inst.transform.matrix[0][axis];
                const float y = inst.transform.matrix[1][axis];
                inst.transform.matrix[0][axis] = yaw.cosine * x - yaw.sine * y;
                inst.transform.matrix[1][axis] = yaw.sine * x + yaw.cosine * y;
            }
        }
        if (!vehremix::DrawInstance(&inst)) {
            enabled = false; pool.clear();
            Log("DrawInstance failed; native rendering restored next frame.");
            return;
        }
        ++submitted;
        ++submittedTotal[e.kind];
        }
    }
    static uint32_t lastLog = 0;
    if (uint32_t(now-lastLog) >= 5000) {
        lastLog = now;
        char text[2048];
        int used = sprintf_s(text, "t=%u active=%u preview=%d liveFire=%u provider=%d tracers=%u/%u hydrant=%u/%u gtavExpl=%u molFix=%u puddle=%u/%u/%u/%u types:event/submission=",
            now, submitted, preview ? 1 : 0, liveFireDraws, liveFireProvider?1:0,
            bullettracers::observedCount, bullettracers::renderedCount,
            firehydrant::activeCount, firehydrant::suppressedNativeCount,
            gtavexplosions::triggeredCount, gtavexplosions::molotovRescuedCount,
            molotovpuddle::spawnedCount, molotovpuddle::activeCount, molotovpuddle::drawCallsTotal, molotovpuddle::drawFailCount);
        for (int k=0; k<presetCount && used > 0 && used < 1900; ++k)
            used += sprintf_s(text+used, sizeof(text)-used, " %d:%u/%u", specs[k].type, observed[k], submittedTotal[k]);
        Log(text);
    }
}
inline void Install() {
    static bool attempted = false;
    const bool worldEnabled = LoadEnabled();
    if (attempted || (!worldEnabled && !screenlens::Requested())) return;
    attempted = true;
    // Verified VC 1.0 Render prologue and particle-table operand. Reject other
    // versions/hooks instead of patching an assumed address or table.
    const unsigned char prologue[] = {0x53,0x56,0x57,0x55,0x81,0xec,0xa0,0,0,0};
    const unsigned char operand[] = {0xc7,0x44,0x24,0x20};
    if (memcmp((void*)0x5608c0, prologue, sizeof(prologue)) || memcmp((void*)0x56092c, operand, 4)) {
        Log("Disabled: unsupported CParticle::Render signature."); return;
    }
    systems = *reinterpret_cast<tParticleSystemData**>(0x560930);
    for (int k = 0; k < presetCount; ++k) if (specs[k].type < 90 && systems[specs[k].type].m_nId != unsigned(specs[k].type)) {
        Log("Disabled: particle table validation failed."); return;
    }
    HMODULE mh = GetModuleHandleA("MinHook.x86.dll");
    if (!mh) mh = LoadLibraryA("MinHook.x86.dll");
    if (!mh) return;
    auto init = reinterpret_cast<int(WINAPI*)()>(GetProcAddress(mh,"MH_Initialize"));
    auto create = reinterpret_cast<int(WINAPI*)(void*,void*,void**)>(GetProcAddress(mh,"MH_CreateHook"));
    auto enable = reinterpret_cast<int(WINAPI*)(void*)>(GetProcAddress(mh,"MH_EnableHook"));
    if (!init || !create || !enable) return;
    const int result = init();
    if (result != 0 && result != 1) return;
    if (create((void*)0x5608c0, (void*)&Render, (void**)&originalRender) != 0) return;
    installed = enable((void*)0x5608c0) == 0;
    Log(installed ? "CParticle::Render hook installed." : "Render hook enable failed.");
    Log(boatparticles::Install(mh)?"Boat hull splash context installed: mirrored 80-degree jets.":
        "Boat hull splash context unavailable; existing native-direction effect retained.");
    if (!worldEnabled) return;
    fountainSitesVerified=installed;
    for(unsigned i=0;i<5;++i) {
        const auto address=fountainCalls[i];
        const auto* bytes=reinterpret_cast<const unsigned char*>(address-7);
        const int displacement=*reinterpret_cast<const int*>(address-4);
        if(bytes[0]!=0x6a || bytes[1]!=(i<4?26:46) || bytes[2]!=0xe8 ||
            uintptr_t(address+displacement)!=0x563cc0) fountainSitesVerified=false;
    }
    Log(fountainSitesVerified?"2DFX fountain call sites verified (vertical/horizontal).":"Fountain enhancement unavailable; native effects retained.");
    seawaysSitesVerified=installed;
    for(auto address:seawaysCalls) {
        const auto* bytes=reinterpret_cast<const unsigned char*>(address-9);
        const int displacement=*reinterpret_cast<const int*>(address-4);
        if(bytes[0]!=0x6a || bytes[1]!=46 || bytes[2]!=0xdd || bytes[3]!=0xd8 || bytes[4]!=0xe8 ||
            uintptr_t(address+displacement)!=0x563cc0) seawaysSitesVerified=false;
    }
    Log(seawaysSitesVerified?"SEAWAYS four wheel splash call sites verified.":"SEAWAYS enhancement unavailable; native effects retained.");
    contactfx::Install(mh);
    bullettracers::Install(mh);
    firehydrant::Install();
    gtavexplosions::Install(mh);
    Log("Live fire provider ready for RTXLights: new GTA V flame core at 18 FPS, continuous GPU smoke, no duplicate core or fire ember spray.");
    const unsigned char meleePrologue[]={0x53,0x56,0x57,0x55,0x81,0xec,0x60,0x01,0,0};
    if(installed && !memcmp((void*)0x5d2ce0,meleePrologue,sizeof(meleePrologue)) &&
        create((void*)0x5d2ce0,(void*)&Melee,(void**)&originalMelee)==0 && enable((void*)0x5d2ce0)==0)
        Log("Chainsaw melee-contact hook installed.");
    const unsigned char impactPrologue[] = {0x53,0x56,0x57,0x55,0x81,0xec,0xa0,0x01,0,0};
    if (installed && !memcmp((void*)0x5cee60, impactPrologue, sizeof(impactPrologue)) &&
        create((void*)0x5cee60, (void*)&BulletImpact, (void**)&originalBulletImpact) == 0 && enable((void*)0x5cee60) == 0)
        Log("DoBulletImpact context installed.");
    else Log("Bullet impact extension unavailable; native effects retained.");
    // Retail VC 1.0 signature checked against the installed executable.
    // Scoped context leaves steam/gun effects outside this function untouched.
    const unsigned char heliPrologue[] = {0x53,0x56,0x57,0x81,0xec,0xa8,0,0,0};
    if (installed && !memcmp((void*)0x5b3250, heliPrologue, sizeof(heliPrologue)) &&
        create((void*)0x5b3250, (void*)&HeliDust, (void**)&originalHeliDust) == 0 &&
        enable((void*)0x5b3250) == 0)
        Log("HeliDustGenerate source context installed.");
    else Log("Helicopter GPU downwash unavailable; native effects retained.");
}
// Explicit diagnostic only. Goes through the original game's allocator and
// our existing trampoline, unlike Preview. Never alters vehicle health/state.
inline void ProbeNativeEvents() {
    if (!nativeProbe || !installed || !ready || CTimer::m_UserPause || CTimer::m_CodePause || !Scene.m_pCamera) return;
    static const uint32_t start = uint32_t(CTimer::m_snTimeInMilliseconds);
    static uint32_t last = 0;
    const uint32_t now = uint32_t(CTimer::m_snTimeInMilliseconds);
    const auto age = uint32_t(now-start);
    if (age < nativeProbeDelay || age > nativeProbeDelay+nativeProbeDuration || uint32_t(now-last) < 80) return;
    last = now;
    const auto* frame = RwCameraGetFrame(Scene.m_pCamera);
    if (!frame) return;
    const auto& m = *RwFrameGetLTM(const_cast<RwFrame*>(frame));
    contactfx::Probe(m);
    for (int k=0;k<presetCount;++k) {
        if (specs[k].type >= 90) continue;
        const float side = float(k%3-1)*1.5f, ahead = k<3 ? 4.f : 7.f;
        const CVector p(m.pos.x+m.at.x*ahead+m.right.x*side,
                        m.pos.y+m.at.y*ahead+m.right.y*side, m.pos.z-.8f);
        const CVector velocity(0,0,.005f);
        if(specs[k].type==1) {
            const bool previous=chainsawContact;chainsawContact=true;
            Observe(1,&p,&velocity);chainsawContact=previous;continue;
        }
        if (specs[k].type == 0 || specs[k].type == 9) {
            const bool previous = bulletImpact;
            bulletImpact = true;
            Observe(specs[k].type, &p, &velocity);
            bulletImpact = previous;
            continue;
        }
        CParticle::AddParticle(static_cast<tParticleType>(specs[k].type), p, velocity, nullptr, .15f, 0,0,0,1000);
    }
}
}

// Versioned, scalar-only ABI consumed by RTXLights. The existing CFire hook
// remains there; neither DLL replaces or chains another hook at 0x48E690.
extern "C" __declspec(dllexport) int __cdecl VCRTX_FireReadyV1() {
    return engineparticles::LiveFireReady()?1:0;
}
extern "C" __declspec(dllexport) int __cdecl VCRTX_DrawFireV1(float x,float y,float z,float strength) {
    return engineparticles::DrawLiveFire(x,y,z,strength)?1:0;
}
extern "C" __declspec(dllexport) int __cdecl VCRTX_DrawFireV2(float x,float y,float z,float strength,uint32_t source) {
    return engineparticles::DrawLiveFire(x,y,z,strength,source)?1:0;
}
extern "C" __declspec(dllexport) int __cdecl VCRTX_DrawFireRingV1(float x,float y,float z,uint32_t ageMs) {
    return engineparticles::DrawFireWave(x,y,z,ageMs)?1:0;
}
