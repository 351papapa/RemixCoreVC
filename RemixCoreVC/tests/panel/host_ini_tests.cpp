#include "HostIni.h"
#include "CoreIni.h"
#include <fstream>
#include <functional>
#include <iostream>
#include <thread>
#include <windows.h>

namespace fs=std::filesystem;
using host_ini::Value;
extern "C" int __cdecl RemixCoreVC_GetWorldMeshModePreview(const wchar_t*);
static void expect(bool b,const char* msg) { if (!b) throw std::runtime_error(msg); }
static void save(const fs::path& p,const std::string& bytes) { std::ofstream f(p,std::ios::binary); f.write(bytes.data(),bytes.size()); expect(bool(f),"fixture write"); }
static std::string load(const fs::path& p) { std::ifstream f(p,std::ios::binary); return std::string(std::istreambuf_iterator<char>(f),{}); }
static std::string utf16(std::wstring_view w) { return "\xff\xfe"+std::string(reinterpret_cast<const char*>(w.data()),w.size()*sizeof(wchar_t)); }

int wmain(int argc,wchar_t** argv) {
    try {
        expect(argc==2,"expected fresh fixture path");
        fs::path dir=argv[1]; expect(fs::create_directory(dir),"fixture directory must be new");
        const auto cfg=dir/L"VCRTXRemix";
        fs::create_directory(cfg);
        const auto legacy=cfg/L"GenericLegacy.ini";
        const std::string prefix="; \x81\xfc\r\n[RTXLights]\r\n  HeadlightRadianceScale \t=  \"";
        const std::string suffix="\" \t; existing\r\nHeadlightRadianceScale=50\r\nRadius=0.2\r\n[Other]\r\nKey=hi";
        save(legacy,prefix+"100"+suffix);
        Value a,b;
        expect(host_ini::read(legacy,"rtxlights","headlightradiancescale",a) && a.present && a.text=="100","first duplicate, quote, whitespace");
        expect(host_ini::write(legacy,"RTXLights","HeadlightRadianceScale",a,"85"),"single key");
        expect(load(legacy)==prefix+"85"+suffix,"ANSI comments, duplicate, CRLF, final newline unchanged");
        expect(!host_ini::write(legacy,"RTXLights","HeadlightRadianceScale",a,"75"),"stale compare must fail");
        expect(!host_ini::write(legacy,"RTXLights","Radius",{true,"0.2"},"1\nBAD=1"),"reject control characters");
        expect(host_ini::read(legacy,"RTXLights","Absent",b) && !b.present,"missing key");
        bool t1=false,t2=false;
        std::thread first([&]{t1=host_ini::write(legacy,"RTXLights","Absent",{},"4");});
        std::thread second([&]{t2=host_ini::write(legacy,"Other","Key",{true,"hi"},"lo");});
        first.join(); second.join();
        expect(t1 && t2,"concurrent pages preserve each edit");
        expect(load(legacy).find("Absent=4\r\n[Other]\r\nKey=lo")!=std::string::npos,"insertion before next section, EOF");
        expect(!host_ini::read(dir/L"missing.ini","Section","Key",b),"missing file");
        const auto bom=dir/L"utf8.ini";
        save(bom,"\xef\xbb\xbf[X]\nK=1\n");
        expect(host_ini::write(bom,"New","Flag",{},"2") && load(bom)=="\xef\xbb\xbf[X]\nK=1\n[New]\nFlag=2\n","UTF8 BOM, LF, new section");
        const auto unified=cfg/L"RemixCore.ini";
        const std::wstring head=L"; 统一配置\r\n[VehLightsRTX.RTXLights]\r\nHeadlightRadianceScale = ";
        const std::wstring tail=L" ; 灯光\r\nHeadlightRadianceScale=22\r\n[WaterLab.General]\r\nFoam=1\r\n";
        save(unified,utf16(head+L"60"+tail));
        const auto logicalVeh=cfg/L"VehLightsRTX.ini";
        save(logicalVeh,"[RTXLights]\nHeadlightRadianceScale=999\n");
        const auto untouched=load(logicalVeh);
        expect(host_ini::read(logicalVeh,"RTXLights","HeadlightRadianceScale",a) && a.text=="60","logical section routing");
        expect(host_ini::write(logicalVeh,"RTXLights","HeadlightRadianceScale",a,"90"),"unicode routed write");
        expect(load(unified)==utf16(head+L"90"+tail) && load(logicalVeh)==untouched,"byte-exact UTF16 patch, untouched legacy");
        expect(host_ini::read(dir/L"WaterLab.ini","General","Foam",b) && b.text=="1","water root resolves unified");
        expect(host_ini::write(dir/L"WaterLab.ini","General","Foam",b,"0"),"other plugin routed single key");
        wchar_t profile[32]={};
        GetPrivateProfileStringW(L"WaterLab.General",L"Foam",L"missing",profile,32,unified.c_str());
        expect(std::wstring(profile)==L"0","Win32 profile reads edited unified file");
        const auto sessionFile=dir/L"Session.ini", world=dir/L"GenericWorld.ini";
        const auto start=utf16(L"; 中文\r\n[A]\r\nX = '1' ; original\r\nX=77\r\n");
        save(sessionFile,start);
        save(world,"[WorldMesh]\nMode=2");
        host_ini::beginSession();
        expect(host_ini::pendingCount()==0 && load(sessionFile)==start,"opening must not write");
        expect(host_ini::write(sessionFile,"A","X",{true,"1"},"3",false),"stage restart only");
        expect(load(sessionFile)==start && host_ini::read(sessionFile,"A","X",a) && a.text=="3","draft overlay only");
        expect(host_ini::write(world,"WorldMesh","Mode",{true,"2"},"1"),"live preview");
        expect(host_ini::write(world,"WorldMesh","Mode",{true,"1"},"0"),"repeat live edit");
        expect(load(world)=="[WorldMesh]\nMode=2" && host_ini::pendingCount()==2,"neither draft may touch disk");
        expect(RemixCoreVC_GetWorldMeshModePreview(world.c_str())==0 &&
               RemixCoreVC_GetWorldMeshModePreview((cfg/L"WorldMeshVC.ini").c_str())==-1,"world mode is scoped to this installation");
        expect(coreini::readIntW(L"A",L"X",0,sessionFile.c_str())==GetPrivateProfileIntW(L"A",L"X",0,sessionFile.c_str()),"deferred drafts are invisible to consumers");
        host_ini::beginSession();
        expect(host_ini::pendingCount()==2 && host_ini::read(world,"WorldMesh","Mode",b) && b.text=="0","reopening keeps the effective values");
        auto result=host_ini::saveSession();
        expect(result.ok && !result.pending && result.changed.size()==2 && load(world)=="[WorldMesh]\nMode=0" &&
               RemixCoreVC_GetWorldMeshModePreview(world.c_str())==-1 &&
               load(sessionFile)==utf16(L"; 中文\r\n[A]\r\nX = '3' ; original\r\nX=77\r\n"),"save draft, retain originals");
        // External unrelated edit in another section must survive the panel's undo.
        expect(host_ini::write(sessionFile,"A","X",{true,"3"},"4"),"preview after save");
        auto external=load(sessionFile)+std::string("\x5b\x00\x42\x00\x5d\x00\x0a\x00",8);
        save(sessionFile,external);
        result=host_ini::revertSession();
        expect(result.ok && load(sessionFile)==utf16(L"; 中文\r\n[A]\r\nX = '3' ; original\r\nX=77\r\n[B]\n"),
               "restore saved value without reverting foreign bytes");
        expect(host_ini::write(world,"New","K",{},"1"),"preview inserted section");
        expect(host_ini::write(world,"New","K",{true,"1"},"72"),"repeat inserted field");
        expect(host_ini::write(world,"New","Q",{},"b"),"second inserted field");
        result=host_ini::revertSession(true);
        expect(result.ok && result.pending==0 && load(world)=="[WorldMesh]\nMode=0","absent section + keys + original missing EOF newline");
        host_ini::beginSession();
        expect(host_ini::write(world,"WorldMesh","Mode",{true,"0"},"7"),"preview conflicting");
        save(world,"[WorldMesh]\nMode=42");
        result=host_ini::revertSession(true);
        expect(result.ok && result.pending==0 && load(world)=="[WorldMesh]\nMode=42","revert only drops the overlay");
        host_ini::beginSession();
        expect(host_ini::write(world,"WorldMesh","Mode",{true,"42"},"5",false),"draft world");
        expect(host_ini::write(sessionFile,"A","X",{true,"3"},"9",false),"draft second file");
        HANDLE denyReplace=CreateFileW(sessionFile.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
        expect(denyReplace!=INVALID_HANDLE_VALUE,"test lock");
        result=host_ini::saveSession();
        expect(!result.ok && result.pending==2 && load(world)=="[WorldMesh]\nMode=42","failed second file restores first file without false save");
        result=host_ini::revertSession(true);CloseHandle(denyReplace);
        expect(result.ok && result.pending==0,"abandon untouched drafts");
        host_ini::beginSession();
        expect(host_ini::write(world,"WorldMesh","Mode",{true,"42"},"5"),"preview before language switch");
        expect(host_ini::write(world,"Panel","Language",{},"en",false),"language joins the draft");
        result=host_ini::revertSession(true);
        expect(result.ok && result.pending==0 && load(world)=="[WorldMesh]\nMode=42","cancel also restores the saved language");
        host_ini::beginSession();
        expect(host_ini::write(world,"Own","K",{},"1"),"add key before external neighboring insert");
        auto document=load(world)+"\n[Own]\nExternal=7\n";
        save(world,document);
        result=host_ini::revertSession(true);
        expect(result.ok && load(world).find("[Own]\nExternal=7\n")!=std::string::npos,
               "retain foreign neighbor, its original line ending, and its section");
        // Retain a newly added inline comment on an originally absent key.
        host_ini::beginSession();
        expect(host_ini::write(world,"Own","Q",{},"2"),"preview field for structural change");
        auto changed=load(world)+"Q=2 ; editor note\n";save(world,changed);
        result=host_ini::revertSession(true);
        expect(result.ok && result.pending==0 && load(world)==changed,
               "preserve externally annotated new assignment");
        host_ini::beginSession();
        expect(host_ini::write(world,"Own","External",{true,"7"},"8",false),"stage before external conflict");
        auto previous=load(world);auto foreign=previous;foreign.replace(foreign.find("External=7"),10,"External=3");
        save(world,foreign);result=host_ini::saveSession();
        expect(!result.ok && result.pending==1 && result.conflicts.size()==1 && load(world)==foreign,
               "save preflight does not commit conflicting draft");
        result=host_ini::revertSession(true);
        expect(result.ok && !result.pending && load(world)==foreign,"discard conflict while preserving external value");
        host_ini::beginSession();
        const auto water=dir/L"WaterLab.ini";
        const auto savedMaster=load(unified);
        expect(host_ini::write(water,"General","Foam",{true,"0"},"1"),"stage water polling value");
        expect(coreini::readIntA("General","Foam",0,water.string().c_str())==1 &&
               coreini::readIntW(L"General",L"Foam",0,water.c_str())==1,"ANSI and wide readers see live unified preview");
        char preview[4]{};
        expect(coreini::readStringA("General","Foam","",preview,4,water.string().c_str())==1 &&
               std::string(preview)=="1" && load(unified)==savedMaster,"string polling sees the draft with intact disk bytes");
        expect(coreini::readStringA("General","Foam","",preview,1,water.string().c_str())==0 && !preview[0],"respect caller buffer size");
        expect(host_ini::revertSession().ok && coreini::readIntW(L"General",L"Foam",1,water.c_str())==0,"polling resumes saved value");
        // Every recognized module routes root/subdirectory aliases to the same
        // master, including installations with no master yet. Legacy files are
        // deliberately present to prove they cannot silently supply stale values.
        struct Module { const wchar_t* file; const wchar_t* prefix; };
        constexpr Module modules[] = {
            {L"RTXLights.ini",L"RTXLights"}, {L"VehLightsRTX.ini",L"VehLightsRTX"},
            {L"SkyBrightness.ini",L"SkyBrightness"}, {L"ParticleEffects.ini",L"ParticleEffects"},
            {L"ParticleAnchors.ini",L"ParticleAnchors"}, {L"WaterLab.ini",L"WaterLab"},
            {L"WaterWaves.ini",L"WaterWaves"}, {L"VegetationIPL.ini",L"VegetationIPL"},
            {L"GTAVC_NoCull_MVL.ini",L"GTAVC_NoCull_MVL"}, {L"WorldMeshVC.ini",L"WorldMeshVC"},
            {L"DffCapture.ini",L"DffCapture"}, {L"PluginLogging.ini",L"PluginLogging"},
        };
        const auto fresh=dir/L"FreshInstallation", freshCfg=fresh/L"VCRTXRemix";
        expect(fs::create_directory(fresh),"fresh isolated installation");
        const auto master=freshCfg/L"RemixCore.ini";
        for (const auto& module:modules) {
            const auto rootItem=coreini::resolve(fresh/module.file,L"Settings");
            const auto subItem=coreini::resolve(freshCfg/module.file,L"Settings");
            expect(rootItem.unified && subItem.unified && rootItem.path==master && subItem.path==master &&
                   rootItem.section==std::wstring(module.prefix)+L".Settings" && rootItem.section==subItem.section,
                   "all twelve root/subdirectory aliases share prefixed master even before creation");
        }
        expect(!fs::exists(freshCfg),"resolving paths creates no directory");
        const auto waterRoot=fresh/L"WaterWaves.ini", waterSub=freshCfg/L"WaterWaves.ini";
        const auto vegetation=freshCfg/L"VegetationIPL.ini", vegetationRoot=fresh/L"VegetationIPL.ini";
        const auto worldRoot=fresh/L"WorldMeshVC.ini", worldSub=freshCfg/L"WorldMeshVC.ini";
        const auto noCull=fresh/L"GTAVC_NoCull_MVL.ini", capture=fresh/L"DffCapture.ini";
        const auto logging=freshCfg/L"PluginLogging.ini";
        const std::string staleWater="[Water]\nWalkDist=999\n", staleVegetation="[Settings]\nEnabled=off\n";
        save(waterRoot,staleWater);
        save(vegetationRoot,staleVegetation);
        expect(host_ini::read(waterRoot,"Water","WalkDist",a) && !a.present &&
               host_ini::read(vegetation,"Settings","Enabled",b) && !b.present,"missing master reports absent keys, not stale legacy values");
        expect(coreini::readIntA("Water","WalkDist",70,waterRoot.string().c_str())==70 &&
               coreini::readIntW(L"Water",L"WalkDist",70,waterSub.c_str())==70,"missing master keeps numeric defaults");
        wchar_t wide[32]{};
        expect(coreini::readStringW(L"Settings",L"Enabled",L"on",wide,32,vegetation.c_str())==2 &&
               std::wstring(wide)==L"on","missing master keeps wide string default");
        expect(!fs::exists(master) && !fs::exists(freshCfg),"polling defaults creates no INI or directory");
        host_ini::beginSession();
        expect(host_ini::write(waterRoot,"Water","WalkDist",{},"80") &&
               host_ini::write(waterSub,"Water","WalkDist",{true,"80"},"90"),"root/subdirectory aliases update one draft");
        expect(host_ini::pendingCount()==1,"aliases do not duplicate transaction entry");
        expect(host_ini::write(vegetation,"Settings","Enabled",{},"on") &&
               host_ini::write(worldRoot,"WorldMesh","Mode",{},"2"),"new module previews share one absent file");
        expect(coreini::readIntW(L"Water",L"WalkDist",0,waterSub.c_str())==90 &&
               coreini::readStringW(L"Settings",L"Enabled",L"",wide,32,vegetationRoot.c_str())==2 &&
               std::wstring(wide)==L"on","module polling sees aliased live previews");
        expect(coreini::readStringW(L"Settings",L"Enabled",L"",wide,1,vegetationRoot.c_str())==0 && !wide[0],
               "wide preview honors output capacity");
        expect(RemixCoreVC_GetWorldMeshModePreview(worldRoot.c_str())==2 &&
               RemixCoreVC_GetWorldMeshModePreview(worldSub.c_str())==2 &&
               RemixCoreVC_GetWorldMeshModePreview((cfg/L"WorldMeshVC.ini").c_str())==-1,
               "WorldMesh preview aliases agree and other installations stay isolated");
        expect(!fs::exists(master),"live previews do not create master");
        result=host_ini::revertSession(true);
        expect(result.ok && !result.pending && !fs::exists(master) && !fs::exists(freshCfg) &&
               RemixCoreVC_GetWorldMeshModePreview(worldRoot.c_str())==-1,"Revert abandons missing-master drafts without files");

        // Creation is transactional, including rollback when another document
        // cannot be saved, and a conflicting file created by an outside editor.
        host_ini::beginSession();
        expect(host_ini::write(vegetation,"Settings","Enabled",{},"on"),"create-only unified draft");
        expect(host_ini::write(world,"Own","External",{true,"3"},"4"),"second generic file for rollback");
        denyReplace=CreateFileW(world.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
        expect(denyReplace!=INVALID_HANDLE_VALUE,"lock existing document");
        result=host_ini::saveSession(); CloseHandle(denyReplace);
        expect(!result.ok && result.pending==2 && !fs::exists(master),"failed cross-file save removes only newly-created master");
        expect(load(waterRoot)==staleWater && load(vegetationRoot)==staleVegetation,"rollback never touches legacy files");
        const auto outside=utf16(L"; outside editor\r\n[VegetationIPL.Settings]\r\nEnabled=off\r\n");
        save(master,outside);
        result=host_ini::saveSession();
        expect(!result.ok && result.conflicts.size()==1 && load(master)==outside,"outside master creator wins conflict");
        expect(host_ini::revertSession(true).ok,"abandon conflicting master creation");
        expect(fs::remove(master),"remove only test-created master");

        host_ini::beginSession();
        expect(host_ini::write(waterRoot,"Water","WalkDist",{},"90") &&
               host_ini::write(vegetation,"Settings","Enabled",{},"on") &&
               host_ini::write(noCull,"General","Enabled",{},"1") &&
               host_ini::write(worldSub,"WorldMesh","Mode",{},"2") &&
               host_ini::write(capture,"Settings","Enabled",{},"0",false) &&
               host_ini::write(logging,"noipl","EnableLog",{},"0"),"six newly-migrated module drafts");
        expect(host_ini::pendingCount()==6 && !fs::exists(master),"one master remains absent until explicit Save");
        result=host_ini::saveSession();
        expect(result.ok && !result.pending && result.changed.size()==6,"Save commits all six logical modules");
        const auto expectedMaster=utf16(
            L"[WaterWaves.Water]\r\nWalkDist=90\r\n"
            L"[VegetationIPL.Settings]\r\nEnabled=on\r\n"
            L"[GTAVC_NoCull_MVL.General]\r\nEnabled=1\r\n"
            L"[WorldMeshVC.WorldMesh]\r\nMode=2\r\n"
            L"[DffCapture.Settings]\r\nEnabled=0\r\n"
            L"[PluginLogging.noipl]\r\nEnableLog=0\r\n");
        expect(load(master)==expectedMaster,"first Save creates complete UTF16LE master with six namespaced sections");
        expect(load(waterRoot)==staleWater && load(vegetationRoot)==staleVegetation,"successful Save leaves stale legacy bytes unchanged");
        for (const auto& module:modules) expect(!fs::exists(freshCfg/module.file),"Save never creates per-module INI files");
        size_t files=0; for (const auto& entry:fs::directory_iterator(freshCfg)) if (entry.is_regular_file()) ++files;
        expect(files==1,"only RemixCore.ini exists in new configuration directory");
        expect(coreini::readIntW(L"WorldMesh",L"Mode",-1,worldRoot.c_str())==2 &&
               coreini::readIntW(L"noipl",L"EnableLog",1,logging.c_str())==0 &&
               RemixCoreVC_GetWorldMeshModePreview(worldRoot.c_str())==-1,"polling resumes saved master after commit");
        wchar_t names[128]{};
        coreini::readStringW(L"Settings",nullptr,L"",names,128,vegetation.c_str());
        expect(std::wstring(names)==L"Enabled" && names[8]==0,"logical-section key enumeration uses module namespace");
        expect(result.changed[0].file==waterRoot && result.changed[0].section=="Water" &&
               result.changed[1].file==vegetation && result.changed[1].section=="Settings",
               "changed callbacks retain logical paths and unprefixed sections");

        host_ini::beginSession();
        expect(host_ini::write(waterSub,"Water","WalkDist",{true,"90"},"100") &&
               host_ini::write(vegetationRoot,"Settings","Enabled",{true,"on"},"off"),"same-master multi-section live transaction");
        auto foreignMaster=load(master)+utf16(L"; unrelated preserved\r\n[Other]\r\nK=7\r\n").substr(2);
        save(master,foreignMaster);
        result=host_ini::revertSession();
        expect(result.ok && !result.pending && load(master)==foreignMaster &&
               coreini::readIntW(L"Water",L"WalkDist",0,waterRoot.c_str())==90,"Revert preserves external unrelated master bytes");
        expect(host_ini::write(waterSub,"Water","WalkDist",{true,"90"},"101") &&
               host_ini::write(vegetationRoot,"Settings","Enabled",{true,"on"},"off"),"two sections before conflict");
        auto conflicting=load(master); const auto needle=utf16(L"WalkDist=90").substr(2);
        conflicting.replace(conflicting.find(needle),needle.size(),utf16(L"WalkDist=91").substr(2));
        save(master,conflicting);
        result=host_ini::saveSession();
        expect(!result.ok && result.pending==2 && result.conflicts.size()==1 && load(master)==conflicting,
               "same-master preflight conflict commits neither section");
        expect(host_ini::revertSession(true).ok && load(master)==conflicting,"discard conflict preserves outside editor value");
        host_ini::beginSession();
        expect(host_ini::write(waterRoot,"Water","WalkDist",{true,"91"},"100") &&
               host_ini::write(vegetation,"Settings","Enabled",{true,"on"},"off"),"retry current values after conflict");
        result=host_ini::saveSession();
        expect(result.ok && result.changed.size()==2 && coreini::readIntW(L"Water",L"WalkDist",0,waterSub.c_str())==100 &&
               coreini::readStringW(L"Settings",L"Enabled",L"",wide,32,vegetationRoot.c_str())==3 &&
               std::wstring(wide)==L"off" && load(master).find(utf16(L"; unrelated preserved").substr(2))!=std::string::npos,
               "same-file Save commits both sections and keeps unrelated bytes");
        expect(host_ini::revertSession(true).ok,"finish session");
        std::cout<<"All HostIni fixtures passed\n";
    } catch(const std::exception& e) { std::cerr<<e.what()<<" (win32 "<<GetLastError()<<")\n"; return 1; }
}
