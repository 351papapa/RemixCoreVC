#include "AirtrainContrailGeometry.h"

#include <cassert>
#include <cstdio>
#include <limits>

int main() {
    using namespace contrails;
    const Colour sky{0.46f, 0.64f, 0.92f};
    const auto clear = appearance(0.0f, 0.0f, 0.0f, 0.25f, sky, 13.0f);
    assert(clear.visibility > 0.90f);
    assert(appearance(0.0f, 0.0f, 0.0f, 0.25f, sky, 23.0f).visibility == 0.0f);
    assert(appearance(0.0f, 0.0f, 1.0f, 0.25f, sky, 13.0f).visibility == 0.0f);
    assert(appearance(0.75f, 0.0f, 0.0f, 0.25f, sky, 13.0f).visibility < 0.26f);

    constexpr std::uint32_t now = 48000u;
    Track track{};
    for (std::size_t i = 0; i < track.position.size(); ++i) {
        const auto x = static_cast<float>(i) * 90.0f;
        track.position[i] = {x, -x / 2.0f, 500.0f};
        track.timestamp[i] = now - 800u - static_cast<std::uint32_t>(i) * 1930u;
    }
    Samples path{};
    const std::size_t count = sample(track, now, path);
    assert(count == maxStations);
    assert(path[0].age == 0.0f && path[count - 1].age < 30.0f);
    for (std::size_t i = 1; i < count; ++i) {
        assert(path[i - 1].age < path[i].age && path[i - 1].position.x < path[i].position.x);
    }

    const Settings defaults{};
    const auto at = [&](std::size_t index, std::size_t id, Vec camera) {
        return station(path, index, count, id, now, camera, {1.0f, 0.0f, 0.0f}, defaults, clear);
    };
    const auto head = at(0, 0, {});
    const auto young = at(3, 0, {});
    const auto old = at(count - 1, 0, {});
    assert(head.opacity == 0.0f && young.opacity > 0.0f && old.opacity < young.opacity);
    assert(old.halfWidth > young.halfWidth && old.separate == 0.0f);
    assert(young.separate > 0.75f && at(3, 3, {}).separate == 0.0f);
    assert(at(3, 3, {12000.0f, 0.0f, 0.0f}).halfWidth > young.halfWidth);
    assert(profile(-1.0f, 0.5f) == 0.0f && profile(1.0f, 0.5f) == 0.0f);
    assert(profile(0.5f, 1.0f) > profile(0.0f, 1.0f));
    assert(profile(0.5f, 0.0f) < profile(0.0f, 0.0f));

    Track two{};
    two.timestamp[0] = now - 200;
    two.timestamp[1] = now - 2200;
    two.position[0] = {5.0f, 0.0f, 500.0f};
    two.position[1] = {0.0f, 0.0f, 500.0f};
    assert(sample(two, now, path) == subdivisions + 1);
    two.position[0].x = 1000.0f;
    assert(sample(two, now, path) == 0);
    two.position[0].x = std::numeric_limits<float>::quiet_NaN();
    assert(sample(two, now, path) == 0);
    two.position[0].x = 5.0f;
    two.timestamp[0] = 5;
    two.timestamp[1] = std::numeric_limits<std::uint32_t>::max() - 2000;
    assert(sample(two, 10u, path) == subdivisions + 1);
    std::printf("contrail geometry verified: six tracks, up to %zu vertices and %zu triangles in one indexed batch\n", maxVertices, maxIndices / 3);
}
