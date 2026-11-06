#pragma once
namespace worldmesh {
// Register once from the host lifecycle constructor, before game events run.
void registerEvents();
// Call at initGameEvent, immediately after ColorFix_Install establishes the
// shared entity funnel. Never call while holding the Windows loader lock.
bool install();
// UI availability reports actual hook installation, not a separate ASI file.
bool isInstalled();
}
