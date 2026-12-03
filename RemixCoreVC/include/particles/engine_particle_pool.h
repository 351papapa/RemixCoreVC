#pragma once
#include <array>
#include <cmath>
#include "fountain_sources.h"
#include <cstdint>

namespace engineparticles {
struct PresetSpec {
    int type;
    float tint[3], opacity, sizeCm[2], life[2], rate, rise, gravity, range, mergeRadius;
};
constexpr PresetSpec specs[] = {
    {33, {.95f,.95f,.95f}, .32f, {22,110}, {1.5f,2.2f}, 14,35,-18,80,.75f},
    {57, {.16f,.16f,.16f}, .68f, {30,165}, {1.8f,2.8f}, 18,50,-18,80,.75f},
    {58, {.42f,.42f,.42f}, .48f, {30,130}, {1.3f,2.f}, 18,50,-18,80,.75f},
    {68, {.92f,.92f,.92f}, .20f, {25,65}, { .35f,.65f}, 12,18,6,50,.35f},
    {69, {.70f,.70f,.70f}, .55f, {65,240}, {1.4f,2.4f}, 32,40,10,50,.35f},
    { 4, {.78f,.68f,.48f}, .62f, {97.5f,330}, { .9f,1.6f}, 70,110,-55,50,.35f},
    // Dust accompanying WHEEL_DIRT; retain the original solid debris.
    { 3, {.34f,.27f,.16f}, .52f, {35,120}, { .5f,.9f}, 42,95,-100,40,.35f},
    // Water droplets, ground downwash, and water downwash mist.
    {47, {.95f,.98f,1.f}, .65f, {150,375}, {.35f,.7f}, 55,600,-480,65,.45f},
    {55, {1.f,1.f,1.f}, .32f, {96,300}, {.7f,1.3f}, 22,220,-25,70,1.f},
    {31, {.90f,.95f,1.f}, .26f, {108,336}, {.65f,1.2f}, 26,260,-35,70,1.f},
    {15, {1.f,.8f,.4f}, 1.f, {45,45}, {.045f,.045f}, 0,0,0,65,.3f},
    {16, {1.f,.8f,.4f}, 1.f, {45,45}, {.045f,.045f}, 0,0,0,65,.3f},
    {17, {.7f,.7f,.7f}, .22f, {14,55}, {.3f,.6f}, 220,50,12,65,.25f},
    {18, {.7f,.7f,.7f}, .22f, {14,55}, {.3f,.6f}, 220,50,12,65,.25f},
    {75, {.18f,.18f,.18f}, .45f, {27.5f,70}, {1.3f,2.f}, 240,8,4,100,.2f},
    {0, {1.f,.65f,.2f}, .9f, {7,3}, {.12f,.3f}, 350,450,-500,65,.15f},
    {9, {.4f,.36f,.3f}, .8f, {18,10}, {.25f,.5f}, 240,220,-650,60,.15f},
    {39, {.9f,.95f,1.f}, .40f, {28,65}, {.25f,.5f}, 65,220,-550,50,.25f},
    {90, {.9f,.95f,1.f}, .55f, {65,160}, {.4f,.7f}, 40,360,-650,45,.25f},
    {6, {.75f,.45f,.45f}, .7f, {22,65}, {.2f,.45f}, 160,180,-350,60,.15f},
    {7, {.65f,.35f,.35f}, .6f, {12,32}, {.15f,.3f}, 120,120,-350,50,.12f},
    {8, {.8f,.5f,.5f}, .8f, {30,80}, {.25f,.55f}, 180,260,-450,60,.15f},
    {91, {.30f,.025f,.02f}, .20f, {30,95}, {.3f,.65f}, 90,35,-15,55,.2f},
    {1, {1.f,.75f,.3f}, .95f, {4,2}, {.12f,.24f}, 250,320,-550,40,.12f},
    {92, {.9f,.97f,1.f}, .5f, {30,75}, {.18f,.4f}, 350,180,-450,35,.18f},
    // Live fire core/smoke and native-event explosion presets.
    // Keep indices so later material/mesh hashes remain stable.
    {27, {1.f,.9f,.7f}, .7f, {55,180}, {.5f,.9f}, 150,65,12,65,.3f},
    {59, {.16f,.15f,.14f}, .35f, {65,300}, {1.2f,2.2f}, 10,65,8,65,.4f},
    // Rate must stay below the 128-particle capacity: Remix otherwise switches
    // to constant-count mode and refills the entire pool at every event.
    {42, {1.f,.95f,.85f}, .85f, {100,300}, {.45f,.75f}, 64,25,0,85,.5f},
    {43, {1.f,.95f,.85f}, .85f, {180,600}, {.7f,1.1f}, 64,55,0,100,.5f},
    {44, {1.f,.95f,.85f}, .85f, {100,350}, {.4f,.7f}, 64,35,0,90,.5f},
    {45, {1.f,.95f,.85f}, .85f, {150,550}, {.5f,.9f}, 64,45,0,100,.5f},
    {100, {1.f,.95f,.85f}, .9f, {120,1000}, {.8f,1.2f}, 30,40,0,110,.5f},
    {101, {.2f,.19f,.18f}, .5f, {200,1000}, {2.f,3.5f}, 40,130,0,110,.5f},
    {102, {1.f,.55f,.15f}, .9f, {5,2}, {.4f,.9f}, 160,650,-400,80,.2f},
    // Fountain droplets: narrow jets, authored velocity and gravity in cm/s.
    {103, {.92f,.97f,1.f}, .65f, {75,180}, {1.8f,2.6f}, 300,500,-981,65,.10f},
    {104, {.92f,.97f,1.f}, .60f, {60,150}, {1.4f,2.2f}, 270,500,-981,65,.10f},
    {105, {.92f,.97f,1.f}, .60f, {60,150}, {.45f,.8f}, 80,450,-480,55,.25f},
    // Burst-wheel road friction, exclusively from verified automobile/bike calls.
    {106, {1.f,.7f,.25f}, .95f, {5,2}, {.12f,.30f}, 180,320,-650,50,.12f},
    // Real rotor contact only; preserve tangent direction from the native event.
    {107, {1.f,.75f,.3f}, .95f, {7,3}, {.12f,.35f}, 240,450,-650,65,.15f},
    // Several seconds of spreading, softly shaded cloud for each TearGas source.
    {23, {1.f,1.f,1.f}, .37f, {90,670}, {5.f,7.f}, 13,80,-2,48,.01f},
};
inline bool usesSeparateFireTimeline(int type) {
    return type==27 || type==59;
}
inline bool isFlash(int type) { return type == 15 || type == 16; }
// Source context is required for shared helicopter particle IDs.
inline bool acceptsSource(int type, bool heliDownwash) {
    return !usesSeparateFireTimeline(type) && ((type != 55 && type != 31) || heliDownwash);
}
inline bool acceptsImpact(int type,bool bullet,bool chainsaw) {
    return type==0 ? bullet || chainsaw : type==1 ? chainsaw : type==9 ? bullet : true;
}
inline bool hidesNative(int type) {
    return type == 33 || type == 57 || type == 58 || type == 68 || type == 69 || type == 4 || type == 39 || (type>=42 && type<=45);
}
constexpr int presetCount = sizeof(specs)/sizeof(specs[0]);
constexpr int tearGasPreset = presetCount - 1;
static_assert(specs[tearGasPreset].type == 23, "The teargas preset must match the native particle ID");

struct TearGasSource {
    float x{}, y{}, z{}, distanceSq{};
};

struct TearGasSources {
    static constexpr unsigned capacity = 4;
    std::array<TearGasSource, capacity> entries{};
    uint32_t frame{};
    unsigned count{};

