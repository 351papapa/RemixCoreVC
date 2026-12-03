#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "AirtrainContrails.h"
#include "AirtrainContrailGeometry.h"
#include "CoreIniMigration.h"
#include "GameLogPath.h"
#include "VcPluginConfigPath.h"
#include "CClock.h"
#include "CGame.h"
#include "CScene.h"
#include "CSprite.h"
#include "CTimer.h"
#include "CWorld.h"
#include "RenderWare.h"
#include "bridge_remix_api.h"
#include "plugin.h"

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string_view>

namespace {
using namespace contrails;

// Vice City 1.0 EN native CPlaneTrails data and weather inputs.
constexpr std::uintptr_t trackArray = 0x9345A0;
constexpr std::uintptr_t fogginess = 0x94DDC0;
constexpr std::uintptr_t cloudCoverage = 0x974BE8;
constexpr std::uintptr_t rain = 0x975340;
constexpr std::uintptr_t wind = 0x97533C;
constexpr std::array<std::uintptr_t, 3> skyTop{0xA0CE98, 0xA0FD70, 0x978D1C};
constexpr wchar_t section[] = L"AirtrainContrails";

Settings settings;

template<typename T> T native(std::uintptr_t address) { return *reinterpret_cast<const T*>(address); }
Vec vector(RwV3d value) { return {value.x, value.y, value.z}; }

float readNumber(const std::filesystem::path& path, const wchar_t* key, float fallback, float minimum, float maximum) {
    wchar_t text[32]{};
    if (!coreini::readStringW(section, key, L"", text, static_cast<DWORD>(std::size(text)), path.c_str()))
        return fallback;
    wchar_t* end{};
    const float result = std::wcstof(text, &end);
    return end != text && *end == L'\0' && std::isfinite(result) ? std::clamp(result, minimum, maximum) : fallback;
}

bool readSettings() {
    wchar_t name[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, name, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return false;
    const auto gameRoot = std::filesystem::path(name).parent_path();
    const auto unified = gameRoot / L"VCRTXRemix" / L"RemixCore.ini";
    const auto legacy = vcconfig::path(gameRoot, L"AirtrainContrails.ini");
    const auto sourceFor = [&](const wchar_t* key) -> const std::filesystem::path& {
        return coreini::hasProfileValue(unified, section, key) ? unified : legacy;
    };
    const bool hasLegacy = coreini::legacyIniExists(legacy);
    settings = {};
    settings.enabled = coreini::readIntW(section, L"Enabled", hasLegacy ? 0 : 1, sourceFor(L"Enabled").c_str()) == 1;
    settings.diagnostics = coreini::readIntW(section, L"Diagnostics", 0, sourceFor(L"Diagnostics").c_str()) == 1;
    const auto& opacitySource = sourceFor(L"Opacity");
    const auto& brightnessSource = sourceFor(L"Brightness");
    settings.opacity = readNumber(opacitySource, L"Opacity", hasLegacy && opacitySource == legacy ? 0.42f : settings.opacity, 0.0f, 1.0f);
    settings.startWidth = readNumber(sourceFor(L"StartWidth"), L"StartWidth", settings.startWidth, 0.3f, 10.0f);
    settings.spread = readNumber(sourceFor(L"Spread"), L"Spread", settings.spread, 0.0f, 50.0f);
    settings.widthPerKm = readNumber(sourceFor(L"MinWidthPerKm"), L"MinWidthPerKm", settings.widthPerKm, 0.0f, 18.0f);
    settings.brightness = readNumber(brightnessSource, L"Brightness", hasLegacy && brightnessSource == legacy ? 1.40f : settings.brightness, 0.0f, 4.0f);
    return settings.enabled;
}

class RemixReady {
public:
    remixapi_Interface api{};

    bool ready() {
        if (view_ && WaitForSingleObject(runtime_, 0) != WAIT_TIMEOUT) close();
        const DWORD now = GetTickCount();
        if (!view_ && (!nextAttempt_ || static_cast<LONG>(now - nextAttempt_) >= 0)) {
            nextAttempt_ = now + 2000;
            open();
        }
        if (!view_) return false;
        // Draw the ribbon only while the separate RTX renderer is active.
        const auto status = static_cast<std::uint32_t>(*view_);
        constexpr std::uint32_t clockMask = (1u << 30) - 1;
        const auto age = (now - (status >> 2)) & clockMask;
        return (status & 3u) == 1u && age <= 500;
    }

    void close() {
        if (view_) UnmapViewOfFile(const_cast<const LONG*>(view_));
        if (runtime_) CloseHandle(runtime_);
        view_ = nullptr;
        runtime_ = nullptr;
    }

private:
    void open() {
        if (remixapi::bridge_initRemixApi(&api) != REMIXAPI_ERROR_CODE_SUCCESS || !api.GetGameValue) return;
        char name[96]{};
        std::uint32_t size = 0;
        constexpr std::string_view prefix = "Local\\RTXVC.RetainedWorld.v1.";
        if (api.GetGameValue("vc.api.retainedWorldMapping", name, sizeof(name), &size) != REMIXAPI_ERROR_CODE_SUCCESS ||
            size <= prefix.size() + 1 || size > sizeof(name) || name[size - 1] != '\0' ||
            !std::string_view(name, size - 1).starts_with(prefix)) return;
        DWORD pid = 0;
        const char* end = name + size - 1;
        const auto parsed = std::from_chars(name + prefix.size(), end, pid);
        if (parsed.ec != std::errc{} || !pid || parsed.ptr == end || *parsed.ptr != '.' || parsed.ptr + 1 == end) return;

        const HANDLE mapping = OpenFileMappingA(FILE_MAP_READ, FALSE, name);
        if (!mapping) return;
        view_ = static_cast<const volatile LONG*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, sizeof(LONG)));
        CloseHandle(mapping);
        if (view_) runtime_ = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (!runtime_) close();
    }

