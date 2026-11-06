#include "VegetationParameters.h"
#include "VegetationControl.h"
#include "PanelLanguage.h"
#include "imgui.h"
#include "VcPluginConfigPath.h"
#include <array>
#include <charconv>
#include <cstring>
#include <filesystem>
#include <string>

namespace vc_vegetation_panel {
namespace {
constexpr const char* helpZh = "100% 保留地图中的全部植被；降低密度会稳定地隐藏部分植被，近景和远景一起变化。开关、密度和排除名单即时预览；保存后下次启动仍然生效。";
constexpr const char* exemptZh = "不受密度影响的模型名称包含词";
constexpr const char* exemptHelpZh = "名称包含任一词语就不受密度影响，不区分英文大小写。用逗号、分号或换行分隔，例如 palm, tree。总开关关闭时仍全部隐藏。";
constexpr const char* failureZh = "配置无法读取或已从其他地方修改，请重新打开本页后调整。";
struct State {
    std::filesystem::path file;
    std::array<host_ini::Value, 3> values;
    std::array<char, 1024> text{};
    float percent = 100.0f;
    bool enabled = true;
    bool loaded = false;
    bool readable = false;
    bool failed = false;
} state;
const char* tr(const char* zh, const char* en) { return VcPanelUseChinese() ? zh : en; }
constexpr const char* keys[] = {"Enabled", "Density", "DensityExemptModels"};
bool write(size_t index, const std::string& next) {
    if (!host_ini::write(state.file, "Settings", keys[index], state.values[index], next)) {
        state.failed = true;
        state.loaded = false;
        return false;
    }
    state.values[index] = {true, next};
    state.failed = false;
    vegetation_ipl::reloadSettings();
    return true;
}
void load() {
    host_ini::Request requests[] = {{"Settings", keys[0]}, {"Settings", keys[1]}, {"Settings", keys[2]}};
    host_ini::readMany(state.file, requests, 3);
    state.readable = true;
    for (size_t i = 0; i < 3; ++i) {
        state.values[i] = requests[i].value;
        state.readable = state.readable && requests[i].readable;
    }
    const auto& enabled = state.values[0];
    const auto boolean = vegetation_ipl::density::canonical(enabled.text);
    state.enabled = !enabled.present || enabled.text.empty() || boolean == "on" || boolean == "true" || boolean == "yes" || boolean == "1";
    float density = 1.0f;
    if (state.values[1].present) {
        const auto& value = state.values[1].text;
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), density);
        state.readable = state.readable && parsed.ec == std::errc() && parsed.ptr == value.data() + value.size() && std::isfinite(density);
    }
    state.percent = vegetation_ipl::density::clamp(density) * 100.0f;
    state.text.fill(0);
    if (state.values[2].text.size() >= state.text.size()) state.readable = false;
    else std::memcpy(state.text.data(), state.values[2].text.data(), state.values[2].text.size());
    state.loaded = true;
}
}
void reset() { state = {}; }
void refresh(const std::vector<host_ini::Key>& changed) {
    for (const auto& key : changed) {
        if (key.file.filename() == L"VegetationIPL.ini" && key.section == "Settings" &&
            (key.key == keys[0] || key.key == keys[1] || key.key == keys[2])) {
            vegetation_ipl::reloadSettings();
            reset();
            return;
        }
    }
}
const char* glyphs() {
    static const std::string text = std::string(helpZh) + exemptZh + exemptHelpZh + failureZh +
        "地图植被显示植被密度内置植被模块未启用独立插件正在管理";
    return text.c_str();
}
void draw(const wchar_t* directory) {
    if (!vegetation_ipl::available()) {
        ImGui::TextWrapped("%s", tr("内置植被模块未启用；独立插件正在管理植被。", "Embedded vegetation is unavailable; the standalone plugin owns vegetation."));
        return;
    }
    const auto file = vcconfig::path(directory, L"VegetationIPL.ini");
    if (state.file != file) { reset(); state.file = file; }
    if (!state.loaded) load();
    ImGui::SeparatorText(tr("地图植被", "Map vegetation"));
    ImGui::TextWrapped("%s", tr(helpZh, "100% keeps all map vegetation. Lower density consistently hides a subset, including its LOD models. Preview is immediate; Save keeps these settings for the next launch."));
    ImGui::BeginDisabled(!state.readable);
    if (ImGui::Checkbox(tr("显示植被（F5）", "Show vegetation (F5)"), &state.enabled)) write(0, state.enabled ? "on" : "off");
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * .6f);
    if (ImGui::SliderFloat(tr("植被密度", "Vegetation density"), &state.percent, 0.0f, 100.0f, "%.1f%%", ImGuiSliderFlags_AlwaysClamp)) {
        char value[48];
        const auto parsed = std::to_chars(value, value + sizeof(value), state.percent / 100.0f, std::chars_format::general, 7);
        if (parsed.ec == std::errc()) write(1, std::string(value, parsed.ptr));
    }
    ImGui::TextWrapped("%s", tr(exemptZh, "Model name fragments excluded from density"));
    if (ImGui::InputTextMultiline("##densityExemptModels", state.text.data(), state.text.size(), ImVec2(-1, ImGui::GetTextLineHeight() * 4)))
        write(2, vegetation_ipl::density::canonical(state.text.data()));
    ImGui::TextWrapped("%s", tr(exemptHelpZh, "Names containing any fragment ignore density (case-insensitive). Separate fragments with commas, semicolons or newlines, for example palm, tree. Turning vegetation off still hides everything."));
    ImGui::EndDisabled();
    if (!state.readable || state.failed) ImGui::TextWrapped("%s", tr(failureZh, "The configuration could not be read or changed elsewhere. Reopen this page and retry."));
}

bool resetDefaults(const wchar_t* directory) {
    if (!directory || !*directory) return false;
    const auto file = vcconfig::path(directory, L"VegetationIPL.ini");
    const char* defaults[] = {"on", "1", ""};
    bool ok = true;
    for (size_t i = 0; i < std::size(keys); ++i) {
        host_ini::Value token;
        if (!host_ini::read(file, "Settings", keys[i], token) ||
            !host_ini::write(file, "Settings", keys[i], token, defaults[i]))
            ok = false;
    }
    vegetation_ipl::reloadSettings();
    reset();
    return ok;
}
} // namespace vc_vegetation_panel
