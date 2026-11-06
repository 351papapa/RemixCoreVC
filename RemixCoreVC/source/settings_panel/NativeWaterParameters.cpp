#include "NativeWaterParameters.h"
#include "NativeWater.h"
#include "HostIni.h"
#include "PanelLanguage.h"
#include "imgui.h"
#include <windows.h>
#include <array>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <string>

namespace vc_native_water_panel {
namespace {
struct Field { const char* key; const char* zh; const char* en; float fallback, minimum, maximum; };
constexpr Field fields[] = {
    {"WalkDist", "步行波浪范围", "Wave distance on foot", 70.f, 0.f, 100000.f},
    {"BoatDist", "船只波浪范围", "Wave distance in a boat", 120.f, 0.f, 100000.f},
    {"WaveHeightMul", "原版波高倍率", "Native wave height multiplier", 1.f, 0.f, 100.f},
    {"UVSpeedMul", "原版水面纹理流速", "Native water texture speed", 1.f, -100.f, 100.f},
};
constexpr const char* title = "原版水面波浪";
constexpr const char* reducedZh = "缩减波浪范围（本次游戏）";
constexpr const char* reducedEn = "Reduce wave distance (this session)";
constexpr const char* note = "调整游戏原版水面，不改变 Remix 替换水体。缩减开关只在本次游戏中生效。";
constexpr const char* unavailable = "原版水面模块未启用。";
constexpr const char* failure = "无法读取或暂存水面参数，请检查配置文件。";
struct Entry { host_ini::Value token; float value = 0; bool readable = false; };
std::array<Entry, 4> entries;
std::filesystem::path file;
ULONGLONG nextRead = 0;
bool editing = false, failed = false;
}
void reset() { nextRead = 0; editing = failed = false; }
const char* glyphs() {
    static const auto text = [] {
        std::string value = std::string(title) + reducedZh + note + unavailable + failure;
        for (const auto& field : fields) value += field.zh;
        return value;
    }();
    return text.c_str();
}
void draw(const wchar_t* directory) {
    const bool zh = VcPanelUseChinese();
    ImGui::SeparatorText(zh ? title : "Native water waves");
    if (!vc_native_water::available()) {
        ImGui::TextWrapped("%s", zh ? unavailable : "The native water module is unavailable.");
        return;
    }
    bool reduced = vc_native_water::reducedDistance();
    if (ImGui::Checkbox(zh ? reducedZh : reducedEn, &reduced))
        vc_native_water::setReducedDistance(reduced);
    const auto path = std::filesystem::path(directory) / L"VCRTXRemix" / L"WaterWaves.ini";
    if (path != file) { file = path; reset(); }
    const auto now = GetTickCount64();
    if (!editing && now >= nextRead) {
        std::array<host_ini::Request, 4> requests;
        for (size_t i = 0; i < requests.size(); ++i) requests[i] = {"Water", fields[i].key};
        host_ini::readMany(file, requests.data(), requests.size());
        for (size_t i = 0; i < entries.size(); ++i) {
            auto& entry = entries[i];
            entry.token = requests[i].value;
            entry.readable = requests[i].readable;
            entry.value = fields[i].fallback;
            if (entry.token.present) {
                float value = 0;
                const auto& text = entry.token.text;
                const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
                if (parsed.ec == std::errc() && parsed.ptr == text.data() + text.size() && std::isfinite(value))
                    entry.value = value;
            }
        }
        nextRead = now + 600;
    }
    editing = false;
    for (size_t i = 0; i < entries.size(); ++i) {
        auto& entry = entries[i];
        const auto& field = fields[i];
        ImGui::PushID(field.key);
        ImGui::BeginDisabled(!entry.readable);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * .42f);
        ImGui::DragFloat(zh ? field.zh : field.en, &entry.value, i < 2 ? 10.f : .01f,
            field.minimum, field.maximum, "%.3f", ImGuiSliderFlags_AlwaysClamp);
        editing |= ImGui::IsItemActive();
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            char value[48]{};
            const auto converted = std::to_chars(value, value + sizeof(value), entry.value);
            const std::string text(value, converted.ptr);
            failed = converted.ec != std::errc() || !host_ini::write(file, "Water", field.key, entry.token, text);
            if (!failed) entry.token = {true, text};
            else nextRead = 0;
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    ImGui::TextWrapped("%s", zh ? note : "These settings affect the game's original water surface. The reduction switch applies to this game session only.");
    if (failed || !entries.front().readable)
        ImGui::TextWrapped("%s", zh ? failure : "Could not read or stage the water settings. Check the configuration file.");
}

bool resetDefaults(const wchar_t* directory) {
    if (!directory || !*directory) return false;
    const auto path = std::filesystem::path(directory) / L"VCRTXRemix" / L"WaterWaves.ini";
    bool ok = true;
    for (const auto& field : fields) {
        host_ini::Value token;
        if (!host_ini::read(path, "Water", field.key, token)) {
            ok = false;
            continue;
        }
        char value[48]{};
        const auto converted = std::to_chars(
            value, value + sizeof(value), field.fallback, std::chars_format::general, 7);
        if (converted.ec != std::errc() ||
            !host_ini::write(path, "Water", field.key, token, std::string(value, converted.ptr)))
            ok = false;
    }
    vc_native_water::setReducedDistance(false);
    reset();
    return ok;
}
}
