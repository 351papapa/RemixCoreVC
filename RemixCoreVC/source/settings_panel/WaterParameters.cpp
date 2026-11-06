#include "WaterParameters.h"
#include "HostIni.h"
#include "PanelLanguage.h"
#include "imgui.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <windows.h>

namespace vc_water_panel {
namespace {
struct Text {
  const char *zh;
  const char *en;
};
const char *label(const Text &t) { return VcPanelUseChinese() ? t.zh : t.en; }
enum class Group { Ocean, Contact, Caustics };
struct Setting {
  Group group;
  const char *key;
  Text title;
  float fallback, lo, hi;
  bool toggle;
};
constexpr Setting settings[] = {
    {Group::Ocean, "Enabled", {"启用 WaterLab 水体", "Enable WaterLab water"}, 0, 0, 1, true},
    {Group::Ocean,
     "HideNativeWater",
     {"替换海面时隐藏原版水面", "Hide the original surface when replacing the ocean"},
     1,
     0,
     1,
     true},
    {Group::Contact,
     "MaxInteractionHeight",
     {"交互水波最大高度", "Maximum interaction wave height"},
     .75f,
     .05f,
     3,
     false},
    {Group::Contact, "FootStrength", {"脚步水波强度", "Foot ripple strength"}, .3f, 0, 1, false},
    {Group::Contact, "FootRadius", {"脚步水波半径", "Foot ripple radius"}, .16f, .08f, .3f, false},
    {Group::Contact,
     "FootSoleOffset",
     {"测量入水深度的鞋底偏移", "Foot sole offset for depth checks"},
     .10f,
     0,
     .2f,
     false},
    {Group::Contact,
     "FootWakeLifetime",
     {"脚步尾流寿命（秒）", "Foot wake lifetime (seconds)"},
     5,
     2,
     8,
     false},
    {Group::Contact, "PedImpactStrength", {"行人入水飞溅强度", "Pedestrian splash strength"}, 1, 0, 2, false},
    {Group::Contact, "Foam", {"接触泡沫", "Contact foam"}, 1, 0, 1, true},
    {Group::Contact, "VehicleFoam", {"车辆泡沫和尾流", "Vehicle foam and wakes"}, 1, 0, 1, true},
    {Group::Contact, "FoamLifetime", {"泡沫寿命（秒）", "Foam lifetime (seconds)"}, 7, 2, 12, false},
    {Group::Caustics, "Caustics", {"显示水下焦散投影片", "Draw underwater caustic sheets"}, 1, 0, 1, true},
    {Group::Caustics, "CausticIntensity", {"焦散投影片强度", "Caustic sheet intensity"}, .18f, 0, 2, false},
    {Group::Caustics,
     "CausticDrop",
     {"焦散投影片低于水面的距离", "Caustic sheet depth below the surface"},
     .65f,
     .05f,
     10,
     false},
};
constexpr Text groupNames[] = {{"海面替换", "Ocean replacement"},
                               {"人物、车辆与水面交互", "Pedestrian and vehicle water effects"},
                               {"水下焦散", "Underwater caustics"}};
constexpr Text header{
    "WaterLab 约每半秒读取一次水体配置。改变脚步或入水强度后，下一次接触水面就会使用新值。",
    "WaterLab reads the water settings about twice a second. Changes to foot and splash strength affect subsequent "
    "water contacts."};
constexpr Text waterNote{"关闭 WaterLab 会恢复游戏原有水面。使用替换海面时，Remix 水体总开关也须打开。",
                         "Disabling WaterLab restores the original surface. Replacing the ocean also "
                         "requires water to be enabled in Remix."};
constexpr Text causticNote{
    "焦散投影片随天气和时间改变亮度。开启后需要游戏目录中的 VCRTXRemix/Textures/waterlab_caustics.dds。",
    "Sheet brightness follows the weather and time. Enabling it requires "
    "VCRTXRemix/Textures/waterlab_caustics.dds in the game directory."};
constexpr Text missing{"无法读取水体配置。",
                       "The water settings could not be read."};
constexpr Text saveError{
    "无法写入水体配置，或该项已在其他地方修改。已保留磁盘值。",
    "Could not save this setting, or it changed externally. Its value on disk was preserved."};
float decode(const Setting &setting, const host_ini::Value &value) {
  if (!value.present || value.text.empty())
    return setting.fallback;
  float result = 0;
  const char *first = value.text.data();
  const char *end = first + value.text.size();
  auto parsed = std::from_chars(first, end, result);
  if (parsed.ec != std::errc() || parsed.ptr == first || !std::isfinite(result))
    return setting.fallback;
  return setting.toggle ? float(result != 0) : std::clamp(result, setting.lo, setting.hi);
}
bool saveValue(const std::filesystem::path &path, const char *key, float v, host_ini::Value &previous) {
  char buf[48];
  auto converted = std::to_chars(buf, buf + sizeof(buf), v, std::chars_format::general, 6);
  if (converted.ec != std::errc())
    return false;
  std::string text(buf, converted.ptr);
  if (!host_ini::write(path, "WaterLab", key, previous, text))
    return false;
  previous = {true, std::move(text)};
  return true;
}
struct Entry {
  ULONGLONG lastWrite = 0;
  float value = 0;
  host_ini::Value previous;
  bool readable = false;
};
struct State {
  std::filesystem::path ini;
  std::array<Entry, std::size(settings)> entries;
  ULONGLONG nextRead = 0;
  bool editing = false, failed = false;
} state;
} // namespace
void reset() { state = {}; }
const char *glyphs() {
  static const std::string all = [] {
    std::string text;
    for (const auto &s : settings)
      text += s.title.zh;
    for (const auto &t : groupNames)
      text += t.zh;
    for (const auto &t : {header, waterNote, causticNote, missing, saveError})
      text += t.zh;
    return text;
  }();
  return all.c_str();
}
void draw(const wchar_t *gameDirectory) {
  const auto path = std::filesystem::path(gameDirectory) / L"WaterLab.ini";
  if (state.ini != path) {
    state = {};
    state.ini = path;
  }
  const auto now = GetTickCount64();
  if (!state.editing && now >= state.nextRead) {
    std::array<host_ini::Request, std::size(settings)> requests{};
    for (size_t i = 0; i < requests.size(); ++i) {
      requests[i].section = "WaterLab";
      requests[i].key = settings[i].key;
    }
    host_ini::readMany(path, requests.data(), requests.size());
    for (size_t i = 0; i < std::size(settings); ++i) {
      auto &e = state.entries[i];
      e.readable = requests[i].readable;
      e.previous = std::move(requests[i].value);
      e.value = decode(settings[i], e.previous);
    }
    state.nextRead = now + 600;
  }
  state.editing = false;
  if (!state.entries.front().readable) {
    ImGui::TextWrapped("%s", label(missing));
    return;
  }
  ImGui::TextWrapped("%s", label(header));
  for (size_t group = 0; group < std::size(groupNames); ++group) {
    if (!ImGui::CollapsingHeader(label(groupNames[group]), ImGuiTreeNodeFlags_DefaultOpen))
      continue;
    for (size_t i = 0; i < std::size(settings); ++i) {
      const auto &s = settings[i];
      if (static_cast<size_t>(s.group) != group)
        continue;
      auto &e = state.entries[i];
      ImGui::PushID(s.key);
      ImGui::BeginDisabled(!e.readable);
      bool save = false;
      if (s.toggle) {
        bool checked = e.value != 0;
        save = ImGui::Checkbox(label(s.title), &checked);
        e.value = checked ? 1.f : 0.f;
      } else {
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * .44f);
        const bool changed =
            ImGui::SliderFloat(label(s.title), &e.value, s.lo, s.hi, "%.3f", ImGuiSliderFlags_AlwaysClamp);
        save = (changed && now - e.lastWrite >= 150) || ImGui::IsItemDeactivatedAfterEdit();
      }
      state.editing |= ImGui::IsItemActive();
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("[WaterLab] / %s", s.key);
      if (save) {
        e.lastWrite = now;
        state.failed = !saveValue(path, s.key, e.value, e.previous);
        if (state.failed)
          state.nextRead = 0;
      }
      ImGui::EndDisabled();
      ImGui::PopID();
    }
    if (group == static_cast<size_t>(Group::Ocean))
      ImGui::TextWrapped("%s", label(waterNote));
    if (group == static_cast<size_t>(Group::Caustics))
      ImGui::TextWrapped("%s", label(causticNote));
  }
  if (state.failed)
    ImGui::TextWrapped("%s", label(saveError));
}

bool resetDefaults(const wchar_t *gameDirectory) {
  if (!gameDirectory || !*gameDirectory) return false;
  const auto path = std::filesystem::path(gameDirectory) / L"WaterLab.ini";
  std::error_code error;
  const bool exists = std::filesystem::exists(path, error);
  if (error) return false;
  bool ok = true;
  for (const auto &setting : settings) {
    host_ini::Value previous;
    if (!host_ini::read(path, "WaterLab", setting.key, previous)) {
      if (!exists) continue;
      ok = false;
      continue;
    }
    if (!saveValue(path, setting.key, setting.fallback, previous)) ok = false;
  }
  reset();
  return ok;
}
} // namespace vc_water_panel
