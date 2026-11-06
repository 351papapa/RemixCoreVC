#include "NoCullParameters.h"
#include "HostIni.h"
#include "NoCullModule.h"
#include "PanelLanguage.h"
#include "imgui.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>
#include <windows.h>

namespace vc_nocull_panel {
namespace {
constexpr const char* title = "视锥、LOD 与流送";
constexpr const char* unavailable = "NoCull 模块未成功安装。请检查 GTAVC_NoCull_MVL.log。";
constexpr const char* fileFailure =
    "无法读取或暂存全部 NoCull 设置，请检查 RemixCore.ini 的 [NoCull.*] 分区。";
constexpr const char* parseFailure = "部分数值无效，当前进程已使用安全默认值；请重新调整该值后保存。";
constexpr const char* masterHelp =
    "关闭后，视锥、LOD、扫描、流送、遮挡、角色动画和距离环都立即回退为原版路径。"
    "FlatWater360 与日志文件开关在下次启动时完全按这里的选择执行。";
constexpr const char* restartHelp =
    "这一项会写入 INI，但当前游戏进程不会重新安装或撤销直接修改的游戏机器码；重开游戏后生效。";

enum class Kind { Boolean, Integer, Float };
enum class Group { Visibility, Ring, Scan, Occlusion, Ped, Restart, Diagnostics, Count };

struct Field {
    const char* section;
    const char* key;
    const char* zhLabel;
    const char* enLabel;
    const char* zhHelp;
    const char* enHelp;
    Kind kind;
    Group group;
    bool restartOnly;
    bool* boolean;
    int* integer;
    float* decimal;
    int minimum;
    int maximum;
    float minimumFloat;
    float maximumFloat;
    const char* format;
};

Field makeBool(const char* section, const char* key, const char* zh, const char* en,
               const char* zhHelpText, const char* enHelpText, Group group, bool restartOnly,
               bool* value) {
    return {section, key, zh, en, zhHelpText, enHelpText, Kind::Boolean, group, restartOnly,
            value, nullptr, nullptr, 0, 0, 0, 0, nullptr};
}
Field makeInt(const char* section, const char* key, const char* zh, const char* en,
              const char* zhHelpText, const char* enHelpText, Group group, bool restartOnly,
              int* value, int minimum, int maximum, const char* format) {
    return {section, key, zh, en, zhHelpText, enHelpText, Kind::Integer, group, restartOnly,
            nullptr, value, nullptr, minimum, maximum, 0, 0, format};
}
Field makeFloat(const char* section, const char* key, const char* zh, const char* en,
                const char* zhHelpText, const char* enHelpText, Group group, bool restartOnly,
                float* value, float minimum, float maximum, const char* format) {
    return {section, key, zh, en, zhHelpText, enHelpText, Kind::Float, group, restartOnly,
            nullptr, nullptr, value, 0, 0, minimum, maximum, format};
}

constexpr const char* groupZh[] = {
    "基础可见性",
    "距离环与流送",
    "扫描与原版遮挡",
    "建筑射线遮挡",
    "角色动画",
    "重启生效",
    "诊断日志",
};
constexpr const char* groupEn[] = {
    "Basic visibility",
    "Distance ring and streaming",
    "Scanning and native occlusion",
    "Building ray occlusion",
    "Ped animation",
    "Restart required",
    "Diagnostics",
};

struct Entry {
    host_ini::Value token;
    bool readable = false;
};

nocull::RuntimeSettings state;
std::vector<Field> fields;
std::vector<Entry> entries;
std::filesystem::path file;
ULONGLONG nextRead = 0;
bool editing = false;
bool failed = false;
bool invalidValue = false;

void initializeFields() {
    if (!fields.empty()) return;
    fields = {
        makeBool("Culling","Enabled","启用 GTAVC NoCull MVL 全部功能","Enable all GTAVC NoCull MVL features",
                 masterHelp,"When off, frustum, LOD, scan, streaming, occlusion, animation and distance-ring paths immediately use native behavior. FlatWater360 and file logging follow this choice at the next launch.",
                 Group::Visibility,false,&state.enabled),
        makeBool("Culling","NativeFrontVisibility","使用原版前向可见性","Native front visibility",
                 "使用原版视锥判断作为基线，只扩展相机后方与配对 LOD；关闭后改用 RearRadius 的旧半径策略。",
                 "Use the native frustum as the baseline and extend rear/pair-LOD handling. Off falls back to the legacy RearRadius policy.",
                 Group::Visibility,false,&state.nativeFrontVisibility),
        makeInt("Culling","RearRadius","后方实体可见半径","Rear entity radius",
                 "旧半径路径中，相机附近实体的强制可见与可选遮挡跳过范围；使用原版前向可见性时，后方配对 LOD 主要由 ReflectionLodRadius 控制。",
                 "Legacy force-visible and optional occlusion-bypass radius. With native front visibility, rear paired LOD retention is mainly controlled by ReflectionLodRadius.",
                 Group::Visibility,false,&state.rearRadius,0,5000,"%d"),
        makeInt("Culling","ReflectionLodRadius","相机后方 LOD 保留范围","Rear/reflection LOD radius",
                 "相机后方和反射路径中，成对建筑 LOD 的保留半径。它不是全局绘制距离，也不会扩大相机远裁剪面。",
                 "Retention radius for paired building LODs used by rear and reflection paths. It is not a global draw distance or camera far-clip override.",
                 Group::Visibility,false,&state.reflectionLodRadius,0,5000,"%d"),
        makeInt("Culling","BuildingFrustumHorizontalDegrees","建筑宽视锥水平角","Building frustum horizontal angle",
                 "仅用于建筑和 dummy。0 关闭宽视锥；有效范围为 30 到 170 度，不会修改相机 FOV。",
                 "Buildings and dummies only. 0 disables it; the useful range is 30-170 degrees. Camera FOV is unchanged.",
                 Group::Visibility,false,&state.buildingFrustumHorizontalDegrees,0,170,"%d deg"),

        makeBool("Culling","DistanceRing","启用近距 HD/LOD 距离环","Enable inner HD/LOD ring",
                 "临时扩展近处成对 HD/LOD 的查询范围，并在每次原生调用后恢复模型距离；不会写全局绘制距离。",
                 "Temporarily extends the inner paired HD/LOD query and restores model distances after each native call. No global draw distance is written.",
                 Group::Ring,false,&state.distanceRing),
        makeInt("Culling","InnerModelRadius","近距 HD/LOD 环半径","Inner HD/LOD ring radius",
                 "近处成对建筑维持 HD 选择、并让距离环参与扫描和异步流送的半径。",
                 "Radius in which paired buildings keep HD selection and the ring participates in scanning and asynchronous streaming.",
                 Group::Ring,false,&state.innerModelRadius,0,5000,"%d"),
        makeBool("Culling","StreamingRecovery","启用异步建筑/TXD 恢复","Enable asynchronous building/TXD recovery",
                 "只通过现有流送入口提高已请求建筑和 TXD 的优先级；不会强载、固定或删除模型。关闭后钩子保留但不再工作。",
                 "Raises priority through the existing streaming entry for already-requested buildings and TXDs. It does not force, pin or delete models.",
                 Group::Ring,false,&state.streamingRecovery),
        makeBool("Culling","StreamingRecoveryCutscenes","户外过场也执行流送恢复","Recover streaming in outdoor cutscenes",
                 "允许户外过场使用现有的异步建筑/TXD 恢复；暂停、室内、禁流和流送通道错误仍会阻止恢复。",
                 "Allow outdoor cutscenes to use existing asynchronous recovery. Pauses, interiors, disabled streaming and channel errors still block it.",
                 Group::Ring,false,&state.streamingRecoveryCutscenes),
        makeInt("Culling","CutsceneHdRadius","过场 HD 扩展半径","Cutscene HD radius",
                 "仅在满足 DistanceRing、流送恢复、过场恢复和补充扫描条件时临时扩展 HD 选择、扫描与请求范围。",
                 "Temporarily extends HD selection, scanning and requests during eligible outdoor cutscenes.",
                 Group::Ring,false,&state.cutsceneHdRadius,0,5000,"%d"),
        makeInt("Culling","CutsceneLodRadius","过场 LOD 流送半径","Cutscene LOD streaming radius",
                 "仅把原生渲染器已请求的户外过场大建筑 LOD 加入异步恢复队列；不改变 LOD 绘制距离。",
                 "Adds renderer-requested outdoor cutscene building LODs to the asynchronous recovery queue. Draw distances are unchanged.",
                 Group::Ring,false,&state.cutsceneLodRadius,0,5000,"%d"),

        makeInt("Culling","ScanRadius","补充扇区扫描半径","Supplemental sector scan radius",
                 "补充扫描使用的最大水平半径；实际范围还会受 NearScanRadius 和可见实体预算限制。",
                 "Maximum horizontal radius for the supplemental scan. The effective range is also limited by NearScanRadius and the visible-entity budget.",
                 Group::Scan,false,&state.scanRadius,0,5000,"%d"),
        makeInt("Culling","NearScanRadius","近场扫描半径","Near scan radius",
                 "补充扫描的独立近场半径；实际半径取它与 ScanRadius 中较小的一个。",
                 "Independent near radius for the supplemental scan. The effective radius is the smaller of this and ScanRadius.",
                 Group::Scan,false,&state.nearScanRadius,0,5000,"%d"),
        makeBool("Culling","ExtraSectorScan","启用补充扇区扫描","Enable supplemental sector scan",
                 "按相机位置补扫邻近扇区，让远处的普通实体和流送候选经过扩展可见性包装器。",
                 "Rescan nearby sectors around the camera so distant entities and streaming candidates reach the extended visibility wrappers.",
                 Group::Scan,false,&state.extraSectorScan),
        makeBool("Culling","DisableOcclusionInRadius","半径内跳过原版遮挡","Bypass native occlusion inside radius",
                 "在 RearRadius 内跳过部分原版遮挡判断；建筑射线遮挡仍可对半径外配对 LOD 生效。",
                 "Bypass part of native occlusion inside RearRadius. Building ray occlusion can still apply to outer paired LODs.",
                 Group::Scan,false,&state.disableOcclusionInRadius),

        makeBool("Culling","BuildingRayOcclusion","启用建筑射线遮挡","Enable building ray occlusion",
                 "对半径外的成对建筑 LOD 做 9 探针、同遮挡物确认和近圈保护。若原生碰撞入口签名不匹配，会保持不可用。",
                 "Use nine probes, same-blocker confirmation and a near keeper zone for outer paired building LODs. Unavailable if the native collision signature differs.",
                 Group::Occlusion,false,&state.buildingRayOcclusion),
        makeInt("Culling","BuildingRayBudget","每帧射线预算","Building rays per frame",
                 "每帧最多处理的建筑遮挡探针数量，范围 1 到 256。",
                 "Maximum building-occlusion probes processed per frame, from 1 to 256.",
                 Group::Occlusion,false,&state.buildingRayBudget,1,256,"%d rays"),
        makeFloat("Culling","BuildingRayBudgetMs","射线时间预算","Building ray time budget",
                 "每帧建筑射线计算的时间上限，范围 0.1 到 5 毫秒。",
                 "Per-frame time limit for building-ray work, from 0.1 to 5 ms.",
                 Group::Occlusion,false,&state.buildingRayBudgetMs,0.1f,5.0f,"%.1f ms"),
        makeInt("Culling","BuildingNearKeepRadius","近圈强制保留半径","Building near keeper radius",
                 "包围盒接触该近圈的建筑永远不做射线剔除；有效下限为 60。",
                 "Buildings whose bounds reach this keeper zone always bypass ray culling. The effective minimum is 60.",
                 Group::Occlusion,false,&state.buildingNearKeepRadius,60,3000,"%d"),

        makeBool("Culling","AnimateOffscreenPeds","更新近处离屏角色动画","Animate nearby off-screen peds",
                 "为附近离屏角色完成完整骨骼矩阵更新，避免镜像和反射渲染复用过期蒙皮矩阵。",
                 "Complete full bone-matrix updates for nearby off-screen peds so mirrors and reflections do not reuse stale skinning matrices.",
                 Group::Ped,false,&state.animateOffscreenPeds),
        makeInt("Culling","OffscreenPedAnimRadius","离屏角色动画半径","Off-screen ped animation radius",
                 "只有相机与角色在该半径内时，才把离屏动画更新提升为完整更新。",
                 "Only peds inside this radius receive a full off-screen animation update.",
                 Group::Ped,false,&state.offscreenPedAnimRadius,0,3000,"%d"),

        makeBool("Culling","FlatWater360","启用平面水面 360 度可见","Enable flat-water 360 visibility",
                 "直接修改近、远水面渲染分支。当前进程不热撤销或重装机器码，因此重开游戏后生效。",
                 "Directly patches near and far water branches. Executable code is not hot-swapped, so this applies after restart.",
                 Group::Restart,true,&state.flatWater360),
        makeBool("GTAVC_NoCull_MVL","EnableLog","启动时创建 NoCull 日志","Create NoCull log at startup",
                 "控制诊断日志文件是否在启动时打开。运行中的日志句柄不会被关闭，因此重开游戏后生效。",
                 "Controls whether the diagnostic log is opened at startup. The live handle is not closed, so this applies after restart.",
                 Group::Restart,true,&state.enableLog),

        makeBool("Culling","Diagnostics","输出周期性能统计","Emit periodic diagnostics",
                 "控制距离环、扫描、流送、建筑射线和角色动画的周期统计。关闭不会关闭已经打开的日志文件。",
                 "Controls periodic ring, scan, streaming, building-ray and ped-animation statistics. It does not close an already-open log file.",
                 Group::Diagnostics,false,&state.diagnostics),
    };
    entries.resize(fields.size());
}

bool parseBool(const std::string& text) {
    return !(text == "0" || text == "false" || text == "False" || text == "FALSE" ||
             text == "no" || text == "No" || text == "NO");
}

template <typename T>
bool parseNumber(const std::string& text, T& value) {
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return parsed.ec == std::errc() && parsed.ptr == text.data() + text.size();
}

std::string fieldText(const Field& field) {
    if (field.kind == Kind::Boolean) return *field.boolean ? "1" : "0";
    char buffer[48]{};
    if (field.kind == Kind::Integer)
        std::snprintf(buffer, sizeof(buffer), "%d", *field.integer);
    else
        std::snprintf(buffer, sizeof(buffer), "%.2f", *field.decimal);
    return buffer;
}

void markWriteFailed() {
    failed = true;
    nextRead = 0;
}

bool writeField(const Field& field, Entry& entry) {
    if (!host_ini::write(file, field.section, field.key, entry.token, fieldText(field))) {
        markWriteFailed();
        return false;
    }
    entry.token = {true, fieldText(field)};
    return true;
}

void applyRuntime() {
    nocull::applySettings(state);
}

void readSettings() {
    initializeFields();
    std::vector<host_ini::Request> requests;
    requests.reserve(fields.size());
    for (const auto& field:fields)
        requests.push_back({field.section, field.key, {}, false});
    host_ini::readMany(file, requests.data(), requests.size());

    state = {};
    invalidValue = false;
    bool readable = true;
    for (size_t i = 0; i < fields.size(); ++i) {
        const auto& field = fields[i];
        auto& entry = entries[i];
        entry = {requests[i].value, requests[i].readable};
        readable = readable && entry.readable;
        if (!entry.token.present) continue;
        bool valid = true;
        if (field.kind == Kind::Boolean) {
            *field.boolean = parseBool(entry.token.text);
        } else if (field.kind == Kind::Integer) {
            int value = *field.integer;
            valid = parseNumber(entry.token.text, value);
            if (valid) *field.integer = std::clamp(value, field.minimum, field.maximum);
        } else {
            float value = *field.decimal;
            valid = parseNumber(entry.token.text, value) && std::isfinite(value);
            if (valid) *field.decimal = std::clamp(value, field.minimumFloat, field.maximumFloat);
        }
        if (!valid) invalidValue = true;
    }
    if (readable) applyRuntime();
    else markWriteFailed();
}

void drawField(const Field& field, Entry& entry) {
    const bool zh = VcPanelUseChinese();
    ImGui::PushID(field.key);
    ImGui::BeginDisabled(!entry.readable);
    bool changed = false;
    bool active = false;
    bool committed = false;
    if (field.kind == Kind::Boolean) {
        bool value = *field.boolean;
        changed = ImGui::Checkbox(zh ? field.zhLabel : field.enLabel, &value);
        if (changed) {
            *field.boolean = value;
            committed = true;
        }
    } else {
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * .56f);
        if (field.kind == Kind::Integer)
            changed = ImGui::SliderInt(zh ? field.zhLabel : field.enLabel, field.integer,
                                       field.minimum, field.maximum, field.format,
                                       ImGuiSliderFlags_AlwaysClamp);
        else
            changed = ImGui::SliderFloat(zh ? field.zhLabel : field.enLabel, field.decimal,
                                         field.minimumFloat, field.maximumFloat, field.format,
                                         ImGuiSliderFlags_AlwaysClamp);
        active = ImGui::IsItemActive();
        committed = ImGui::IsItemDeactivatedAfterEdit();
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered() && entry.readable)
        ImGui::SetTooltip("%s", zh ? field.zhHelp : field.enHelp);
    ImGui::PopID();

