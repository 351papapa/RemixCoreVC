#include "TextureHashParameters.h"
#include "TextureHashModule.h"
#include "PanelLanguage.h"
#include "imgui.h"
#include <array>
#include <string>

namespace vc_texture_hash_panel {
namespace {
struct Caption { const char* zh;const char* en; };
constexpr Caption realtimeLabel{"实时记录已加载贴图", "Record loaded textures in real time"};
constexpr Caption realtimeHelp{"默认关闭。开启后记录当前已加载的贴图，并继续记录游戏新载入的贴图。关闭立即停止自动记录。",
  "Off by default. Records currently loaded textures and continues recording new textures as the game loads them. Turning it off stops automatic recording."};
constexpr Caption hookMissing{"贴图加载监听未就绪，无法开启实时记录。", "The texture loading observer is not ready; real-time recording is unavailable."};
constexpr Caption nameLabel{"TXD 名称", "TXD name"};
constexpr Caption recordLabel{"记录这个 TXD", "Record this TXD"};
constexpr Caption manualHelp{"输入 TXD 名称，例如 generic 或 generic.txd，大小写不限。只请求这个 TXD；实时开关关闭时也可使用。",
  "Enter a TXD name, such as generic or generic.txd; case does not matter. Requests only this TXD. Works while real-time recording is off."};
constexpr Caption outputHelp{"输出：logs/TextureHashVC.csv。哈希直接来自 Remix 运行库；失败条目的 hash 为空，status 说明原因。文件到 16 MiB 后轮换，保留一份 TextureHashVC.previous.csv。",
  "Output: logs/TextureHashVC.csv. Hashes come directly from the Remix runtime. Failed entries have an empty hash and a status. Files rotate at 16 MiB, keeping TextureHashVC.previous.csv."};
constexpr Caption counters{"实时成功：%llu；未能记录：%llu；待处理：%u", "Real-time recorded: %llu; unavailable/dropped: %llu; pending: %u"};
constexpr Caption manualCounters{"请求 #%llu：%s；贴图 %u；成功 %u；不可用 %u", "Request #%llu: %s; textures %u; recorded %u; unavailable %u"};
constexpr Caption apiWaiting{"等待运行库哈希接口（首次记录时检查）。", "Waiting for the runtime hash interface (checked when recording starts)."};
constexpr Caption ioFailure{"写入日志失败，请检查游戏 logs 目录权限和剩余磁盘空间。", "Could not write the log. Check the game logs directory permissions and free disk space."};
constexpr std::array<Caption,12> statuses{{
  {"尚未请求 TXD。", "No TXD requested."},
  {"请求已排队。", "Request queued."},
  {"等待游戏流式加载指定 TXD。", "Waiting for the game to stream the requested TXD."},
  {"正在记录 TXD 内的贴图。", "Recording textures in the TXD."},
  {"记录完成。", "Recording complete."},
  {"已结束，部分贴图未能记录。", "Finished; some textures could not be recorded."},
  {"名称无效：请输入不含路径的 TXD 名称（最多 20 字符，可带 .txd）。", "Invalid name: use a TXD name without a path (up to 20 characters, optionally followed by .txd)."},
  {"游戏 TXD 表中没有这个名称。", "This name was not found in the game's TXD table."},
  {"这个 TXD 当前未加载，且没有可用的流式归档条目。", "This TXD is not loaded and has no available streaming archive entry."},
  {"当前游戏的流式布局未通过校验，未请求加载。", "The current streaming layout could not be verified; no load was requested."},
  {"等待加载超时。请确认游戏正在运行且流式加载可用。", "Loading timed out. Check that the game is running and streaming is available."},
  {"记录因日志写入失败而停止。", "Recording stopped because the log could not be written."}
}};
std::array<char,64> name{};
const char* text(Caption value){return VcPanelUseChinese()?value.zh:value.en;}
}
void reset(){name.fill(0);}
bool resetDefaults(){texturehash::setRealtime(false);reset();return true;}
const char* glyphs() {
  static const std::string value=[] {
    std::string value;
    for(auto caption:{realtimeLabel,realtimeHelp,hookMissing,nameLabel,recordLabel,manualHelp,outputHelp,counters,manualCounters,apiWaiting,ioFailure})value+=caption.zh;
    for(auto caption:statuses)value+=caption.zh;
    return value;
  }();
  return value.c_str();
}
void draw() {
  auto status=texturehash::snapshot();
  bool enabled=status.realtime;
  ImGui::BeginDisabled(!status.hooksReady);
  if(ImGui::Checkbox(text(realtimeLabel),&enabled))texturehash::setRealtime(enabled);
  ImGui::EndDisabled();
  ImGui::TextWrapped("%s",text(realtimeHelp));
  if(!status.hooksReady)ImGui::TextWrapped("%s",text(hookMissing));
  ImGui::Text(text(counters),static_cast<unsigned long long>(status.realtimeWritten),
    static_cast<unsigned long long>(status.realtimeDropped),status.pending);
  ImGui::Separator();
  ImGui::BeginDisabled(status.busy);
  ImGui::TextUnformatted(text(nameLabel));
  const float available=ImGui::GetContentRegionAvail().x;
  const float buttonWidth=ImGui::CalcTextSize(text(recordLabel)).x+2.0f*ImGui::GetStyle().FramePadding.x;
  const float spacing=ImGui::GetStyle().ItemSpacing.x;
  const bool sameLine=available>=140.0f+buttonWidth+spacing;
  ImGui::SetNextItemWidth(sameLine?available-buttonWidth-spacing:available);
  const bool enter=ImGui::InputText("##texture_hash_txd",name.data(),name.size(),ImGuiInputTextFlags_EnterReturnsTrue);
  if(sameLine)ImGui::SameLine();
  if(ImGui::Button(text(recordLabel)) || enter)texturehash::requestTxd(name.data());
  ImGui::EndDisabled();
  ImGui::TextWrapped("%s",text(manualHelp));
  status=texturehash::snapshot();
  const auto index=static_cast<unsigned>(status.requestState);
  if(index<statuses.size())ImGui::TextWrapped("%s",text(statuses[index]));
  if(status.requestId)ImGui::Text(text(manualCounters),static_cast<unsigned long long>(status.requestId),
    status.txd,status.found,status.written,status.unavailable);
  if((status.busy || status.realtime) && !status.apiReady)ImGui::TextWrapped("%s",text(apiWaiting));
  if(status.ioError)ImGui::TextWrapped("%s",text(ioFailure));
  ImGui::Separator();
  ImGui::TextWrapped("%s",text(outputHelp));
}
}
