#pragma once

#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace club_spotlights {

using Position = std::array<float, 3>;
using Color = std::array<uint8_t, 3>;

struct Row {
    int area, model, effect;
    Position anchor, origin, direction;
    Color color, outputColor;
    bool forceFlash;
};

inline bool FixtureArea(int area) {
    return area == 5 || area == 17;
}

inline float DistanceSquared(const Position& a, const Position& b) {
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

inline bool Match(const Row& row, int area, const Position& nativePosition, const Color& nativeColor) {
    constexpr float tolerance = 0.15f;
    return row.area == area && row.color == nativeColor &&
        DistanceSquared(row.anchor, nativePosition) < tolerance * tolerance;
}

inline bool FlashOn(const Row& row, uint32_t timeMs) {
    // Match the native FLASH1 phase spacing for constant/flickering fixtures.
    return !row.forceFlash || ((timeMs + uint32_t(row.effect) * 0x80u) & 0x200u) != 0;
}

inline bool ParseRow(std::string_view line, Row& row) {
    std::array<float, 19> values{};
    size_t count = 0;
    for (;;) {
        if (count == values.size()) return false;
        const size_t comma = line.find(',');
        auto token = line.substr(0, comma);
        const size_t first = token.find_first_not_of(" \t\r");
        if (first == token.npos) return false;
        token = token.substr(first, token.find_last_not_of(" \t\r") - first + 1);
        auto& value = values[count++];
        const auto result = std::from_chars(token.data(), token.data() + token.size(), value);
        if (result.ec != std::errc{} || result.ptr != token.data() + token.size() || !std::isfinite(value))
            return false;
        if (comma == line.npos) break;
        line.remove_prefix(comma + 1);
    }
    if (count != 15 && count != 18 && count != 19) return false;

    if ((values[0] != 5.f || values[1] != 4711.f) &&
        (values[0] != 17.f || values[1] != 4726.f)) return false;
    const auto byte = [](float value) { return value >= 0.f && value <= 255.f && std::floor(value) == value; };
    if (!byte(values[2]) || !byte(values[6]) || !byte(values[7]) || !byte(values[8]) ||
        (values[6] == 0.f && values[7] == 0.f && values[8] == 0.f)) return false;

    const Color nativeColor{uint8_t(values[6]), uint8_t(values[7]), uint8_t(values[8])};
    Color outputColor = nativeColor;
    if (count >= 18) {
        if (!byte(values[15]) || !byte(values[16]) || !byte(values[17]) ||
            (values[15] == 0.f && values[16] == 0.f && values[17] == 0.f)) return false;
        outputColor = {uint8_t(values[15]), uint8_t(values[16]), uint8_t(values[17])};
    }
    const bool forceFlash = count == 19 && values[18] == 1.f;
    if (count == 19 && values[18] != 0.f && !forceFlash) return false;

    Row parsed{int(values[0]), int(values[1]), int(values[2]),
        {values[3], values[4], values[5]}, {values[9], values[10], values[11]},
        {values[12], values[13], values[14]}, nativeColor, outputColor, forceFlash};
    const float normalLengthSquared = DistanceSquared(parsed.direction, {});
    if (normalLengthSquared < 0.81f || normalLengthSquared > 1.21f ||
        DistanceSquared(parsed.anchor, parsed.origin) > 0.36f) return false;
    const float normalLength = std::sqrt(normalLengthSquared);
    for (auto& coordinate : parsed.direction)
        coordinate /= normalLength;
    row = parsed;
    return true;
}

} // namespace club_spotlights
