#pragma once

// ============================================================
// City-wide RTX lights, built from VCLodLights.dat definitions
// WITHOUT depending on the VCLodLights plugin.
//
// VCLodLights renders its distance coronas as sprites, and the
// sprite-capture path in RemixLights relies on the plugin calling
// CSprite::CalcScreenCoors before each sprite draw. Recent builds
// inline that projection, so the capture no longer fires.
//
// CityLights instead reads the .dat directly (per-model lamp
// offsets + world-anchored additional_coronas), attaches them to
// the building/object pools every frame, and submits them through
// the same Remix hash cache / GC as the native corona path.
// ============================================================

void CityLights_LoadDat();
void CityLights_Submit();
// Helicopter searchlight: reads the game's CHeli searchlight state from the
// vehicle pool and submits a rotating disk light (head -> ground spot).
// Independent of the .dat takeover; gated by [Searchlight] in RTXLights.ini.
void HeliSearchlight_Submit();

// True when CityLights is the active dat-driven light source (enabled, dat
// parsed, models resolved, takeover on). When active, the 2DFX capture path
// should stop emitting to avoid doubles.
bool CityLights_Active();
// Number of lamps CityLights currently tracks (for the frame debug log).
int  CityLights_Count();
// True when this frame's oricoord= relocation pass suppressed a native corona
// / pointlight at a marker's original position (it is replaced by a relocated
// dat light). Called from SubmitAll before emitting those sources.
bool CityLights_SuppressesCorona(unsigned int id);
bool CityLights_SuppressesPointLight(int index);