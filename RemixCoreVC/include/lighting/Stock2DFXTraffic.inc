// Included by CityLights.cpp. Stock Project2DFX support is deliberately
// version-locked: no pattern guessing, export injection, detours or writes.
namespace Stock2DFX {
// Two official CI builds of VCLodLights.asi are accepted. Commits c77832d and
// d80844f differ only in documentation, so both binaries share one code and
// data layout: every RVA below was re-verified against the second build by
// disassembly (call site opcodes, car vector, corona pool, INI flag stores,
// farClip/fog pointer initialisers). Only the DOS-stub size, the PE timestamp
// and therefore the file SHA-256 differ between them.
constexpr uint32_t ImageSize=0x250000, TimeStamp=0x6AB619A0, TimeStampAlt=0x6AB67F86;
constexpr uint32_t DosStubOffset=0x118, DosStubOffsetAlt=0x120;
constexpr uint32_t SimulationRva=0x1040E0, CarsRva=SimulationRva+176;
struct Snapshot {
    Vector32 cars;
    float accumulator,farClip,fog,groundOffset,radius;
    int coronaCapacity;
    uint8_t render,cars3D,boats3D,maritime,coronaLights;
};
// SEH lives in POD-only helpers (no C++ unwinding inside __try).
static bool HeaderMatches(HMODULE module) {
    __try {
        const auto* base=reinterpret_cast<const uint8_t*>(module);
        const auto* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if(dos->e_magic!=IMAGE_DOS_SIGNATURE)return false;
        if(dos->e_lfanew!=DosStubOffset && dos->e_lfanew!=DosStubOffsetAlt)return false;
        const auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS32*>(base+dos->e_lfanew);
        return nt->Signature==IMAGE_NT_SIGNATURE && nt->FileHeader.Machine==IMAGE_FILE_MACHINE_I386 &&
            (nt->FileHeader.TimeDateStamp==TimeStamp || nt->FileHeader.TimeDateStamp==TimeStampAlt) &&
            nt->OptionalHeader.Magic==IMAGE_NT_OPTIONAL_HDR32_MAGIC &&
            nt->OptionalHeader.SizeOfImage==ImageSize &&
            base[0x528A8]==0xB9 && *reinterpret_cast<const uintptr_t*>(base+0x528A9)==uintptr_t(base)+SimulationRva &&
            base[0x528B2]==0xE8;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static bool SupportedFile(HMODULE module) {
    if(!HeaderMatches(module))return false;
    wchar_t path[32768]; DWORD length=GetModuleFileNameW(module,path,32768);
    if(!length || length>=32768)return false;
    HANDLE file=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE)return false;
    HCRYPTPROV provider=0;HCRYPTHASH hash=0;bool ok=false;
    if(CryptAcquireContextW(&provider,nullptr,nullptr,PROV_RSA_AES,CRYPT_VERIFYCONTEXT) &&
       CryptCreateHash(provider,CALG_SHA_256,0,0,&hash)) {
        BYTE buffer[32768],digest[32]; DWORD n=0; bool readOk=true;
        for(;;) {
            if(!ReadFile(file,buffer,sizeof(buffer),&n,nullptr)){readOk=false;break;}
            if(!n)break;
            if(!CryptHashData(hash,buffer,n,0)){readOk=false;break;}
        }
        DWORD size=sizeof(digest);
        static const BYTE expected[32]={0x84,0xA8,0x9A,0x9D,0x52,0x32,0x98,0x42,0x8B,0x23,0xD5,0x39,0x75,0xD2,0xA1,0x20,
            0xF7,0xDF,0xD8,0x2B,0x2C,0xF1,0x63,0xAC,0x9D,0x46,0xE7,0xD2,0x98,0x67,0x15,0xFA};
        static const BYTE expectedAlt[32]={0x40,0x94,0x99,0x71,0x1D,0xF6,0x4D,0x81,0x24,0x0F,0x6F,0xCB,0x29,0xD3,0x92,0x28,
            0x85,0x35,0x7F,0x48,0x9B,0x23,0x69,0x6E,0xE6,0x62,0x73,0xFF,0xBE,0xAF,0x6B,0xA8};
        ok=readOk && CryptGetHashParam(hash,HP_HASHVAL,digest,&size,0) && size==32 &&
            (!memcmp(digest,expected,32) || !memcmp(digest,expectedAlt,32));
    }
    if(hash)CryptDestroyHash(hash);if(provider)CryptReleaseContext(provider,0);CloseHandle(file);
    return ok;
}
static bool ReadState(HMODULE module,Snapshot& s) {
    __try {
        const auto* p=reinterpret_cast<const uint8_t*>(module);
        memcpy(&s.cars,p+CarsRva,sizeof(s.cars));
        memcpy(&s.accumulator,p+SimulationRva+4,4);
        s.render=p[0x106624];s.cars3D=p[0x106679];s.boats3D=p[0x1036FD];
        s.maritime=p[0x1036FC];s.coronaLights=p[0x1036FE];
        memcpy(&s.coronaCapacity,p+0x1036DC,4);
        memcpy(&s.groundOffset,p+0x106690,4);memcpy(&s.radius,p+0x1036F8,4);
        const float* farClip=*reinterpret_cast<const float* const*>(p+0x2421D0);
        const float* fog=*reinterpret_cast<const float* const*>(p+0x2423F0);
        if(!farClip || !fog)return false; // GameRef not resolved yet.
        s.farClip=*farClip;s.fog=*fog;
        return std::isfinite(s.accumulator) && s.accumulator>=0 && s.accumulator<=.25f &&
            std::isfinite(s.farClip) && s.farClip>0 && s.farClip<=100000.f &&
            std::isfinite(s.fog) && s.fog>=0 && s.fog<=1.01f &&
            std::isfinite(s.groundOffset) && std::abs(s.groundOffset)<=2.f &&
            std::isfinite(s.radius) && s.radius>=0 && s.radius<=100.f &&
            s.render<=1 && s.cars3D<=1 && s.boats3D<=1 && s.maritime<=1 && s.coronaLights<=1;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static bool CopyCars(HMODULE module,Vector32 v,Car* out,uint32_t count) {
    __try {
        for(uint32_t i=0;i<count;++i)
            memcpy(out+i,reinterpret_cast<const void*>(uintptr_t(v.begin)+size_t(i)*CarStride),sizeof(Car));
        Vector32 after;memcpy(&after,reinterpret_cast<const uint8_t*>(module)+CarsRva,sizeof(after));
        return !memcmp(&after,&v,sizeof(v));
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static float FogVisibility(Vec p) {
    const auto* cam=Scene.m_pCamera;
    if(!cam || cam->farPlane<=cam->fogPlane)return 1.f;
    const auto& m=cam->viewMatrix;
    float depth=p.x*m.right.z+p.y*m.up.z+p.z*m.at.z+m.pos.z;
    return Sat((cam->farPlane-depth)/(cam->farPlane-cam->fogPlane));
}
static bool VisibleBody(const Car& car,const Context& ctx) {
    Vec p=car.previousPosition+(car.position-car.previousPosition)*ctx.interpolation;
    RwV3d center{p.x,p.y,p.z-.55f+.8f*(car.boat?1.f:1.2f)},screen{};
    float width=0,height=0;
    auto project=reinterpret_cast<bool(__cdecl*)(const RwV3d*,RwV3d*,float*,float*,bool)>(0x5778B0);
    if(!project(&center,&screen,&width,&height,true))return false;
    float radius=car.boat?8.f:4.8f, mx=std::abs(width)*radius,my=std::abs(height)*radius;
    return screen.x>=-mx && screen.y>=-my && screen.x<=RsGlobal.maximumWidth+mx && screen.y<=RsGlobal.maximumHeight+my;
}
static void Submit(HMODULE module) {
    static HMODULE checked=nullptr;static bool supported=false;
    if(checked!=module) {
        checked=module;supported=SupportedFile(module);
        CityLog("[Stock2DFX] %s",supported?"verified official ASI; read-only traffic reader ready":"unsupported ASI; traffic reader disabled (no memory probing)");
    }
    if(!supported || !HeaderMatches(module) || CGame::currArea!=0)return;
    Snapshot snapshot{};if(!ReadState(module,snapshot))return;
    if(!snapshot.render || !snapshot.cars3D || snapshot.coronaLights || snapshot.coronaCapacity!=0) {
        static bool warned=false;if(!warned){warned=true;CityLog("[Stock2DFX] requires [LodLights] RenderLodLights=1 DistantCars3D=1 DistantCars3DLights=0 MaxNumberOfLodLights=0; restart game after editing INI");}
        return; // Do not overlap the existing sprite-capture path.
    }
    uint32_t count;if(!ValidVector(snapshot.cars,count))return;
    static std::vector<Car> cars;cars.resize(count);
    if(!CopyCars(module,snapshot.cars,cars.data(),count))return;
    const auto& cam=TheCamera.GetPosition();
    float fov=TheCamera.m_asCams[TheCamera.m_nActiveCam<3?TheCamera.m_nActiveCam:0].m_fFOV;
    float hour=float(CClock::ms_nGameClockHours)+float(CClock::ms_nGameClockMinutes)/60.f;
    float daylight=Sat((hour-5.5f)/1.5f)*Sat((20.5f-hour)/2.f);
    Context ctx{{cam.x,cam.y,cam.z},Sat(snapshot.accumulator*30.f),snapshot.farClip,
        std::isfinite(fov)&&fov>0&&fov<70?std::tan(fov*.00872664626f)/.700207538f:1.f,
        snapshot.groundOffset,snapshot.radius,(std::max)(1.f-daylight,Sat(snapshot.fog)*.8f),uint32_t(CTimer::m_snTimeInMilliseconds)};
    bool passHasSphereDraw = false;
    unsigned emitted=0;
    for(const Car& car:cars) {
        if(car.boat && (!snapshot.maritime || !snapshot.boats3D))continue;
        Pose pose;if(!MakePose(car,ctx,pose)||!VisibleBody(car,ctx))continue;
        if(car.boat) {
            // Game's read-only no-waves water query, same as stock renderer.
            float water;
            auto query=reinterpret_cast<bool(__cdecl*)(float,float,float,float*)>(0x5C2BE0);
            if(query(pose.position.x,pose.position.y,pose.position.z,&water)&&std::isfinite(water))pose.position.z=water;
        }
        EmitLamps(car,ctx,pose,FogVisibility(pose.position),[&](const Lamp& l) {
            float alpha=float(uint8_t(l.rgba>>24))/255.f;
            float scale=kCoronaRadianceScale*alpha/255.f;
            LightSourceScope sourceScope("3_PROJECT2DFX", "stock_readonly_traffic", l.id);
            SubmitTrafficSphere(passHasSphereDraw, 0x5452414600000000ULL|l.id,l.position.x,l.position.y,l.position.z,
                uint8_t(l.rgba)*scale,uint8_t(l.rgba>>8)*scale,uint8_t(l.rgba>>16)*scale,
                (std::max)(kCoronaRadiusMin,l.size*kCoronaRadiusScale),g_corona2DFXVolumetric);
            // CoronaBoard: the distance gate and de-duplication live in PushLampAt
            // (see CoronaBoard.h). Pushed right after the light is emitted, so a
            // board can only exist where a light does.
            coronaboard::PushLampAt(l.position.x, l.position.y, l.position.z,
                uint8_t(l.rgba), uint8_t(l.rgba>>8), uint8_t(l.rgba>>16), true, coronaboard::kSrcStockTraffic,
                coronaboard::StarKind::Point, 0x5452414600000000ULL | l.id,
                (std::max)(kCoronaRadiusMin,l.baseSize*kCoronaRadiusScale));
            ++emitted;
        });
    }
    static unsigned frame=0;if((frame++%300)==0)CityLog("[Stock2DFX] slots=%u RTX lamps=%u; shared stock simulation, read-only",count,emitted);
}
}
