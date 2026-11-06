#pragma once

namespace vc_nocull_panel {
void draw(const wchar_t* directory);
bool resetDefaults(const wchar_t* directory);
void reset();
void reloadRuntime();
const char* glyphs();
}
