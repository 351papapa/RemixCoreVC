#include "LightingParameters.h"
#include "LightingBindings.h"
#include "HostIni.h"
#include "PanelLanguage.h"
#include "LightCulling.h"
#include <imgui.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <mutex>
#include <vector>

namespace vc_lighting {
namespace {
constexpr const char* conflictZh = "保存失败。请检查文件权限，或重读其他程序修改后的值。";
constexpr const char* reloadZh = "重读配置";
constexpr const char* hintZh = "点击开关或拖动数值，释放后预览。按住 Ctrl 点击数值可直接输入。";
constexpr const char* worldZh = "启用城市灯接管后，额外二维灯源由城市数据库提供。灯表中逐灯指定的参数优先。";
constexpr const char* coronaZh = "这些参数调整游戏生成的光晕灯芯。启用排重前，请确认其他插件也绘制了对应灯组。";
constexpr const char* missingZh = "无法读取配置";
constexpr const char* groupTitlesZh[] = {"游戏光源", "二维灯源", "城市灯", "灯光剔除", "探照灯", "光晕灯芯", "车辆灯具", "出租车", "警灯"};
constexpr const char* sectionNames[] = {"Lights","2DFX Extension","CityLights","LightCulling","Searchlight","CoronaBoard","RTXLights","TaxiLight","Siren"};
constexpr const char* groupTitlesEn[] = {"Game lights","2DFX","City lights","Light culling","Searchlight","Corona boards","Vehicle lights","Taxi","Emergency lights"};
struct FieldState { host_ini::Value token; float value=0; bool readable=false; };
struct Page { std::filesystem::path file; std::vector<FieldState> fields; int lastFrame=-2; bool failed=false; };
struct Change { const Control* field; float value; };
std::array<Page,3> pages;
std::mutex changesMutex;
std::vector<Change> changes;
std::atomic<bool> dirty{false};

List controls(Group group) {
    switch (group) {
    case Group::World: return world();
    case Group::Coronas: return coronas();
    default: return vehicles();
    }
}
float decode(const Control& item,const host_ini::Value& token) {
    float value=item.fallback;
    if (token.present) {
        const auto& text=token.text;
        float parsed=0;
        auto pos=std::from_chars(text.data(),text.data()+text.size(),parsed);
        if (pos.ec==std::errc{} && pos.ptr==text.data()+text.size() && std::isfinite(parsed)) value=parsed;
    }
    return value;
}
void reload(Page& page,List list) {
    page.fields.clear();
    std::vector<host_ini::Request> requests;
    requests.reserve(list.count);
    for (size_t i=0;i<list.count;++i) requests.push_back({list.first[i].section,list.first[i].key,{}});
    host_ini::readMany(page.file,requests.data(),requests.size());
    for (size_t i=0;i<list.count;++i) {
        const auto& item=list.first[i];
        FieldState field;
        field.readable=requests[i].readable;
        field.token=std::move(requests[i].value);
        field.value=decode(item,field.token);
        page.fields.push_back(std::move(field));
    }
}
void enqueue(const Control& item,float value) {
    std::lock_guard<std::mutex> lock(changesMutex);
    auto found=std::find_if(changes.begin(),changes.end(),[&](const Change& change){return change.field==&item;});
    if (found==changes.end()) changes.push_back({&item,value});
    else found->value=value;
    dirty.store(true,std::memory_order_release);
}
bool commit(Page& page,FieldState& state,const Control& item) {
    float value=std::clamp(state.value,item.low,item.high);
    if (!std::isfinite(value)) return false;
    char buf[32];
    auto result=std::to_chars(buf,buf+sizeof(buf),value);
    if (result.ec!=std::errc{}) return false;
    std::string str(buf,result.ptr);
    if (!host_ini::write(page.file,item.section,item.key,state.token,str)) return false;
    state.token={true,str};
    state.value=value;
    enqueue(item,value);
    return true;
}
}
bool pending() { return dirty.load(std::memory_order_acquire); }
void pump() {
    if (!pending()) return;
    std::vector<Change> work;
    {
        std::lock_guard<std::mutex> lock(changesMutex);
        changes.swap(work);
        dirty.store(false,std::memory_order_release);
    }
    bool reloadCulling=false;
    for (const auto& edit:work) {
        if (auto field=std::get_if<bool*>(&edit.field->field)) **field=edit.value!=0;
        else *std::get<float*>(edit.field->field)=edit.value;
        reloadCulling |= std::string_view(edit.field->section)=="LightCulling";
    }
    // The central culler owns a second settings block and its visibility history.
    // Reload/reset it through its original entry point after a culling edit only.
    if (reloadCulling) LightCulling_LoadConfig(".\\VCRTXRemix\\RTXLights.ini");
}
void refresh(const std::vector<host_ini::Key>& keys) {
    for (const auto& key:keys) {
        const auto file=key.file.filename();
        for (auto group:{Group::World,Group::Coronas,Group::Vehicles}) {
            if (file!=(group==Group::Vehicles ? L"VehLightsRTX.ini" : L"RTXLights.ini")) continue;
            auto list=controls(group);
            for (size_t i=0;i<list.count;++i) {
                const auto& item=list.first[i];
                if (key.section!=item.section || key.key!=item.key) continue;
                auto& page=pages[static_cast<size_t>(group)];
                page.lastFrame=-2;
                host_ini::Value disk;
                if (host_ini::read(key.file,key.section,key.key,disk)) enqueue(item,decode(item,disk));
            }
        }
    }
}
const char* glyphs() {
    static const std::string text=[] {
        std::string s=std::string(conflictZh)+reloadZh+hintZh+worldZh+coronaZh+missingZh;
        for (const auto* title:groupTitlesZh) s+=title;
        for (auto group:{Group::World,Group::Coronas,Group::Vehicles}) {
            auto list=controls(group);
            for (size_t i=0;i<list.count;++i) s+=list.first[i].zh;
        }
        return s;
    }();
    return text.c_str();
}
void draw(Group group,const wchar_t* gameDirectory) {
    if (!gameDirectory || !*gameDirectory) return;
    auto& page=pages.at(static_cast<size_t>(group));
    auto list=controls(group);
    const bool zh=VcPanelUseChinese();
    const auto file=std::filesystem::path(gameDirectory)/L"VCRTXRemix"/
        (group==Group::Vehicles ? L"VehLightsRTX.ini" : L"RTXLights.ini");
    ImGui::PushID(static_cast<int>(group));
    const int frame=ImGui::GetFrameCount();
    const bool refresh=ImGui::SmallButton(zh ? reloadZh : "Reload settings");
    if (refresh || page.file!=file || page.lastFrame+1!=frame) {
        page.file=file;
        reload(page,list);
        page.failed=false;
    }
    page.lastFrame=frame;
    ImGui::TextWrapped("%s",zh ? hintZh : "Toggle a switch or release a drag to preview. Ctrl-click a number for direct input.");
    if (group==Group::World) ImGui::TextWrapped("%s",zh ? worldZh : "City takeover supplies 2DFX lights from its database. Per-lamp overrides take precedence.");
    if (group==Group::Coronas) ImGui::TextWrapped("%s",zh ? coronaZh : "These change the game's corona cores. Skip duplicate rows only if another provider draws those groups.");
    if (page.failed) ImGui::TextWrapped("%s",zh ? conflictZh : "Could not save. Check permissions or reload after an external edit.");
    for (size_t section=0;section<std::size(sectionNames);++section) {
        bool opened=false;
        for (size_t i=0;i<list.count;++i) {
            const auto& item=list.first[i];
            if (std::string_view(item.section)!=sectionNames[section]) continue;
            if (!opened) {
                ImGui::Separator();
                ImGui::TextUnformatted(zh ? groupTitlesZh[section] : groupTitlesEn[section]);
                opened=true;
            }
            auto& state=page.fields[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::BeginDisabled(!state.readable);
            const char* label=zh ? item.zh : item.en;
            bool save=false;
            if (std::holds_alternative<bool*>(item.field)) {
                bool checked=state.value!=0;
                if (ImGui::Checkbox(label,&checked)) { state.value=checked ? 1.f : 0.f; save=true; }
            } else {
                ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x*.36f);
                // Use the current value to choose speed so low values on wide-scale
                // intensity controls remain practical to edit by dragging.
                float speed=(std::max)(0.001f,std::abs(state.value)*.01f);
                ImGui::DragFloat(label,&state.value,speed,item.low,item.high,"%.4g",ImGuiSliderFlags_AlwaysClamp);
                save=ImGui::IsItemDeactivatedAfterEdit();
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("[%s] %s%s",item.section,item.key,
                    state.readable ? "" : (zh ? missingZh : " (unavailable)"));
            }
            ImGui::PopID();
            if (save) {
                page.failed=!commit(page,state,item);
                if (page.failed) { reload(page,list); }
            }
        }
    }
    ImGui::PopID();
}

bool resetDefaults(const wchar_t* gameDirectory) {
    if (!gameDirectory || !*gameDirectory) return false;
    bool ok = true;
    for (auto group : {Group::World, Group::Coronas, Group::Vehicles}) {
        const auto file = std::filesystem::path(gameDirectory) / L"VCRTXRemix" /
            (group == Group::Vehicles ? L"VehLightsRTX.ini" : L"RTXLights.ini");
        std::error_code error;
        const bool exists = std::filesystem::exists(file, error);
        if (error) {
            ok = false;
            continue;
        }
        auto list = controls(group);
        auto& page = pages[static_cast<size_t>(group)];
        for (size_t i = 0; i < list.count; ++i) {
            const auto& item = list.first[i];
            host_ini::Value token;
            if (!host_ini::read(file, item.section, item.key, token)) {
                if (!exists) continue;
                ok = false;
                continue;
            }
            char text[48]{};
            const auto converted = std::to_chars(
                text, text + sizeof(text), item.fallback, std::chars_format::general, 7);
            if (converted.ec != std::errc{} ||
                !host_ini::write(file, item.section, item.key, token, std::string(text, converted.ptr))) {
                ok = false;
                continue;
            }
            enqueue(item, item.fallback);
        }
        page.file = file;
        page.lastFrame = -2;
        page.failed = false;
    }
    pump();
    return ok;
}
}
