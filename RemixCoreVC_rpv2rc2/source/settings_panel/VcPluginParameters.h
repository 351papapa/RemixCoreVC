#pragma once

// The game HUD and input callbacks own all panel state.
void OpenVcPluginSettings(const wchar_t* gameDirectory);
void DrawVcPluginSettings(const wchar_t* gameDirectory);
const char* VcPluginPanelGlyphs();
bool VcPluginPanelHasChineseFont();

// Pump only on the game's window thread. The predicate may be read from the UI thread.
void PumpVcPluginSettings();
bool VcPluginSettingsNeedsPump();
