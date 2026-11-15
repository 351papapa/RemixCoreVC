#pragma once
#include "LightCullingMath.h"

enum class CityLightKind { Sphere, Disk, Rect, Distant };
constexpr bool CityLightParticipatesInCulling(CityLightKind kind) {
    return kind==CityLightKind::Sphere || kind==CityLightKind::Disk || kind==CityLightKind::Rect;
}
void LightCulling_LoadConfig(const char* path);
void LightCulling_BeginFrame();
bool LightCulling_CameraPosition(float& x, float& y, float& z);
bool LightCulling_Allow(uint64_t hash, float x, float y, float z, CityLightKind kind, bool moving = false);
void LightCulling_EndFrame();
void LightCulling_Submitted();

void LightCulling_RecordNative(int source, bool allowed);

// Last Allow call on the render thread; diagnostics only.
const char* LightCulling_LastReason();
const char* LightCulling_CameraSource();
