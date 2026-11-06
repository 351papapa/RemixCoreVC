#include "WorldMeshParameters.h"
#include "WorldMeshModule.h"
#include "HostIni.h"
#include "PanelLanguage.h"
#include "imgui.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <array>
#include <charconv>
#include <filesystem>
#include <iterator>
#include <string>
#include <windows.h>
#include "VcPluginConfigPath.h"

namespace vc_world_panel {
namespace {
struct Caption {
  const char *zh;
  const char *en;
};
struct Choice {
  int mode;
  Caption caption;
};
constexpr Choice choices[] = {
    {0, {"原生绘制（游戏 D3D9）", "Native game draws (D3D9)"}},
    {3, {"常驻实例（WorldMesh API）", "Persistent instances (WorldMesh API)"}},
    {1, {"诊断探针（保留原生绘制）", "Diagnostic probe (keeps native draws)"}},
    {2, {"逐次提交（WorldMesh API）", "Immediate submissions (WorldMesh API)"}},
};
constexpr Caption selector{"世界模型渲染方式", "World mesh render mode"};
constexpr Caption details{
    "内置 WorldMesh 约每秒读取一次模式。切换会清空模型与实例缓存，重建时可能短暂停顿。",
    "WorldMesh reads the mode about once a second. Switching clears the mesh and instance caches and can "
    "briefly stall while they rebuild."};
constexpr Caption fallback{"D3D9 模式下，场景由游戏绘制。支持的单表面蒙皮模型通过桥接提交骨骼和绑定姿态，供 Remix 匹配替换。其他模型沿用游戏绘制。",
                           "D3D9 mode draws the world through the game. Supported single-surface skinned models "
                           "send bones and bind poses through the bridge for Remix replacements. Other models use the game draw."};
constexpr Caption unloaded{"内置 WorldMesh 未就绪，无法切换。", "The embedded WorldMesh module is not ready."};
constexpr Caption missing{"无法读取 RemixCore.ini 中的 WorldMeshVC 配置。",
                          "The WorldMeshVC settings in RemixCore.ini could not be read."};
constexpr Caption invalid{"Mode 的现有值无法识别，已保留原值。",
                          "The existing Mode value could not be read. It has been preserved."};
constexpr Caption rejected{
    "保存失败或 Mode 已从其他地方修改。已重新读取配置。",
    "Could not save the mode, or an external edit took precedence. The configuration was reloaded."};
constexpr Caption accepted{"已预览。WorldMesh 会在下次读取时切换。",
                           "Preview applied. WorldMesh will switch on its next configuration poll."};
const char *label(Caption t) { return VcPanelUseChinese() ? t.zh : t.en; }
int choiceIndex(const host_ini::Value &value) {
  int mode = 0; // WorldMeshVC.cpp defaults a missing Mode key to native.
  if (value.present) {
    const char *first = value.text.data();
    const char *last = first + value.text.size();
    const auto parsed = std::from_chars(first, last, mode);
    if (parsed.ec != std::errc() || parsed.ptr != last || mode < 0 || mode > 3)
      return -1;
  }
  for (size_t i = 0; i < std::size(choices); ++i)
    if (choices[i].mode == mode)
      return static_cast<int>(i);
  return -1;
}
struct State {
  std::filesystem::path ini;
  host_ini::Value disk;
  ULONGLONG nextRead = 0;
  bool readable = false;
  int status = 0;
} state;
} // namespace
void reset() { state = {}; }
const char *glyphs() {
  static const auto text = [] {
    std::string out;
    for (const auto &entry : choices)
      out += entry.caption.zh;
    for (const auto t : {selector, details, fallback, unloaded, missing, invalid, rejected, accepted})
      out += t.zh;
    return out;
  }();
  return text.c_str();
}
void draw(const wchar_t *gameDirectory) {
  if (!worldmesh::isInstalled()) {
    ImGui::TextWrapped("%s", label(unloaded));
    return;
  }
  const auto ini = vcconfig::path(gameDirectory,L"WorldMeshVC.ini");
  const auto now = GetTickCount64();
  if (state.ini != ini) {
    state = {};
    state.ini = ini;
  }
  if (now >= state.nextRead) {
    state.readable = host_ini::read(ini, "WorldMesh", "Mode", state.disk);
    state.nextRead = now + 600;
  }
  if (!state.readable) {
    ImGui::TextWrapped("%s", label(missing));
    return;
  }
  const int selected = choiceIndex(state.disk);
  if (selected < 0) {
    ImGui::TextWrapped("%s", label(invalid));
    return;
  }
  ImGui::PushID("WorldMeshVC.Mode");
  if (ImGui::BeginCombo(label(selector), label(choices[selected].caption))) {
    for (int i = 0; i < static_cast<int>(std::size(choices)); ++i) {
      if (ImGui::Selectable(label(choices[i].caption), i == selected) && i != selected) {
        const auto next = std::to_string(choices[i].mode);
        if (host_ini::write(ini, "WorldMesh", "Mode", state.disk, next)) {
          state.disk = {true, next};
          state.status = 1;
        } else {
          state.status = -1;
          state.nextRead = 0;
        }
      }
      if (i == selected)
        ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
  ImGui::PopID();
  ImGui::TextDisabled("RemixCore.ini / [WorldMeshVC.WorldMesh] / Mode=%d",
                      choices[choiceIndex(state.disk)].mode);
  ImGui::TextWrapped("%s", label(details));
  ImGui::TextWrapped("%s", label(fallback));
  if (state.status)
    ImGui::TextWrapped("%s", label(state.status > 0 ? accepted : rejected));
}

bool resetDefaults(const wchar_t *gameDirectory) {
  if (!gameDirectory || !*gameDirectory) return false;
  const auto ini = vcconfig::path(gameDirectory, L"WorldMeshVC.ini");
  std::error_code error;
  const bool exists = std::filesystem::exists(ini, error);
  if (error) return false;
  host_ini::Value token;
  if (!host_ini::read(ini, "WorldMesh", "Mode", token)) return !exists;
  reset();
  return host_ini::write(ini, "WorldMesh", "Mode", token, "0");
}
} // namespace vc_world_panel
