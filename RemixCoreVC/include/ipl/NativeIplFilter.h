#pragma once
#include "NoIplPolicy.h"
#include <string>

namespace nativeipl {
// Call once on the game thread at initRwEvent, before any LoadLevel. Never
// installs/uninstalls in response to panel edits or save-game loading.
void install();
const noipl::Policy& startupPolicy();
std::string status();
bool installed();
}
