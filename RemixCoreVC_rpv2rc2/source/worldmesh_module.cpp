#include "WorldMeshModule.h"
// Reuse the maintained implementation with a host-owned lifecycle and direct
// Core calls. This translation unit has no Bootstrap or DllMain of its own.
#define REMIXCORE_EMBEDDED_WORLDMESH 1
#include "../../WorldMeshVC_rpv2rc2/WorldMeshVC.cpp"
