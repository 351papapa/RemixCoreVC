#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vegetation_ipl {
bool available();
void reloadSettings();
void reloadEnabled(); // Compatibility with the previous environment page.

namespace density {
inline char lower(char ch) {
    return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + ('a' - 'A')) : ch;
}
inline std::vector<std::string> tokens(std::string_view text) {
    std::vector<std::string> result;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find_first_of(",;\r\n", start);
        if (end == text.npos) end = text.size();
        auto part = text.substr(start, end - start);
        const auto first = part.find_first_not_of(" \t");
        if (first != part.npos) {
            part = part.substr(first, part.find_last_not_of(" \t") - first + 1);
            std::string token(part);
            std::transform(token.begin(), token.end(), token.begin(), lower);
            if (std::find(result.begin(), result.end(), token) == result.end()) result.push_back(std::move(token));
        }
        start = end + 1;
    }
    return result;
}
inline std::string canonical(std::string_view text) {
    std::string result;
    for (const auto& token : tokens(text)) {
        if (!result.empty()) result += ',';
        result += token;
    }
    return result;
}
inline bool exempt(std::string_view model, const std::vector<std::string>& words) {
    for (const auto& word : words) {
        if (!word.empty() && std::search(model.begin(), model.end(), word.begin(), word.end(),
            [](char a, char b) { return lower(a) == lower(b); }) != model.end()) return true;
    }
    return false;
}
inline float clamp(float value) {
    return std::isfinite(value) ? (std::max)(0.0f, (std::min)(1.0f, value)) : 1.0f;
}
// Stable across frames, restarts and IPL load order. Identical placements share a decision.
inline float sample(std::string_view model, const float* transform, size_t count) {
    uint32_t hash = 2166136261u;
    for (char ch : model) { hash ^= static_cast<unsigned char>(lower(ch)); hash *= 16777619u; }
    for (size_t i = 0; i < count; ++i) {
        const float value = transform[i] == 0.0f ? 0.0f : transform[i];
        uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        for (unsigned shift = 0; shift < 32; shift += 8) { hash ^= (bits >> shift) & 255u; hash *= 16777619u; }
    }
    hash ^= hash >> 16; hash *= 0x7feb352du;
    hash ^= hash >> 15; hash *= 0x846ca68bu; hash ^= hash >> 16;
    return static_cast<float>(hash >> 8) / 16777216.0f;
}
inline bool visible(bool enabled, float amount, float rank, bool isExempt) {
    return enabled && (isExempt || rank < clamp(amount));
}
} // namespace density
} // namespace vegetation_ipl