    const volatile LONG* view_{};
    HANDLE runtime_{};
    DWORD nextAttempt_{};
};

RemixReady remixReady;

std::array<RwIm2DVertex, maxVertices> vertices;
std::array<RwImVertexIndex, maxIndices> indices;

class RibbonRenderStates {
public:
    bool apply() {
        // Save all incoming values before changing any game render state.
        for (auto& state : states_) {
            if (!RwRenderStateGet(state.name, &state.previous)) return false;
        }
        for (const auto& state : states_) {
            ++changed_;
            if (!RwRenderStateSet(state.name, reinterpret_cast<void*>(state.value))) return false;
        }
        return true;
    }

    ~RibbonRenderStates() {
        while (changed_) {
            const auto& state = states_[--changed_];
            RwRenderStateSet(state.name, state.previous);
        }
    }

private:
    struct State {
        RwRenderState name;
        std::uintptr_t value;
        void* previous{};
    };
    std::array<State, 7> states_{{
        {rwRENDERSTATETEXTURERASTER, 0},
        {rwRENDERSTATEVERTEXALPHAENABLE, TRUE},
        {rwRENDERSTATESRCBLEND, rwBLENDSRCALPHA},
        {rwRENDERSTATEDESTBLEND, rwBLENDINVSRCALPHA},
        {rwRENDERSTATEZTESTENABLE, FALSE},
        {rwRENDERSTATEZWRITEENABLE, FALSE},
        {rwRENDERSTATECULLMODE, rwCULLMODECULLNONE},
    }};
    std::size_t changed_{};
};

struct Batch {
    unsigned vertexCount{}, indexCount{}, realTracks{}, distantTracks{}, visibilityChecks{};
};

RwUInt8 channel(float value) { return static_cast<RwUInt8>(fraction(value) * 255.0f + 0.5f); }

bool project(Vec position, RwV3d& screen) {
    RwReal width{}, height{};
    return CSprite::CalcScreenCoors({position.x, position.y, position.z}, &screen, &width, &height, false)
        && std::isfinite(screen.x) && std::isfinite(screen.y) && std::isfinite(screen.z);
}

