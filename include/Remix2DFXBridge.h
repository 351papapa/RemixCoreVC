#pragma once
#include <stdint.h>
// Main game thread only. Caller owns buffers; no STL or game pointers cross ABI.
// There is intentionally no DAT/custom corona size in this interface.
// Copy(nullptr, capacity) returns total records. Copy(out, capacity) returns
// actual records written (at most capacity). No retained pointers to buffers.
struct Remix2DFXLampV1 {
    uint32_t id, entity, model, effect;
    float x,y,z, localX,localY,localZ;
    float coronaSize,pointRange,drawDistance;
    uint32_t rgba,active;
};
struct Remix2DFXApiV1 {
    uint32_t size,version,lampSize;
    uint32_t (__cdecl* Copy)(Remix2DFXLampV1*,uint32_t);
};
using GetRemix2DFXApiV1 = const Remix2DFXApiV1* (__cdecl*)(uint32_t);
static_assert(sizeof(Remix2DFXLampV1)==60,"Bridge ABI must remain fixed");

// Request version 2, fall back to 1. A provider returns the requested version.
// v1 effect is an original-effect index; only v2 interprets it as these flags.
// Traffic explicitly identifies a signal, independent of client DAT size/color.
// Non-traffic records use StateNA/TypeNA. Ordinary lamp scheduling stays client-owned.
constexpr uint32_t Remix2DFXEffect_Traffic    = 1u << 1;
constexpr uint32_t Remix2DFXEffect_Lit        = 1u << 0;   // 1 = lit this frame
constexpr uint32_t Remix2DFXEffect_StateShift = 8;         // 0 green / 1 yellow / 2 red
constexpr uint32_t Remix2DFXEffect_StateMask  = 0xFFu << Remix2DFXEffect_StateShift;
constexpr uint32_t Remix2DFXEffect_TypeShift  = 16;        // provider CTrafficLights::Type()
constexpr uint32_t Remix2DFXEffect_TypeMask   = 0xFFu << Remix2DFXEffect_TypeShift;
constexpr uint32_t Remix2DFXEffect_StateNA    = 3u;        // not a traffic light
constexpr uint32_t Remix2DFXEffect_TypeNA     = 0xFFu;

struct Remix2DFXTrafficV1 { uint32_t id,rgba; float x,y,z,size; };
struct Remix2DFXTrafficApiV1 {
 uint32_t size,version,lampSize;
 uint32_t (__cdecl* Copy)(Remix2DFXTrafficV1*,uint32_t);
};
using GetRemix2DFXTrafficApiV1=const Remix2DFXTrafficApiV1* (__cdecl*)(uint32_t);

static_assert(sizeof(Remix2DFXTrafficV1)==24,"Traffic ABI must remain fixed");
static_assert(sizeof(void*)==4,"Bridge is for the 32-bit game process");
static_assert(sizeof(Remix2DFXApiV1)==16 && sizeof(Remix2DFXTrafficApiV1)==16,"API ABI mismatch");
