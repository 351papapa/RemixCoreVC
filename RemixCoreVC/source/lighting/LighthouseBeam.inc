namespace lighthouse {

constexpr short kBeamModel = 3101;
constexpr uint64_t kLightHash = 0x56434c4947485448ull;
constexpr float kDegreesToRadians = 0.01745329252f;
constexpr float kNativeDrawRange = 2000.f;

// VC 1.0's moving-thing registry. Kind 1 is the od_lightbeam controller.
struct NativeMovingThing {
    void* next;
    void* previous;
    uint16_t kind;
    uint16_t inactive;
    CVector position;
    CBuilding* building;
};
static_assert(sizeof(NativeMovingThing) == 0x1C);

bool enabled = false;
remixapi_LightHandle light = nullptr;
const CEntity* submittedEntity = nullptr;
unsigned submittedFrame = 0;
unsigned attemptedFrame = 0;
bool attempted = false;
bool trace = false;
bool localBeamAvailable = false;
DWORD nextCapabilityPoll = 0;
HANDLE runtimeProcess = nullptr;
const volatile LONG* runtimeState = nullptr;
float emitterRadius = 0.35f;
float surfaceRadiance = 60.f;
float volumetricScale = 192.f;
float coneHalfAngle = 6.f;
float coneSoftness = 0.f;

void ReleaseLight() {
    submittedEntity = nullptr;
    if (light && g_remixInitialized && g_remixInterface.DestroyLight)
        g_remixInterface.DestroyLight(light);
    light = nullptr;
}

void CloseRuntimeState() {
    if (runtimeState) UnmapViewOfFile(const_cast<const LONG*>(runtimeState));
    if (runtimeProcess) CloseHandle(runtimeProcess);
    runtimeState = nullptr;
    runtimeProcess = nullptr;
}

void Reset() {
    ReleaseLight();
    CloseRuntimeState();
    attempted = false;
    nextCapabilityPoll = 0;
    localBeamAvailable = false;
}

bool OpenRuntimeState() {
    char name[96]{};
    uint32_t size = 0;
    constexpr std::string_view prefix = "Local\\RTXVC.RetainedWorld.v1.";
    if (g_remixInterface.GetGameValue("vc.api.retainedWorldMapping", name, sizeof(name), &size) != REMIXAPI_ERROR_CODE_SUCCESS ||
        size <= prefix.size() + 1 || size > sizeof(name) || name[size - 1] ||
        !std::string_view(name, size - 1).starts_with(prefix)) return false;

    DWORD pid = 0;
    const char* end = name + size - 1;
    const auto parsed = std::from_chars(name + prefix.size(), end, pid);
    if (parsed.ec != std::errc{} || !pid || parsed.ptr == end || *parsed.ptr != '.' || parsed.ptr + 1 == end) return false;
    HANDLE mapping = OpenFileMappingA(FILE_MAP_READ, FALSE, name);
    if (!mapping) return false;
    runtimeState = static_cast<const volatile LONG*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, sizeof(LONG)));
    CloseHandle(mapping);
    if (runtimeState) runtimeProcess = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!runtimeProcess) CloseRuntimeState();
    return runtimeState != nullptr;
}

bool RuntimeReady() {
    if (!runtimeState || WaitForSingleObject(runtimeProcess, 0) != WAIT_TIMEOUT) {
        CloseRuntimeState();
        return false;
    }
    // Shared by the Bridge processes. A missing fresh, ready heartbeat leaves the stock beam visible.
    const auto state = static_cast<uint32_t>(*runtimeState);
    constexpr uint32_t clockMask = (1u << 30) - 1;
    const uint32_t age = (GetTickCount() - (state >> 2)) & clockMask;
    return (state & 3u) == 1u && age <= 500u;
}

bool BeamAvailable() {
    if (!g_remixInitialized || !g_remixInterface.GetGameValue || !g_remixInterface.CreateLight ||
        !g_remixInterface.UpdateLightDefinition || !g_remixInterface.DrawLightInstance ||
        !g_remixInterface.DestroyLight) return false;
    const DWORD now = GetTickCount();
    if (!nextCapabilityPoll || static_cast<LONG>(now - nextCapabilityPoll) >= 0) {
        nextCapabilityPoll = now + 2000;
        char version[8]{};
        uint32_t size = 0;
        localBeamAvailable = g_remixInterface.GetGameValue("__vc.lighthouse.localBeamVersion", version,
            sizeof(version), &size) == REMIXAPI_ERROR_CODE_SUCCESS && size == 2 && version[0] == '1' && version[1] == '\0';
        if (localBeamAvailable && !runtimeState) OpenRuntimeState();
    }
    return localBeamAvailable && RuntimeReady();
}

CBuilding* FindBeam() {
    const auto count = *reinterpret_cast<const uint16_t*>(0xA1093C);
    if (count > 48) return nullptr;
    const auto* things = reinterpret_cast<const NativeMovingThing*>(0x7D3858);
    for (unsigned i = 0; i < count; ++i) {
        CBuilding* building = things[i].building;
        if (things[i].kind == 1 && building && IsBuildingPointerValid(building) &&
            building->m_nModelIndex == kBeamModel) return building;
    }
    return nullptr;
}

bool OwnsCurrentFrame() {
    return submittedEntity && submittedFrame == CTimer::m_FrameCounter && g_remixInitialized && RuntimeReady();
}

