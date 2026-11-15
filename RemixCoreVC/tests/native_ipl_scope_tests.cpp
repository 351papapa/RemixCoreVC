// Exercise the actual hook callbacks against a synthetic model operand/table.
// No game process, game DLL or executable code is attached or invoked.
#include "../source/ipl/NativeIplFilter.cpp"
#include <cstdio>
#include <cstdlib>
namespace noipl {
void seedCatalog(const std::filesystem::path&) {}
void observeScene(const std::string&,const std::string&) {}
void recordSceneReturn(const std::string&) {}
void recordPlacement(const std::string&,bool,bool) {}
Policy loadPolicy(const std::filesystem::path&,bool) {return {};}
}
// Pool lifecycle itself is exercised by native_ipl_live_tests.cpp. This fixture
// isolates the actual native loader scopes and parser boundary.
namespace nativeipl::live {
bool prepareHooks(std::vector<patch::Edit>&,std::string&){return true;}
void activate(const noipl::Policy&){}
uint64_t beginPlacement(const std::string&,const char*,int){return 1;}
void bindPlacement(uint64_t,void*){}
void finishPlacement(uint64_t){}
void noteUntrackedPlacement(const std::string&,void*){}
bool isSourceSuppressed(const std::string& source){return nativeipl::policy.enabled&&!nativeipl::policy.allows(source);}
}
namespace {
int originals=0;
int ownerAdds=0;
std::string lastRawScene;
bool lastSceneDeny=false;
int __cdecl nativeInstance(const char*) {++originals;return 73;}
void __cdecl ownerWorldAdd(void*){++ownerAdds;}
void expect(bool ok,const char* label){if(!ok){std::fprintf(stderr,"FAIL %s\n",label);std::exit(1);}std::printf("PASS %s\n",label);}
void __cdecl nativeScene(const char* filename){
    using namespace nativeipl;
    lastRawScene=filename;
    lastSceneDeny=currentScene->deny;
    if(std::strcmp(filename,"data/maps/outer.ipl")==0){
        auto* before=currentScene;
        expect(wrappedInstance("345 box 0 0 0")==73,"denied dummy preserves native initialization for live restoration");
        wrappedScene("data/maps/allow.ipl");
        expect(currentScene==before && currentScene->deny,"nested scope restored");
        expect(wrappedInstance("345box 0 0 0")==73,"native percent-d accepts adjacent name");
    }else{
        wrappedInstance("345 box 0 0 0");
    }
}
}
int main(){
    using namespace nativeipl;
    auto* instructions=VirtualAlloc(reinterpret_cast<void*>(0x480000),65536,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
    if(instructions!=reinterpret_cast<void*>(0x480000)) {MEMORY_BASIC_INFORMATION m{};VirtualQuery(reinterpret_cast<void*>(0x480000),&m,sizeof(m));std::fprintf(stderr,"mapping result=%p error=%lu allocation=%p state=%lu type=%lu\n",instructions,GetLastError(),m.AllocationBase,m.State,m.Type);}
    expect(instructions==reinterpret_cast<void*>(0x480000),"allocate synthetic operand region");
    std::vector<unsigned char*> models(10001,nullptr);
    unsigned char dummy[0x28]{},building[0x28]{};
    *reinterpret_cast<short*>(dummy+0x22)=0;
    *reinterpret_cast<short*>(building+0x22)=-1;
    models[345]=dummy;models[474]=building;models[10000]=dummy;
    *reinterpret_cast<void**>(0x48AC97)=models.data();
    int id=-1;bool isDummy=false;
    expect(modelKind("10000 huge",id,isDummy) && id==10000 && isDummy,"extended model table without guessed streaming limit");
    expect(!modelKind("-1 invalid",id,isDummy),"reject invalid negative lookup");
    originalInstance=&nativeInstance;originalScene=&nativeScene;
    rootUtf8="j:/game";policy.enabled=true;policy.valid=true;active=true;
    policy.allowed.insert("native:data/maps/allow.ipl");
    expect(wrappedInstance("345 box")==73 && originals==1,"out-of-scope native call passes through");
    wrappedScene("data/maps/outer.ipl");
    expect(originals==4 && currentScene==nullptr && currentPlacement==nullptr,"nested native instances complete and scopes clear");
    Scene blocked;blocked.identified=true;blocked.deny=true;blocked.key="native:data/maps/outer.ipl";
    currentScene=&blocked;
    expect(wrappedInstance("474 road")==73 && originals==5,"denied building reaches original instance function");
    currentScene=nullptr;
    active=false;wrappedScene("data/maps/denied.ipl");
    expect(originals==6,"failed installation surviving wrapper is pass-through");
    active=true;policy.enabled=false;wrappedScene("data/maps/denied.ipl");
    expect(originals==7,"OFF preserves native instance behavior");
    nextWorldAdd=&ownerWorldAdd;
    blocked.deny=false;
    {PlacementGuard placement(&blocked,474,false);filteredBuildingAdd(reinterpret_cast<void*>(1));}
    expect(ownerAdds==1,"allowed instance forwards audited provider side effects");
    blocked.deny=true;
    {PlacementGuard placement(&blocked,474,false);filteredBuildingAdd(reinterpret_cast<void*>(1));}
    expect(ownerAdds==2,"initially denied instance registers provider once before lifecycle detachment");
    filteredBuildingAdd(reinterpret_cast<void*>(1));
    expect(ownerAdds==3,"unscoped Add preserves audited provider chain");
    policy.enabled=true;active=true;
    const int before=originals;
    wrappedScene("data\\maps\\denied.ipl  ");
    expect(originals==before+1&&lastSceneDeny,"retail DAT two trailing spaces select denied policy while preserving initialization");
    expect(lastRawScene=="data\\maps\\denied.ipl  ","native loader receives original padded path unchanged");
    wrappedScene("data\\maps\\allow.ipl\t\r\n");
    expect(originals==before+2&&!lastSceneDeny,"allowed padded DAT path preserves native instance");
    std::string key,error;
    expect(!noipl::canonicalKey("data/maps/denied.ipl  ",rootUtf8,key,error),"persistent key validation still rejects trailing padding");
    expect(sceneInputPath("data/maps./denied.ipl  ")=="data/maps./denied.ipl","boundary normalization does not strip component dots");
    VirtualFree(instructions,0,MEM_RELEASE);
}
