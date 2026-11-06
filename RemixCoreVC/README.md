# Unified RemixCoreVC

The Win32 `Release GTA-VC` target builds one `RemixCoreVC.asi`. It includes
WorldMesh, DFF capture, Vegetation IPL, native WaterAdjust, the NoCull
visibility/LOD extension and texture hash recording in addition to the existing
Core modules. WorldMesh calls the Core material services directly; the sibling
WorldMesh, DFF and NoCull source directories remain build inputs, not additional
runtime plugins.

Deploy this ASI with the existing plugin dependencies. Remove these standalone
ASIs from the game's loading directory after backing them up:

- `WorldMeshVC.asi`, `DffCapture.asi`, `WaterAdjust.asi`, `hashv2.asi`
- `GTAVC_NoCull_MVL.asi`
- `SunFlareSuppressVC.asi` and `StreamingToggle.asi` are retired, not embedded.

Do not load a standalone VegetationIPL ASI alongside the embedded module.
Existing `VCRTXRemix` configuration files are retained.

## Settings panel

Press **F10** to open the Core panel. Chinese text uses Windows **SimHei**
(`%WINDIR%/Fonts/simhei.ttf`); no bundled font or ELF file is required.

- **DFF Capture**: choose a single model or an inclusive ID range. Editing a
  single model's ID or DFF name resolves the other field. Names are
  case-insensitive and may include `.dff`. Capture starts only with the button.
  Vehicles and character models are supported.
  Explicit requests include models even when the standalone configuration says
  SkipExisting or SkipVehicles. Pause, resume and next-mesh controls are in the
  same page. The panel reports output and runtime observer
  availability. Geometric inventory alone is not a successful runtime hash.
- **Vegetation IPL**: enable/disable, density and model-name exclusions preview
  immediately. Exclusions match case-insensitive substrings; comma, semicolon
  and newline separators are accepted. Save/Revert uses the existing panel
  session. Density selects a stable subset and keeps near/LOD visibility
  consistent. Hidden entities remain allocated for live restoration; density is
  not a memory-release control. Configuration is in
  `VegetationIPL.ini [Settings]`: `Enabled`, `Density` (0–1), and
  `DensityExemptModels`.
- **Water interaction**: native water controls read `WaterWaves.ini [Water]`
  (`WalkDist`, `BoatDist`, `WaveHeightMul`, `UVSpeedMul`). These adjust the
  original game's water independently of WaterLab. The panel's session-only
  reduction switch controls the wave distance for the current game session.
- **Frustum, LOD and streaming**: the NoCull page replaces hand-editing
  `GTAVC_NoCull_MVL.ini`. Its master switch disables every runtime NoCull
  policy at once: frustum expansion, paired LOD retention, distance-ring
  policy, supplemental scans, native occlusion bypass, asynchronous streaming,
  building-ray occlusion, off-screen ped animation and diagnostics. Wrappers
  and call sites remain installed but fall back to original game behavior; they
  are not hot-uninstalled.

  The page exposes all `[Culling]` values: `Enabled`, `RearRadius`, `ScanRadius`,
  `NearScanRadius`, `ExtraSectorScan`, `DisableOcclusionInRadius`,
  `Diagnostics`, `AnimateOffscreenPeds`, `OffscreenPedAnimRadius`,
  `BuildingFrustumHorizontalDegrees`, `NativeFrontVisibility`,
  `ReflectionLodRadius`, `DistanceRing`, `InnerModelRadius`,
  `StreamingRecovery`, `StreamingRecoveryCutscenes`, `CutsceneLodRadius`,
  `CutsceneHdRadius`, `BuildingRayOcclusion`, `BuildingRayBudget`,
  `BuildingRayBudgetMs`, `BuildingNearKeepRadius` and `FlatWater360`, plus
  `[GTAVC_NoCull_MVL] EnableLog` from the same file. `ReflectionLodRadius`
  retains paired building LODs behind the camera without changing camera FOV,
  the camera far plane or global draw distance.

  All runtime policy controls apply to the current session. `FlatWater360`
  directly changes executable code and `EnableLog` controls a startup log
  handle, so both are explicitly restart-required. At launch, an off master
  switch suppresses `FlatWater360` installation.
- **Texture Hash**: automatic recording starts off for each game session.
  Enter a TXD name and press the adjacent Record button for an independent
  request. Hashes come from Remix's texture API. See
  [the recorder details](docs/texturehash/README.md) for output, bounded work and
  asynchronous TXD loading behavior.

Native hooks and addresses target VC 1.0 EN. Unsupported texture-streaming
layouts fail visibly without requesting an unverified model ID. Manual capture
and recording tasks communicate through game-thread queues and UI snapshots.

## Build and checks

Build `RemixCoreVC.vcxproj` with MSBuild, `Configuration=Release GTA-VC`,
`Platform=Win32`, and `PLUGIN_SDK_DIR` pointing to the full plugin-sdk checkout.
The generated project supports overriding `OutDir` and `IntDir`.

Focused checks live in the DFF selection tests, Core vegetation density/settings
tests, WorldMesh embedded service tests, and TextureHash policy tests. Actual
Remix API and RenderWare behavior also require a game smoke test.
