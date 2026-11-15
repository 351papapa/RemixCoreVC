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
#include "NoIplParameters.h"
#include "TextureHashParameters.h"
#include "imgui.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <string>
#include <windows.h>

namespace {
enum class Page { World, Coronas, Vehicles, Water, Sky, Weather, Particles, Renderer, NoCull, Vegetation, DffCapture, TextureHash, NativeIpl, Logs };
struct Section { Page page; const char* zh; const char* en; };
constexpr Section pages[] = {
    {Page::World,"场景灯光","World lights"}, {Page::Coronas,"灯晕与灯芯","Coronas"},
    {Page::Vehicles,"车辆与灯光","Vehicles and lights"}, {Page::Water,"水面交互","Water interaction"},
    {Page::Sky,"天空与日月","Sky, sun and moon"}, {Page::Weather,"天气","Weather"},
    {Page::Particles,"粒子特效","Particle effects"}, {Page::Renderer,"渲染方式","Rendering mode"},
    {Page::NoCull,"视锥与 LOD","Frustum and LOD"}, {Page::Vegetation,"Vegetation IPL","Vegetation IPL"},
    {Page::DffCapture,"DFF Capture","DFF Capture"},
    {Page::TextureHash,"Texture Hash","Texture Hash"},
    {Page::NativeIpl,"原生地图 IPL","Native IPL"}, {Page::Logs,"日志","Logs"}
};
Page page=Page::World;
host_ini::Value languageToken;
bool chinese=false;
bool languageWriteFailed=false;
std::filesystem::path languageFile;
enum class Action { None, Save, Revert };
Action lastAction=Action::None;
host_ini::Result lastResult{};
constexpr const char* saveZh="保存";
constexpr const char* revertZh="还原到上次保存";
constexpr const char* pendingZh="已暂存 %zu 项修改。关闭面板保留草稿；保存写入磁盘，生效方式见各项说明。";
constexpr const char* languageErrorZh="无法暂存语言选择，请重试。";
constexpr const char* savedZh="已保存。";
constexpr const char* revertedZh="已还原到上次保存。";
constexpr const char* retryZh="仍有修改未能处理。请检查文件权限后重试。";
constexpr const char* conflictZh="保留了其他程序修改的值：";

enum class LogApply { Restart, Save, Preview };
struct LogOption {
    const char* section;
    const char* key;
    const char* zh;
    const char* en;
    const char* output;
    bool enabledByDefault;
    LogApply apply;
};
constexpr LogOption logOptions[] = {
    {"PluginLogging.RTXLights", "EnableLog", "RTXLights 场景灯光诊断", "RTXLights world light diagnostics",
     "logs/CityLights.log, logs/CoronaBoard.log, logs/fire_step.txt\n"
     "logs/RTXLights_Im3D.log, logs/RTXLights_LightCulling.log, logs/StadiumLED.log\n"
     "logs/LightCulling.log, logs/LightSources.log, logs/LightTransitions.log", true, LogApply::Restart},
    {"PluginLogging.RTXSphere", "EnableLog", "RTXSphere 天空与色彩诊断", "RTXSphere sky and color diagnostics",
     "logs/RTXSphere_sky.log, logs/RTXSphere_colorfix.log", true, LogApply::Restart},
    {"PluginLogging.vehlights", "EnableLog", "车辆灯光诊断", "Vehicle light diagnostics",
     "logs/VehLightsDebug.txt, logs/VehLights_MVLUpdated.log\n"
     "logs/VehLights_DetachedParts.log, logs/VehLights_MVLNativeTxd.log", true, LogApply::Restart},
    {"PluginLogging.noipl", "EnableLog", "植被与原生 IPL 日志", "Vegetation and native IPL logs",
     "logs/VegetationIPL.log, logs/NativeIPL.log", true, LogApply::Restart},
    {"PluginLogging.GTAVC_NoCull_MVL", "EnableLog", "NoCull 日志", "NoCull log",
     "logs/GTAVC_NoCull_MVL.log", true, LogApply::Restart},
    {"PluginLogging.DffCapture", "EnableLog", "DFF 捕捉诊断", "DFF capture diagnostics",
     "logs/DffCapture.log", true, LogApply::Restart},
    {"PluginLogging.WaterLab", "EnableLog", "水面交互诊断", "WaterLab diagnostics",
     "logs/WaterLab.log", true, LogApply::Restart},
    {"PluginLogging.ParticleAnchors", "EnableLog", "粒子诊断", "Particle diagnostics",
     "logs/EngineParticles.log, logs/ParticleMigration.log", true, LogApply::Restart},
    {"PluginLogging.Environment", "EnableLog", "时间、场景与湿度诊断", "Time, world and wetness diagnostics",
     "logs/RemixCoreVC_Time.log, logs/RemixCoreVC_NumosWorld.log, logs/WetnessZones.log", true, LogApply::Restart},
    {"PluginLogging.VCPluginSettings", "EnableLog", "F10 面板日志", "F10 panel log",
     "logs/VCPluginSettings.log", true, LogApply::Restart},
    {"RTXLights.LightCulling", "Diagnostics", "灯光剔除统计", "Light culling diagnostics",
     "logs/LightCulling.log, logs/LightTransitions.log", true, LogApply::Restart},
    {"RTXLights.LightSourceLog", "Enabled", "逐灯来源追踪", "Per-light source tracing",
     "logs/LightSources.log", true, LogApply::Restart},
    {"ParticleAnchors.EngineParticles", "Telemetry", "相机遥测", "Camera telemetry",
     "logs/CameraTelemetry.log", false, LogApply::Restart},
    {"GTAVC_NoCull_MVL.Culling", "Diagnostics", "NoCull 周期统计", "NoCull periodic diagnostics",
     "logs/GTAVC_NoCull_MVL.log", true, LogApply::Preview},
    {"WorldMeshVC.WorldMesh", "Diagnostics", "WorldMesh 详细诊断", "WorldMesh detailed diagnostics",
     "logs/WorldMeshVC.log", false, LogApply::Save},
};
constexpr struct LogGroup { LogApply apply; const char* zh; const char* en; } logGroups[] = {
    {LogApply::Restart, "保存并重启游戏后生效", "Applies after saving and restarting"},
    {LogApply::Save, "保存后生效", "Applies after saving"},
    {LogApply::Preview, "即时预览，保存后保留", "Live preview, retained on Save"},
};
constexpr const char* logErrorZh="无法读取或暂存日志设置。请检查 RemixCore.ini 后重试。";
constexpr const char* startupErrorsZh="部分模块仍会记录启动错误。";
constexpr const char* captureLinksZh="纹理哈希由 Texture Hash 写入 logs/TextureHashVC.csv。模型导出见 DFF Capture。";
constexpr const char* measureLinkZh="WorldMesh 帧测量由 [WorldMeshVC.Validation] 的 Measure 单独控制，写入 logs/WorldMeshVC_frames_<id>.csv。";
std::array<host_ini::Request, std::size(logOptions)> logValues{};
ULONGLONG nextLogRead=0;
bool logWriteFailed=false;

void drawLogs(const wchar_t* directory, bool zh) {
    const auto file=std::filesystem::path(directory)/L"VCRTXRemix"/L"RemixCore.ini";
    const auto now=GetTickCount64();
    if (now>=nextLogRead) {
        for (size_t i=0; i<logValues.size(); ++i)
            logValues[i]={logOptions[i].section,logOptions[i].key};
        host_ini::readMany(file,logValues.data(),logValues.size());
        nextLogRead=now+600;
    }
    bool readable=true;
    for (const auto& group:logGroups) {
        ImGui::SeparatorText(zh ? group.zh : group.en);
        for (size_t i=0; i<logValues.size(); ++i) {
            const auto& option=logOptions[i];
            if (option.apply!=group.apply) continue;
            auto& entry=logValues[i];
            readable=readable && entry.readable;
            bool enabled=entry.value.present ? std::strtol(entry.value.text.c_str(),nullptr,10)!=0
                                             : option.enabledByDefault;
            ImGui::PushID(option.section);
            ImGui::BeginDisabled(!entry.readable);
            if (ImGui::Checkbox(zh ? option.zh : option.en,&enabled)) {
                const char* value=enabled ? "1" : "0";
                const bool preview=option.apply==LogApply::Preview;
                logWriteFailed=!host_ini::write(file,entry.section,entry.key,entry.value,value,preview);
                if (logWriteFailed) nextLogRead=0;
                else {
                    entry.value={true,value};
                    if (preview) vc_nocull_panel::reloadRuntime();
                }
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s",option.output);
            ImGui::PopID();
        }
    }
    if (!readable || logWriteFailed)
        ImGui::TextWrapped("%s",zh ? logErrorZh : "Could not read or stage the log settings. Check RemixCore.ini and retry.");
    ImGui::Separator();
    ImGui::TextWrapped("%s",zh ? startupErrorsZh : "Some modules still report startup errors.");
    ImGui::TextWrapped("%s",zh ? captureLinksZh : "Texture Hash writes logs/TextureHashVC.csv. Use DFF Capture for model exports.");
    ImGui::TextWrapped("%s",zh ? measureLinkZh : "Measure in [WorldMeshVC.Validation] writes logs/WorldMeshVC_frames_<id>.csv.");
}

void readLanguage() {
    languageToken={};
    host_ini::read(languageFile,"Panel","Language",languageToken);
    chinese=languageToken.present ? languageToken.text=="zh-CN" : PRIMARYLANGID(GetUserDefaultUILanguage())==LANG_CHINESE;
    languageWriteFailed=false;
}
void finish(Action action) {
    lastAction=action;
    lastResult=action==Action::Save ? host_ini::saveSession() : host_ini::revertSession();
    if (action==Action::Revert && lastResult.ok) vc_noipl_panel::onSessionReverted();
    auto refresh=lastResult.changed;
    refresh.insert(refresh.end(),lastResult.conflicts.begin(),lastResult.conflicts.end());
    if (refresh.empty()) return;
    readLanguage();
    nextLogRead=0;
    logWriteFailed=false;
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
    vc_noipl_panel::reset();
}
void sessionControls(bool zh) {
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
    if (remaining) ImGui::TextWrapped(zh ? pendingZh : "%zu unsaved changes. Closing retains the draft; Save persists it. Apply behavior is described per setting.",remaining);
    if (lastAction==Action::None) return;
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
    nextLogRead=0;
    logWriteFailed=false;
    vc_environment::reset();
    vc_water_panel::reset();
    vc_world_panel::reset();
    vc_vegetation_panel::reset();
    vc_dff_capture_panel::reset();
    vc_native_water_panel::reset();
    vc_nocull_panel::reset();
    vc_texture_hash_panel::reset();
    vc_noipl_panel::reset();
}
const char* VcPluginPanelGlyphs() {
    static const std::string chars=[] {
        std::string s="罪恶都市插件设置中文语言关闭保存语言选择失败本次调整只影响插件中相应的功能";
        for (auto text:{saveZh,revertZh,pendingZh,savedZh,revertedZh,retryZh,conflictZh,languageErrorZh}) s+=text;
        for (const auto& p:pages) s+=p.zh;
        for (const auto& option:logOptions) s+=option.zh;
        for (const auto& group:logGroups) s+=group.zh;
        for (auto text:{logErrorZh,startupErrorsZh,captureLinksZh,measureLinkZh}) s+=text;
        s+=vc_environment::glyphs();
        s+=vc_water_panel::glyphs();
        s+=vc_lighting::glyphs();
        s+=vc_world_panel::glyphs();
        s+=vc_vegetation_panel::glyphs();
        s+=vc_dff_capture_panel::glyphs();
        s+=vc_native_water_panel::glyphs();
        s+=vc_nocull_panel::glyphs();
        s+=vc_texture_hash_panel::glyphs();
        s+=vc_noipl_panel::glyphs();
        return s;
    }();
    return chars.c_str();
}
void DrawVcPluginSettings(const wchar_t* dir) {
    const bool zh=VcPanelUseChinese();
    constexpr const char* shortEn[]={"World","Coronas","Vehicles","Water","Sky","Weather","Particles","Renderer","Frustum/LOD","Vegetation IPL","DFF Capture","Texture Hash","Native IPL","Logs"};
    constexpr const char* shortZh[]={"场景灯光","灯晕","车辆","水面","天空","天气","粒子","渲染","视锥/LOD","Vegetation IPL","DFF Capture","Texture Hash","原生 IPL","日志"};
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
    sessionControls(zh);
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
    case Page::NativeIpl: vc_noipl_panel::draw(dir); break;
    case Page::Logs: drawLogs(dir,zh); break;
    }
    ImGui::EndChild();
    ImGui::PopID();
    ImGui::EndTable();
}
bool VcPluginSettingsNeedsPump() { return vc_lighting::pending(); }
void PumpVcPluginSettings() { vc_lighting::pump(); }
