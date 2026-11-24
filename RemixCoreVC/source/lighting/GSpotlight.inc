namespace gspotlight {
namespace {

constexpr auto kIniPath = ".\\VCRTXRemix\\RTXLights.ini";
constexpr uint64_t kLightHash = 0x47535054ull;
constexpr uint64_t kWarmupLightHash = 0x47535041ull;
constexpr short kFixtureModel = 1802;
constexpr short kRibbonAModel = 1803;
constexpr short kRibbonBModel = 1801;
constexpr float kDrawDistance = 500.f;
constexpr float kPoseEpsilonSquared = 0.000001f;
constexpr float kDegreesToRadians = 0.01745329252f;
constexpr float kOuterHalfAngle = 15.f;
constexpr float kInnerHalfAngle = 12.f;
constexpr float kFinalOuterHalfAngle = 31.f;
constexpr float kFinalInnerHalfAngle = 26.f;

const CVector kFixturePosition{-354.531f, 989.975f, 45.8f};
const CVector kRibbonAPosition{-324.797f, 991.184f, 71.708f};
const CVector kRibbonBPosition{-419.28f, 952.886f, 140.66f};

// The stock ribbons' near rings coincide with this lens in the fixture's local space.
const CVector kLensOffset{-0.445443f, -0.123760f, 0.697652f};
const CVector kLensDirection{-0.749302f, -0.159271f, 0.642790f};
// Fit the original stencil's UVs onto the receiving facade.
const CVector kFinalFacadePoint{-476.5264f, 954.138f, 160.181f};

bool enabled = false;
bool trace = false;
bool runtimeSupported = false;
bool capabilityLogged = false;
bool attempted = false;
unsigned attemptedFrame = 0;
DWORD nextCapabilityPoll = 0;
remixapi_LightHandle light = nullptr;
short litRibbon = 0;
CVector lightOrigin{};
CVector lightDirection{};

void Log(const char* event, short ribbon = 0) {
    if (!trace) return;
    FILE* file = nullptr;
    if (fopen_s(&file, GameLogPath("RTXLights_GSpotlight.log"), "a") != 0) return;
    std::fprintf(file,
        "frame=%u time=%d %s ribbon=%d origin=%.4f,%.4f,%.4f direction=%.5f,%.5f,%.5f\n",
        CTimer::m_FrameCounter, CTimer::m_snTimeInMilliseconds, event, int(ribbon),
        lightOrigin.x, lightOrigin.y, lightOrigin.z, lightDirection.x, lightDirection.y, lightDirection.z);
    std::fclose(file);
}

void ReleaseLight() {
    if (litRibbon) Log("off", litRibbon);
    if (light && g_remixInitialized && g_remixInterface.DestroyLight) {
        g_remixInterface.DestroyLight(light);
    }
    light = nullptr;
    litRibbon = 0;
}

bool RuntimeSupported() {
    if (!g_remixInitialized || !g_remixInterface.GetGameValue || !g_remixInterface.CreateLight ||
        !g_remixInterface.DrawLightInstance || !g_remixInterface.DestroyLight) {
        return false;
    }
    if (runtimeSupported) return true;
    const DWORD now = GetTickCount();
    if (nextCapabilityPoll && static_cast<LONG>(now - nextCapabilityPoll) < 0) return false;

    nextCapabilityPoll = now + 2000;
    char version[2]{};
    uint32_t size = 0;
    runtimeSupported = g_remixInterface.GetGameValue("__remix.lightGobos.apiOverrideVersion",
        version, sizeof(version), &size) == REMIXAPI_ERROR_CODE_SUCCESS &&
        size == sizeof(version) && version[0] == '1' && version[1] == '\0';
    if (runtimeSupported || !capabilityLogged) {
        Log(runtimeSupported ? "runtime-supported" : "runtime-unavailable");
        capabilityLogged = true;
    }
    return runtimeSupported;
}

struct Fixture {
    CObject* object = nullptr;
    short ribbon = 0;
};

Fixture FindFixture() {
    auto* pool = CPools::ms_pObjectPool;
    Fixture found;
    if (!pool) return found;

    for (int i = 0; i < pool->m_nSize; ++i) {
        CObject* object = pool->GetAt(i);
        if (!object) continue;
        const short model = object->m_nModelIndex;
        const CVector& position = object->GetPosition();
        if (model == kFixtureModel && (position - kFixturePosition).MagnitudeSqr() < 4.f) {
            found.object = object;
        } else if ((model == kRibbonAModel && (position - kRibbonAPosition).MagnitudeSqr() < 4.f) ||
                   (model == kRibbonBModel && (position - kRibbonBPosition).MagnitudeSqr() < 4.f)) {
            found.ribbon = model;
        }
        if (found.object && found.ribbon) break;
    }
    return found;
}

bool Create(const CVector& origin, const CVector& direction, bool finale) {
    remixapi_LightInfoSphereEXT sphere{};
    sphere.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_SPHERE_EXT;
    sphere.position = {origin.x, origin.y, origin.z};
    sphere.radius = 0.35f;
    sphere.shaping_hasvalue = 1;
    sphere.shaping_value.direction = {direction.x, direction.y, direction.z};
    const float outerHalfAngle = finale ? kFinalOuterHalfAngle : kOuterHalfAngle;
    const float innerHalfAngle = finale ? kFinalInnerHalfAngle : kInnerHalfAngle;
    sphere.shaping_value.coneAngleDegrees = outerHalfAngle;
    // Remix fades over a cosine interval, with full intensity at the inner cone.
    sphere.shaping_value.coneSoftness = std::cos(innerHalfAngle * kDegreesToRadians) -
                                      std::cos(outerHalfAngle * kDegreesToRadians);
    sphere.volumetricRadianceScale = finale ? 0.12f : 3.5f;

    remixapi_LightInfo info{};
    info.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO;
    info.pNext = &sphere;
    info.hash = finale ? kLightHash : kWarmupLightHash;
    const float radiance = finale ? 160000.f : 16000.f;
    info.radiance = {radiance, radiance * 0.96f, radiance * 0.88f};

    return g_remixInterface.CreateLight(&info, &light) == REMIXAPI_ERROR_CODE_SUCCESS && light;
}

} // namespace

void Install() {
    enabled = corebench::enabled(corebench::Searchlight) &&
        coreini::readIntA("GSpotlight", "Enabled", 0, kIniPath) != 0;
    trace = enabled && GetEnvironmentVariableA("REMIXCORE_GSPOTLIGHT_TRACE", nullptr, 0) != 0;
}

void Reset() {
    ReleaseLight();
    attempted = false;
    runtimeSupported = false;
    capabilityLogged = false;
    nextCapabilityPoll = 0;
}

void Submit() {
    if (!enabled || (attempted && attemptedFrame == CTimer::m_FrameCounter)) return;
    attempted = true;
    attemptedFrame = CTimer::m_FrameCounter;

    if (CGame::currArea || !Scene.m_pCamera || !CClock::GetIsTimeInRange(22, 8)) {
        ReleaseLight();
        return;
    }
    RwFrame* cameraFrame = RwCameraGetFrame(Scene.m_pCamera);
    const RwMatrix* camera = cameraFrame ? RwFrameGetLTM(cameraFrame) : nullptr;
    if (!camera || (CVector(camera->pos) - kFixturePosition).MagnitudeSqr2D() > kDrawDistance * kDrawDistance) {
        ReleaseLight();
        return;
    }

    // The mission script removes and re-creates these ribbons to flicker the lamp.
    // After it succeeds the second ribbon remains in the object pool.
    const Fixture fixture = FindFixture();
    if (!fixture.object || !fixture.ribbon || !RuntimeSupported()) {
        ReleaseLight();
        return;
    }

    const CMatrix& matrix = fixture.object->GetMatrix();
    const bool finale = fixture.ribbon == kRibbonBModel;
    CVector origin;
    origin.FromMultiply(matrix, kLensOffset);
    CVector direction;
    direction.FromMultiply3x3(matrix, kLensDirection);
    if (finale) {
        // The native stencil sat in front of the building. Aim at the receiving
        // facade so the replacement follows its walls and window recesses.
        direction = kFinalFacadePoint - origin;
    }
    const float lengthSquared = direction.MagnitudeSqr();
    if (!std::isfinite(lengthSquared) || lengthSquared < 0.25f ||
        !std::isfinite(origin.MagnitudeSqr())) {
        ReleaseLight();
        return;
    }
    direction /= std::sqrt(lengthSquared);

    if (!light || (origin - lightOrigin).MagnitudeSqr() > kPoseEpsilonSquared ||
        (direction - lightDirection).MagnitudeSqr() > kPoseEpsilonSquared) {
        ReleaseLight();
        lightOrigin = origin;
        lightDirection = direction;
        if (!Create(origin, direction, finale)) {
            Log("create-failed", fixture.ribbon);
            ReleaseLight();
            return;
        }
    }
    if (g_remixInterface.DrawLightInstance(light) != REMIXAPI_ERROR_CODE_SUCCESS) {
        Log("draw-failed", fixture.ribbon);
        ReleaseLight();
        return;
    }
    if (litRibbon != fixture.ribbon) Log("on", fixture.ribbon);
    litRibbon = fixture.ribbon;
}

} // namespace gspotlight
