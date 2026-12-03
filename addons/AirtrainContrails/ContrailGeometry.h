#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace contrails {
struct Vec {
    float x{}, y{}, z{};
    Vec operator+(Vec other) const { return {x + other.x, y + other.y, z + other.z}; }
    Vec operator-(Vec other) const { return {x - other.x, y - other.y, z - other.z}; }
    Vec operator*(float amount) const { return {x * amount, y * amount, z * amount}; }
};

inline float dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec cross(Vec a, Vec b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline Vec unit(Vec value, Vec fallback) {
    const float square = dot(value, value);
    return square > 0.0001f ? value * (1.0f / std::sqrt(square)) : fallback;
}
inline float fraction(float value) { return std::clamp(value, 0.0f, 1.0f); }
inline float smooth(float value) {
    const float t = fraction(value);
    return t * t * (3.0f - 2.0f * t);
}

inline constexpr std::size_t trackCount = 6;
inline constexpr std::size_t nativeSamples = 16;
inline constexpr std::size_t subdivisions = 4;
inline constexpr std::size_t maxStations = (nativeSamples - 1) * subdivisions + 1;
inline constexpr std::size_t crossSamples = 9;
inline constexpr std::size_t maxVertices = trackCount * maxStations * crossSamples;
inline constexpr std::size_t maxIndices = trackCount * (maxStations - 1) * (crossSamples - 1) * 6;

struct Track {
    std::array<Vec, nativeSamples> position;
    std::array<std::uint32_t, nativeSamples> timestamp;
};
static_assert(sizeof(Track) == 0x100 && offsetof(Track, timestamp) == 0xC0);
static_assert(maxVertices < 65536);

struct Settings {
    bool enabled{};
    bool diagnostics{};
    float opacity{0.42f};
    float startWidth{2.4f};
    float spread{17.0f};
    float widthPerKm{3.0f};
    float brightness{1.40f};
};

struct Colour { float r, g, b; };
struct Appearance { float visibility, wind; };

inline Appearance appearance(float fog, float clouds, float rain, float wind, Colour sky, float hours) {
    const float coverage = (std::max)({fog, clouds, rain});
    const float skyBrightness = (std::max)({sky.r, sky.g, sky.b});
    const float daylight = smooth((hours - 5.60f) / 2.0f) * smooth((20.75f - hours) / 2.4f);
    return {fraction((std::min)(1.0f - coverage, skyBrightness)) * daylight,
        fraction(wind)};
}

struct Sample { Vec position; float age; };
using Samples = std::array<Sample, maxStations>;

inline std::size_t sample(const Track& track, std::uint32_t now, Samples& output) {
    std::array<Sample, nativeSamples> history{};
    std::size_t count = 0;
    for (std::size_t i = 0; i < nativeSamples; ++i) {
        const auto age = now - track.timestamp[i];
        if (!track.timestamp[i] || age > 30000) break;
        const Vec position = track.position[i];
        if (!std::isfinite(dot(position, position))) break;
        const float seconds = i == 0 && age <= 2100 ? 0.0f : age * 0.001f;
        // Do not join a despawned path to a new spawn or draw across a native history gap.
        if (count) {
            const Sample& previous = history[count - 1];
            const Vec step = position - previous.position;
            if (seconds <= previous.age || seconds - previous.age > 4.25f || dot(step, step) > 420.0f * 420.0f) break;
        }
        history[count++] = {position, seconds};
    }
    if (count < 2) return 0;

    std::size_t used = 0;
    for (std::size_t i = 0; i + 1 < count; ++i) {
        const Sample a = history[i], b = history[i + 1];
        const Vec before = history[i ? i - 1 : i].position;
        const Vec after = history[(std::min)(i + 2, count - 1)].position;
        const Vec step = b.position - a.position;
        const Vec along = unit(step, {});
        const float length = std::sqrt(dot(step, step));
        // Use segment-scaled tangents so the moving head cannot overshoot a short new span.
        const Vec tangentA = unit(b.position - before, along) * length;
        const Vec tangentB = unit(after - a.position, along) * length;
        for (std::size_t j = 0; j < subdivisions; ++j) {
            const float u = static_cast<float>(j) / subdivisions;
            const float u2 = u * u, u3 = u2 * u;
            const Vec position = a.position + step * (3.0f * u2 - 2.0f * u3)
                + tangentA * (u3 - 2.0f * u2 + u) + tangentB * (u3 - u2);
            output[used++] = {position, a.age + (b.age - a.age) * u};
        }
    }
    output[used++] = history[count - 1];
    return used;
}

inline float noiseKnot(std::uint32_t knot, std::size_t track) {
    std::uint32_t hash = knot ^ (0x9E3779B9u * static_cast<std::uint32_t>(track + 1));
    hash ^= hash >> 16;
    hash *= 0x7FEB352Du;
    hash ^= hash >> 15;
    return static_cast<float>(hash & 0xFFFFu) / 32767.5f - 1.0f;
}

inline float noise(std::uint32_t time, std::size_t track) {
    constexpr std::uint32_t interval = 450;
    const auto knot = time / interval;
    const float a = noiseKnot(knot, track), b = noiseKnot(knot + 1, track);
    return a + (b - a) * smooth(static_cast<float>(time % interval) / interval);
}

inline float bell(float x) {
    const float value = fraction(1.0f - x * x);
    return value * value * value;
}

struct Station { Vec centre, side; float halfWidth, opacity, separate; };
inline Station station(const Samples& path, std::size_t i, std::size_t count, std::size_t track,
                       std::uint32_t now, Vec camera, Vec cameraRight, const Settings& settings,
                       const Appearance& look) {
    const Sample at = path[i];
    const Vec tangent = path[(std::min)(i + 1, count - 1)].position - path[i ? i - 1 : 0].position;
    const Vec lateral = unit({-tangent.y, tangent.x, 0.0f}, cameraRight);
    const auto stamp = now - static_cast<std::uint32_t>(at.age * 1000.0f);
    const float ripple = noise(stamp, track);
    const float drift = at.age * look.wind * 0.64f;
    const float turbulence = smooth(at.age / 7.0f) * ripple;
    const Vec centre = at.position + Vec{-0.86f * drift, -0.50f * drift, -0.19f * at.age}
        + lateral * (2.0f * turbulence);
    const Vec towardCamera = camera - centre;
    const float distance = std::sqrt(dot(towardCamera, towardCamera));
    const Vec side = unit(cross(tangent, towardCamera), cameraRight);
    const float width = settings.startWidth + settings.spread * std::sqrt(fraction(at.age / 30.0f));
    const float screenWidth = distance * settings.widthPerKm * 0.001f;
    const float half = 0.5f * (std::max)(width * (1.0f + 0.11f * turbulence), screenWidth);
    const float appear = smooth((at.age - 0.56f) / 1.0f);
    const float fade = fraction((30.0f - at.age) / 10.0f);
    const float density = settings.opacity * look.visibility * appear * fade
        * std::sqrt(settings.startWidth / width) * (0.89f + 0.11f * ripple);
    const float separate = track < 3 ? 1.0f - smooth((at.age - 0.9f) / 4.9f) : 0.0f;
    return {centre, side, half, density, separate};
}

inline float profile(float offset, float separate) {
    const float core = bell(offset);
    const float split = bell((offset - 0.43f) / 0.56f) + bell((offset + 0.43f) / 0.56f);
    return offset == -1.0f || offset == 1.0f ? 0.0f : core + (split - core) * separate;
}
} // namespace contrails
