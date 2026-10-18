#pragma once
#include <cstdint>

// Diagnostic context only; does not change Remix hashes or light ownership.
struct LightSourceContext {
    const char* source = "OTHER";
    const char* detail = "unclassified";
    uint64_t object = 0;
    int model = -1;
    int effect = -1;
};
class LightSourceScope {
    LightSourceContext previous;
public:
    LightSourceScope(const char* source, const char* detail, uint64_t object = 0,
                     int model = -1, int effect = -1);
    explicit LightSourceScope(uint64_t cachedHash);
    ~LightSourceScope();
    LightSourceScope(const LightSourceScope&) = delete;
    LightSourceScope& operator=(const LightSourceScope&) = delete;
};
