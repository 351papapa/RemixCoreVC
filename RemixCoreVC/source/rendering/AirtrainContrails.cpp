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
#include "RenderWare.h"
#include "bridge_remix_api.h"
#include "plugin.h"

#include <charconv>
#include <cstdio>
#include <cstring>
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

    DWORD runtimePid() const { return runtimePid_; }

    void close() {
        runtimePid_ = 0;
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
        if (runtime_) runtimePid_ = pid;
        else close();
    }

    const volatile LONG* view_{};
    HANDLE runtime_{};
    DWORD runtimePid_{};
    DWORD nextAttempt_{};
};

RemixReady remixReady;

// Wire layout shared with the Runtime's depth-tested world ribbon pass.
struct RibbonVertex {
    float x, y, z, opacity;
};

struct RibbonPacket {
    volatile LONG sequence;
    DWORD tick;
    std::uint32_t vertexCount, indexCount;
    std::array<RibbonVertex, maxVertices> vertices;
    std::array<std::uint32_t, maxIndices> indices;
};
static_assert(sizeof(RibbonVertex) == 16);
static_assert(offsetof(RibbonPacket, vertices) == 16);
static_assert(offsetof(RibbonPacket, indices) == 16 + 3294 * 16);
static_assert(sizeof(RibbonPacket) == 16 + 3294 * 16 + 17280 * 4);

std::array<RibbonVertex, maxVertices> vertices;
std::array<std::uint32_t, maxIndices> indices;

struct Batch {
    unsigned vertexCount{}, indexCount{}, realTracks{}, distantTracks{};
};

class RibbonOutput {
public:
    bool publish(DWORD runtimePid, const Batch& batch) {
        if (runtimePid != pid_) close();
        if (!packet_ && (!batch.indexCount || !open(runtimePid))) return false;
        if (!batch.indexCount && !hasRibbon_) return false;

        InterlockedOr(&packet_->sequence, 1);
        packet_->tick = GetTickCount();
        packet_->vertexCount = batch.vertexCount;
        packet_->indexCount = batch.indexCount;
        if (batch.indexCount) {
            std::memcpy(packet_->vertices.data(), vertices.data(), batch.vertexCount * sizeof(vertices[0]));
            std::memcpy(packet_->indices.data(), indices.data(), batch.indexCount * sizeof(indices[0]));
        }
        InterlockedIncrement(&packet_->sequence);
        hasRibbon_ = batch.indexCount != 0;
        return hasRibbon_;
    }

    void clear() { publish(pid_, {}); }

    void close() {
        if (packet_) {
            clear();
            UnmapViewOfFile(packet_);
        }
        if (mapping_) CloseHandle(mapping_);
        packet_ = nullptr;
        mapping_ = nullptr;
        pid_ = 0;
    }

private:
    bool open(DWORD runtimePid) {
        if (!runtimePid) return false;
        wchar_t name[80]{};
        if (swprintf_s(name, L"Local\\Remix.DepthRibbon.v1.%lu", runtimePid) < 0) return false;
        mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(RibbonPacket), name);
        if (!mapping_) return false;
        packet_ = static_cast<RibbonPacket*>(MapViewOfFile(mapping_, FILE_MAP_WRITE, 0, 0, sizeof(RibbonPacket)));
        if (!packet_) {
            close();
            return false;
        }
        pid_ = runtimePid;
        return true;
    }

    RibbonPacket* packet_{};
    HANDLE mapping_{};
    DWORD pid_{};
    bool hasRibbon_{};
} ribbon;

bool project(Vec position, RwV3d& screen) {
    RwReal width{}, height{};
    return CSprite::CalcScreenCoors({position.x, position.y, position.z}, &screen, &width, &height, false)
        && std::isfinite(screen.x) && std::isfinite(screen.y) && std::isfinite(screen.z);
}

struct ProjectedStation {
    bool valid{};
    bool withinFrame{};
};

