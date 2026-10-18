#pragma once

// Ported from Project2DFX (SA LodLights) "[IDETweaker] PreloadLODs":
// after the game loads, force-request every LOD model with
// GAME_REQUIRED | KEEP_IN_MEMORY so LOD lights stay available
// city-wide without streaming pop-in / load stalls.
void PreloadLODs_Init();