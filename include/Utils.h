#pragma once

#include "Config.h"
#include <string>

// MinHook
bool LoadMinHook();
bool CreateAndEnableHook(void* target, void* detour, void** original, const char* name);

// Hash
uint64_t HashAddLight(int i, float x, float y, float z);
uint64_t HashCorona(unsigned int id);
uint64_t HashCoronaDisk(unsigned int id);
uint64_t Hash2DFX(uint32_t id);
uint64_t HashCityLight(uintptr_t ent, int idx);
uint64_t HashCityCorona(int idx);
uint64_t HashSearchlight(uintptr_t ent);

// DAT file
std::string FindDatPath();
void LoadDatFile();
void BuildAdditionalCoronaDB();
float LookupAdditionalCoronaSize(float wx, float wy, float wz);

// 2DFX module detection
void Find2DFXModuleRange();

// Dedup helpers
bool NearAL(float x, float y, float z);
bool NearNativeCorona(float x, float y, float z);
bool NearValidNativeCorona(float x, float y, float z);