    editing = editing || active;
    if (changed && !field.restartOnly) applyRuntime();
    if (committed && !writeField(field, entry)) failed = true;
}

void drawGroup(Group group) {
    const bool zh = VcPanelUseChinese();
    ImGui::SeparatorText(zh ? groupZh[static_cast<int>(group)] : groupEn[static_cast<int>(group)]);
    for (size_t i = 0; i < fields.size(); ++i)
        if (fields[i].group == group) drawField(fields[i], entries[i]);
}
} // namespace

void reset() {
    initializeFields();
    entries.assign(fields.size(), {});
    nextRead = 0;
    editing = false;
    failed = false;
    invalidValue = false;
}

void reloadRuntime() {
    nocull::reloadSettings();
    nextRead = 0;
}

bool resetDefaults(const wchar_t* directory) {
    if (!directory || !*directory) return false;
    initializeFields();
    const auto path = std::filesystem::path(directory) / L"VCRTXRemix" / L"GTAVC_NoCull_MVL.ini";
    std::vector<host_ini::Request> requests;
    requests.reserve(fields.size());
    for (const auto& field : fields)
        requests.push_back({field.section, field.key, {}, false});
    host_ini::readMany(path, requests.data(), requests.size());
    entries.resize(fields.size());
    for (size_t i = 0; i < fields.size(); ++i)
        entries[i] = {requests[i].value, requests[i].readable};

    state = nocull::RuntimeSettings{};
    file = path;
    bool ok = true;
    bool readable = true;
    for (size_t i = 0; i < fields.size(); ++i) {
        readable = readable && entries[i].readable;
        ok = writeField(fields[i], entries[i]) && ok;
    }
    if (readable) applyRuntime();
    failed = !ok;
    invalidValue = false;
    nextRead = 0;
    return ok;
}

