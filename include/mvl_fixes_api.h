#pragma once
#include <cstdint>
struct MVLFixesApiV1 {
    uint32_t size,version;
    bool (__cdecl* ready)();
    void (__cdecl* prepareVehicle)(CVehicle*);
    bool (__cdecl* allowMaterialChange)(RpAtomic*);
    void (__cdecl* applyVisibility)(CVehicle*);
    bool (__cdecl* subscribe)(void (__cdecl*)(CVehicle*));
    const char* (__cdecl* originalName)(RpAtomic*);
};
using MVLFixesGetApi=const MVLFixesApiV1*(__cdecl*)(uint32_t);
