#include "LightingBindings.h"
#include "LightingParameters.h"
#include "HostIni.h"
#include "imgui_internal.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>

namespace {
bool chinese=false, culling=true, corona=false;
float headlamp=100;
int cullingReloads=0;
std::map<ImGuiID,ImRect> boxes;
std::map<std::string,ImRect> items;
}
bool VcPanelUseChinese() { return chinese; }
void LightCulling_LoadConfig(const char*) { ++cullingReloads; }
namespace vc_lighting {
// Bind ordinary storage instead of installing game hooks in the test executable.
List world() { static const Control rows[]={{"LightCulling","Enabled","剔除","Culling",1,0,1,&culling}}; return rows; }
List coronas() { static const Control rows[]={{"CoronaBoard","Enable","灯芯","Coronas",0,0,1,&corona}}; return rows; }
List vehicles() { static const Control rows[]={{"RTXLights","HeadlightRadianceScale","车灯","Headlamp",100,0,2000,&headlamp}}; return rows; }
}
void ImGuiTestEngineHook_ItemAdd(ImGuiContext*,ImGuiID id,const ImRect& bb,const ImGuiLastItemData*) { boxes[id]=bb; }
void ImGuiTestEngineHook_ItemInfo(ImGuiContext*,ImGuiID id,const char* label,ImGuiItemStatusFlags) {
    auto p=boxes.find(id); if (label && p!=boxes.end()) items[label]=p->second;
}
void ImGuiTestEngineHook_Log(ImGuiContext*,const char*,...) {}
const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*,ImGuiID) { return nullptr; }
namespace {
void expect(bool v,const char* s) { if (!v) throw std::runtime_error(s); }
}
int wmain(int argc,wchar_t** argv) {
    try {
        expect(argc==2,"expected new fixture directory");
        std::filesystem::path game=argv[1]; expect(std::filesystem::create_directory(game),"fresh fixture required");
        const auto cfg=game/L"VCRTXRemix";
        std::filesystem::create_directory(cfg);
        auto lights=cfg/L"RTXLights.ini", veh=cfg/L"VehLightsRTX.ini";
        std::ofstream(lights)<<"[LightCulling]\nEnabled=1\n[CoronaBoard]\nEnable=0\n";
        std::ofstream(veh)<<"[RTXLights]\nHeadlightRadianceScale=100\nHeadlightRadianceScale=50\n";
        ImGui::CreateContext();
        ImGui::GetCurrentContext()->TestEngineHookItems=true;
        auto& io=ImGui::GetIO(); io.DisplaySize={900,680}; io.IniFilename=nullptr;
        unsigned char* pixels=nullptr; int w,h; io.Fonts->GetTexDataAsRGBA32(&pixels,&w,&h);
        using vc_lighting::Group;
        auto group=Group::World;
        auto frame=[&] {
            items.clear(); boxes.clear();
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({0,0}); ImGui::SetNextWindowSize({880,660});
            ImGui::Begin("Settings"); vc_lighting::draw(group,game.c_str()); ImGui::End();
            ImGui::Render();
        };
        auto press=[&](const char* label) {
            frame(); frame();
            auto rect=items.at(label);
            ImVec2 pos(rect.Min.x+7,rect.GetCenter().y);
            io.AddMousePosEvent(pos.x,pos.y); frame();
            io.AddMouseButtonEvent(0,true); frame(); frame();
            return pos;
        };
        auto release=[&] {io.AddMouseButtonEvent(0,false); frame(); frame();};
        press("Culling"); release();
        expect(culling && vc_lighting::pending(),"game value must not change on UI thread");
        vc_lighting::pump(); expect(!culling && cullingReloads==1 && !vc_lighting::pending(),"game thread culling reload");
        host_ini::Value read;
        expect(host_ini::read(lights,"LightCulling","Enabled",read) && read.text=="0","checkbox persisted");
        group=Group::Coronas; chinese=true;
        press("灯芯"); release(); vc_lighting::pump();
        expect(corona && cullingReloads==1 && !items.count("Coronas"),"language and independent category");
        group=Group::Vehicles; chinese=false;
        auto pos=press("Headlamp"); io.AddMousePosEvent(pos.x+60,pos.y); frame(); frame();
        expect(!vc_lighting::pending() && headlamp==100,"defer drag until release");
        release(); vc_lighting::pump(); expect(headlamp>100,"vehicle slider hot update");
        expect(host_ini::read(veh,"RTXLights","HeadlightRadianceScale",read) && std::stof(read.text)==headlamp,"vehicle first duplicate saved");
        pos=press("Headlamp"); io.AddMousePosEvent(pos.x+40,pos.y); frame();
        expect(host_ini::write(veh,"RTXLights","HeadlightRadianceScale",read,"75"),"external edit");
        release(); expect(!vc_lighting::pending(),"CAS failed: no stale native mutation");
        expect(host_ini::read(veh,"RTXLights","HeadlightRadianceScale",read) && read.text=="75","external edit preserved");
        ImGui::DestroyContext();
        std::cout<<"Native lighting: three groups, real ImGui clicks, language toggle, release-to-commit and stale-edit rejection passed\n";
    } catch(const std::exception& e) {std::cerr<<e.what()<<"\n"; return 1;}
}
