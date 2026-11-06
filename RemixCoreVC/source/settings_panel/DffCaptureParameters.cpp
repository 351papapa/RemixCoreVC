#include "DffCaptureParameters.h"
#include "dffcapture/DffCaptureModule.h"
#include "PanelLanguage.h"
#include "imgui.h"
#include <cstdio>
#include <string>

namespace vc_dff_capture_panel {
namespace {
struct State {
  int mode = 0, id = 0, first = 0, last = 0;
  char name[96]{};
  bool initialized = false, waitingForName = false, valid = false;
  double lookupDue = 0;
  std::uint64_t serial = 0;
} state;
const char* text(const char* zh, const char* en) { return VcPanelUseChinese() ? zh : en; }
void lookupId() {
  state.waitingForName = false;
  state.valid = false;
  state.name[0] = 0;
  state.serial = vc_dff_capture::lookupById(state.id);
}
}
void reset() { state = {}; }
const char* glyphs() {
  return "单个模型范围模型起始结束名称名称可省略后缀大小写不限捕捉只在点击按钮后开始人物和载具均可捕捉稳定皮肤"
         "请输入有效的模型范围需满足已注册上限正在查询尚未注册模块游戏尚未就绪正在捕捉已排队当前网格输出"
         "状态绘制调用收到哈希尚未连接真实哈希反馈仅可记录几何与材质清单停止捕捉开始捕捉暂停继续下一网格请先修正选择保存配置不会开始捕捉…";
}
void draw(const wchar_t*) {
  auto info = vc_dff_capture::snapshot();
  if (!state.initialized && info.ready) { state.initialized = true; lookupId(); }
  const bool busy = info.running || info.queued;
  ImGui::TextWrapped("%s", text("捕捉只在点击按钮后开始。人物和载具均可捕捉。",
      "Capture starts only when you click the button. Character and vehicle models are included."));
  ImGui::BeginDisabled(busy);
  ImGui::RadioButton(text("单个模型", "Single model"), &state.mode, 0);
  ImGui::SameLine();
  ImGui::RadioButton(text("模型范围", "ID range"), &state.mode, 1);
  if (state.mode == 0) {
    if (ImGui::InputInt("Model ID", &state.id)) lookupId();
    if (ImGui::InputText(text("DFF 名称", "DFF name"), state.name, sizeof(state.name))) {
      state.valid = false;
      state.waitingForName = true;
      state.lookupDue = ImGui::GetTime() + .2;
    }
    if (state.waitingForName && ImGui::GetTime() >= state.lookupDue) {
      state.waitingForName = false;
      state.serial = vc_dff_capture::lookupByName(state.name);
    }
    if (!state.waitingForName && state.serial && info.lookupSerial == state.serial) {
      state.valid = info.lookupValid;
      if (info.lookupValid) {
        state.id = info.lookupId;
        // Do not rewrite a name while the user is still editing it.
        if (!ImGui::IsItemActive()) std::snprintf(state.name, sizeof(state.name), "%s", info.lookupName.c_str());
      }
    }
    ImGui::TextWrapped("%s", text("名称可省略 .dff 后缀，大小写不限。", "The .dff suffix is optional; names are case-insensitive."));
    if (state.waitingForName || (state.serial && info.lookupSerial != state.serial))
      ImGui::TextDisabled("%s", text("正在查询…", "Looking up the model..."));
    else if (!state.valid && !info.lookupError.empty()) ImGui::TextWrapped("%s", info.lookupError.c_str());
  } else {
    ImGui::InputInt(text("起始 ID", "Start ID"), &state.first);
    ImGui::InputInt(text("结束 ID", "End ID"), &state.last);
    state.valid = info.modelCount > 0 && state.first >= 0 && state.first <= state.last && state.last < info.modelCount;
    if (!state.valid) ImGui::TextWrapped("%s", text("请输入有效范围：0 <= 起始 ID <= 结束 ID < 已注册模型上限。",
        "Enter a valid range: 0 <= Start ID <= End ID < the model-table limit."));
  }
  ImGui::EndDisabled();
  ImGui::Text("%s: %d", text("已注册模型上限", "Model-table limit"), info.modelCount);
  if (!info.installed) ImGui::TextWrapped("%s", text("尚未注册捕捉模块。", "The capture module is not installed."));
  else if (!info.ready) ImGui::TextWrapped("%s", text("游戏尚未就绪。", "Load a game before starting capture."));
  if (!info.status.empty()) ImGui::TextWrapped("%s: %s", text("状态", "Status"), info.status.c_str());
  if (info.running) {
    ImGui::Text("ID %d: %s", info.currentId, info.currentName.c_str());
    ImGui::Text("%s: %d / %d", text("当前网格", "Current mesh"), info.meshIndex, info.meshCount);
    if (ImGui::Button(info.paused ? text("继续", "Resume") : text("暂停", "Pause")))
      vc_dff_capture::requestPaused(!info.paused);
    ImGui::SameLine();
    if (ImGui::Button(text("下一网格", "Next mesh"))) vc_dff_capture::requestNextMesh();
  }
  ImGui::Text("%s: %u | %s: %u | %s: %u", text("绘制调用", "Draw calls"), info.drawCalls,
              text("收到哈希", "Runtime hash records"), info.observedHashes,
              text("稳定皮肤", "Stable skin hashes"), info.stableSkinHashes);
  if (!info.outputDirectory.empty()) ImGui::TextWrapped("%s: %s", text("输出", "Output"), info.outputDirectory.c_str());
  if (busy && !info.observerAvailable) ImGui::TextWrapped("%s", text(
      "尚未连接真实哈希反馈，仅可记录几何与材质清单。",
      "The draw observer is unavailable. Only geometry/material inventory can be recorded; runtime hashes will be marked unavailable."));
  if (busy && ImGui::Button(text("停止捕捉", "Stop capture"))) vc_dff_capture::requestStop();
  ImGui::Separator();
  const bool valid = state.mode == 0 ? state.valid && !state.waitingForName && info.lookupSerial == state.serial :
      info.modelCount > 0 && state.first >= 0 && state.first <= state.last && state.last < info.modelCount;
  ImGui::BeginDisabled(busy || !info.ready || !valid);
  if (ImGui::Button(text("开始捕捉", "Start capture"), ImVec2(-1, 0))) {
    vc_dff_capture::Request request;
    request.mode = state.mode == 0 ? vc_dff_capture::Mode::Single : vc_dff_capture::Mode::Range;
    request.modelId = state.id;
    request.modelName = state.name;
    request.firstId = state.first;
    request.lastId = state.last;
    vc_dff_capture::requestStart(request);
  }
  ImGui::EndDisabled();
}
} // namespace vc_dff_capture_panel
