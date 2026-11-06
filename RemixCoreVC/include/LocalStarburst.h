#pragma once

#include <bridge_remix_api.h> // Supplies the Remix types for the 32-bit caller.
#include "remix/remix_local_starbursts.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace coronaboard {

enum class StarKind : uint32_t { Point, StreetSpot, Headlight, TailLight, OtherSpot, Rectangle };

inline float StarScreenFraction(StarKind kind, float emitterRadius, float configuredAngularSize) {
    if (kind == StarKind::Headlight) return configuredAngularSize;
    if (!std::isfinite(emitterRadius) || emitterRadius <= 0.f || !std::isfinite(configuredAngularSize)) return 0.f;
    // Vehicle signal bulbs reach the reference width at a quarter of a VC unit.
    const float referenceRadius = kind == StarKind::TailLight ? 0.25f : 1.f;
    return (std::min)(emitterRadius, referenceRadius) / referenceRadius * std::clamp(configuredAngularSize, 0.f, 1.f);
}

inline float StarDiskRadius(float x, float y) {
    if (!std::isfinite(x) || !std::isfinite(y) || x <= 0.f || y <= 0.f) return 0.f;
    return static_cast<float>(std::sqrt(double(x) * double(y))); // Equal-area circular radius.
}

inline bool StreetLampGroup(std::string_view group) {
    // Canonical VC IDE names, also used by the additional_coronas group comments.
    static constexpr std::string_view names[] = { "lamppost1", "lamppost2", "lamppost3", "mlamppost",
        "lampost_coast", "streetlamp1", "streetlamp2", "doublestreetlght1" };
    for (auto name : names) {
        if (name.size() == group.size() && std::equal(name.begin(), name.end(), group.begin(),
            [](char lower, char c) { return lower == ((c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c); }))
            return true;
    }
    return false;
}

inline StarKind CityStarKind(bool rectangle, bool disk, bool street) {
    if (rectangle) return StarKind::Rectangle;
    if (disk) return street ? StarKind::StreetSpot : StarKind::OtherSpot;
    return StarKind::Point;
}

// Resolve competing records by intensity and ID, including overlapping static
// DAT/entity sources. Never merge adjacent bulbs solely because their car is shared.
inline bool PreferStar(const remixapi_LocalStarburstSource& a, const remixapi_LocalStarburstSource& b) {
    return a.opacity != b.opacity ? a.opacity > b.opacity : a.sourceId < b.sourceId;
}

inline bool SameStar(const remixapi_LocalStarburstSource& a, const remixapi_LocalStarburstSource& b) {
    if (a.sourceId == b.sourceId) return true;
    if (a.kind != static_cast<uint32_t>(StarKind::StreetSpot) || a.kind != b.kind) return false;
    const float x = a.position[0] - b.position[0], y = a.position[1] - b.position[1], z = a.position[2] - b.position[2];
    return x*x + y*y + z*z < 0.0004f; // 2 cm, well below the spacing between actual lamp bulbs.
}

template<size_t Capacity>
struct StarBatch {
    remixapi_LocalStarburstSource records[Capacity];
    size_t count = 0;
    unsigned duplicates = 0, overflow = 0;

    void add(const remixapi_LocalStarburstSource& star) {
        for (size_t i = 0; i < count; ++i) {
            if (SameStar(records[i], star)) {
                if (PreferStar(star, records[i])) records[i] = star;
                ++duplicates;
                return;
            }
        }
        if (count < Capacity) {
            records[count++] = star;
            return;
        }
        ++overflow;
        auto weakest = std::max_element(records, records + count, PreferStar);
        if (PreferStar(star, *weakest)) *weakest = star;
    }
};

} // namespace coronaboard
