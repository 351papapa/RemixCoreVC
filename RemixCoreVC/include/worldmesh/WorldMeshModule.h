#pragma once
class CEntity;
namespace worldmesh {
// Register once from the host lifecycle constructor, before game events run.
void registerEvents();
// Call at initGameEvent, immediately after ColorFix_Install establishes the
// shared entity funnel. Never call while holding the Windows loader lock.
bool install();
// UI availability reports actual hook installation, not a separate ASI file.
bool isInstalled();
// Called synchronously on a live, independently validated offscreen sector node.
// False keeps the native scan and render path for this entity.
bool DeferOutdoorStatic(CEntity* entity);
extern bool g_hasPendingOrdered;
void flushOrderedImpl();
inline void flushOrdered() { if (g_hasPendingOrdered) flushOrderedImpl(); }
}
