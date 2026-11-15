#include "WorldMeshModule.h"
// Reuse the maintained implementation with a host-owned lifecycle and direct
// Core calls. This translation unit has no Bootstrap or DllMain of its own.
#define REMIX_CORE_HOST 1
#define REMIXCORE_EMBEDDED_WORLDMESH 1
#include "WorldMeshVC.cpp"
#undef REMIX_CORE_HOST
