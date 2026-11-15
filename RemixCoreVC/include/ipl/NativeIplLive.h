#pragma once
#include "NoIplPolicy.h"
#include "NativeIplPatch.h"
#include <cstdint>
#include <string>
#include <vector>

namespace nativeipl::live {
struct RequestResult {
    bool accepted=false;
    uint64_t requestId=0;
    std::string error;
};
struct Snapshot {
    noipl::Policy applied;
    bool available=false, pending=false, busy=false;
    uint64_t requestedId=0, appliedId=0;
    uint64_t tracked=0, worldPresent=0, worldRemoved=0, invalidated=0;
    // Operations from the latest request, including partial transitions; not lifetime totals.
    // applied/appliedId above still identify the last fully completed policy.
    uint64_t removed=0, restored=0;
    bool resourceCountsKnown=false;
    uint64_t rwReleased=0, modelsReleased=0, txdsReleased=0;
    uint64_t resourcesShared=0, resourcesProtected=0;
    std::string status, error;
};
// UI-safe queue/snapshot. Acceptance is not completion; mutations run in pump.
RequestResult queuePolicy(const noipl::Policy&);
Snapshot snapshot();
// Current entity lookup verifies its pool token. Unknown entities are unaffected.
bool isSuppressed(const void*);
uint64_t recordId(const void*);
bool isRecordSuppressed(uint64_t);
bool isSourceSuppressed(const std::string&);
// Historical provider registration only: exact initial pointer/model and
// captured local-to-world transform; ambiguity returns zero. Not a live-pointer lookup.
uint64_t stableSourceRecordId(uintptr_t initialPtr,int model,float localX,float localY,float localZ,float worldX,float worldY,float worldZ);

// Host/game-thread integration, not UI entry points.
bool prepareHooks(std::vector<patch::Edit>&,std::string& error);
void activate(const noipl::Policy&);
void pump();
uint64_t beginPlacement(const std::string& sourceKey,const char* rawLine,int model);
void bindPlacement(uint64_t record,void* entity);
void finishPlacement(uint64_t record);
void noteUntrackedPlacement(const std::string& sourceKey,void* entity);
} // namespace nativeipl::live
