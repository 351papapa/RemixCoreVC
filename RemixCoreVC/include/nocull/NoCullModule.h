#pragma once

namespace nocull {

// Complete runtime configuration. FlatWater360 and EnableLog are included so
// the panel can round-trip every NoCull-owned INI value; those two startup
// options are intentionally not hot-applied by applySettings().
struct RuntimeSettings {
    bool enabled = true;
    int rearRadius = 300;
    int scanRadius = 300;
    int nearScanRadius = 350;
    bool airborneTrimSupplemental = false;
    bool extraSectorScan = true;
    bool disableOcclusionInRadius = true;
    bool diagnostics = true;
    bool animateOffscreenPeds = true;
    int offscreenPedAnimRadius = 200;
    int buildingFrustumHorizontalDegrees = 120;
    bool nativeFrontVisibility = true;
    int reflectionLodRadius = 1000;
    int skylineLodRadius = 0;
    bool distanceRing = true;
    int innerModelRadius = 300;
    bool streamingRecovery = true;
    bool streamingRecoveryCutscenes = true;
    int cutsceneLodRadius = 1500;
    int cutsceneHdRadius = 600;
    bool buildingRayOcclusion = true;
    int buildingRayBudget = 64;
    float buildingRayBudgetMs = 2.0f;
    int buildingNearKeepRadius = 60;
    bool flatWater360 = true;
    bool enableLog = true;
};

// Installs the stable NoCull wrappers once. The master switch gates every
// runtime policy owned by NoCull; direct startup patches are handled below.
void install();
bool available();
bool enabled();
bool flatWaterActive();
bool buildingRayAvailable();
RuntimeSettings currentSettings();
void applySettings(const RuntimeSettings& settings);

// Re-read the in-memory runtime values after the shared INI session is
// reverted. Installation and executable patches remain unchanged.
void reloadSettings();

} // namespace nocull
