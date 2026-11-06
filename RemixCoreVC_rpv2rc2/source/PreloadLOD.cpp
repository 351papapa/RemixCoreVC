#include "PreloadLOD.h"
#include "Config.h"
#include "CModelInfo.h"
#include "CStreaming.h"
#include "CBaseModelInfo.h"

#include <vector>
#include <cstdio>
#include <cstring>
#include <windows.h>

// ============================================================
// PreloadLODs
// ============================================================
// Ported from Project2DFX (SA LodLights) "[IDETweaker] PreloadLODs":
//   - collect every LOD model (VC names LOD models with a "lod" token:
//     LODlBd1, lodxrefhse1, LODMAIN_BODY, LODCARGOSHP03, BLOD_01, ...)
//   - request them with GAME_REQUIRED | KEEP_IN_MEMORY so they are
//     loaded once and never evicted -> their 2dfx lights (and the
//     native AddLight/RegisterCorona pipeline feeding RTXLights) stay
//     active everywhere instead of only near the player.
// Controlled by [CityLights] PreloadLODs in RTXLights.ini.
// ============================================================
static const int kStreamingGameRequired = 0x2;
static const int kStreamingKeepInMemory = 0x8;

// VC 1.0 streaming model slots (7951 total, incl. ~1450 TXD slots;
// fastman92 limit adjuster may extend the array but the used model
// count stays within this range for vanilla data).
static const int kMaxModelSlots = 7951;

static bool s_preloadLODsDone = false;

void PreloadLODs_Init()
{
    if (s_preloadLODsDone) return;
    s_preloadLODsDone = true;
    if (!g_preloadLODs) return;

    std::vector<int> lodModels;
    for (int i = 0; i < kMaxModelSlots; i++) {
        CBaseModelInfo* mi = CModelInfo::GetModelInfo(i);
        if (!mi) continue;
        const char* n = mi->m_szName;
        if (n[0] == '\0') continue;

        bool isLod = false;
        for (const char* p = n; p[0] && p[1] && p[2]; p++) {
            if ((p[0] | 0x20) == 'l' && (p[1] | 0x20) == 'o' && (p[2] | 0x20) == 'd') {
                isLod = true;
                break;
            }
        }
        if (!isLod) continue;
        if (!CStreaming::IsObjectInCdImage(i)) continue;

        lodModels.push_back(i);
    }

    char dbg[128];
    sprintf(dbg, "[PreloadLODs] %d LOD models found", (int)lodModels.size());
    OutputDebugStringA(dbg);

    if (lodModels.empty()) return;

    for (int idx : lodModels)
        CStreaming::RequestModel(idx, kStreamingGameRequired | kStreamingKeepInMemory);
    CStreaming::LoadAllRequestedModels(false);

    sprintf(dbg, "[PreloadLODs] requested %d LOD models", (int)lodModels.size());
    OutputDebugStringA(dbg);
}