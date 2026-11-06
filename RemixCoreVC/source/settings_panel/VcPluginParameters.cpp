#include "VcPluginParameters.h"
#include "EnvironmentParameters.h"
#include "HostIni.h"
#include "LightingParameters.h"
#include "PanelLanguage.h"
#include "WaterParameters.h"
#include "WorldMeshParameters.h"
#include "DffCaptureParameters.h"
#include "VegetationParameters.h"
#include "NativeWaterParameters.h"
#include "NoCullParameters.h"
#include "TextureHashParameters.h"
#include "imgui.h"
#include <algorithm>
#include <filesystem>
#include <string>
#include <windows.h>

namespace {
enum class Page { World, Coronas, Vehicles, Water, Sky, Weather, Particles, Renderer, NoCull, Vegetation, DffCapture, TextureHash };
struct Section { Page page; const char* zh; const char* en; };
constexpr Section pages[] = {
    {Page::World,"场景灯光","World lights"}, {Page::Coronas,"灯晕与灯芯","Coronas"},
    {Page::Vehicles,"车辆与灯光","Vehicles and lights"}, {Page::Water,"水面交互","Water interaction"},
    {Page::Sky,"天空与日月","Sky, sun and moon"}, {Page::Weather,"天气","Weather"},
    {Page::Particles,"粒子特效","Particle effects"}, {Page::Renderer,"渲染方式","Rendering mode"},
    {Page::NoCull,"视锥与 LOD","Frustum and LOD"}, {Page::Vegetation,"Vegetation IPL","Vegetation IPL"},
    {Page::DffCapture,"DFF Capture","DFF Capture"},
    {Page::TextureHash,"Texture Hash","Texture Hash"}
};
Page page=Page::World;
host_ini::Value languageToken;
bool chinese=false;
bool languageWriteFailed=false;
std::filesystem::path languageFile;
enum class Action { None, Save, Revert, Defaults };
Action lastAction=Action::None;
host_ini::Result lastResult{};
bool lastDefaultsOk=true;
constexpr const char* saveZh="保存";
constexpr const char* revertZh="还原到上次保存";
constexpr const char* defaultsZh="重置全部为默认值";
constexpr const char* pendingZh="已暂存 %zu 项修改。关闭面板后仍会保留，点击保存可在下次游戏中使用。";
constexpr const char* languageErrorZh="无法暂存语言选择，请重试。";
constexpr const char* savedZh="已保存。";
constexpr const char* revertedZh="已还原到上次保存。";
constexpr const char* retryZh="仍有修改未能处理。请检查文件权限后重试。";
constexpr const char* conflictZh="保留了其他程序修改的值：";
constexpr const char* defaultsDoneZh="已重置为默认值。点击保存后持久化到配置文件。";
constexpr const char* defaultsFailedZh="部分设置无法重置。请检查配置文件权限或是否存在未处理的外部修改。";
void readLanguage() {
    languageToken={};
    host_ini::read(languageFile,"Panel","Language",languageToken);
    chinese=languageToken.present ? languageToken.text=="zh-CN" : PRIMARYLANGID(GetUserDefaultUILanguage())==LANG_CHINESE;
    languageWriteFailed=false;
}
void finish(Action action) {
    lastAction=action;
    lastResult=action==Action::Save ? host_ini::saveSession() : host_ini::revertSession();
    auto refresh=lastResult.changed;
    refresh.insert(refresh.end(),lastResult.conflicts.begin(),lastResult.conflicts.end());
    if (refresh.empty()) return;
    readLanguage();
    // Re-read accepted/restored values, including outside edits that won a
    // conflict. Drop cached widget tokens so future writes compare fresh data.
    vc_environment::refresh(refresh);
    vc_lighting::refresh(refresh);
    vc_vegetation_panel::refresh(refresh);
    vc_lighting::pump();
    vc_water_panel::reset();
    vc_world_panel::reset();
    vc_vegetation_panel::reset();
    vc_dff_capture_panel::reset();
    vc_native_water_panel::reset();
    vc_nocull_panel::reloadRuntime();
    vc_nocull_panel::reset();
    vc_texture_hash_panel::reset();
}

bool resetAllToDefaults(const wchar_t* dir) {
    bool ok = vc_environment::resetDefaults(dir);
    ok = vc_lighting::resetDefaults(dir) && ok;
    ok = vc_water_panel::resetDefaults(dir) && ok;
    ok = vc_world_panel::resetDefaults(dir) && ok;
    ok = vc_vegetation_panel::resetDefaults(dir) && ok;
    ok = vc_native_water_panel::resetDefaults(dir) && ok;
    ok = vc_nocull_panel::resetDefaults(dir) && ok;
    ok = vc_texture_hash_panel::resetDefaults() && ok;

    vc_environment::reset();
    vc_lighting::pump();
    vc_water_panel::reset();
    vc_world_panel::reset();
    vc_vegetation_panel::reset();
    vc_dff_capture_panel::reset();
    vc_native_water_panel::reset();
    vc_nocull_panel::reset();
    vc_texture_hash_panel::reset();
    page = Page::World;
    return ok;
}

void sessionControls(bool zh,const wchar_t* dir) {
    if (ImGui::Button(zh ? defaultsZh : "Reset all to defaults"))
        ImGui::OpenPopup("###reset_all_defaults");
    if (ImGui::BeginPopupModal("###reset_all_defaults",nullptr,ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextWrapped("%s",zh
            ? "将所有可持久化设置改为默认值，并停止实时贴图记录。改动仍需要点击保存才会写入磁盘。"
            : "Reset every persistent setting to its default and stop real-time texture recording. You still need to Save to write the changes to disk.");
        if (ImGui::Button(zh ? "重置" : "Reset",ImVec2(120,0))) {
            lastAction=Action::Defaults;
            lastResult={};
            lastDefaultsOk=resetAllToDefaults(dir);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(zh ? "取消" : "Cancel",ImVec2(120,0)))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    const auto pending=host_ini::pendingCount();
    ImGui::BeginDisabled(pending==0);
    if (ImGui::Button(zh ? saveZh : "Save")) finish(Action::Save);
    const char* revertLabel=zh ? revertZh : "Revert to saved";
    const auto& style=ImGui::GetStyle();
    if (ImGui::GetItemRectSize().x+style.ItemSpacing.x+ImGui::CalcTextSize(revertLabel).x+
        2*style.FramePadding.x<=ImGui::GetContentRegionAvail().x) ImGui::SameLine();
    if (ImGui::Button(revertLabel)) finish(Action::Revert);
    ImGui::EndDisabled();
    const auto remaining=host_ini::pendingCount();
    if (remaining) ImGui::TextWrapped(zh ? pendingZh : "%zu unsaved changes. Close the panel to keep them for this game. Save to use them next time.",remaining);
    if (lastAction==Action::None) return;
    if (lastAction==Action::Defaults) {
        ImGui::TextWrapped("%s",zh
            ? (lastDefaultsOk ? defaultsDoneZh : defaultsFailedZh)
            : (lastDefaultsOk
                ? "Defaults staged. Save to persist them."
                : "Some defaults could not be staged. Check file permissions or external changes."));
        return;
    }
    if (lastResult.pending) {
        ImGui::TextWrapped("%s",zh ? retryZh : "Some edits could not be processed. Check permissions and retry.");
    } else if (!remaining && lastResult.conflicts.empty()) {
        const bool saved=lastAction==Action::Save;
        ImGui::TextUnformatted(saved ? (zh ? savedZh : "Saved.") : (zh ? revertedZh : "Reverted to saved settings."));
    }
    if (!lastResult.conflicts.empty()) {
        ImGui::TextWrapped("%s",zh ? conflictZh : "External changes were kept:");
        for (const auto& key:lastResult.conflicts)
            ImGui::BulletText("[%s] %s",key.section.c_str(),key.key.c_str());
    }
}
void selectLanguage(bool zh) {
    const std::string name=zh ? "zh-CN" : "en";
    if (host_ini::write(languageFile,"Panel","Language",languageToken,name,false)) {
        languageToken={true,name};
        chinese=zh;
        languageWriteFailed=false;
    } else {
        readLanguage();
        languageWriteFailed=true;
    }
}
}
bool VcPanelUseChinese() { return chinese && VcPluginPanelHasChineseFont(); }
void OpenVcPluginSettings(const wchar_t* dir) {
    host_ini::beginSession();
    languageFile=std::filesystem::path(dir)/L"VCRTXRemix"/L"RTXLights.ini";
    readLanguage();
    vc_environment::reset();
    vc_water_panel::reset();
    vc_world_panel::reset();
    vc_vegetation_panel::reset();
    vc_dff_capture_panel::reset();
    vc_native_water_panel::reset();
    vc_nocull_panel::reset();
    vc_texture_hash_panel::reset();
}
const char* VcPluginPanelGlyphs() {
    static const std::string chars=[] {
        std::string s="罪恶都市插件设置中文语言关闭保存重置全部为默认值取消语言选择失败本次调整只影响插件中相应的功能";
        for (auto text:{saveZh,revertZh,defaultsZh,pendingZh,savedZh,revertedZh,retryZh,conflictZh,defaultsDoneZh,defaultsFailedZh,languageErrorZh}) s+=text;
        for (const auto& p:pages) s+=p.zh;
        s+=vc_environment::glyphs();
        s+=vc_water_panel::glyphs();
        s+=vc_lighting::glyphs();
        s+=vc_world_panel::glyphs();
        s+=vc_vegetation_panel::glyphs();
        s+=vc_dff_capture_panel::glyphs();
        s+=vc_native_water_panel::glyphs();
        s+=vc_nocull_panel::glyphs();
        s+=vc_texture_hash_panel::glyphs();
        return s;
    }();
    return chars.c_str();
}
void DrawVcPluginSettings(const wchar_t* dir) {
    const bool zh=VcPanelUseChinese();
    constexpr const char* shortEn[]={"World","Coronas","Vehicles","Water","Sky","Weather","Particles","Renderer","Frustum/LOD","Vegetation IPL","DFF Capture","Texture Hash"};
    constexpr const char* shortZh[]={"场景灯光","灯晕","车辆","水面","天空","天气","粒子","渲染","视锥/LOD","Vegetation IPL","DFF Capture","Texture Hash"};
    const auto& style=ImGui::GetStyle();
    const ImVec2 available=ImGui::GetContentRegionAvail();
    float longest=0.f;
    for (const auto& item:pages)
        longest=std::max(longest,ImGui::CalcTextSize(zh ? item.zh : item.en).x);
    const float navWidth=std::min(available.x*.35f,longest+style.ScrollbarSize+style.FramePadding.x*2);
    const auto flags=ImGuiTableFlags_BordersInnerV|ImGuiTableFlags_SizingFixedFit|ImGuiTableFlags_NoSavedSettings;
    if (!ImGui::BeginTable("###sections",2,flags,available)) return;
    ImGui::TableSetupColumn("###categories",ImGuiTableColumnFlags_WidthFixed,navWidth);
    ImGui::TableSetupColumn("###settings",ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::BeginChild("###navigation",ImVec2(0,0));
    ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign,ImVec2(.5f,.5f));
    for (const auto& item:pages) {
        const int index=static_cast<int>(item.page);
        const char* name=zh ? item.zh : item.en;
        const bool compact=ImGui::CalcTextSize(name).x > ImGui::GetContentRegionAvail().x;
        const char* label=compact ? (zh ? shortZh[index] : shortEn[index]) : name;
        ImGui::PushID(index);
        if (ImGui::Selectable(label,page==item.page,0,ImVec2(0,ImGui::GetFrameHeight())))
            page=item.page;
        if (compact && ImGui::IsItemHovered()) ImGui::SetTooltip("%s",name);
        ImGui::PopID();
    }
    ImGui::PopStyleVar();
    ImGui::Separator();
    if (ImGui::Button(zh ? "语言" : "Language",ImVec2(-FLT_MIN,ImGui::GetFrameHeight())))
        ImGui::OpenPopup("###language");
    if (ImGui::BeginPopup("###language")) {
        ImGui::BeginDisabled(!VcPluginPanelHasChineseFont());
        if (ImGui::Selectable("中文###zh",zh)) selectLanguage(true);
        ImGui::EndDisabled();
        if (ImGui::Selectable("English###en",!zh)) selectLanguage(false);
        ImGui::EndPopup();
    }
    ImGui::EndChild();
    ImGui::TableSetColumnIndex(1);
    sessionControls(zh,dir);
    ImGui::PushID(static_cast<int>(page));
    ImGui::BeginChild("###parameters",ImVec2(0,0),0,ImGuiWindowFlags_HorizontalScrollbar);
    const auto& current=pages[static_cast<int>(page)];
    ImGui::SeparatorText(zh ? current.zh : current.en);
    if (languageWriteFailed) ImGui::TextWrapped("%s",zh ? languageErrorZh : "Could not stage the language choice. Please retry.");
    switch (page) {
    case Page::World: vc_lighting::draw(vc_lighting::Group::World,dir); break;
    case Page::Coronas: vc_lighting::draw(vc_lighting::Group::Coronas,dir); break;
    case Page::Vehicles:
        vc_environment::drawBurntVehicles(dir);
        vc_lighting::draw(vc_lighting::Group::Vehicles,dir);
        break;
    case Page::Water: vc_native_water_panel::draw(dir); vc_water_panel::draw(dir); break;
    case Page::Sky: vc_environment::draw(vc_environment::Group::Sky,dir); break;
    case Page::Weather: vc_environment::draw(vc_environment::Group::Weather,dir); break;
    case Page::Particles: vc_environment::draw(vc_environment::Group::Particles,dir); break;
    case Page::Renderer: vc_world_panel::draw(dir); break;
    case Page::NoCull: vc_nocull_panel::draw(dir); break;
    case Page::Vegetation: vc_vegetation_panel::draw(dir); vc_environment::draw(vc_environment::Group::Vegetation,dir); break;
    case Page::DffCapture: vc_dff_capture_panel::draw(dir); break;
    case Page::TextureHash: vc_texture_hash_panel::draw(); break;
    }
    ImGui::EndChild();
    ImGui::PopID();
    ImGui::EndTable();
}
bool VcPluginSettingsNeedsPump() { return vc_lighting::pending(); }
void PumpVcPluginSettings() { vc_lighting::pump(); }