const char* glyphs() {
    static const std::string value = [] {
        initializeFields();
        std::string text = std::string(title) + unavailable + fileFailure + parseFailure +
            masterHelp + restartHelp;
        for (const auto* item:groupZh) text += item;
        for (const auto& field:fields) {
            text += field.zhLabel;
            text += field.zhHelp;
        }
        text += "NoCull 状态已启用已停用当前进程已安装未安装重启生效保存后写回"
                "建筑射线遮挡不可用：原生碰撞入口签名不匹配。";
        return text;
    }();
    return value.c_str();
}

void draw(const wchar_t* directory) {
    initializeFields();
    const bool zh = VcPanelUseChinese();
    ImGui::SeparatorText(zh ? title : "Frustum, LOD and streaming");
    if (!nocull::available()) {
        ImGui::TextWrapped("%s", zh ? unavailable : "The NoCull module did not install. Check GTAVC_NoCull_MVL.log.");
        return;
    }

    const auto path = std::filesystem::path(directory) / L"VCRTXRemix" / L"GTAVC_NoCull_MVL.ini";
    if (path != file) {
        file = path;
        reset();
    }

    const ULONGLONG now = GetTickCount64();
    if (!editing && now >= nextRead) {
        readSettings();
        nextRead = now + 600;
    }

    editing = false;
    for (int i = 0; i < static_cast<int>(Group::Count); ++i)
        drawGroup(static_cast<Group>(i));

    if (!nocull::buildingRayAvailable()) {
        ImGui::TextWrapped("%s", zh ? "建筑射线遮挡不可用：原生碰撞入口签名不匹配。"
                                    : "Building ray occlusion is unavailable: the native collision signature differs.");
    }
    ImGui::Text("%s: %s", zh ? "NoCull 状态" : "NoCull status",
                nocull::enabled() ? (zh ? "已启用" : "enabled") : (zh ? "已停用" : "disabled"));
    ImGui::Text("%s: %s", zh ? "FlatWater360 当前进程" : "FlatWater360 this session",
                nocull::flatWaterActive() ? (zh ? "已安装" : "installed") : (zh ? "未安装" : "not installed"));
    ImGui::TextWrapped("%s", zh ? restartHelp :
        "Restart-only values are staged in the INI. This process does not hot-install or remove direct executable patches.");
    if (failed || invalidValue) {
        ImGui::TextWrapped("%s", zh ? (invalidValue ? parseFailure : fileFailure) :
            (invalidValue ? "Some values were invalid and were clamped to safe defaults." :
                            "Could not read or stage the NoCull settings. Check the INI file."));
    }
}
} // namespace vc_nocull_panel
