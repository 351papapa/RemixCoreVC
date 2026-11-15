#pragma once
#include "NoIplPolicy.h"
#include <filesystem>
namespace noipl {
// logicalFile is game/VCRTXRemix/NoIPL.ini; CoreIni routes it to RemixCore.ini.
// diskOnly=true bypasses the panel draft. Never reload the runtime snapshot.
Policy loadPolicy(const std::filesystem::path& logicalFile, bool diskOnly = true);
// All keys stage with livePreview=false. Save/Revert are owned by HostIni.
bool stagePolicy(const std::filesystem::path& logicalFile, const Policy& value, std::string& error);
} // namespace noipl
