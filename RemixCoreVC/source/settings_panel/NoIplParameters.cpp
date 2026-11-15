#include "NoIplParameters.h"
#include "NoIplCatalog.h"
#include "NoIplConfig.h"
#include "NativeIplFilter.h"
#include "NativeIplLive.h"
#include "PanelLanguage.h"
#include "imgui.h"
#include <algorithm>
#include <filesystem>
#include <string>
#include <windows.h>

namespace vc_noipl_panel {
namespace {
std::filesystem::path file;
noipl::Policy draft, saved;
std::string failure;
std::string applyFailure;
bool autoApply = true;
char search[256]{};
ULONGLONG nextRead = 0;
constexpr const char* applyZh = "选择表示允许此文件的原生地图实例。开启过滤后，未选择的文件被移出当前世界；重新允许或关闭过滤会请求恢复实例。实时应用在下一次游戏更新处理，完成状态以实际结果为准。区域、路径和其他元数据保留。";
constexpr const char* persistenceZh = "保存只写入下次启动策略，不代替应用。关闭面板保留草稿；未保存的当前世界修改不会成为下次启动策略。";
constexpr const char* scopeZh = "全选、全不选、反选作用于全部可控文件，包含搜索隐藏的行。Vegetation IPL、脚本和拾取物由各自来源管理。";
bool same(const noipl::Policy& a, const noipl::Policy& b) {
    return a.valid == b.valid && a.enabled == b.enabled && a.allowed == b.allowed && a.unresolved == b.unresolved;
}
bool sameWorldPolicy(const noipl::Policy& a, const noipl::Policy& b) {
    return a.valid == b.valid && a.enabled == b.enabled && a.allowed == b.allowed;
}
void applyDraft() {
    if (!draft.valid) { applyFailure = "Invalid draft policy: " + draft.error; return; }
    const auto result = nativeipl::live::queuePolicy(draft);
    applyFailure = result.accepted ? std::string{} : result.error;
    if (!result.accepted && applyFailure.empty()) applyFailure = "The native world did not accept this policy request";
}
bool stage(const noipl::Policy& policy) {
    if (!noipl::stagePolicy(file, policy, failure)) { nextRead = 0; return false; }
    draft = noipl::loadPolicy(file, false);
    if (autoApply) applyDraft();
    return true;
}
void toggleAll(const std::vector<noipl::CatalogEntry>& entries, int operation) {
    auto next = draft;
    for (const auto& entry : entries) {
        if (!entry.controllable()) continue;
        const bool selected = next.allowed.count(entry.key) != 0;
        if (operation == 0 || (operation == 2 && !selected)) next.allowed.insert(entry.key);
        else next.allowed.erase(entry.key);
    }
    stage(next);
}
}
void reset() { nextRead = 0; failure.clear(); }
void onSessionReverted() {
    reset();
    if (file.empty()) return;
    // Read after HostIni discarded edits; never fall back to a stale startup policy.
    draft = noipl::loadPolicy(file, false);
    saved = noipl::loadPolicy(file, true);
    if (autoApply) applyDraft();
}
const char* glyphs() {
    return "—、。一上下不与世中为义也于些享他代以件任会体何作例保修候允元入全共关其典写准出击则创别到制前功动勾包匹区单原反发取受只可各名后含启和回图在地块型域声处复失子字存安完实察对尚尽已应建开引归当录径待态恢情戏成或才执抑护择拾按据排接控搜操收改放效数整文断新无旧时明是显更替最有未本来板析果模次此歧求法游源滤点物状现理生用由界留略的盘目知确磁示移稿策筛管索纹结置胜脚自草获藏行表被装见观规解计认记许识诊详说请调象资跟路踪过近返还这选部配释重量钩闭队际除隐面首默（），：；";
}
void draw(const wchar_t* directory) {
    const bool zh = VcPanelUseChinese();
    const auto root = std::filesystem::path(directory);
    const auto target = root / L"VCRTXRemix" / L"NoIPL.ini";
    if (target != file) { file = target; autoApply = true; applyFailure.clear(); reset(); }
    noipl::seedCatalog(root);
    const auto entries = noipl::catalogSnapshot();
    const auto now = GetTickCount64();
    if (now >= nextRead) {
        draft = noipl::loadPolicy(file, false);
        saved = noipl::loadPolicy(file, true);
        nextRead = now + 1000;
    }
    const auto world = nativeipl::live::snapshot();
    ImGui::BeginDisabled(!draft.valid);
    bool enabled = draft.enabled;
    if (ImGui::Checkbox(zh ? "启用原生地图过滤" : "Enable native IPL filtering", &enabled)) {
        auto next = draft; next.enabled = enabled;
        if (enabled && !draft.configured) for (const auto& entry : entries) if (entry.controllable()) next.allowed.insert(entry.key);
        stage(next);
    }
    ImGui::EndDisabled();
    if (ImGui::Checkbox(zh ? "实时应用草稿" : "Apply draft live", &autoApply) && autoApply) applyDraft();
    ImGui::SameLine();
    ImGui::BeginDisabled(!draft.valid || !world.available);
    if (ImGui::Button(zh ? "应用到当前世界" : "Apply to current world")) applyDraft();
    ImGui::EndDisabled();
    ImGui::TextUnformatted(zh ? "勾选 = 保留；保存 = 下次启动。" : "Checked = keep; Save = next startup.");
    ImGui::BeginDisabled(!draft.valid);
    if (ImGui::Button(zh ? "全选" : "Select all")) toggleAll(entries, 0);
    ImGui::SameLine(); if (ImGui::Button(zh ? "全不选" : "Select none")) toggleAll(entries, 1);
    ImGui::SameLine(); if (ImGui::Button(zh ? "反选" : "Invert")) toggleAll(entries, 2);
    ImGui::EndDisabled();
    ImGui::InputText(zh ? "搜索" : "Search", search, sizeof(search));

    const bool worldKnown = world.available || world.appliedId != 0;
    ImGui::TextWrapped(zh ? "草稿 %s (%zu) | 世界最近完成 %s (%zu) | 磁盘 %s (%zu)" : "Draft %s (%zu) | World last complete %s (%zu) | Disk %s (%zu)",
        draft.enabled ? "ON" : "OFF", draft.allowed.size(),
        worldKnown ? (world.applied.enabled ? "ON" : "OFF") : "?", worldKnown ? world.applied.allowed.size() : size_t{0},
        saved.enabled ? "ON" : "OFF", saved.allowed.size());
    if (!same(draft, saved)) ImGui::TextUnformatted(zh ? "草稿未保存" : "Draft has unsaved changes");
    if (world.available && !sameWorldPolicy(draft, world.applied)) ImGui::TextUnformatted(zh ? "草稿尚未完整应用到当前世界" : "Draft is not fully applied to the current world");
    if (world.pending || world.busy) ImGui::TextUnformatted(zh ? "请求处理中；排队不代表完成" : "Request pending/in progress; queued does not mean completed");
    if (!world.available) ImGui::TextWrapped("%s: %s", zh ? "实时操作不可用" : "Live operation unavailable", world.status.c_str());
    if (!world.error.empty()) ImGui::TextWrapped("%s: %s", zh ? "实时操作未完整成功" : "Live operation did not fully succeed", world.error.c_str());
    if (!applyFailure.empty()) ImGui::TextWrapped("%s: %s", zh ? "应用请求未接受" : "Apply request was not accepted", applyFailure.c_str());
    if (!saved.valid) ImGui::TextWrapped("%s: %s", zh ? "磁盘配置无效" : "Invalid saved policy", saved.error.c_str());
    if (!draft.valid) ImGui::TextWrapped("%s: %s", zh ? "草稿配置无效" : "Invalid draft policy", draft.error.c_str());
    if (!failure.empty()) ImGui::TextWrapped("%s", failure.c_str());
    if (world.resourceCountsKnown)
        ImGui::TextWrapped(zh ? "最近资源：释放模型 %llu / 纹理字典 %llu；共享/未确认保留 %llu / 保护保留 %llu" : "Last resources: released models %llu / TXDs %llu; retained shared/unconfirmed %llu / protected %llu",
            world.modelsReleased, world.txdsReleased, world.resourcesShared, world.resourcesProtected);
    else ImGui::TextUnformatted(zh ? "资源释放结果尚未确认" : "Resource release counts are not confirmed");

    if (ImGui::TreeNode("noipl_diagnostics", "%s", zh ? "操作说明与诊断" : "Instructions and diagnostics")) {
        ImGui::TextWrapped("%s", zh ? applyZh : "Selected files allow native instances. Unselected files are removed with filtering enabled; allowing them or disabling filtering requests restoration. Changes run on the next game update. Zone, path and other metadata are preserved.");
        ImGui::TextWrapped("%s", zh ? persistenceZh : "Save only persists the next startup policy; it does not apply it. Closing retains the draft. Unsaved world changes do not become the next startup policy.");
        ImGui::TextWrapped("%s", autoApply
            ? (zh ? "实时应用已开启：改勾选自动排队；还原到上次保存也会请求应用已保存策略。" : "Live apply is on: edits queue automatically; Revert to saved also requests that saved policy for the world.")
            : (zh ? "实时应用已关闭：改勾选和还原只改草稿；点击应用到当前世界后才执行。" : "Live apply is off: edits and Revert change only the draft; use Apply to current world to execute."));
        ImGui::TextWrapped("%s", zh ? scopeZh : "Batch actions affect all controllable files, including hidden search results. Vegetation IPL, scripts and pickups retain their own source ownership.");
        if (!draft.configured) ImGui::TextWrapped("%s", zh ? "新安装首次启用默认选择当前已知文件；保存后才会用于下次启动。" : "First enable on a new installation selects known files; Save persists the next startup policy.");
        ImGui::TextWrapped("%s: %s", zh ? "原生钩子" : "Native hooks", nativeipl::status().c_str());
        ImGui::TextWrapped("%s: %s", zh ? "实时状态" : "Live status", world.status.c_str());
        ImGui::Text(zh ? "请求 %llu；最近完成 %llu" : "Requested %llu; last completed %llu", world.requestedId, world.appliedId);
        ImGui::Text(zh ? "跟踪 %llu；世界中 %llu；已移出 %llu；失效记录 %llu" : "Tracked %llu; in world %llu; removed %llu; invalidated %llu",
            world.tracked, world.worldPresent, world.worldRemoved, world.invalidated);
        ImGui::Text(zh ? "最近请求操作：移除 %llu；恢复 %llu；释放 RW 对象 %llu" : "Latest request operations: removed %llu; restored %llu; released RW objects %llu", world.removed, world.restored, world.rwReleased);
        ImGui::TextWrapped("%s", zh ? "资源按原生引用尽量回收；共享、引用未确认或受保护的资源保留。这些计数不代表显存已全部归还。" : "Reclaim follows native references where possible; resources with shared, unconfirmed or protected references remain. Counts do not prove all GPU memory was returned.");
        for (const auto& entry : entries) if (!entry.controllable()) {
            ImGui::TextWrapped("%s — %s", entry.path.c_str(), entry.metadataOnly
                ? (zh ? "元数据保留、无可筛选实例" : "metadata retained; no controllable instances")
                : (zh ? "来源无法识别或由其他模块管理" : "Unidentified source or managed by another module"));
            ImGui::TextWrapped("%s", entry.key.c_str());
            ImGui::TextWrapped("%s: %s", zh ? "磁盘候选（物理获胜文件未确认）" : "Disk candidate (winning file unverified)", entry.physicalPath.c_str());
            if (entry.returned) ImGui::TextUnformatted(zh ? "调用返回，解析结果未确认" : "LoadScene returned; parse success unverified");
            if (!entry.error.empty()) ImGui::TextWrapped("%s", entry.error.c_str());
        }
        for (const auto& key : draft.allowed) {
            if (std::none_of(entries.begin(), entries.end(), [&](const noipl::CatalogEntry& e) { return e.key == key; }))
                ImGui::TextWrapped("%s: %s", zh ? "保存规则尚未在目录中发现" : "Saved rule not yet found in catalog", key.c_str());
        }
        for (const auto& token : draft.unresolved)
            ImGui::TextWrapped("%s: %s", zh ? "待处理旧名单（无匹配或有歧义，不会自动放行）" : "Unresolved legacy token (not allowed automatically)", token.c_str());
        ImGui::TreePop();
    }
    size_t controlled = 0, selected = 0;
    for (const auto& entry : entries) if (entry.controllable()) { ++controlled; if (draft.allowed.count(entry.key)) ++selected; }
    ImGui::Text(zh ? "允许 %zu / 可控 %zu；元数据或其他来源 %zu" : "Allowed %zu / controllable %zu; metadata/other %zu", selected, controlled, entries.size() - controlled);
    if (draft.enabled && selected == 0) ImGui::TextUnformatted(zh ? "未允许任何已识别原生实例文件。" : "No identified native instance file is allowed.");
    const auto query = noipl::foldAscii(search);
    for (const auto& entry : entries) {
        if (!entry.controllable() || (!query.empty() && noipl::foldAscii(entry.key).find(query) == std::string::npos)) continue;
        ImGui::PushID(entry.key.c_str());
        bool allow = draft.allowed.count(entry.key) != 0;
        ImGui::BeginDisabled(!draft.valid);
        if (ImGui::Checkbox(entry.path.c_str(), &allow)) {
            auto next = draft;
            if (allow) next.allowed.insert(entry.key); else next.allowed.erase(entry.key);
            stage(next);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::TreeNode("details", "%s", zh ? "详情" : "Details")) {
            ImGui::TextWrapped("%s | %s", entry.key.c_str(), entry.observed ? (zh ? "已观察" : "observed") : (zh ? "声明" : "declared"));
            for (const auto& declaration : entry.declarations) ImGui::BulletText("%s", declaration.c_str());
            ImGui::TextWrapped("%s: %s", zh ? "磁盘候选" : "Disk candidate", entry.physicalPath.c_str());
            ImGui::TextUnformatted(zh ? "物理获胜文件未确认" : "Physical winning file is unverified");
            if (entry.returned) ImGui::TextUnformatted(zh ? "调用返回，解析结果未确认" : "LoadScene returned; parse success is unverified");
            ImGui::Text(zh ? "实例行 %llu；创建策略允许 %llu；创建策略抑制 %llu；其中 Dummy %llu" : "Disk inst lines %llu; creation policy allowed %llu; creation policy suppressed %llu; Dummy subset %llu",
                entry.instCount, entry.allowedCount, entry.rejectedCount, entry.dummyRejectedCount);
            ImGui::TextUnformatted(zh ? "创建策略计数不是当前物体数或成功移除数；实际结果见操作诊断。" : "Creation policy counts are not current entity counts or successful removals; see operation diagnostics for actual results.");
            if (!entry.error.empty()) ImGui::TextWrapped("%s", entry.error.c_str());
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
}
} // namespace vc_noipl_panel
