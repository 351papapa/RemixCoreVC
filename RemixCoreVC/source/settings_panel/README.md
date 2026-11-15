# Vice City RemixCore settings

Press F10 while Vice City is active to open the in-game Dear ImGui menu. Press F10 or Esc to return to play. Select a category in the left column to edit its settings on the right. Each category has its own scroll position. Save and Revert to saved sit above the scrollable settings. Choose 中文 or English from the language button below the category list. The language is saved with the Core configuration.

The panel uses the default Dear ImGui look and draws on the game HUD with the game's own device. Its pointer follows Windows client coordinates. Vice City continues to poll DirectInput while the panel is open and discards menu input before mapping it to the camera.

Changes across all pages, including the language choice, stay in memory when the panel closes. Open it again to continue editing. Save writes the changes to the configuration. Revert to saved discards the current draft. Most controls preview during play. The panel marks settings that require Save or a restart. Embedded WorldMesh reads the selected mode on its next configuration poll, about once a second.

Map vegetation runs inside RemixCore. The Vegetation page and F5 share the visibility preview. Save to retain the visibility on the next launch. The `VegetationIPL.*` sections of `VCRTXRemix/RemixCore.ini` specify the resource directories, LOD and placement settings. The Native IPL page controls original map placements by IPL file.

CoreIni resolves the component settings into `VCRTXRemix/RemixCore.ini`. HostIni edits individual values and checks the previously read value before applying changes. External plugins retain their own configuration files. The Logs page controls module diagnostics, including `logs/VCPluginSettings.log` via `EnableLog` in `[PluginLogging.VCPluginSettings]`.

Release GTA-VC | Win32 in RemixCoreVC.vcxproj builds the panel into RemixCoreVC.asi. The vendored Dear ImGui sources include the upstream MIT license in vendor/imgui/LICENSE.txt.
