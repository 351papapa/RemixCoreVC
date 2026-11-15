#pragma once
#include "LightCullingMath.h"
void LightRay_LoadConfig(const char* path);
void LightRay_BeginFrame(uint32_t now);
bool LightRay_Blocked(uint64_t hash, citycull::Vec camera, citycull::Vec light, float influence, bool moving = false);
void LightRay_EndFrame();

bool LightRay_DeferUnverified(uint64_t hash);

struct LightRayDebugState { bool exists=false, hasResult=false, blocked=false, pending=false, moving=false, autoMoving=false; uint32_t age=0; unsigned probeStep=0; };
LightRayDebugState LightRay_DebugState(uint64_t hash);
