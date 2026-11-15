#pragma once
#include <cstddef>
#include <cstdint>
#include "CVector.h"
#include "rw/rwcore.h"

// VC 1.0: Plugin-SDK CCoronas.cpp aCoronas=0x815128; reVC Coronas.h
// CRegisteredCorona validates 0x68. SDK itself only forward-declares the class.
struct VCRegisteredCoronaView {
    CVector coors;
    uint32_t id, lastLOScheck;
    RwTexture* texture;
    float size, someAngle, drawDist, nearDist, heightAboveRoad;
    uint8_t red, green, blue, alpha, fadeAlpha;
    bool registeredThisFrame;
    int8_t flareType, reflection;
    uint8_t flags, padding35;
    int16_t prevX[6], prevY[6];
    uint8_t prevRed[6], prevGreen[6], prevBlue[6];
    bool hasValue[6];
    uint8_t padding66[2];
};
static_assert(sizeof(void*) == 4, "VC native corona view requires x86");
static_assert(sizeof(VCRegisteredCoronaView) == 0x68, "Native corona array stride");
static_assert(offsetof(VCRegisteredCoronaView, id) == 0x0C, "Native corona id");
static_assert(offsetof(VCRegisteredCoronaView, texture) == 0x14, "Native corona texture");
static_assert(offsetof(VCRegisteredCoronaView, size) == 0x18, "Native corona radius");
static_assert(offsetof(VCRegisteredCoronaView, alpha) == 0x2F, "Native corona alpha");
static_assert(offsetof(VCRegisteredCoronaView, fadeAlpha) == 0x30, "Native corona fade");
static_assert(offsetof(VCRegisteredCoronaView, flags) == 0x34, "Native corona flags");
static_assert(offsetof(VCRegisteredCoronaView, prevX) == 0x36, "Native corona streak history");