    void clear() { count = 0; }

    void observe(TearGasSource source, uint32_t currentFrame) {
        if (!std::isfinite(source.distanceSq)) return;
        if (frame != currentFrame) {
            frame = currentFrame;
            count = 0;
        }
        unsigned farthest = 0;
        for (unsigned i = 0; i < count; ++i) {
            const auto& entry = entries[i];
            const float dx = entry.x - source.x, dy = entry.y - source.y, dz = entry.z - source.z;
            // Native emits multiple particles at the exact canister origin each frame.
            // A small tolerance combines those events without merging adjacent canisters.
            constexpr float sameCanister = specs[tearGasPreset].mergeRadius;
            if (dx * dx + dy * dy + dz * dz < sameCanister * sameCanister) return;
            if (entry.distanceSq > entries[farthest].distanceSq) farthest = i;
        }
        if (count < entries.size()) {
            entries[count++] = source;
        } else if (source.distanceSq < entries[farthest].distanceSq) {
            entries[farthest] = source;
        }
    }
};

struct Emitter {
    float x{}, y{}, z{};
    uint32_t time{};
    int kind{-1};
    uint32_t frame{};
    float nx{}, ny{}, nz{1};
    uint8_t variant{};
    float launchSpeed{};
    bool hullLocalAzimuth{}; // Verified left/right hull event; do not add slot-random yaw.
    bool sternWash{};
    // Per-source width/height multiplier.  This is intentionally kept on the
    // short-lived emitter entry instead of mutating the shared particle
    // descriptor, so ordinary traffic and the other wheels remain unchanged.
    float sizeXScale{1.f}, sizeYScale{1.f};
};
// Short-lived source cache, not a pool of simulated particles. No allocations
// and no retained game pointers (vehicles can be destroyed or recycled).
struct Pool {
    std::array<Emitter, 96> entries{};
    uint32_t randomState{0x715ac439u};
    uint8_t nextVariant() {
        randomState ^= randomState << 13;
        randomState ^= randomState >> 17;
        randomState ^= randomState << 5;
        return uint8_t(randomState & 15);
    }
    void clear() { for (auto& e : entries) e.kind = -1; }
    void observe(int kind, float x, float y, float z, uint32_t now, uint32_t frame = 0, float vx = 0, float vy = 0, float vz = 1, bool hullLocalAzimuth = false, bool sternWash = false) {
        if (kind < 0 || kind >= presetCount) return;
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return;
        Emitter* free = nullptr;
        Emitter* nearest = nullptr;
        float nearestSq = specs[kind].mergeRadius * specs[kind].mergeRadius;
        for (auto& e : entries) {
            if (e.kind < 0 || uint32_t(now - e.time) > 150 ||
                (e.kind >= 10 && !isFlash(specs[e.kind].type) && e.frame != frame)) {
                if (!free) free = &e;
                continue;
            }
            const float dx = x-e.x, dy = y-e.y, dz = z-e.z;
            const float d = dx*dx + dy*dy + dz*dz;
            if (e.kind == kind && e.hullLocalAzimuth == hullLocalAzimuth && e.sternWash == sternWash && d < nearestSq) { nearest = &e; nearestSq = d; }
        }
        auto* e = nearest ? nearest : free;
        if (e) {
            const uint8_t variant = isFlash(specs[kind].type) ?
                (nearest && nearest->frame == frame ? nearest->variant : nextVariant()) : 0;
            *e = {x, y, z, now, kind, frame};
            e->variant = variant;
            e->hullLocalAzimuth = hullLocalAzimuth;
            e->sternWash = sternWash;
            const float len = std::sqrt(vx*vx + vy*vy + vz*vz);
            if(isFountain(specs[kind].type)) e->launchSpeed=fountainSpeed(len);
            if (std::isfinite(len) && len > .00001f) {
                e->nx = vx/len; e->ny = vy/len; e->nz = vz/len;
            }
        }
    }
};
// A cached location is not permission to keep emitting. Only this game frame
// may spawn; live GPU particles continue independently after their source ends.
inline bool emitsThisFrame(const Emitter& e, uint32_t frame) {
    return e.kind >= 0 && e.frame == frame;
}
inline bool shouldSubmit(const Emitter& e, uint32_t now, uint32_t frame) {
    return e.kind >= 0 && (isFlash(specs[e.kind].type) ?
        uint32_t(now-e.time) < 45 : emitsThisFrame(e, frame));
}
// Uniform lifetime samples; both ends are transparent, with a gentle tail.
constexpr float alphaEnvelope[9] = {0, .72f, 1, .90f, .74f, .53f, .32f, .12f, 0};
// Authored centimetres, not VC world metres. Shader multiplies by sceneScale.
}