void Submit() {
    if (!enabled) return;
    const unsigned frame = CTimer::m_FrameCounter;
    if (attempted && attemptedFrame == frame) return;
    attempted = true;
    attemptedFrame = frame;
    submittedEntity = nullptr;

    if (CGame::currArea || !CClock::GetIsTimeInRange(20, 5) || !Scene.m_pCamera || !ColorFix_OwnsEntityRender()) {
        ReleaseLight();
        return;
    }
    CBuilding* building = FindBeam();
    if (!building || !building->m_pRwObject) {
        ReleaseLight();
        return;
    }

    const CMatrix& matrix = building->GetMatrix();
    const CVector position = matrix.GetPosition();
    RwFrame* cameraFrame = RwCameraGetFrame(Scene.m_pCamera);
    const RwMatrix* camera = cameraFrame ? RwFrameGetLTM(cameraFrame) : nullptr;
    if (!camera) {
        ReleaseLight();
        return;
    }
    const float distanceX = position.x - camera->pos.x;
    const float distanceY = position.y - camera->pos.y;
    if (distanceX * distanceX + distanceY * distanceY > kNativeDrawRange * kNativeDrawRange) {
        ReleaseLight();
        return;
    }

    // The beam mesh is authored along its local +Z, the CMatrix up column. The native
    // moving-thing updater rotates this column around world Z with no vertical tilt.
    CVector direction = matrix.GetUp();
    const float length = std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
    if (!std::isfinite(length) || length < 0.5f || std::abs(direction.z) > 0.02f || !BeamAvailable()) {
        ReleaseLight();
        return;
    }
    direction.x /= length;
    direction.y /= length;
    direction.z /= length;

    remixapi_LightInfoSphereEXT sphere{};
    sphere.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_SPHERE_EXT;
    sphere.position = { position.x, position.y, position.z };
    sphere.radius = emitterRadius;
    sphere.shaping_hasvalue = 1;
    sphere.shaping_value.direction = { direction.x, direction.y, direction.z };
    sphere.shaping_value.coneAngleDegrees = coneHalfAngle;
    sphere.shaping_value.coneSoftness = coneSoftness;
    sphere.shaping_value.focusExponent = 0.f;
    sphere.volumetricRadianceScale = volumetricScale;

    remixapi_LightInfo info{};
    info.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO;
    info.pNext = &sphere;
    info.hash = kLightHash;
    info.radiance = { surfaceRadiance, surfaceRadiance, surfaceRadiance * 0.78125f };
    info.isDynamic = true;

    const auto status = light ? g_remixInterface.UpdateLightDefinition(light, &info)
                              : g_remixInterface.CreateLight(&info, &light);
    if (status != REMIXAPI_ERROR_CODE_SUCCESS || !light ||
        g_remixInterface.DrawLightInstance(light) != REMIXAPI_ERROR_CODE_SUCCESS) {
        ReleaseLight();
        return;
    }
    submittedEntity = building;
    submittedFrame = frame;
    if (trace && frame % 60 == 0) {
        FILE* file = nullptr;
        if (fopen_s(&file, GameLogPath("RTXLights_Lighthouse.log"), "a") == 0) {
            std::fprintf(file, "frame=%u time=%d origin=%.4f %.4f %.4f direction=%.5f %.5f %.5f\n",
                frame, CTimer::m_snTimeInMilliseconds, position.x, position.y, position.z, direction.x, direction.y, direction.z);
            std::fclose(file);
        }
    }
}

bool ShouldHide(const void* entity) {
    return entity == submittedEntity && OwnsCurrentFrame();
}

float ReadFloat(const char* key, const char* fallback, float min, float max) {
    char value[32]{};
    coreini::readStringA("Lighthouse", key, fallback, value, sizeof(value), ".\\VCRTXRemix\\RTXLights.ini");
    char* end = nullptr;
    float number = std::strtof(value, &end);
    if (end == value || *end || !std::isfinite(number)) number = std::strtof(fallback, nullptr);
    return std::clamp(number, min, max);
}

void Install() {
    if (enabled || plugin::GetGameVersion() != GAME_10EN ||
        reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) != 0x400000 ||
        !coreini::readIntA("Lighthouse", "Enabled", 1, ".\\VCRTXRemix\\RTXLights.ini")) return;
    constexpr unsigned char registrySignature[] = { 0x0F, 0xBF, 0x48, 0x5C, 0x0F, 0xB7, 0x15, 0xB4, 0xE9, 0x68, 0x00 };
    if (std::memcmp(reinterpret_cast<const void*>(0x54F5C5), registrySignature, sizeof(registrySignature))) return;

    emitterRadius = ReadFloat("Radius", "0.35", 0.01f, 10.f);
    surfaceRadiance = ReadFloat("SurfaceRadiance", "60", 0.1f, 10000.f);
    volumetricScale = ReadFloat("VolumetricScale", "192", 1.f, 10000.f);
    coneHalfAngle = ReadFloat("ConeHalfAngle", "6", 0.5f, 30.f);
    // Remix interpolates in cosine space from the outer edge to the fully lit inner cone.
    const float outerAngle = coneHalfAngle * kDegreesToRadians;
    coneSoftness = std::cos(outerAngle * 0.83f) - std::cos(outerAngle);
    trace = GetEnvironmentVariableA("REMIXCORE_LIGHTHOUSE_TRACE", nullptr, 0) != 0;
    enabled = true;
}

} // namespace lighthouse
