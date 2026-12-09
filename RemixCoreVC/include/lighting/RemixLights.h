#pragma once

#include "AreaVolumetric.h"
#include "Config.h"

bool InitRemixApi();
void ResetClubSpotlights();
void SubmitAll();

// Public wrappers used by the city-lights module (static EmitLight path).
void SubmitCityLight(uint64_t hash, float px, float py, float pz,
    float r, float g, float b, float radius, float volumetricScale, bool moving = false);
void SubmitCitySpotSphere(uint64_t hash, float px, float py, float pz,
    float r, float g, float b, float radius,
    float dirX, float dirY, float dirZ, float coneDeg, float coneSoft, float focusExp,
    float volumetricScale);
void SubmitTrafficSphere(bool& passHasSphereDraw, uint64_t hash, float px, float py, float pz,
    float cr, float cg, float cb, float radius, float volumetricScale);
void SubmitCityDiskLight(uint64_t hash, float px, float py, float pz,
    float r, float g, float b, const DiskPreset& preset, float volumetricScale);
const DiskPreset* FindDiskPresetPublic(uint8_t r, uint8_t g, uint8_t b);
void SubmitCityRectLight(uint64_t hash, float px, float py, float pz,
    float r, float g, float b, const RectPreset& preset, float volumetricScale);
const RectPreset* FindRectPresetPublic(float x, float y, float z);

// Helicopter searchlight: a white disk light at the heli head, re-oriented
// every frame toward the ground light spot. Position/direction changes above
// a small epsilon recreate the light; otherwise the cached handle is kept.
void SubmitSearchlightDisk(uint64_t hash, float px, float py, float pz,
    float dirX, float dirY, float dirZ, float radiance, float size,
    float coneDeg, float volumetricScale);