Batch build(const RwMatrix& camera, float width, float height, const Appearance& look, std::uint32_t now) {
    const auto& tracks = *reinterpret_cast<const std::array<Track, trackCount>*>(trackArray);
    Batch batch{};
    const Vec position = vector(camera.pos), right = vector(camera.right);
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
                const float offset = 2.0f * t - 1.0f;
                const Vec point = current.centre + across * offset;
                vertices[start + i * crossSamples + j] = {point.x, point.y, point.z,
                    fraction(opacity * profile(offset, current.separate))};
            }
        }
        const unsigned firstIndex = batch.indexCount;
        for (std::size_t begin = 0; begin + 1 < count;) {
            const std::size_t end = (std::min)(begin + subdivisions, count - 1);
            const auto first = projected.begin() + begin;
            const auto after = projected.begin() + end + 1;
            if (std::all_of(first, after, [](const auto& p) { return p.valid; }) &&
                std::any_of(first, after, [](const auto& p) { return p.withinFrame; })) {
                for (std::size_t i = begin; i < end; ++i) {
                    for (std::size_t j = 0; j + 1 < crossSamples; ++j) {
                        const auto a = start + i * crossSamples + j;
                        const auto b = a + crossSamples;
                        for (const auto vertex : {a, a + 1, b, a + 1, b + 1, b})
                            indices[batch.indexCount++] = static_cast<std::uint32_t>(vertex);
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
    std::fprintf(file, "pid=%lu frame=%u mode=%s real=%u distant=%u vertices=%u triangles=%u submitted=%u visibility=%.3f\n",
        GetCurrentProcessId(), CTimer::m_FrameCounter, mode, batch.realTracks, batch.distantTracks,
        batch.vertexCount, batch.indexCount / 3, unsigned(submitted), visibility);
    std::fclose(file);
}

void render() {
    if (!Scene.m_pCamera || CGame::currArea != 0) { ribbon.clear(); return; }
    if (!remixReady.ready()) { ribbon.clear(); log("native"); return; }
    const float hour = CClock::ms_nGameClockHours + CClock::ms_nGameClockMinutes / 60.0f;
    const auto channelAt = [](std::uintptr_t address) { return fraction(native<int>(address) / 256.0f); };
    const Colour sky{channelAt(skyTop[0]), channelAt(skyTop[1]), channelAt(skyTop[2])};
    const auto look = appearance(native<float>(fogginess), native<float>(cloudCoverage), native<float>(rain), native<float>(wind), sky, hour);
    if (look.visibility <= 0.006f) { ribbon.clear(); log("weather-or-night", {}, look.visibility); return; }
    RwFrame* frame = RwCameraGetFrame(Scene.m_pCamera);
    const RwMatrix* matrix = frame ? RwFrameGetLTM(frame) : nullptr;
    const RwRaster* raster = RwCameraGetRaster(Scene.m_pCamera);
    if (!matrix || !raster) { ribbon.clear(); return; }
    const std::uint32_t now = static_cast<std::uint32_t>(CTimer::m_snTimeInMilliseconds);
    const Batch batch = build(*matrix, static_cast<float>(RwRasterGetWidth(raster)),
                              static_cast<float>(RwRasterGetHeight(raster)), look, now);
    const bool submitted = ribbon.publish(remixReady.runtimePid(), batch);
    log(batch.indexCount ? "remix-world-depth" : "empty", batch, look.visibility, submitted);
}

} // namespace

namespace airtrain_contrails {

void install() {
    static bool installed = false;
    if (installed || !plugin::IsGameVersion10en() ||
        reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)) != 0x400000u) return;
    // An upgrading installation may still have the original add-on loaded.
    if (GetModuleHandleW(L"AirtrainContrails.asi") || !readSettings()) return;
    plugin::Events::drawingEvent.before += render;
    installed = true;
}

void shutdown() {
    ribbon.close();
    remixReady.close();
}

} // namespace airtrain_contrails
