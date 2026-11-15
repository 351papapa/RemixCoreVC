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

// Dedicated per-light transition tracing is only for diagnostic builds.
// Compile every translation unit with /DREMIX_LIGHT_TRANSITION_TRACE=1 to enable.
#ifndef REMIX_LIGHT_TRANSITION_TRACE
#define REMIX_LIGHT_TRANSITION_TRACE 0
#endif
#if REMIX_LIGHT_TRANSITION_TRACE
void LightTraceNativeInput(uint32_t id,float x,float y,float z,unsigned r,unsigned g,unsigned b,unsigned alpha);
#else
inline void LightTraceNativeInput(uint32_t,float,float,float,unsigned,unsigned,unsigned,unsigned) {}
#endif
