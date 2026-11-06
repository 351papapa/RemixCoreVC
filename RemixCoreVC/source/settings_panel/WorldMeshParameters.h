#pragma once
namespace vc_world_panel {
void draw(const wchar_t *gameDirectory);
bool resetDefaults(const wchar_t *gameDirectory);
const char *glyphs();
void reset();
} // namespace vc_world_panel