bool sightClear(Vec camera, Vec target) {
    // The native LOS walks a bounded sector grid. Clip offshore endpoints inward
    // along the actual view ray, keeping the traversed sectors and height correct.
    constexpr float minX = WORLD_MIN_X + 0.25f, maxX = WORLD_MAX_X - 0.25f;
    constexpr float minY = WORLD_MIN_Y + 0.25f, maxY = WORLD_MAX_Y - 0.25f;
    if (!(camera.x >= minX && camera.x <= maxX && camera.y >= minY && camera.y <= maxY)) return false;
    const Vec step = target - camera;
    float end = 1.0f;
    if (target.x < minX) end = (std::min)(end, (minX - camera.x) / step.x);
    if (target.x > maxX) end = (std::min)(end, (maxX - camera.x) / step.x);
    if (target.y < minY) end = (std::min)(end, (minY - camera.y) / step.y);
    if (target.y > maxY) end = (std::min)(end, (maxY - camera.y) / step.y);
    const Vec limited = camera + step * end;
    return CWorld::GetIsLineOfSightClear({camera.x, camera.y, camera.z}, {limited.x, limited.y, limited.z},
                                        true, true, false, true, true, true, false);
}

struct ProjectedStation {
    Vec centre{};
    bool valid{};
    bool withinFrame{};
    int visibility{-1};
};

Batch build(const RwMatrix& camera, float width, float height, const Appearance& look, std::uint32_t now) {
    const auto& tracks = *reinterpret_cast<const std::array<Track, trackCount>*>(trackArray);
    Batch batch{};
    const Vec position = vector(camera.pos), right = vector(camera.right);
    const float screenZ = RwIm2DGetNearScreenZ();
    for (std::size_t track = 0; track < tracks.size(); ++track) {
        Samples stations{};
        const auto count = sample(tracks[track], now, stations);
        if (!count) continue;
        const std::size_t start = batch.vertexCount;
        std::array<ProjectedStation, maxStations> projected{};
        for (std::size_t i = 0; i < count; ++i) {
            const Station current = station(stations, i, count, track, now, position, right, settings, look);
            const Vec delta = current.centre - position;
            const float distance = std::sqrt(dot(delta, delta));
            if (distance < 120.0f) continue;
            const Vec across = current.side * current.halfWidth;
            RwV3d left{}, rightEdge{};
            if (!project(current.centre - across, left) || !project(current.centre + across, rightEdge)) continue;
            projected[i].centre = current.centre;
            projected[i].valid = true;
            // Allow screen-edge triangles to leave the raster normally.
            constexpr float border = 80.0f;
            projected[i].withinFrame = (std::max)(left.x, rightEdge.x) >= -border &&
                (std::min)(left.x, rightEdge.x) <= width + border &&
                (std::max)(left.y, rightEdge.y) >= -border &&
                (std::min)(left.y, rightEdge.y) <= height + border;
            const float opacity = settings.brightness * current.opacity * smooth((distance - 120.0f) / 90.0f);
            for (std::size_t j = 0; j < crossSamples; ++j) {
                const float t = static_cast<float>(j) / (crossSamples - 1);
                const RwUInt8 alpha = channel(opacity * profile(2.0f * t - 1.0f, current.separate));
                auto& vertex = vertices[start + i * crossSamples + j];
                RwIm2DVertexSetScreenX(&vertex, left.x + (rightEdge.x - left.x) * t);
                RwIm2DVertexSetScreenY(&vertex, left.y + (rightEdge.y - left.y) * t);
                RwIm2DVertexSetScreenZ(&vertex, screenZ);
                RwIm2DVertexSetRecipCameraZ(&vertex, 1.0f);
                RwIm2DVertexSetIntRGBA(&vertex, 255, 255, 255, alpha);
            }
        }
        const auto checkPoint = [&](std::size_t index) {
            auto& point = projected[index];
            if (point.visibility < 0) {
                ++batch.visibilityChecks;
                point.visibility = sightClear(position, point.centre) ? 1 : 0;
            }
            return point.visibility == 1;
        };
        const unsigned firstIndex = batch.indexCount;
        // Reuse checks at group boundaries. Both boundary rays must be visible
        // before drawing the group's interpolated station strips.
        for (std::size_t begin = 0; begin + 1 < count;) {
            const std::size_t end = (std::min)(begin + subdivisions, count - 1);
            const auto first = projected.begin() + begin;
            const auto after = projected.begin() + end + 1;
            if (std::all_of(first, after, [](const auto& p) { return p.valid; }) &&
                std::any_of(first, after, [](const auto& p) { return p.withinFrame; }) &&
                checkPoint(begin) && checkPoint(end)) {
                for (std::size_t i = begin; i < end; ++i) {
                    for (std::size_t j = 0; j + 1 < crossSamples; ++j) {
                        const auto a = start + i * crossSamples + j;
                        const auto b = a + crossSamples;
                        for (const auto vertex : {a, a + 1, b, a + 1, b + 1, b})
                            indices[batch.indexCount++] = static_cast<RwImVertexIndex>(vertex);
                    }
                }
            }
            begin = end;
        }
        if (batch.indexCount == firstIndex) continue;
        batch.vertexCount += static_cast<unsigned>(count * crossSamples);
        if (track < 3) {
            ++batch.realTracks;
        } else {
            ++batch.distantTracks;
        }
    }
    return batch;
}

