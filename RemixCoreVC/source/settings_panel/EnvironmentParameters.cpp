#include "EnvironmentParameters.h"
#include "HostIni.h"
#include "PanelLanguage.h"
#include "imgui.h"
#include "../../include/core/VcPluginConfigPath.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <iterator>
#include <map>
#include <string>

void CoreReloadSunMoon();
void CoreReloadSkybox();
int CoreCurrentSkyMode();
void CoreReloadSkyBrightness();
void CoreReloadColorFix();
void CoreReloadScreenDrops();
void WeatherBridge_LoadConfig();
namespace vegetation_ipl { bool available(); void reloadEnabled(); }

namespace vc_environment {
namespace {
enum class Apply { Sun, Sky, Brightness, Weather, Color, Vegetation, ScreenDrops, Restart };
struct Option {
    const char* key;
    const char* zh;
    const char* en;
    float fallback, low, high;
    bool toggle = false;
    bool integer = false;
};
struct Control {
    host_ini::Value original;
    float value = 0;
    bool readable = false;
};
std::map<std::string, Control> cache;
bool failed = false;
bool skyModeLoaded = false;
host_ini::Value skyModeToken;
const char* tr(const char* zh, const char* en) { return VcPanelUseChinese() ? zh : en; }

constexpr Option sun[] = {
    {"SunRadianceScale","太阳光强倍率","Sun radiance",5,0,50},
    {"MoonRadianceScale","月光强度倍率","Moon radiance",.1f,0,10},
    {"SunAngularDiameter","太阳角直径","Sun angular diameter",.53f,.01f,20},
    {"MoonAngularDiameter","月亮角直径","Moon angular diameter",2,.01f,20},
    {"SunAzimuthOffsetDeg","太阳方位偏移（度）","Sun azimuth offset (degrees)",0,-180,180},
    {"SunElevationOffsetDeg","太阳高度偏移（度）","Sun elevation offset (degrees)",0,-90,90},
    {"SunAzimuthInvert","反转太阳方位","Invert sun azimuth",0,0,1,true},
    {"SunSmoothingSeconds","太阳方向平滑（秒）","Sun smoothing (seconds)",.4f,.01f,30}
};
constexpr Option classicSky[] = {
    {"SkyGradientCenter","天空渐变中心（度）","Sky gradient center (degrees)",0,-85,85}
};
constexpr Option legacySky[] = {
    {"SkyTopBlendFactor","天空顶部混合","Upper sky blend",.7f,0,1},
    {"SkyBottomBlendFactor","天空底部混合","Lower sky blend",.5f,0,1},
    {"HorizonAngle","地平线角度","Horizon angle",-10,-89.9f,89.9f},
    {"SkyGlowAngle","天空辉光角度","Sky glow angle",30,-89.8f,89.9f}
};
constexpr Option brightness[] = {
    {"Enable","按游戏时刻控制天空亮度","Use game time for sky brightness",1,0,1,true},
    {"WeatherTransitionSeconds","天气亮度过渡（秒）","Weather brightness transition (seconds)",10,0,120}
};
constexpr Option weather[] = {{"Enabled","同步 VC 天气到 Remix","Sync VC weather to Remix",0,0,1,true}};
constexpr Option skybox[] = {{"DrawSkybox","绘制天空盒","Draw skybox",1,0,1,true}};
constexpr Option vehiclePaint[] = {{"VehiclePaintCoat","车身主次车漆清漆效果","Vehicle primary/secondary paint clear coat",1,0,1,true}};
constexpr Option scorch[] = {{"ScorchScale","烧毁车辆颜色倍率","Burnt vehicle color multiplier",.1f,.01f,1}};
constexpr Option vegetation[] = {{"Enabled","显示地图植被（F5）","Show map vegetation (F5)",1,0,1,true}};
constexpr Option lod[] = {
    {"Enabled","加载远景植被模型","Load vegetation LOD models",1,0,1,true},
    {"Distance","默认远景距离","Fallback LOD distance",300,1,10000}
};
constexpr Option limits[] = {
    {"InstanceRadius","生成半径","Placement radius",0,0,10000},
    {"MaxInstances","最大实例数","Maximum instances",0,0,65535,false,true},
    {"MaxDrawDistance","最大绘制距离","Maximum draw distance",0,0,10000}
};
constexpr const char* vegetationHelpZh="显示开关可即时预览。以下参数在保存并重新启动游戏后生效。限制值为零表示不设上限。";
constexpr const char* vegetationUnavailableZh="内置植被模块未启用。加载独立 VegetationIPL.asi 时，植被由独立插件管理。";
constexpr const char* particleHelpZh="粒子材质和发射器在载入游戏时创建。本页修改保存后在下次启动生效。";
constexpr Option particleGeneral[] = {
    {"Enabled","使用自定义粒子配置","Use custom particle settings",1,0,1,true},
    {"DistanceLimit","引擎粒子的全局距离上限","Engine particle distance limit",80,0,1000}
};
constexpr const char* screenDropHelpZh="屏幕水滴和血滴沿用原版存续时间，保存后生效。船速响应仅增强玩家船真实船壳水花触发的水滴；频率随船速和原生水花强度增加，镜头距离最后20%平滑减弱。上限只限制新增水滴，不删除原有水滴。需要兼容的 RTX 运行库；未连接时保留原版效果。天气雨滴单独控制。";
constexpr Option screenDrops[] = {
    {"WaterEnabled","RTX 屏幕水滴","RTX native screen water droplets",0,0,1,true},
    {"BloodEnabled","RTX 屏幕血滴","RTX native screen blood droplets",0,0,1,true},
    {"BoatSprayEnabled","船速响应屏幕水花","Boat-speed screen spray",0,0,1,true},
    {"BoatDropsPerSecond","高速水花频率（滴/秒）","Full-speed droplets per second",24,0,60},
    {"BoatFullRateSpeedMeters","达到最高频率的船速（米/秒）","Full-rate boat speed (m/s)",25,1,100},
    {"BoatCameraRangeMeters","船体水花到镜头距离（米）","Spray-to-camera range (m)",18,1,50},
    {"BoatMaxWaterDrops","屏幕水滴上限","Screen water droplet limit",32,1,63,false,true}
};
constexpr Option appearance[] = {
    {"EmissiveIntensity","自发光强度","Emission intensity",0,0,10000},
    {"OpacityScale","不透明度倍率","Opacity scale",1,0,1},
    {"SizeScale","尺寸倍率","Size scale",1,.001f,100},
    {"Distance","可见距离","Visible distance",0,0,10000}
};
struct Effect { const char* section; const char* zh; };
constexpr Effect effects[] = {
    {"Exhaust","排气"},{"Flamethrower","火焰喷射器"},{"AuthoredFire","火焰卡片"},{"MolotovRing","燃烧瓶火环"},
    {"EngineSteam","引擎水汽"},{"EngineSmoke","引擎烟雾"},{"EngineSmoke2","引擎烟雾 2"},{"TyreSmoke","胎烟"},
    {"BurningTyreSmoke","燃烧胎烟"},{"Sand","扬沙"},{"WheelDirt","车轮泥土"},{"BoatSplash","船体水花"},
    {"HeliDust","直升机扬尘"},{"HeliWaterMist","直升机水雾"},{"GunFlash","枪口闪光"},{"GunFlashNoAnim","静态枪口闪光"},
    {"GunSmoke","枪口烟雾"},{"GunSmoke2","枪口烟雾 2"},{"RocketSmoke","火箭尾烟"},{"ImpactSparks","撞击火花"},
    {"ImpactDebris","撞击碎屑"},{"WheelSpray","车轮水花"},{"WakeSplash","尾流水花"},{"Blood","血滴"},
    {"BloodSmall","小血滴"},{"BloodSpurt","血液喷溅"},{"BloodMist","血雾"},{"ChainsawSparks","电锯火花"},
    {"FootSplash","脚步水花"},{"LiveFire","燃烧火焰"},{"LiveFireSmoke","燃烧烟雾"},{"ExplosionMedium","中型爆炸"},
    {"ExplosionLarge","大型爆炸"},{"ExplosionMediumFast","快速中型爆炸"},{"ExplosionLargeFast","快速大型爆炸"},
    {"VehicleExplosionFire","载具爆炸火焰"},{"VehicleExplosionSmoke","载具爆炸烟雾"},{"VehicleExplosionSparks","载具爆炸火花"},
    {"FountainVertical","竖直喷泉"},{"FountainHorizontal","水平喷泉"},{"SeawaysSplash","水上行驶水花"},
    {"BurstTyreSparks","爆胎火花"},{"RotorCollisionSparks","旋翼碰撞火花"},{"GrenadeFireball","手雷火球"},
    {"GrenadeSmoke","手雷烟雾"},{"RainBurn","雨中燃烧"}
};
void reload(Apply kind) {
    switch (kind) {
    case Apply::Sun: CoreReloadSunMoon(); break;
    case Apply::Sky: CoreReloadSkybox(); break;
    case Apply::Brightness: CoreReloadSkyBrightness(); break;
    case Apply::Weather: WeatherBridge_LoadConfig(); break;
    case Apply::Color: CoreReloadColorFix(); break;
    case Apply::Vegetation: vegetation_ipl::reloadEnabled(); break;
    case Apply::ScreenDrops: CoreReloadScreenDrops(); break;
    case Apply::Restart: break;
    }
}
template <size_t N>
void controls(const std::filesystem::path& file, const char* section, const Option (&options)[N], Apply apply, bool existingOnly=false) {
    for (const auto& option : options) {
        const auto id = file.filename().string() + "/" + section + "/" + option.key;
        auto [it, fresh] = cache.try_emplace(id);
        auto& field = it->second;
        if (fresh) {
            field.readable = host_ini::read(file,section,option.key,field.original);
            field.value = option.fallback;
            if (field.readable && field.original.present) {
                const auto& s = field.original.text;
                if (option.toggle && file.filename()==L"VegetationIPL.ini") {
                    field.value=(_stricmp(s.c_str(),"on")==0 || _stricmp(s.c_str(),"true")==0 ||
                                 _stricmp(s.c_str(),"yes")==0 || s=="1") ? 1.f : 0.f;
                } else {
                    const auto parsed=std::from_chars(s.data(),s.data()+s.size(),field.value);
                    field.readable = parsed.ec==std::errc() && parsed.ptr==s.data()+s.size() && std::isfinite(field.value);
                }
            }
        }
        if (existingOnly && !field.original.present) continue;
        ImGui::PushID(id.c_str());
        ImGui::BeginDisabled(!field.readable);
        const char* name=tr(option.zh,option.en);
        bool write=false;
        if (option.toggle) {
            bool on=field.value!=0;
            if (ImGui::Checkbox(name,&on)) { field.value=on ? 1.f : 0.f; write=true; }
        } else {
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * .41f);
            if (option.integer) {
                int n=static_cast<int>(std::clamp(field.value,option.low,option.high));
                if (ImGui::SliderInt(name,&n,int(option.low),int(option.high),"%d",ImGuiSliderFlags_AlwaysClamp))
                    field.value=static_cast<float>(n);
            } else ImGui::SliderFloat(name,&field.value,option.low,option.high,"%.3f",ImGuiSliderFlags_AlwaysClamp);
            write=ImGui::IsItemDeactivatedAfterEdit();
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s / %s",section,option.key);
        ImGui::PopID();
        if (!write) continue;
        char number[48];
        const auto parsed=std::to_chars(number,number+sizeof(number),field.value,std::chars_format::general,7);
        if (parsed.ec!=std::errc()) continue;
        const std::string next=(option.toggle && file.filename()==L"VegetationIPL.ini")
            ? (field.value==0 ? "off" : "on") : std::string(number,parsed.ptr);
        // Enabling a bridge can publish values for which the host has no getter.
        // Keep these switches in the draft until Save, so Revert cannot leave a runtime override.
        const bool deferredEnable=option.toggle && (apply==Apply::Brightness || apply==Apply::Weather);
        const bool live=apply!=Apply::Restart && !deferredEnable;
        if (host_ini::write(file,section,option.key,field.original,next,live)) {
            field.original={true,next};
            if (live) reload(apply);
            failed=false;
        } else {
            failed=true;
            cache.erase(it);
        }
    }
}
}
void reset() { cache.clear(); skyModeLoaded=false; failed=false; }
void refresh(const std::vector<host_ini::Key>& keys) {
    std::array<bool,static_cast<size_t>(Apply::Restart)> affected{};
    for (const auto& key:keys) {
        Apply apply=Apply::Restart;
        if (key.file.filename()==L"ParticleEffects.ini" && key.section=="ScreenDrops") apply=Apply::ScreenDrops;
        if (key.file.filename()==L"SkyBrightness.ini") apply=Apply::Brightness;
        if (key.file.filename()==L"VegetationIPL.ini" && key.section=="Settings" && key.key=="Enabled") apply=Apply::Vegetation;
        if (key.file.filename()==L"RTXLights.ini") {
            if (key.section=="SunMoon") apply=Apply::Sun;
            else if (key.section=="Skybox") apply=Apply::Sky;
            else if (key.section=="WeatherBridge") apply=Apply::Weather;
            else if (key.section=="ColorFix") apply=Apply::Color;
        }
        if (apply!=Apply::Restart) affected[static_cast<size_t>(apply)]=true;
    }
    for (size_t i=0;i<affected.size();++i) if (affected[i]) reload(static_cast<Apply>(i));
    reset();
}
void drawBurntVehicles(const wchar_t* dir) {
    const auto lights = std::filesystem::path(dir)/L"VCRTXRemix"/L"RTXLights.ini";
    ImGui::SeparatorText(tr("车身清漆","Vehicle paint coat"));
    controls(lights,"ColorFix",vehiclePaint,Apply::Color);
    ImGui::SeparatorText(tr("烧毁车辆","Burnt vehicles"));
    controls(lights,"ColorFix",scorch,Apply::Color);
    if (failed) ImGui::TextWrapped("%s",tr("配置有变动或无法写入，请重新调整。","The configuration changed or could not be written. Review the value and retry."));
}
void draw(Group group,const wchar_t* dir) {
    const auto folder=std::filesystem::path(dir)/L"VCRTXRemix";
    const auto lights=folder/L"RTXLights.ini";
    if (group==Group::Sky) {
        ImGui::TextWrapped("%s",tr("天空亮度同步开关在保存后生效。","The sky-brightness sync switch takes effect on Save."));
        ImGui::SeparatorText(tr("日月光源","Sun and moon"));
        controls(lights,"SunMoon",sun,Apply::Sun);
        ImGui::SeparatorText(tr("天空亮度","Sky brightness"));
        controls(folder/L"SkyBrightness.ini","General",brightness,Apply::Brightness);
        ImGui::SeparatorText(tr("天空渐变","Sky gradient"));
        const char* names[]={tr("经典渐变","Classic gradient"),tr("原版罪恶都市","Original Vice City"),tr("自定义角度","Custom angles")};
        const char* tokens[]={"classic","originalvc","legacy"};
        int mode=std::clamp(CoreCurrentSkyMode(),0,2);
        if (!skyModeLoaded) skyModeLoaded=host_ini::read(lights,"Skybox","SkyMode",skyModeToken);
        ImGui::BeginDisabled(!skyModeLoaded);
        if (ImGui::Combo(tr("天空模式","Sky mode"),&mode,names,3)) {
            if (host_ini::write(lights,"Skybox","SkyMode",skyModeToken,tokens[mode])) {
                skyModeToken={true,tokens[mode]};
                CoreReloadSkybox();
                failed=false;
            } else {
                skyModeLoaded=false;
                failed=true;
            }
        }
        ImGui::EndDisabled();
        if (CoreCurrentSkyMode()==0) controls(lights,"Skybox",classicSky,Apply::Sky);
        if (CoreCurrentSkyMode()==2) controls(lights,"Skybox",legacySky,Apply::Sky);
        ImGui::SeparatorText(tr("天空盒栅格化","Skybox rasterization"));
        controls(lights,"Skybox",skybox,Apply::Sky);
    } else if (group==Group::Weather) {
        ImGui::SeparatorText(tr("游戏天气同步","Game weather sync"));
        ImGui::TextWrapped("%s",tr("天气同步开关在保存后生效。","Weather sync changes take effect on Save."));
        controls(lights,"WeatherBridge",weather,Apply::Weather);
    } else if (group==Group::Vegetation) {
        if (!vegetation_ipl::available()) {
            ImGui::TextWrapped("%s",tr(vegetationUnavailableZh,"Embedded vegetation is unavailable. If VegetationIPL.asi is loaded, that plugin owns map vegetation."));
            return;
        }
        const auto file=vcconfig::path(dir,L"VegetationIPL.ini");
        // Visibility and density are controlled by the dedicated Vegetation IPL page.
        ImGui::TextWrapped("%s",tr(vegetationHelpZh,"Visibility previews immediately. Save and restart the game to apply the settings below. A limit of zero means unlimited."));
        ImGui::SeparatorText(tr("远景模型","LOD models"));
        controls(file,"Lod",lod,Apply::Restart);
        ImGui::SeparatorText(tr("生成与绘制限制","Placement and drawing limits"));
        controls(file,"Limits",limits,Apply::Restart);
    } else {
        const auto file=folder/L"ParticleEffects.ini";
        ImGui::SeparatorText(tr("屏幕水滴与血滴","Screen water and blood droplets"));
        ImGui::TextWrapped("%s",tr(screenDropHelpZh,"Screen droplets retain native triggers and lifetimes. Changes apply on save. A compatible RTX runtime is required; vanilla rendering remains when unavailable. Weather droplets use the separate RTX Lens Rain controls."));
        controls(file,"ScreenDrops",screenDrops,Apply::ScreenDrops);
        ImGui::Separator();
        ImGui::TextWrapped("%s",tr(particleHelpZh,"Particle assets and emitters are created at startup. Settings below take effect next launch."));
        controls(file,"General",particleGeneral,Apply::Restart);
        static size_t selected=0;
        if (ImGui::BeginCombo(tr("特效","Effect"),tr(effects[selected].zh,effects[selected].section))) {
            for (size_t i=0;i<std::size(effects);++i) {
                if(ImGui::Selectable(tr(effects[i].zh,effects[i].section),selected==i)) selected=i;
            }
            ImGui::EndCombo();
        }
        controls(file,effects[selected].section,appearance,Apply::Restart,true);
    }
    if (failed) ImGui::TextWrapped("%s",tr("配置有变动或无法写入，请重新调整。","The configuration changed or could not be written. Review the value and retry."));
}
const char* glyphs() {
    static const std::string chars=[] {
        std::string s="日月光源天空亮度渐变按游戏时刻控制天气同步烧毁车辆配置有变动或无法写入请重新载入粒子发射器在载入游戏时创建本页修改保存后在下次启动生效特效当前模式外观";
        auto append=[&](const auto& options){for(const auto& o:options)s+=o.zh;};
        s+=particleHelpZh; s+=screenDropHelpZh; s+="屏幕水滴与血滴"; append(screenDrops);
        s+=vegetationHelpZh; s+=vegetationUnavailableZh; s+="远景模型生成与绘制限制";
        append(vegetation);append(lod);append(limits);
        s+="天空亮度同步开关在保存后生效。天气同步";
        s+="经典渐变原版罪恶都市自定义角度天空模式车身清漆";
        append(sun);append(classicSky);append(legacySky);append(brightness);append(weather);append(skybox);append(vehiclePaint);append(scorch);append(particleGeneral);append(appearance);append(effects);
        return s;
    }();
    return chars.c_str();
}
} // namespace vc_environment
