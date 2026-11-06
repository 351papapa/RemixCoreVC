# Vice City RemixCore settings

Press F10 while Vice City is active to open the in-game Dear ImGui menu. Press F10 or Esc to return to play. Select a category in the left column to edit its settings on the right. Each category has its own scroll position. Save and Revert to saved sit above the scrollable settings. Choose 中文 or English from the language button below the category list. The language is saved with the Core configuration.

The panel uses the default Dear ImGui look and draws on the game HUD with the game's own device. Its pointer follows Windows client coordinates. Vice City continues to poll DirectInput while the panel is open and discards menu input before mapping it to the camera.

Changes across all pages, including the language choice, stay in memory when the panel closes. Open it again to continue editing. Save writes the changes to the configuration for the next launch. Revert to saved discards the current draft. Most controls preview during play. The panel marks switches that take effect on Save. Saved particle material and emitter edits take effect at the next launch. World mesh mode is built into RemixCoreVC and reads the selected mode on its next configuration poll, about once a second.

Map vegetation runs inside RemixCore. The Vegetation page and F5 share the visibility preview. Save to retain the visibility on next launch. LOD and placement limits are applied when models and buildings are created on the next launch. Paths, model definitions and placements use the `VegetationIPL.*` sections of `VCRTXRemix\RemixCore.ini` and the configured resource directories. When the standalone VegetationIPL.asi is loaded, it owns vegetation for that run.

Core resolves every built-in component setting through CoreIni into the single file `VCRTXRemix\RemixCore.ini`. HostIni edits individual values and checks the previously read value before applying changes. Legacy component INIs are imported once, with existing unified values taking priority. External plugins retain their own configuration files. The optional panel lifecycle log is logs/VCPluginSettings.log; its switch is `EnableLog` in `[Logging.VCPluginSettings]`.

Release GTA-VC | Win32 in RemixCoreVC.vcxproj builds the panel into RemixCoreVC.asi. The vendored Dear ImGui sources include the upstream MIT license in vendor/imgui/LICENSE.txt.
