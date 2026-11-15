// Copyright (c) 2026 351papapa. MIT license: licenses/WaterAdjust-MIT.txt.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "NativeWater.h"
#include "CoreIni.h"
#include "../../include/core/VcPluginConfigPath.h"
#include "plugin.h"
#include "Patch.h"
#include "settings_panel/Panel.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>

namespace vc_native_water {
namespace {
bool installed = false;
bool reduced = false;
bool keyHeld = false;
ULONGLONG nextRead = 0;
std::string ini;
float walk = 70.f, boat = 120.f;

float read(const char* key, float fallback, float minimum, float maximum) {
    char text[96]{};
    coreini::readStringA("Water", key, "", text, sizeof(text), ini.c_str());
    char* end = nullptr;
    const float value = std::strtof(text, &end);
    while (end && (*end == ' ' || *end == '\t')) ++end;
    return end != text && end && !*end && std::isfinite(value)
        ? std::clamp(value, minimum, maximum) : fallback;
}
void distances() {
    const float w = reduced ? 0.f : walk;
    const float b = reduced ? 0.f : boat;
    plugin::patch::Set<float>(0x69CD70, w);
    plugin::patch::Set<float>(0x69CD74, w + 90.f);
    plugin::patch::Set<float>(0x69CD68, b);
    plugin::patch::Set<float>(0x69CD6C, b + 90.f);
}
void reload() {
    walk = read("WalkDist", 70.f, 0.f, 100000.f);
    boat = read("BoatDist", 120.f, 0.f, 100000.f);
    distances();
    const float height = read("WaveHeightMul", 1.f, 0.f, 100.f);
    const float speed = read("UVSpeedMul", 1.f, -100.f, 100.f);
    plugin::patch::Set<float>(0x69CD24, .5f * height);
    plugin::patch::Set<float>(0x69CCD0, .25f * height);
    plugin::patch::Set<float>(0x69CD9C, .0005f * speed);
    plugin::patch::Set<float>(0x69CDA0, .0006f * speed);
}
}
void install() {
    if (installed || plugin::GetGameVersion() != GAME_10EN) return;
    if (GetModuleHandleW(L"WaterAdjust.asi") || GetModuleHandleW(L"WaterAdjust.VC.asi")) {
        OutputDebugStringA("RemixCoreVC: standalone WaterAdjust owns native water.\n");
        return;
    }
    wchar_t executable[MAX_PATH]{};
    const DWORD size = GetModuleFileNameW(nullptr, executable, MAX_PATH);
    if (!size || size >= MAX_PATH) return;
    ini = vcconfig::path(std::filesystem::path(executable).parent_path(), L"WaterWaves.ini").string();
    installed = true;
    reload();
    nextRead = GetTickCount64() + 500;
    OutputDebugStringA("RemixCoreVC: native WaterAdjust module installed.\n");
}
void poll() {
    if (!installed) return;
    const ULONGLONG now = GetTickCount64();
    if (now >= nextRead) {
        reload();
        nextRead = now + 500;
    }
    const bool down = (GetAsyncKeyState('N') & 0x8000) != 0;
    DWORD foreground = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
    if (down && !keyHeld && foreground == GetCurrentProcessId() && !vc_settings::isOpen() &&
        !(GetAsyncKeyState(VK_CONTROL) & 0x8000) && !(GetAsyncKeyState(VK_MENU) & 0x8000)) {
        reduced = !reduced;
        distances();
    }
    keyHeld = down;
}
bool available() { return installed; }
}
