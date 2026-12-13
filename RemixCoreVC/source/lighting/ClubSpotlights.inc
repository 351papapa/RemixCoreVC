namespace club_spotlights {
namespace {
constexpr auto kIniPath = ".\\VCRTXRemix\\RTXLights.ini";
constexpr auto kSection = "ClubSpotlights";
constexpr auto kFixtureFile = ".\\VCRTXRemix\\ClubSpotlights.csv";
constexpr uint64_t kHashPrefix = 0x5643434c42000000ull;
constexpr float kDegreesToRadians = 0.01745329252f;
constexpr size_t kMaxFixtures = 64;
constexpr float kLensClearance = 0.015f;

struct Fixture {
    Row row;
    remixapi_LightHandle handle = nullptr;
    int seenFrame = -1;
    uint8_t alpha = 0;
};

std::vector<Fixture> fixtures;
bool configured = false;
bool trace = false;
FILE* traceLog = nullptr;
int activeArea = 0;
float coneHalfAngle = 15.f;
float coneSoftness = 0.f;
float radianceMultiplier = 1.f;
float volumetricScale = 32.f;

FILE* TraceFile() {
    if (!traceLog && trace)
        fopen_s(&traceLog, GameLogPath("RTXLights_ClubSpotlights.log"), "a");
    return traceLog;
}

uint64_t Hash(const Row& row) {
    return kHashPrefix | (uint64_t(row.model) << 8) | uint64_t(row.effect);
}

void LogState(const Fixture& fixture, const CollectedCorona* source) {
    if (auto* log = TraceFile()) {
        const auto& row = fixture.row;
        std::fprintf(log, "pid=%lu frame=%d area=%d model=%d effect=%d state=%s alpha=%u nativeId=%u "
            "native=%.5f,%.5f,%.5f rgb=%u,%u,%u outputRGB=%u,%u,%u lens=%.5f,%.5f,%.5f direction=%.5f,%.5f,%.5f\n",
            GetCurrentProcessId(), g_frameCounter, row.area, row.model, row.effect,
            source ? "on" : "off", unsigned(fixture.alpha), source ? source->id : 0u,
            source ? source->x : row.anchor[0], source ? source->y : row.anchor[1], source ? source->z : row.anchor[2],
            unsigned(row.color[0]), unsigned(row.color[1]), unsigned(row.color[2]),
            unsigned(row.outputColor[0]), unsigned(row.outputColor[1]), unsigned(row.outputColor[2]),
            row.origin[0], row.origin[1], row.origin[2], row.direction[0], row.direction[1], row.direction[2]);
    }
}

float ReadFloat(const char* key, float fallback, float low, float high) {
    char value[32]{};
    const DWORD size = coreini::readStringA(kSection, key, "", value, sizeof(value), kIniPath);
    float number{};
    const auto parsed = std::from_chars(value, value + size, number);
    return parsed.ec == std::errc{} && parsed.ptr == value + size && std::isfinite(number)
        ? std::clamp(number, low, high) : fallback;
}

bool LoadFixtures() {
    std::ifstream input(gameroot::resolveA(kFixtureFile), std::ios::binary | std::ios::ate);
    if (!input || input.tellg() > 64 * 1024) return false;
    input.seekg(0);
    std::vector<Fixture> loaded;
    std::string line;
    while (std::getline(input, line)) {
        const auto first = line.find_first_not_of(" \t\r");
        if (first == line.npos || line[first] == '#') continue;
        Row row{};
        if (loaded.size() == kMaxFixtures || !ParseRow(line, row)) return false;
        for (const auto& fixture : loaded) {
            if (Hash(fixture.row) == Hash(row) || Match(fixture.row, row.area, row.anchor, row.color))
                return false;
        }
        loaded.push_back({row});
    }
    if (!input.eof() || loaded.empty()) return false;
    fixtures.swap(loaded);
    return true;
}

void Configure() {
    configured = true;
    trace = GetEnvironmentVariableA("REMIXCORE_CLUB_SPOTLIGHT_TRACE", nullptr, 0) != 0;
    const bool enabled = coreini::readIntA(kSection, "Enabled", 1, kIniPath) != 0;
    if (enabled && LoadFixtures()) {
        coneHalfAngle = ReadFloat("ConeHalfAngle", 15.f, 2.f, 60.f);
        coneSoftness = std::cos(coneHalfAngle * 0.78f * kDegreesToRadians) - std::cos(coneHalfAngle * kDegreesToRadians);
        radianceMultiplier = ReadFloat("RadianceMultiplier", 1.f, 0.01f, 32.f);
        volumetricScale = ReadFloat("VolumetricScale", 32.f, 0.f, 512.f);
    }
    if (auto* log = TraceFile()) {
        std::fprintf(log, "pid=%lu enabled=%d fixtures=%zu coneHalfAngle=%.2f radianceMultiplier=%.3f volumetricScale=%.3f\n",
            GetCurrentProcessId(), int(enabled), fixtures.size(), coneHalfAngle, radianceMultiplier, volumetricScale);
        std::fflush(log);
    }
}

void Destroy(Fixture& fixture) {
    if (fixture.handle && g_remixInitialized && g_remixInterface.DestroyLight)
        g_remixInterface.DestroyLight(fixture.handle);
    fixture.handle = nullptr;
    if (fixture.alpha) {
        fixture.alpha = 0;
        LogState(fixture, nullptr);
    }
    fixture.seenFrame = -1;
}

bool WriteDefinition(Fixture& fixture, uint8_t alpha) {
    const auto& row = fixture.row;
    remixapi_LightInfoSphereEXT sphere{};
    sphere.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_SPHERE_EXT;
    sphere.position = {
        row.origin[0] + row.direction[0] * kLensClearance,
        row.origin[1] + row.direction[1] * kLensClearance,
        row.origin[2] + row.direction[2] * kLensClearance};
    sphere.radius = row.area == 17 ? 0.101314f : 0.121665f;
    sphere.shaping_hasvalue = 1;
    sphere.shaping_value.direction = {row.direction[0], row.direction[1], row.direction[2]};
    sphere.shaping_value.coneAngleDegrees = coneHalfAngle;
    sphere.shaping_value.coneSoftness = coneSoftness;
    sphere.volumetricRadianceScale = alpha ? volumetricScale : 0.f;

    const float lightScale = (alpha / (255.f * 255.f)) * kCoronaRadianceScale * radianceMultiplier;
    remixapi_LightInfo info{};
    info.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO;
    info.pNext = &sphere;
    info.hash = Hash(row);
    info.radiance = {row.outputColor[0] * lightScale, row.outputColor[1] * lightScale, row.outputColor[2] * lightScale};
    info.isDynamic = true;
    const auto status = fixture.handle ? g_remixInterface.UpdateLightDefinition(fixture.handle, &info)
                                      : g_remixInterface.CreateLight(&info, &fixture.handle);
    return status == REMIXAPI_ERROR_CODE_SUCCESS && fixture.handle;
}

} // namespace

void LeaveArea() {
    if (!activeArea) return;
    for (auto& fixture : fixtures)
        Destroy(fixture);
    activeArea = 0;
    if (traceLog) std::fflush(traceLog);
}

void BeginFrame(int area) {
    if (area != activeArea)
        LeaveArea();
    if (!FixtureArea(area) || !g_remixInterface.CreateLight || !g_remixInterface.UpdateLightDefinition ||
        !g_remixInterface.DrawLightInstance || !g_remixInterface.DestroyLight) {
        LeaveArea();
        return;
    }
    if (!configured) Configure();
    if (!fixtures.empty()) activeArea = area;
}

bool Submit(const CollectedCorona& corona, const Color& color, bool& passHasSphereDraw) {
    if (!activeArea || !g_remixInitialized || corona.alpha == 0 || corona.radius <= 0.01f) return false;
    for (auto& fixture : fixtures) {
        if (!Match(fixture.row, activeArea, {corona.x, corona.y, corona.z}, color)) continue;
        // Claim the native corona even during the forced off phase so it cannot
        // fall through to a generic RTX sphere. EndFrame zeros the cached light.
        if (!FlashOn(fixture.row, uint32_t(CTimer::m_snTimeInMilliseconds))) return true;
        if (fixture.seenFrame == g_frameCounter) return true;

        const bool wasOn = fixture.alpha != 0;
        if ((!fixture.handle || fixture.alpha != corona.alpha) && !WriteDefinition(fixture, corona.alpha)) {
            Destroy(fixture);
            return false;
        }
        LightSourceScope scope("1_NATIVE", "club_spotlight", corona.id, fixture.row.model, fixture.row.effect);
        if (!DrawLightInstanceTracked(fixture.handle, Hash(fixture.row))) {
            Destroy(fixture);
            return false;
        }
        passHasSphereDraw = true;
        fixture.seenFrame = g_frameCounter;
        fixture.alpha = corona.alpha;
        if (!wasOn) LogState(fixture, &corona);
        return true;
    }
    return false;
}

void EndFrame() {
    if (!activeArea) return;
    if (!g_remixInitialized) {
        LeaveArea();
        return;
    }
    for (auto& fixture : fixtures) {
        if (!fixture.alpha || fixture.seenFrame == g_frameCounter) continue;
        // Persistent external lights are auto-instanced by the runtime; leaving
        // out a draw call alone would not turn a native flashing emitter off.
        if (!WriteDefinition(fixture, 0)) {
            Destroy(fixture);
            continue;
        }
        fixture.alpha = 0;
        LogState(fixture, nullptr);
    }
    if (traceLog && g_frameCounter % 60 == 0) std::fflush(traceLog);
}

} // namespace club_spotlights

void ResetClubSpotlights() {
    club_spotlights::LeaveArea();
    ResetSpotSphereCache();
    if (club_spotlights::traceLog) {
        std::fclose(club_spotlights::traceLog);
        club_spotlights::traceLog = nullptr;
    }
}
