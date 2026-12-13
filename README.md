# RemixCore VC

English · [简体中文](README.zh-CN.md)

RemixCoreVC is the game-side plugin for GTA Vice City Remix Plus. It reads game state, sends lighting and material data to Remix, and provides in-game settings through the F10 panel.

Companion Runtime: [351papapa/dxvk-remix](https://github.com/351papapa/dxvk-remix)

## Controls

- `F10` opens or closes the RemixCore settings panel.
- `Esc` closes the settings panel.
- `F5` toggles map vegetation.
- Most changes appear immediately. Save from the panel to keep them between sessions.
- Reset All to Defaults stages the default settings. Save to write them to the configuration file.

## Modules

### Core runtime

The core manages the plugin lifecycle, game events, Remix API initialization and recovery, configuration paths, log directories, and commands shared by modules. It also handles world changes, transitions between interiors and exteriors, and state restoration after a game restart.

### Settings panel

The in-game ImGui panel has pages for scene lighting, coronas and light sources, vehicles and lights, water interaction, sky and celestial bodies, weather, particle effects, rendering modes, view frustum and LOD, Vegetation IPL, DFF Capture, and Texture Hash. Native IPL and logging have dedicated pages. All pages share the save, restore, and unsaved changes controls.

### Lighting

The plugin manages and extends city lights, streetlights, traffic lights, vehicle lights, coronas, spotlights, stadium lights, and window lighting. Settings cover intensity, radius, color, spot shaping, volumetric lighting, visible light sources, signs, and vehicle lights. Light culling and ray-traced occlusion help control rendering cost. The Scene Lights, Coronas and Light Sources, and Vehicles and Lights pages provide the related controls.

Native sphere lights and distant traffic lights can reuse a visible light handle when their position, color or radius changes. The plugin checks for bridge support and preserves the first draw of each lighting pass. Set `UpdateVisibleSpheres=0` in `[RTXLights.Lights]` to use the original submission path.

The lighthouse spotlight follows the rotation of the original `od_lightbeam` model (ID 3101). With a Runtime that supports its local volumetric beam, the default reach is 450 m and `VolumetricScale` defaults to 192. Set `ConeHalfAngle` under `[RTXLights.Lighthouse]` in `RemixCore.ini` to adjust its width. The default half-angle is 6°, giving a 12° full cone. The plugin hides the original beam mesh and suppresses the native lighthouse glare corona on frames where it submits the RTX spotlight, while keeping IDE and DAT files intact.

`RemixLodLights.dat` supports `@spot`, `@volumetric`, and `@clubspot` tags (including club strobe mode). Additional Gobo-shaped spotlights include the police helicopter searchlight (`[RTXLights.Searchlight]`) and the first-person aiming tactical spotlight (`[RTXLights.AimSpotlight]`).

### Vehicles

This module handles vehicle light nodes, texture-switched lights, headlights (with Gobo shaping and orientation corrections), taillights, brake and reverse lights, fog lights, turn signals, hazard lights, emergency lights, taxi lights, license plate lights, and additional physical lights. It binds lights to damageable parts, supports trailers and custom MVL models, hides zero-alpha rotor atomics during vehicle rendering to prevent RTX coplanar clipping, and handles exhaust flames, exhaust smoke, tire smoke, and other vehicle particles.

### Particle effects

The plugin converts native particles and custom effects into meshes, materials, and emissive data that Remix can render. Effects include fire, multi-layer GPU explosions, conformal Molotov spilled-petrol ground puddles, emissive bullet tracers, 3-layer fire hydrant jets/splashes/mist, smoke, sparks, blood, splashes, dust, tire smoke, exhaust, and muzzle effects. A global distance limit and per-effect brightness, opacity, size, and visibility distance are configurable.

RemixCoreVC also renders soft white Airtrain contrails from the game's flight paths with world-space depth submission. The effect fades in beyond 120 world units in clear daylight and checks world occlusion. Its settings are in `[AirtrainContrails]` in `RemixCore.ini`. If upgrading from the standalone add-on, remove `AirtrainContrails.asi` from the game directory. Keys missing from the unified section can still be read from the former INI.

### Rendering and materials

This module corrects material color, roughness, vehicle paint clearcoat, and post-processing state in Remix. It also handles rain wetness, interior and exterior material differences, color shifts, 2DFX size, and clearing stale Remix texture hashes when the VC texture pool reuses a D3D object. The Rendering Mode page selects how WorldMesh submits geometry.

### Sky, sun, and moon

The plugin synchronizes game time with the Remix sky, sun, and moon. It supports sky modes, transition settings, skyboxes, horizon sun feathering, sunset disk glow blending, publishing native `SunCorona` RGB for optional NUMOS Dust Tint, and controls for celestial intensity, angular diameter, azimuth, and elevation. Time-jump detection and smoothing keep the sky in sync during cutscenes and after loading a save.

### Weather and world state

The plugin sends Vice City weather types, rain intensity, interiors, and world changes to Remix. The weather module manages transition timing, wetness, surface roughness, puddles, and wetness tags. The world-state module tells Remix to refresh the environment when the player changes areas.

With a compatible Runtime, rain intensity updates independently of draw state, vegetation and lens-rain snapshots are queued per frame, and the screen-droplet query can return without waiting for the renderer's command stream to finish. Weather presets, screen droplets, and wet surface effects remain active.

### Water

The plugin provides native water adjustments and WaterLab extensions. It supports wave distance and height for walking and boats, texture flow, ocean waves, shoreline foam, wakes, footstep splashes, and GPU water data. These settings are available on the Water Interaction page.

### Vegetation IPL

This module loads and manages the map's vegetation IPL files, models, and textures. It controls visibility, density, and exclusions. Near and LOD instances use the same visibility decision, and disabling vegetation stops the corresponding instances from being created. It has a dedicated settings page and the `F5` shortcut.

### Native IPL

Native map placements can be managed by IPL file. The F10 Native IPL page lists the entries that can be searched and toggled. After saving, the panel identifies settings that take effect after a world reload or game restart.

### WorldMesh

WorldMesh submits world buildings and skinned meshes to Remix. It supports native and retained rendering modes, multi-surface paired GPU skinning, material caching, draw observation, and stable skin identities. DFF Capture can include stable character and vehicle mesh keys in replacement lists.

### View frustum, LOD, and streaming

This module extends visibility in front of, behind, and to the sides of the camera. It preserves paired building LODs and restores distant models and cutscene assets. It supports a wider frustum, inner-ring streaming, asynchronous requests, native occlusion bypass, ray-traced building occlusion, off-screen character animation, 360-degree water, and distance rings. The settings panel provides a master switch and individual controls.

With `StaticSectorTrickle=8` (the default) in `[GTAVC_NoCull_MVL.Culling]`, the supplemental outdoor scan refreshes one of eight groups each frame. An offscreen static object qualifies once it has been submitted on consecutive frames and WorldMesh confirms that all its opaque groups can stay visible at the same transform. For eligible native objects in the player's reflection radius, the game can reuse a verified visibility result and still draws the object every frame. Set `NativeSectorVisibilityReuse=0` to disable this shortcut. Visible objects and interiors use the regular scan. Set `StaticSectorTrickle=0` and restart the game to restore the full supplemental scan outdoors.

### DFF Capture

DFF Capture displays DFF meshes one at a time for a model or range of model IDs. It records materials, draw calls, and Runtime hashes. Character meshes also produce a stable skin hash for replacement assets. Capture can be started, paused, resumed, advanced to the next mesh, or stopped. Each session writes its results to JSON.

### Texture Hash

The module uses the Remix Runtime texture interface to record TXD names, texture names, dimensions, and hashes. It supports manual requests and automatic scanning. A bounded queue avoids blocking the game thread. The logger checks existing CSV entries by texture identity and merges repeated successful captures.

### Logging

The F10 Logging page manages diagnostics across modules. It shows which settings take effect immediately after saving and which require restarting the game.

### Remix API and compatibility

The plugin wraps the Remix API, GPU water extension, and game bridge interfaces. It manages API versions, available entry points, material state, instance submission, and fallback behavior for unsupported versions.

## Build

Use a Visual Studio MSVC toolchain that supports v145, the Windows SDK, and a Plugin SDK with a built x86 `plugin_vc.lib`. Set the Plugin SDK path before building.

```powershell
$env:PLUGIN_SDK_DIR = '<full path to plugin-sdk>'
.\build.ps1
```

You can also pass `-PluginSdkDir '<full path to plugin-sdk>'` to `build.ps1`. The script looks up MSBuild automatically. Use `-MSBuild` to supply a specific executable.

The build outputs `build\bin\RemixCoreVC.asi`.

## Install

1. Copy `RemixCoreVC.asi` into the game directory.
2. Copy `RemixCoreVC/config/RemixCore.ini` to `<game directory>\VCRTXRemix\RemixCore.ini`. If a configuration already exists, keep it and use the template to add any missing settings. When upgrading, carry over your settings into the corresponding sections before launching the game.
3. Copy the contents of `RemixCoreVC/assets/VCRTXRemix/Textures` to `<game directory>\VCRTXRemix\Textures`.
4. For the club spotlights, copy `RemixCoreVC/assets/VCRTXRemix/ClubSpotlights.csv` to `<game directory>\VCRTXRemix`.

Particle textures and stadium LED albedo and emissive textures load from the game's texture directory. Install the stadium LED Remix material definitions in `<game directory>\rtx-remix\mods\RTXLights_StadiumLED`.

Installations that use corona cards or a custom pickup star also need `lens_flare_identity.dds`, `rtx_pickup_star.txd`, and their Remix materials. The plugin loads these assets from the game's `VCRTXRemix\Textures` directory.

Source files are in `RemixCoreVC/source`, headers are in `RemixCoreVC/include`, and module documentation is in `RemixCoreVC/docs`.

## Configuration

RemixCoreVC stores its lighting, vehicle lights, sky brightness, particles, water, DFF Capture, WorldMesh, Vegetation IPL, Native IPL, NoCull/LOD, and logging settings in `VCRTXRemix\RemixCore.ini`. Section names keep their original module prefixes.

```ini
[RTXLights.SunMoon]
[RTXLights.Lighthouse]
[VehLightsRTX.RTXLights]
[DffCapture.Capture]
[WorldMeshVC.WorldMesh]
[VegetationIPL.Settings]
[NoIPL.Settings]
[GTAVC_NoCull_MVL.Culling]
[PluginLogging.DffCapture]
```

Configuration migration fills missing settings and keeps values already in `RemixCore.ini`.

Use the F10 Logging page to manage module diagnostics. `Measure` under `[WorldMeshVC.Validation]` controls WorldMesh frame measurement. The plugin keeps the three most recent measurement CSV files.

`WeatherConfig.ini`, `VCBenchmark.ini`, `StreamingToggle.ini`, proxy INI files, and settings owned by other standalone plugins stay in their own files.
