#include "plugin.h"
#include <windows.h>
namespace waterlab { bool install(); }
namespace {
class RemixCoreLifecycle {
public:
    RemixCoreLifecycle() {
        plugin::Events::initGameEvent += [] {
            if (!waterlab::install()) {
                OutputDebugStringA("RemixCoreVC: WaterLab module disabled (signature mismatch or hook install failure).\n");
            } else {
                OutputDebugStringA("RemixCoreVC: WaterLab module installed.\n");
            }
        };
    }
};
RemixCoreLifecycle g_lifecycle;
}
BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(module);
    return TRUE;
}