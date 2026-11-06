#pragma once
#include "HostIni.h"
#include <vector>
namespace vc_lighting {
enum class Group { World, Coronas, Vehicles };
void draw(Group group, const wchar_t* gameDirectory);
bool resetDefaults(const wchar_t* gameDirectory);
const char* glyphs();
void refresh(const std::vector<host_ini::Key>& keys);
bool pending();
void pump();
}
