#include "CoreIni.h"
#include "WeatherBridge.h"
#include "Config.h"
#include "CWeather.h"
#include "CCamera.h"
#include "postfx_tint_state.h"
#include "weather_bridge_state.h"
#include <windows.h>
#include <cstdio>
#include <cstring>

static bool g_wbEnabled = false;
static weatherbridge::Mapping g_weatherMapping;
static weatherbridge::Publisher g_weatherPublisher;
static postfxtint::Publisher g_postFxTintPublisher;

namespace {
// CTimeCycle::Update copies its interpolated Blur RGB to this normal camera blur type.
// Scripted, security and weapon camera effects use other types and are not timecycle data.
constexpr int kMotionBlurLightScene = 2;

void PublishPostFxTint(bool cameraReady)
{
    if (!g_remixInitialized || !g_remixInterface.SetGameValue) return;
    const bool valid = cameraReady && TheCamera.m_nBlurType == kMotionBlurLightScene;
    g_postFxTintPublisher.update(valid, TheCamera.m_nBlurRed, TheCamera.m_nBlurGreen, TheCamera.m_nBlurBlue,
        [](const char* key, const char* value) {
            return g_remixInterface.SetGameValue(key, value) == REMIXAPI_ERROR_CODE_SUCCESS;
        });
}
} // namespace

void WeatherBridge_LoadConfig()
{
    HMODULE module = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCSTR>(&WeatherBridge_LoadConfig), &module);
    char path[MAX_PATH] = {};
    if (module) GetModuleFileNameA(module, path, MAX_PATH);
    char* slash = strrchr(path, '\\');
    if (slash) *(slash + 1) = '\0'; else path[0] = '\0';
    strcat_s(path, "VCRTXRemix\\RTXLights.ini");
    g_wbEnabled = coreini::readIntA("WeatherBridge", "Enabled", 0, path) != 0;
    g_weatherMapping = {};
    for (int i = 0; i < 6; ++i) {
        char key[32];
        sprintf_s(key, "GameWeather%d", i);
        g_weatherMapping.current[i] = coreini::readIntA("WeatherBridge", key, i, path);
        sprintf_s(key, "FallbackWeather%d", i);
        g_weatherMapping.fallback[i] = coreini::readIntA("WeatherBridge", key, i == 4 ? 0 : i == 5 ? 2 : i, path);
    }
    g_weatherPublisher.reset();
    g_postFxTintPublisher.reset();
    OutputDebugStringA("[WeatherBridge] NUMOS preset files own appearance and transition duration. IDs 0..5 retain configured fallbacks; no atmospheric User-layer overrides are written.\n");
}

void WeatherBridge_ResetForLoad()
{
    g_weatherPublisher.reset();
    g_postFxTintPublisher.reset();
    PublishPostFxTint(false);
}

void WeatherBridge_Update()
{
    // The tint feed is independent of the optional NUMOS weather preset bridge.
    PublishPostFxTint(true);
    if (!g_wbEnabled || !g_remixInitialized || !g_remixInterface.SetConfigVariable) return;
    g_weatherPublisher.update(CWeather::NewWeatherType, CWeather::OldWeatherType, g_weatherMapping,
        [](const char* key, const char* value) {
            const auto result = g_remixInterface.SetConfigVariable(key, value);
            if (result != REMIXAPI_ERROR_CODE_SUCCESS) {
                char message[192];
                sprintf_s(message, "[WeatherBridge] %s rejected (status=%u); stopped until reload.\n", key, unsigned(result));
                OutputDebugStringA(message);
            }
            return result == REMIXAPI_ERROR_CODE_SUCCESS;
        });
}
