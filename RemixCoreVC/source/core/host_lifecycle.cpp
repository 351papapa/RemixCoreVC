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
#include <cstdio>
#include <cstdint>
#include <windows.h>
namespace vegetation_ipl { void install(); }
namespace waterlab { bool install(); }
namespace {
void sanitizeSaveSlotsForVanillaFont() {
    // Vanilla VC 1.0 CFont::GetNumberLines (0x550C70) indexes a 210-entry ASCII width table
    // without bounds checks; CJK/non-Latin UTF-16 save titles (e.g. from wm_vcchs.asi) hang
    // infinitely at 0x550DDF if wm_vcchs.asi is later disabled. Step aside whenever a CJK font
    // hook is active.
    if (GetModuleHandleA("wm_vcchs.asi") != nullptr) return;
    if (*reinterpret_cast<const uint8_t*>(0x550C70) == 0xE9 ||
        *reinterpret_cast<const uint8_t*>(0x551040) == 0xE9) return;
    constexpr uintptr_t kSlotFileNameBase = 0x7DC148;
    constexpr size_t    kSlotFileNameStride = 0x208;
    constexpr uintptr_t kSlotSaveDateBase = 0x8121F8;
    constexpr size_t    kSlotSaveDateStride = 0x8C;
    for (int slot = 0; slot < 8; ++slot) {
        auto* title = reinterpret_cast<uint16_t*>(kSlotFileNameBase + size_t(slot) * kSlotFileNameStride);
        bool hasNonLatin = false;
        for (int i = 0; i < 24 && title[i] != 0; ++i) {
            if (title[i] >= 0x0100u) {
                hasNonLatin = true;
                break;
            }
        }
        if (hasNonLatin) {
            char ascii[24]{};
            std::snprintf(ascii, sizeof(ascii), "Save Slot %d (CJK)", slot + 1);
            int i = 0;
            for (; ascii[i] != '\0' && i < 23; ++i) {
                title[i] = static_cast<uint16_t>(static_cast<unsigned char>(ascii[i]));
            }
            title[i] = 0;
        }
        auto* date = reinterpret_cast<uint16_t*>(kSlotSaveDateBase + size_t(slot) * kSlotSaveDateStride);
        for (int i = 0; i < 69 && date[i] != 0; ++i) {
            if (date[i] >= 0x0100u) {
                date[i] = static_cast<uint16_t>('?');
            }
        }
    }
}
class RemixCoreLifecycle {
public:
    RemixCoreLifecycle() {
        numos_world::install();
        worldmesh::registerEvents();
        texturehash::registerEvents();
        static plugin::ThiscallEvent<plugin::AddressListMulti<
            0x4971CC, GAME_10EN, plugin::H_CALL,
            0x497298, GAME_10EN, plugin::H_CALL,
            0x4A3DF2, GAME_10EN, plugin::H_CALL>,
            plugin::PRIORITY_AFTER, plugin::ArgPickNone, void()> afterPopulateSlotInfo;
        afterPopulateSlotInfo += [] { sanitizeSaveSlotsForVanillaFont(); };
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