void log(const char* mode, Batch batch = {}, float visibility = 0.0f, bool submitted = false) {
    if (!settings.diagnostics) return;
    static DWORD next{};
    const DWORD now = GetTickCount();
    if (next && static_cast<LONG>(now - next) < 0) return;
    next = now + 2000;
    const auto path = GameLogPathW(L"AirtrainContrails.log");
    FILE* file{};
    if (!*path || _wfopen_s(&file, path, L"a") || !file) return;
    std::fprintf(file, "pid=%lu frame=%u mode=%s real=%u distant=%u lineOfSight=%u vertices=%u triangles=%u submitted=%u visibility=%.3f\n",
        GetCurrentProcessId(), CTimer::m_FrameCounter, mode, batch.realTracks, batch.distantTracks, batch.visibilityChecks,
        batch.vertexCount, batch.indexCount / 3, unsigned(submitted), visibility);
    std::fclose(file);
}

void render() {
    if (!Scene.m_pCamera || CGame::currArea != 0) return;
    if (!remixReady.ready()) { log("native"); return; }
    const float hour = CClock::ms_nGameClockHours + CClock::ms_nGameClockMinutes / 60.0f;
    const auto channelAt = [](std::uintptr_t address) { return fraction(native<int>(address) / 256.0f); };
    const Colour sky{channelAt(skyTop[0]), channelAt(skyTop[1]), channelAt(skyTop[2])};
    const auto look = appearance(native<float>(fogginess), native<float>(cloudCoverage), native<float>(rain), native<float>(wind), sky, hour);
    if (look.visibility <= 0.006f) { log("weather-or-night", {}, look.visibility); return; }
    RwFrame* frame = RwCameraGetFrame(Scene.m_pCamera);
    const RwMatrix* matrix = frame ? RwFrameGetLTM(frame) : nullptr;
    const RwRaster* raster = RwCameraGetRaster(Scene.m_pCamera);
    if (!matrix || !raster) return;
    const std::uint32_t now = static_cast<std::uint32_t>(CTimer::m_snTimeInMilliseconds);
    const Batch batch = build(*matrix, static_cast<float>(RwRasterGetWidth(raster)),
                              static_cast<float>(RwRasterGetHeight(raster)), look, now);
    if (!batch.indexCount) { log("empty", batch, look.visibility); return; }
    RibbonRenderStates states;
    bool submitted = false;
    if (states.apply()) {
        constexpr RwUInt32 projectionState = 3; // D3DTS_PROJECTION
        std::array<float, 16> previousProjection{};
        constexpr std::array<float, 16> orthographicProjection{
            1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f,
        };
        RwD3D8GetTransform(projectionState, previousProjection.data());
        // These vertices already carry screen positions. Identify this one batch as
        // an orthographic overlay while keeping the real scene projection for later draws.
        if (RwD3D8SetTransform(projectionState, orthographicProjection.data())) {
            submitted = RwIm2DRenderIndexedPrimitive(rwPRIMTYPETRILIST, vertices.data(), batch.vertexCount,
                                                     indices.data(), batch.indexCount) != FALSE;
        }
        RwD3D8SetTransform(projectionState, previousProjection.data());
    }
    log("remix-screen", batch, look.visibility, submitted);
}

} // namespace

namespace airtrain_contrails {

void install() {
    static bool installed = false;
    if (installed || !plugin::IsGameVersion10en() ||
        reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)) != 0x400000u) return;
    // An upgrading installation may still have the original add-on loaded.
    if (GetModuleHandleW(L"AirtrainContrails.asi") || !readSettings()) return;
    plugin::Events::drawFontsEvent.after += render;
    installed = true;
}

void shutdown() {
    remixReady.close();
}

} // namespace airtrain_contrails
