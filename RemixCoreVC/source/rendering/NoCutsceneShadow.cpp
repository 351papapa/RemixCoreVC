#include "plugin.h"
#include "CCutsceneObject.h"
#include "VcPluginConfigPath.h"

#include <windows.h>
#include <filesystem>

namespace {

// Empty __fastcall replacement matching __thiscall CCutsceneObject::CreateShadow().
void __fastcall CreateShadowNoOp(CCutsceneObject*, void*) {}

bool ShouldDisableCutsceneShadow() {
    wchar_t exePath[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return true;

    const auto iniPath = vcconfig::path(std::filesystem::path(exePath).parent_path(), L"RemixCore.ini");
    return GetPrivateProfileIntW(L"CutscenePhotography", L"DisableShadow", 1, iniPath.c_str()) != 0;
}

void InstallNoCutsceneShadow() {
    if (!ShouldDisableCutsceneShadow())
        return;

    const int addr = ADDRESS_BY_VERSION(0x4E03E0, 0x4E0400, 0x4E02A0);
    if (addr == 0)
        return;

    plugin::patch::RedirectJump(addr, CreateShadowNoOp);
    OutputDebugStringA("RemixCoreVC: Cutscene shadow disabled (CCutsceneObject::CreateShadow).\n");
}

struct NoCutsceneShadow {
    NoCutsceneShadow() { plugin::Events::initRwEvent += InstallNoCutsceneShadow; }
} g_noCutsceneShadow;

} // namespace
