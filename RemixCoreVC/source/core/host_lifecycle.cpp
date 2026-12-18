#include "AirtrainContrails.h"
#include "RtxUiInjection.h"
#include "CoreBisection.h"
#include "CoreIniMigration.h"
#include "WorldMeshModule.h"
#include "DffCaptureModule.h"
#include "NativeWater.h"
#include "NoCullModule.h"
#include "NumosWorldChange.h"
#include "NativeIplFilter.h"
#include "NativeIplLive.h"
#include "TextureHashModule.h"
#include "plugin.h"
#include "RenderWare.h"
#include "settings_panel/Panel.h"
#include <windows.h>
namespace vegetation_ipl { void install(); }
namespace waterlab { bool install(); }
namespace {
class RemixCoreLifecycle {
public:
    RemixCoreLifecycle() {
        numos_world::install();
        worldmesh::registerEvents();
        texturehash::registerEvents();
        plugin::Events::initRwEvent += [] {
            nativeipl::install();
            vegetation_ipl::install();
            vc_dff_capture::install();
            vc_native_water::install();
            airtrain_contrails::install();
            rtx_ui_injection::install();
            if (RsGlobal.ps) vc_settings::start(RsGlobal.ps->window);
        };
        plugin::Events::shutdownRwEvent += [] { rtx_ui_injection::onDeviceLost(); airtrain_contrails::shutdown(); vc_settings::stop(); };
        plugin::Events::gameProcessEvent.before += [] { nativeipl::live::pump(); };
        plugin::Events::gameProcessEvent += [] { vc_settings::pollInput(); vc_native_water::poll(); };
        plugin::Events::drawHudEvent.after += [] { vc_settings::drawHud(); };
        plugin::Events::d3dLostEvent.before += [] { rtx_ui_injection::onDeviceLost(); vc_settings::invalidateDevice(); };
        plugin::Events::d3dResetEvent.after += [] { rtx_ui_injection::onDeviceReset(); vc_settings::resetDevice(); };
        // CGame::Process calls CPad::UpdatePads at this SDK-identified call site.
        static plugin::CdeclEvent<plugin::AddressListMulti<0x4A4412, GAME_10EN, plugin::H_CALL,
            0x4A4432, GAME_11EN, plugin::H_CALL, 0x4A42D2, GAME_STEAM, plugin::H_CALL>,
            plugin::PRIORITY_AFTER, plugin::ArgPickNone, void()> afterPads;
        afterPads += [] { vc_settings::consumePad(); };
        // VC 1.0 EN calls UpdateMouse here inside UpdatePads, before mapping
        // the sampled mouse into gameplay buttons or passing it to the camera.
        static plugin::CdeclEvent<plugin::AddressListMulti<0x4AB6CA, GAME_10EN, plugin::H_CALL>,
            plugin::PRIORITY_AFTER, plugin::ArgPickNone, void()> afterMouse;
        afterMouse += [] { vc_settings::consumeMouse(); };
        plugin::Events::initGameEvent += [] {
            corebench::record();
            if (!corebench::enabled(corebench::Water)) return;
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
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        wchar_t executable[MAX_PATH]{};
        const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
        if (length && length < MAX_PATH &&
            !coreini::migrateLegacyConfiguration(std::filesystem::path(executable).parent_path()))
            OutputDebugStringA("RemixCoreVC: legacy INI migration was incomplete.\n");
        nocull::install();
    }
    return TRUE;
}
