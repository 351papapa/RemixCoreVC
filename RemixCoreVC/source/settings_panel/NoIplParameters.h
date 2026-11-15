#pragma once
namespace vc_noipl_panel {
void draw(const wchar_t* directory);
void reset();
// Called only after HostIni has actually discarded its drafts. Save does not apply.
void onSessionReverted();
const char* glyphs();
}
