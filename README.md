# RemixCore VC

English · [简体中文](README.zh-CN.md)

RemixCoreVC is the game-side plugin for GTA Vice City Remix Plus. It reads game state, sends lighting and material data to Remix, and provides in-game settings through the F10 panel.

Companion Runtime: [351papapa/dxvk-remix](https://github.com/351papapa/dxvk-remix) · Updates Manifest: [351papapa/VCRTXRemix-Updates](https://github.com/351papapa/VCRTXRemix-Updates) · Vehicle Compatibility: [351papapa/MVLFixes](https://github.com/351papapa/MVLFixes)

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

The plugin manages and extends city lights, streetlights, traffic lights, vehicle lights, coronas, spotlights, stadium lights, and experimental window lighting. Settings cover intensity, radius, color, spot shaping, volumetric lighting, visible light sources, signs, and vehicle lights. Light culling and ray-traced occlusion help control rendering cost. The Scene Lights, Coronas and Light Sources, and Vehicles and Lights pages provide the related controls.

Native sphere lights and distant traffic lights can reuse visible light handles when their position, color, or radius changes.

### Vehicles

This module handles vehicle light nodes, texture-switched lights, headlights (with Gobo shaping and orientation corrections), taillights, brake and reverse lights, fog lights, turn signals, hazard lights, emergency lights, taxi lights, license plate lights, and additional physical lights. It binds lights to damageable parts, supports trailers and custom MVL models, and handles exhaust flames, exhaust smoke, tire smoke, and other vehicle particles.

### Particle effects

The plugin converts native Vice City particles and custom game-side effects into meshes, materials, and emissive data for Remix. It handles fire, multi-layer explosions, reworked Molotov ground puddles and burning flames, bullet tracers, fire hydrant jets/splashes/mist, smoke, sparks, blood, splashes, dust, tire smoke, exhaust, and muzzle effects, with configurable global distance limits and per-effect brightness, opacity, size, and range.

### Rendering and materials

This module adjusts game-side material colors, alpha/cull states, interior/exterior differences, and 2DFX scaling. It also provides cutscene fill lighting and photography controls (idea inspired by [Gamination](https://github.com/Gamination)'s Vice City RTX Remix project) and reports cutscene state to the Runtime. The Rendering Mode page selects how WorldMesh submits geometry.

### Sky, sun, and moon

The plugin synchronizes Vice City's game clock, sun/moon directions, sky state, and time-jump transitions (such as cutscenes and save loads) with the companion Runtime, and exposes celestial and sky controls in the F10 panel.

### Weather and world state

The plugin reads Vice City's weather types, rain intensity, thunder/lightning bursts, rainbow state, interior/no-rain cull zones (including supplemental zones from `VCRTXRemix\ExtraNoRainZones.txt`), and world/save changes, and synchronizes them with the companion Runtime (which handles the actual wetness, precipitation, lightning, and rainbow rendering).

### Water

The plugin provides native Vice City water adjustments (wave height/distance, texture flow, and boat/walking interactions), feeds game-side boat/pedestrian interaction data to the companion Runtime, and exposes water controls on the Water Interaction page.

### Vegetation IPL

This module loads and manages the map's vegetation IPL files, models, and textures. It controls visibility, density, and exclusions. Near and LOD instances use the same visibility decision, and disabling vegetation stops the corresponding instances from being created. It has a dedicated settings page and the `F5` shortcut.

### Native IPL

Native map placements can be managed by IPL file. The F10 Native IPL page lists the entries that can be searched and toggled. After saving, the panel identifies settings that take effect after a world reload or game restart.

### WorldMesh

WorldMesh submits world buildings and skinned meshes to Remix. It supports native and retained rendering modes, batched retained draws, cross-save cache retention, multi-surface paired GPU skinning, material caching, draw observation, and stable skin identities. DFF Capture can include stable character and vehicle mesh keys in replacement lists.

### View frustum, LOD, and streaming

This module extends visibility in front of, behind, and to the sides of the camera. It preserves paired building LODs and restores distant models and cutscene assets. It supports a wider frustum, inner-ring streaming, asynchronous requests, native occlusion bypass, ray-traced building occlusion, off-screen character animation, 360-degree water, and distance rings. The settings panel provides a master switch and individual controls.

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
4. For club spotlights and supplemental no-rain zones, copy `RemixCoreVC/assets/VCRTXRemix/ClubSpotlights.csv` and `ExtraNoRainZones.txt` to `<game directory>\VCRTXRemix`.

Particle textures and stadium LED albedo and emissive textures load from the game's texture directory. Install the stadium LED Remix material definitions in `<game directory>\rtx-remix\mods\RTXLights_StadiumLED`.

Installations that use corona cards or a custom pickup star also need `lens_flare_identity.dds`, `rtx_pickup_star.txd`, and their Remix materials. The plugin loads these assets from the game's `VCRTXRemix\Textures` directory.

Source files are in `RemixCoreVC/source`, headers are in `RemixCoreVC/include`, and module documentation is in `RemixCoreVC/docs`.

## Configuration

RemixCoreVC stores its settings in `VCRTXRemix\RemixCore.ini`, which can be tuned directly from the in-game F10 panel. Configuration migration fills missing settings and keeps existing values.

Use the F10 Logging page to manage module diagnostics. Standalone plugin configs stay in their own files.

## Credits

- [NVIDIA RTX Remix](https://github.com/NVIDIAGameWorks/rtx-remix) & [Remix Plus](https://github.com/RemixProjGroup/dxvk-remix) ([Kim2091 / Sparkles](https://github.com/Kim2091) & contributors)
- [xoxor4d (`gta4-rtx`)](https://github.com/xoxor4d/gta4-rtx) — GTA RTX plugin & weather/world bridge references
- [Gamination](https://github.com/Gamination) — cutscene fill-lighting idea and Vice City RTX Remix references
- [RenderHook (`petrgeorgievsky/gtarenderhook`)](https://github.com/petrgeorgievsky/gtarenderhook) — RenderWare / GTA rendering hook references
- [Plugin SDK](https://github.com/dk22pac/plugin-sdk), [Dear ImGui](https://github.com/ocornut/imgui), [MinHook](https://github.com/TsudaKageyu/minhook)

See [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) for full license notices.
