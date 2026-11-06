#include "HostIni.h"
#include "CoreIni.h"
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <windows.h>

namespace fs=std::filesystem;
using host_ini::Value;
extern "C" int __cdecl RemixCoreVC_GetWorldMeshModePreview(const wchar_t*);

static void expect(bool value,const char* message) {
    if(!value) throw std::runtime_error(message);
}
static void save(const fs::path& file,const std::string& bytes) {
    std::ofstream stream(file,std::ios::binary);
    stream.write(bytes.data(),static_cast<std::streamsize>(bytes.size()));
    expect(bool(stream),"fixture write");
}
static std::string load(const fs::path& file) {
    std::ifstream stream(file,std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(stream),{});
}
static std::string utf16(std::wstring_view text) {
    return "\xff\xfe"+std::string(
        reinterpret_cast<const char*>(text.data()),text.size()*sizeof(wchar_t));
}
static int profileInt(const std::wstring& section,const std::wstring& key,const fs::path& file) {
    return GetPrivateProfileIntW(section.c_str(),key.c_str(),-1,file.c_str());
}

int wmain(int argc,wchar_t** argv) {
    try {
        expect(argc==2,"expected fresh fixture path");
        const fs::path dir=argv[1];
        expect(fs::create_directory(dir),"fixture directory must be new");
        const auto cfg=dir/L"VCRTXRemix";
        fs::create_directory(cfg);
        Value a,b;

        for(const auto& source:coreini::sources) {
            const auto location=coreini::resolve(dir/source.name,L"Probe");
            expect(location.unified&&location.path==cfg/L"RemixCore.ini"&&
                   location.section==std::wstring(source.prefix)+L".Probe",
                   "every RemixCore source maps to the unified file");
        }

        // Low-level editing still preserves comments, duplicate keys and bytes.
        const auto generic=dir/L"Generic.ini";
        const std::string prefix="; \x81\xfc\r\n[A]\r\n  X \t=  \"";
        const std::string suffix="\" \t; existing\r\nX=50\r\nY=0.2\r\n[Other]\r\nKey=hi";
        save(generic,prefix+"100"+suffix);
        expect(host_ini::read(generic,"a","x",a)&&a.present&&a.text=="100",
               "first duplicate, quote, whitespace");
        expect(host_ini::write(generic,"A","X",a,"85"),"single key");
        expect(load(generic)==prefix+"85"+suffix,
               "ANSI comments, duplicate, CRLF and final newline unchanged");
        expect(!host_ini::write(generic,"A","X",a,"75"),"stale compare must fail");
        expect(!host_ini::write(generic,"A","Y",{true,"0.2"},"1\nBAD=1"),
               "reject control characters");
        bool t1=false,t2=false;
        std::thread first([&]{t1=host_ini::write(generic,"A","Absent",{},"4");});
        std::thread second([&]{t2=host_ini::write(generic,"Other","Key",{true,"hi"},"lo");});
        first.join();second.join();
        expect(t1&&t2&&load(generic).find("Absent=4\r\n[Other]\r\nKey=lo")!=std::string::npos,
               "concurrent independent writes");
        expect(!host_ini::read(dir/L"missing.ini","Section","Key",b),"unknown missing file");

        // All RemixCore-owned filenames route to the same physical file.
        const auto unified=cfg/L"RemixCore.ini";
        const auto legacy=cfg/L"VehLightsRTX.ini";
        save(legacy,"[RTXLights]\r\nHeadlightRadianceScale=35\r\n");
        const std::wstring head=L"; 统一配置\r\n[VehLightsRTX.RTXLights]\r\nHeadlightRadianceScale = ";
        const std::wstring tail=L" ; 灯光\r\nHeadlightRadianceScale=22\r\n[WaterLab.General]\r\nFoam=1\r\n";
        save(unified,utf16(head+L"60"+tail));
        const auto untouched=load(legacy);
        expect(host_ini::read(legacy,"RTXLights","HeadlightRadianceScale",a)&&a.text=="60",
               "logical filename routes to unified section");
        expect(host_ini::write(legacy,"RTXLights","HeadlightRadianceScale",a,"90"),
               "write mapped old filename");
        expect(load(unified)==utf16(head+L"90"+tail)&&load(legacy)==untouched,
               "mapped write changes only unified UTF16 file");

        // Missing unified keys fall back to an untouched legacy file, while a
        // present unified value always wins.
        const auto lights=cfg/L"RTXLights.ini";
        save(lights,"[Fallback]\r\nKey=9\r\n");
        expect(coreini::readIntA("Fallback","Key",0,lights.string().c_str())==9,
               "ANSI fallback to legacy");
        expect(coreini::readIntW(L"Fallback",L"Key",0,lights.c_str())==9,
               "wide fallback to legacy");
        WritePrivateProfileStringW(L"RTXLights.Fallback",L"Key",L"4",unified.c_str());
        expect(coreini::readIntW(L"Fallback",L"Key",0,lights.c_str())==4,
               "unified value overrides legacy");

        // Migration copies missing keys and never overwrites unified values.
        const auto dff=dir/L"DffCapture.ini";
        save(dff,"[Capture]\r\nDisplayMilliseconds=321\r\nSkipExisting=0\r\n");
        WritePrivateProfileStringW(
            L"DffCapture.Capture",L"DisplayMilliseconds",L"500",unified.c_str());
        expect(coreini::migrateAll(dir),"legacy migration succeeds");
        expect(profileInt(L"DffCapture.Capture",L"DisplayMilliseconds",unified)==500,
               "migration preserves unified value");
        expect(profileInt(L"DffCapture.Capture",L"SkipExisting",unified)==0,
               "migration copies missing key");
        const auto migrationRoot=dir/L"MigrationOnly";
        const auto migrationCfg=migrationRoot/L"VCRTXRemix";
        fs::create_directories(migrationCfg);
        const auto migrationWaves=migrationCfg/L"WaterWaves.ini";
        save(migrationWaves,"[Water]\r\nWalkDist=456\r\n");
        expect(coreini::migrateAll(migrationRoot),"migration creates a unified file");
        const auto migrationUnified=migrationCfg/L"RemixCore.ini";
        expect(profileInt(L"WaterWaves.Water",L"WalkDist",migrationUnified)==456&&
               fs::exists(migrationWaves),"migration leaves the legacy source intact");

        // Sessions can span ordinary files and unified logical files.
        const auto sessionFile=dir/L"Session.ini";
        const auto world=dir/L"WorldMeshVC.ini";
        const auto sessionStart=utf16(L"; 中文\r\n[A]\r\nX = '1' ; original\r\nX=77\r\n");
        save(sessionFile,sessionStart);
        save(world,"[WorldMesh]\r\nMode=2\r\n");
        host_ini::beginSession();
        expect(host_ini::write(sessionFile,"A","X",{true,"1"},"3",false),
               "stage restart-only value");
        expect(host_ini::write(world,"WorldMesh","Mode",{true,"2"},"1"),
               "stage live world value");
        expect(host_ini::write(world,"WorldMesh","Mode",{true,"1"},"0"),
               "repeat live world value");
        expect(host_ini::pendingCount()==2&&load(sessionFile)==sessionStart&&
               load(world)=="[WorldMesh]\r\nMode=2\r\n","drafts stay off disk");
        expect(RemixCoreVC_GetWorldMeshModePreview(world.c_str())==0,
               "world consumer sees the live draft");
        auto result=host_ini::saveSession();
        expect(result.ok&&!result.pending&&result.changed.size()==2,
               "save both logical files");
        expect(profileInt(L"WorldMeshVC.WorldMesh",L"Mode",unified)==0&&
               load(world)=="[WorldMesh]\r\nMode=2\r\n","world writes unified only");
        expect(load(sessionFile)==utf16(L"; 中文\r\n[A]\r\nX = '3' ; original\r\nX=77\r\n"),
               "ordinary file save retains duplicate and comments");
        expect(RemixCoreVC_GetWorldMeshModePreview(world.c_str())==0,
               "saved world mode remains readable");

        // A conflicting external edit is detected without committing the draft.
        host_ini::beginSession();
        expect(host_ini::write(sessionFile,"A","X",{true,"3"},"4",false),
               "stage conflicting value");
        auto foreign=load(sessionFile);
        const auto persistedValue=utf16(L"'3'").substr(2);
        const auto foreignValue=utf16(L"'8'").substr(2);
        const auto position=foreign.find(persistedValue);
        expect(position!=std::string::npos,"find persisted UTF16 value");
        foreign.replace(position,persistedValue.size(),foreignValue);
        save(sessionFile,foreign);
        result=host_ini::saveSession();
        expect(!result.ok&&result.pending==1&&result.conflicts.size()==1&&
               load(sessionFile)==foreign,"external conflict is not overwritten");
        expect(host_ini::revertSession(true).ok,"discard conflicting draft");

        // Unified polling sees live drafts, while Revert restores disk values.
        host_ini::beginSession();
        const auto water=dir/L"WaterLab.ini";
        const auto saved=load(unified);
        expect(host_ini::write(water,"General","Foam",{true,"1"},"0"),
               "stage water value");
        expect(coreini::readIntA("General","Foam",1,water.string().c_str())==0&&
               coreini::readIntW(L"General",L"Foam",1,water.c_str())==0&&
               load(unified)==saved,"readers see draft without disk writes");
        char preview[4]{};
        expect(coreini::readStringA("General","Foam","",preview,4,water.string().c_str())==1&&
               std::string(preview)=="0","string preview");
        expect(host_ini::revertSession().ok&&
               coreini::readIntW(L"General",L"Foam",0,water.c_str())==1,
               "revert resumes persisted value");

        // A fresh installation creates RemixCore.ini only on explicit Save.
        const auto freshRoot=dir/L"Fresh";
        fs::create_directory(freshRoot);
        const auto vegetation=freshRoot/L"VegetationIPL.ini";
        host_ini::beginSession();
        expect(host_ini::read(vegetation,"General","Enable",b)&&!b.present,
               "fresh managed file opens with defaults");
        expect(host_ini::write(vegetation,"General","Enable",{},"1"),
               "fresh managed file can stage");
        const auto freshUnified=freshRoot/L"VCRTXRemix"/L"RemixCore.ini";
        expect(!fs::exists(freshUnified)&&!fs::exists(vegetation),
               "staging creates no file");
        expect(host_ini::saveSession().ok&&fs::exists(freshUnified)&&
               !fs::exists(vegetation)&&
               profileInt(L"VegetationIPL.General",L"Enable",freshUnified)==1,
               "explicit Save creates only unified file");
        host_ini::revertSession(true);

        std::cout<<"All HostIni fixtures passed\n";
    } catch(const std::exception& error) {
        std::cerr<<error.what()<<" (win32 "<<GetLastError()<<")\n";
        return 1;
    }
}
