#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

#include "plugin.h"
#include "CCamera.h"
#include "CCutsceneMgr.h"
#include "CScene.h"
#include "CWorld.h"
#include "CoreIni.h"
#include "CutscenePhotography.h"
#include "GameLogPath.h"
#include "RenderWare.h"
#include "bridge_remix_api.h"

extern remixapi_Interface g_remixInterface;
extern bool g_remixInitialized;

namespace {
constexpr char kIniPath[] = ".\\VCRTXRemix\\RemixCore.ini";
using cutscene_photography::lightingKey;
using cutscene_photography::lightingSection;
constexpr uint32_t kFocusTarget = 1;
constexpr uint32_t kFocusCut = 2;
constexpr int kHeadBone = 5;
constexpr int kChestBone = 3;
constexpr int kMaxActors = 50;
constexpr float kMaxDistanceSquared = 60.0f * 60.0f;
constexpr DWORD kOcclusionHoldMs = 150;
constexpr DWORD kSubjectSwitchMs = 250;
constexpr DWORD kTraceIntervalMs = 250;
constexpr DWORD kLightingSampleMs = 50;
constexpr float kMaxLightDistanceSquared = 14.0f * 14.0f;
constexpr float kDegreesToRadians = 0.01745329252f;
constexpr float kNominalLampRadius = 0.22f;
using SubmitFocus = remixapi_ErrorCode (REMIXAPI_CALL*)(float, float, float, uint32_t);

struct Actor {
    const CCutsceneObject* object;
    CVector focalPoint;
    CVector chest;
    float score;
    int castIndex;
};

struct Light {
    remixapi_LightHandle handle{};
    CVector position{};
    CVector direction{};
    CVector tint{};
    float angle{};
    float radius{};
    float energy{};
    bool draw{};
};

struct Shot {
    const CCutsceneObject* subject{};
    const CCutsceneObject* challenger{};
    CVector focus{};
    CVector camera{};
    CVector forward{};
    RwV2d viewWindow{};
    std::array<char, 9> name{};
    std::array<Light, 2> lights{};
    DWORD lastVisible{};
    DWORD challengerSince{};
    DWORD lastTrace{};
    DWORD lastLightingSample{};
    DWORD lastLightingTrace{};
    float intensity{};
    CVector ambient{};
    unsigned lightDefinitionWrites{};
    bool active{};
    bool focusSubmitted{};
    bool lightingSampled{};
};

struct Settings {
    bool focus{};
    bool lighting{};
    bool diagnostics{};
    bool focusTrace{};
    bool lightingTrace{};
    unsigned actors{1};
};

Shot g_shot;
Settings g_settings;
enum class LightingRequest { None, Enable, Disable };
std::atomic<LightingRequest> g_lightingRequest{LightingRequest::None};
int g_cutsceneActivePublished = -1;

void publishCutsceneActive(bool active) {
    if (!g_remixInitialized || !g_remixInterface.SetGameValue)
        return;
    const int state = active ? 1 : 0;
    if (state == g_cutsceneActivePublished)
        return;
    if (g_remixInterface.SetGameValue("__vc.cutscene.active", active ? "1" : "0") == REMIXAPI_ERROR_CODE_SUCCESS)
        g_cutsceneActivePublished = state;
}

bool traceEnabled(const char* name) {
    char value[2]{};
    return GetEnvironmentVariableA(name, value, sizeof(value)) == 1 && value[0] == '1';
}

void readSettings() {
    const std::string ini = gameroot::resolveA(kIniPath);
    g_settings.focus = GetPrivateProfileIntA(lightingSection, "AutoFocus", 0, ini.c_str()) != 0;
    g_settings.lighting = coreini::readIntA(lightingSection, lightingKey, 0, ini.c_str()) != 0;
    g_settings.diagnostics = GetPrivateProfileIntA(lightingSection, "Diagnostics", 0, ini.c_str()) != 0;
    g_settings.focusTrace = traceEnabled("REMIXCORE_CUTSCENE_FOCUS_TRACE");
    g_settings.lightingTrace = traceEnabled("REMIXCORE_CUTSCENE_LIGHT_TRACE");
    g_settings.actors = std::clamp(GetPrivateProfileIntA(lightingSection, "Actors", g_settings.lighting ? 2 : 1, ini.c_str()), 1u, 2u);
}

float dot(const CVector& a, const CVector& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

CVector normalized(const CVector& v, const CVector& fallback) {
    const float squared = dot(v, v);
    return squared > 1e-8f ? v * (1.0f / std::sqrt(squared)) : fallback;
}

remixapi_Float3D apiVector(const CVector& v) { return {v.x, v.y, v.z}; }

SubmitFocus focusApi() {
    static HMODULE module = nullptr;
    static SubmitFocus submit = nullptr;
    const auto current = GetModuleHandleA("d3d9.dll");
    if (module != current) {
        module = current;
        submit = current ? reinterpret_cast<SubmitFocus>(GetProcAddress(current, "remixapi_SubmitDofFocus")) : nullptr;
    }
    return submit;
}

RpAtomic* findSkin(RpAtomic* atomic, void* data) {
    // Hierarchy and skin must belong to the same atomic.
    if (RpSkinAtomicGetHAnimHierarchy(atomic)) {
        *static_cast<RpAtomic**>(data) = atomic;
        return nullptr;
    }
    return atomic;
}

CVector bone(RpAtomic* atomic, RpHAnimHierarchy* hierarchy, int tag, CVector fallback) {
    const int index = RpHAnimIDGetIndex(hierarchy, tag);
    auto* matrices = RpHAnimHierarchyGetMatrixArray(hierarchy);
    if (index < 0 || index >= hierarchy->numNodes || !matrices)
        return fallback;

    RwV3d position = matrices[index].pos;
    if (hierarchy->flags & rpHANIMHIERARCHYLOCALSPACEMATRICES) {
        RwV3d local = position;
        RwV3dTransformPoints(&position, &local, 1, RwFrameGetLTM(RpAtomicGetFrame(atomic)));
    }
    return {position.x, position.y, position.z};
}

bool visible(const CVector& camera, const CVector& target) {
    CColPoint point{};
    CEntity* entity = nullptr;
    return !CWorld::ProcessLineOfSight(camera, target, point, entity,
        true, false, false, true, false, true, true);
}

void setFocusSubject(const Actor* actor, DWORD now) {
    g_shot.subject = actor ? actor->object : nullptr;
    if (actor) {
        g_shot.focus = actor->focalPoint;
        g_shot.lastVisible = now;
    }
}

void selectFocus(const Actor* preferred, const Actor* incumbent, bool cut, DWORD now) {
    if (cut || !g_shot.subject || (preferred && preferred->object == g_shot.subject)) {
        g_shot.challenger = nullptr;
        setFocusSubject(preferred, now);
        return;
    }

    const auto* challenger = preferred ? preferred->object : nullptr;
    if (challenger != g_shot.challenger) {
        g_shot.challenger = challenger;
        g_shot.challengerSince = now;
    }
    if (preferred && now - g_shot.challengerSince >= (incumbent ? kSubjectSwitchMs : kOcclusionHoldMs)) {
        g_shot.challenger = nullptr;
        setFocusSubject(preferred, now);
    } else if (incumbent) {
        setFocusSubject(incumbent, now);
    } else if (now - g_shot.lastVisible > kOcclusionHoldMs) {
        setFocusSubject(nullptr, now);
    }
}

void destroy(Light& light) {
    if (light.handle && g_remixInitialized && g_remixInterface.DestroyLight)
        g_remixInterface.DestroyLight(light.handle);
    light = {};
}

void applyLightingRequest() {
    const auto request = g_lightingRequest.exchange(LightingRequest::None, std::memory_order_relaxed);
    if (request == LightingRequest::None)
        return;
    const bool enabled = request == LightingRequest::Enable;
    if (enabled == g_settings.lighting)
        return;

    g_settings.lighting = enabled;
    g_shot.lightingSampled = false;
    g_shot.lastLightingTrace = 0;
    unsigned handlesCleared = 0;
    if (!enabled) {
        for (auto& light : g_shot.lights) {
            handlesCleared += light.handle != nullptr;
            destroy(light);
        }
    }
    if (g_settings.lightingTrace) {
        if (auto* log = std::fopen(GameLogPath("CutsceneLighting.log"), "a")) {
            std::fprintf(log, "pid=%lu shot=%s lightingEnabled=%d handlesCleared=%u ms=%lu\n",
                GetCurrentProcessId(), g_shot.name.data(), int(enabled), handlesCleared, GetTickCount());
            std::fclose(log);
        }
    }
}

void clear() {
    if (g_shot.focusSubmitted) {
        if (auto submit = focusApi())
            submit(0.0f, 0.0f, 0.0f, kFocusCut);
    }
    for (auto& light : g_shot.lights)
        destroy(light);
    g_shot = {};
}

CVector sceneAmbient() {
    // VC's timecycle drives the global RenderWare ambient light. This is a scene proxy, not HDR exposure.
    const auto* world = Scene.m_pWorld;
    if (world) {
        const auto* lights = &world->directionalLightList;
        for (auto* link = rwLinkListGetFirstLLLink(lights);
             link && link != rwLinkListGetTerminator(lights); link = rwLLLinkGetNext(link)) {
            const auto* light = rwLLLinkGetConstData(link, RpLight, inWorld);
            if (RpLightGetTypeMacro(light) == rpLIGHTAMBIENT && (RpLightGetFlagsMacro(light) & rpLIGHTLIGHTATOMICS)) {
                const auto& color = light->color;
                if (std::isfinite(color.red) && std::isfinite(color.green) && std::isfinite(color.blue)) {
                    return {std::clamp(color.red, 0.0f, 1.0f), std::clamp(color.green, 0.0f, 1.0f),
                        std::clamp(color.blue, 0.0f, 1.0f)};
                }
            }
        }
    }
    return {0.40f, 0.40f, 0.40f};
}

void setLight(unsigned index, const CVector& position, const CVector& aim, const CVector& tint,
    float angle, float radius, float energy) {
    auto& light = g_shot.lights[index];
    const bool fill = index != 0;
    const CVector direction = normalized(aim - position, {0.0f, 0.0f, -1.0f});
    const CVector movement = light.position - position;
    const CVector tintChange = light.tint - tint;
    if (!light.handle || dot(movement, movement) > 0.04f * 0.04f || dot(direction, light.direction) < 0.9994f
        || std::abs(light.energy - energy) >= 0.15f || std::abs(light.angle - angle) >= 0.5f
        || std::abs(light.radius - radius) >= 0.01f || dot(tintChange, tintChange) > 0.01f * 0.01f) {
        remixapi_LightInfoSphereEXT spot{};
        spot.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_SPHERE_EXT;
        spot.position = apiVector(position);
        spot.radius = radius;
        spot.shaping_hasvalue = true;
        spot.shaping_value.direction = apiVector(direction);
        spot.shaping_value.coneAngleDegrees = angle;
        // RTX interpolates in cosine space, with a fully lit inner core and a soft outer edge.
        const float outer = angle * kDegreesToRadians;
        spot.shaping_value.coneSoftness = std::cos(outer * 0.70f) - std::cos(outer);
        spot.shaping_value.focusExponent = 1.0f;
        spot.volumetricRadianceScale = 0.0f;

        remixapi_LightInfo definition{};
        definition.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO;
        definition.pNext = &spot;
        definition.hash = 0x56434355544c0000ull + index;
        definition.radiance = {energy * tint.x, energy * tint.y * (fill ? 0.96f : 0.93f),
            energy * tint.z * (fill ? 1.0f : 0.86f)};
        definition.isDynamic = true;
        if (light.handle) {
            if (g_remixInterface.UpdateLightDefinition(light.handle, &definition) != REMIXAPI_ERROR_CODE_SUCCESS)
                return;
        } else if (g_remixInterface.CreateLight(&definition, &light.handle) != REMIXAPI_ERROR_CODE_SUCCESS) {
            light.handle = nullptr;
            return;
        }
        light.position = position;
        light.direction = direction;
        light.tint = tint;
        light.radius = radius;
        light.angle = angle;
        light.energy = energy;
        ++g_shot.lightDefinitionWrites;
    }
    light.draw = true;
}

bool lightPosition(const CVector& aim, const CVector& offset, CVector& position) {
    position = aim + offset;
    CColPoint obstruction{};
    CEntity* entity = nullptr;
    if (CWorld::ProcessLineOfSight(aim, position, obstruction, entity,
            true, false, false, true, false, true, true)) {
        const CVector hit = obstruction.m_vecPoint - aim;
        if (dot(hit, hit) < 0.36f)
            return false;
        position = aim + hit * 0.82f;
    }
    return true;
}

bool aimLight(unsigned index, const CVector& aim, const CVector& camera, const CVector& right, const CVector& tint,
    float spread, float energy, const Actor* partner = nullptr) {
    if (energy < 0.25f)
        return false;
    const bool fill = index != 0;
    const CVector towardCamera = normalized(camera - aim, {0.0f, -1.0f, 0.0f});
    const CVector offset = towardCamera * (fill ? 2.25f : 2.7f) + right * (fill ? 0.95f : -1.05f)
        + CVector{0.0f, 0.0f, fill ? 0.40f : 0.95f};
    CVector position;
    if (!lightPosition(aim, offset, position) || (partner && !visible(position, partner->chest)))
        return false;
    const auto distance = position - aim;
    const float distanceSquared = dot(distance, distance);
    // When a wall pushes the lamp closer, hold roughly the same illuminance at the subject.
    energy *= std::clamp(distanceSquared / dot(offset, offset), 0.08f, 1.0f);
    const float distanceToAim = std::sqrt(distanceSquared);
    const float angle = std::clamp(std::atan2(spread, distanceToAim) / kDegreesToRadians, 24.0f, 42.0f);
    setLight(index, position, aim, tint, angle, std::min(kNominalLampRadius, 0.20f * distanceToAim), energy);
    return g_shot.lights[index].draw;
}

void updateLighting(const Actor* subject, const Actor* partner, const CVector& camera, const CVector& forward,
    const CVector& right, bool cut, DWORD now) {
    if (!subject || dot(subject->chest - camera, subject->chest - camera) >= kMaxLightDistanceSquared) {
        for (auto& light : g_shot.lights)
            light.draw = false;
        g_shot.lightingSampled = false;
        return;
    }

    const DWORD elapsed = now - g_shot.lastLightingSample;
    if (cut || !g_shot.lightingSampled || elapsed >= kLightingSampleMs) {
        const auto ambient = sceneAmbient();
        const float weight = cut || !g_shot.lightingSampled ? 1.0f : 1.0f - std::exp(-0.005f * static_cast<float>(elapsed));
        g_shot.ambient += (ambient - g_shot.ambient) * weight;
        g_shot.lightingSampled = true;
        g_shot.lastLightingSample = now;
        for (auto& light : g_shot.lights)
            light.draw = false;

        const float luma = dot(g_shot.ambient, {0.2126f, 0.7152f, 0.0722f});
        const float tintAmount = 0.24f * std::clamp(luma / 0.25f, 0.0f, 1.0f);
        const float tintReference = std::max(luma, 0.02f);
        const auto tintChannel = [tintAmount, tintReference](float channel) {
            return 1.0f + tintAmount * std::clamp(channel / tintReference - 1.0f, -0.5f, 0.5f);
        };
        const CVector tint{tintChannel(g_shot.ambient.x), tintChannel(g_shot.ambient.y), tintChannel(g_shot.ambient.z)};
        const auto aim = subject->chest + (subject->focalPoint - subject->chest) * 0.45f;
        const float key = g_shot.intensity * 3.6f * std::clamp((0.56f - luma) / 0.36f, 0.0f, 1.0f);
        const float fill = g_shot.intensity * 0.9f * std::clamp((0.30f - luma) / 0.13f, 0.0f, 1.0f);
        bool shared = false;
        if (partner) {
            const auto gap = partner->chest - subject->chest;
            const float spreadSquared = dot(gap, gap);
            if (spreadSquared < 2.75f * 2.75f && std::abs(dot(gap, forward)) < 1.4f
                && dot(partner->chest - camera, partner->chest - camera) < kMaxLightDistanceSquared) {
                shared = aimLight(0, aim + gap * 0.5f, camera, right, tint, 1.05f + 0.5f * std::sqrt(spreadSquared), key, partner);
            }
        }
        if (!shared && !aimLight(0, aim, camera, right, tint, 1.05f, key))
            aimLight(0, aim, camera, right * -0.75f, tint, 1.05f, key);
        if (g_shot.lights[0].draw)
            aimLight(1, aim, camera, right, tint, 1.10f, fill);

        if (g_settings.lightingTrace && (cut || now - g_shot.lastLightingTrace >= kTraceIntervalMs)) {
            g_shot.lastLightingTrace = now;
            if (auto* log = std::fopen(GameLogPath("CutsceneLighting.log"), "a")) {
                const auto& keyLight = g_shot.lights[0];
                const auto& fillLight = g_shot.lights[1];
                std::fprintf(log, "pid=%lu shot=%s cut=%d subject=%d partner=%d shared=%d lights=%u"
                    " ambient=%.3f key=%.3f fill=%.3f definitions=%u ms=%lu keyPos=%.3f,%.3f,%.3f cone=%.3f"
                    " ambientRgb=%.3f,%.3f,%.3f tint=%.3f,%.3f,%.3f\n",
                    GetCurrentProcessId(), g_shot.name.data(), int(cut), subject->castIndex,
                    partner ? partner->castIndex : -1, int(shared), unsigned(keyLight.draw) + unsigned(fillLight.draw),
                    luma, keyLight.draw ? keyLight.energy : 0.0f,
                    fillLight.draw ? fillLight.energy : 0.0f, g_shot.lightDefinitionWrites, now,
                    keyLight.position.x, keyLight.position.y, keyLight.position.z, keyLight.angle,
                    g_shot.ambient.x, g_shot.ambient.y, g_shot.ambient.z, tint.x, tint.y, tint.z);
                std::fclose(log);
            }
        }
    }

    for (const auto& light : g_shot.lights) {
        if (light.draw)
            g_remixInterface.DrawLightInstance(light.handle);
    }
}

void update() {
    applyLightingRequest();
    publishCutsceneActive(CCutsceneMgr::ms_running || TheCamera.m_bWideScreenOn);
    if (!g_settings.focus && !g_settings.lighting) {
        if (g_shot.active)
            clear();
        return;
    }
    if (!CCutsceneMgr::ms_running && !g_shot.active)
        return;
    auto* camera = TheCamera.m_pRwCamera;
    if (!CCutsceneMgr::ms_running || !camera || !RwCameraGetFrame(camera)) {
        if (g_shot.active)
            clear();
        return;
    }

    const auto& matrix = *RwFrameGetLTM(RwCameraGetFrame(camera));
    const CVector position{matrix.pos.x, matrix.pos.y, matrix.pos.z};
    const CVector forward{matrix.at.x, matrix.at.y, matrix.at.z};
    const CVector right{matrix.right.x, matrix.right.y, matrix.right.z};
    const CVector up{matrix.up.x, matrix.up.y, matrix.up.z};
    const auto viewWindow = *RwCameraGetViewWindow(camera);
    if (viewWindow.x <= 0.0f || viewWindow.y <= 0.0f)
        return;

    std::array<char, 9> name{};
    std::memcpy(name.data(), CCutsceneMgr::ms_cutsceneName, name.size() - 1);
    const bool changed = !g_shot.active || name != g_shot.name;
    const CVector cameraMove = position - g_shot.camera;
    const bool cut = changed || dot(cameraMove, cameraMove) > 4.0f || dot(forward, g_shot.forward) < 0.94f
        || std::abs(viewWindow.x - g_shot.viewWindow.x) > 0.15f
        || std::abs(viewWindow.y - g_shot.viewWindow.y) > 0.15f;
    if (changed) {
        clear();
        char value[24]{};
        const std::string ini = gameroot::resolveA(kIniPath);
        GetPrivateProfileStringA("CutscenePhotography.Scale", name.data(), "1", value, sizeof(value), ini.c_str());
        const float scale = std::strtof(value, nullptr);
        g_shot.intensity = std::isfinite(scale) ? std::clamp(scale, 0.0f, 2.0f) : 1.0f;
    }
    g_shot.active = true;
    g_shot.name = name;
    g_shot.camera = position;
    g_shot.forward = forward;
    g_shot.viewWindow = viewWindow;

    const auto project = [&](const CVector& point) {
        const CVector offset = point - position;
        const float depth = dot(offset, forward);
        if (!(depth > 0.15f))
            return std::numeric_limits<float>::infinity();
        const float x = dot(offset, right) / (depth * viewWindow.x);
        const float y = dot(offset, up) / (depth * viewWindow.y);
        return std::abs(x) <= 1.0f && std::abs(y) <= 1.0f
            ? x * x + y * y : std::numeric_limits<float>::infinity();
    };

    std::array<Actor, kMaxActors> candidates{};
    size_t count = 0;
    const int castCount = std::clamp(CCutsceneMgr::ms_numCutsceneObjs, 0, kMaxActors);
    for (int i = 0; i < castCount; ++i) {
        auto* object = CCutsceneMgr::ms_pCutsceneObjects[i];
        if (!object || !object->m_pRwObject || object->m_pRwObject->type != rpCLUMP ||
            object->m_pAttachTo || object->m_pAttachmentObject)
            continue;

        const CVector root = object->GetPosition();
        const CVector away = root - position;
        if (dot(away, away) > kMaxDistanceSquared || dot(away, forward) < -0.6f)
            continue;

        RpAtomic* skin = nullptr;
        RpClumpForAllAtomics(object->m_pRwClump, findSkin, &skin);
        if (!skin)
            continue;
        auto* hierarchy = RpSkinAtomicGetHAnimHierarchy(skin);
        const auto head = bone(skin, hierarchy, kHeadBone, root + CVector{0.0f, 0.0f, 0.65f});
        const auto chest = bone(skin, hierarchy, kChestBone, root + CVector{0.0f, 0.0f, 0.45f});
        CVector point = head;
        float score = project(head);
        if (g_settings.focus && !std::isfinite(score)) {
            point = chest;
            score = project(chest);
        }
        if (!std::isfinite(score))
            continue;
        const float incumbent = !cut && object == g_shot.subject ? (g_settings.focus ? 0.09f : 0.16f) : 0.0f;
        candidates[count++] = {object, point, chest, score - incumbent, i};
    }
    std::sort(candidates.begin(), candidates.begin() + count, [](const auto& a, const auto& b) {
        return a.score == b.score ? a.castIndex < b.castIndex : a.score < b.score;
    });

    std::array<const Actor*, 2> visibleActors{};
    unsigned selected = 0;
    size_t checked = 0;
    const Actor* incumbent = nullptr;
    for (; checked < std::min(count, size_t{4}) && selected < g_settings.actors; ++checked) {
        const auto& actor = candidates[checked];
        if (visible(position, actor.focalPoint)) {
            visibleActors[selected++] = &actor;
            if (actor.object == g_shot.subject)
                incumbent = &actor;
        }
    }

    const DWORD now = GetTickCount();
    const auto* previousSubject = g_shot.subject;
    const auto* preferred = visibleActors[0];
    if (g_settings.focus) {
        if (!cut && preferred && previousSubject && !incumbent) {
            // A centered challenger can precede the current subject in the visibility budget.
            const auto end = candidates.begin() + count;
            const auto current = std::find_if(candidates.begin() + checked, end,
                [previousSubject](const Actor& actor) { return actor.object == previousSubject; });
            if (current != end && visible(position, current->focalPoint))
                incumbent = &*current;
        }
        selectFocus(preferred, incumbent, cut, now);
    } else if (preferred || cut || !previousSubject || now - g_shot.lastVisible > kOcclusionHoldMs) {
        setFocusSubject(preferred, now);
    }

    if (g_settings.focus) {
        if (auto submit = focusApi()) {
            const uint32_t flags = (g_shot.subject ? kFocusTarget : 0u) | (cut ? kFocusCut : 0u);
            if (flags || g_shot.focusSubmitted) {
                auto result = submit(g_shot.focus.x, g_shot.focus.y, g_shot.focus.z, flags);
                g_shot.focusSubmitted = g_shot.subject && result == REMIXAPI_ERROR_CODE_SUCCESS;
            }
        }
    }
    const bool focusChanged = cut || previousSubject != g_shot.subject;
    const bool trace = g_settings.focusTrace && g_settings.focus &&
        (focusChanged || now - g_shot.lastTrace >= kTraceIntervalMs);
    if (trace || (g_settings.diagnostics && focusChanged)) {
        g_shot.lastTrace = now;
        if (auto* log = std::fopen(GameLogPath("CutscenePhotography.log"), "a")) {
            std::fprintf(log, "pid=%lu shot=%s cut=%d cast=%d visible=%u target=%p submitted=%d xyz=%.3f,%.3f,%.3f"
                " focusDepth=%.3f challenger=%p challengerMs=%lu held=%d\n",
                GetCurrentProcessId(), g_shot.name.data(), int(cut), castCount, selected,
                static_cast<const void*>(g_shot.subject), int(g_shot.focusSubmitted),
                g_shot.focus.x, g_shot.focus.y, g_shot.focus.z,
                g_shot.subject ? dot(g_shot.focus - position, forward) : 0.0f,
                static_cast<const void*>(g_shot.challenger),
                g_shot.challenger ? now - g_shot.challengerSince : 0ul,
                int(g_shot.subject && (!preferred || preferred->object != g_shot.subject) && !incumbent));
            std::fclose(log);
        }
    }
    if (!g_settings.lighting || g_shot.intensity <= 0.0f || !g_remixInitialized || !g_remixInterface.CreateLight
        || !g_remixInterface.UpdateLightDefinition || !g_remixInterface.DrawLightInstance || !g_remixInterface.DestroyLight)
        return;
    const auto* subject = incumbent && incumbent->object == g_shot.subject ? incumbent : preferred;
    const auto* partner = g_settings.actors == 2 ? (subject == preferred ? visibleActors[1] : preferred) : nullptr;
    updateLighting(subject, partner, position, forward, right, cut, now);
}

void shutdown() {
    clear();
    publishCutsceneActive(false);
    g_cutsceneActivePublished = -1;
}

struct RegisterCutscenePhotography {
    RegisterCutscenePhotography() {
        if (plugin::GetGameVersion() != GAME_10EN)
            return;
        plugin::Events::initRwEvent += readSettings;
        plugin::Events::drawingEvent.before += update;
        plugin::Events::shutdownRwEvent.before += shutdown;
    }
} g_register;
}

void cutscene_photography::requestLighting(bool enabled) {
    g_lightingRequest.store(enabled ? LightingRequest::Enable : LightingRequest::Disable, std::memory_order_relaxed);
}
