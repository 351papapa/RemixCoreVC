#pragma once
#include "HostIni.h"
#include <vector>
namespace vc_environment {
enum class Group { Sky, Weather, Particles, Vegetation };
void draw(Group group, const wchar_t* directory);
bool resetDefaults(const wchar_t* directory);
void reset();
void drawBurntVehicles(const wchar_t* directory);
const char* glyphs();
void refresh(const std::vector<host_ini::Key>& keys);
}
