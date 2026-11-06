#pragma once
#include "HostIni.h"
namespace vc_vegetation_panel {
void draw(const wchar_t* gameDirectory);
bool resetDefaults(const wchar_t* gameDirectory);
void reset();
void refresh(const std::vector<host_ini::Key>& keys);
const char* glyphs();
}
