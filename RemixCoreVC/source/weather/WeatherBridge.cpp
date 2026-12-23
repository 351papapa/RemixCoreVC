#include "CoreIni.h"
#include "WeatherBridge.h"
#include "Config.h"
#include "CWeather.h"
#include "CCamera.h"
#include "CGame.h"
#include "CTimer.h"
#include "postfx_tint_state.h"
#include "remix_queued_frame_state.h"
#include "weather_bridge_state.h"
#include <windows.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

static bool g_wbEnabled = false;
static bool g_wbLightningSync = true;
static bool g_wbHurricaneLightning = true;
static bool g_wbRainbowSync = true;
static float g_wbPostRainRainbowSec = 90.0f;
static weatherbridge::Mapping g_weatherMapping;
static weatherbridge::Publisher g_weatherPublisher;
static postfxtint::Publisher g_postFxTintPublisher;

namespace {
// CTimeCycle::Update copies its interpolated Blur RGB to this normal camera blur type.
// Scripted, security and weapon camera effects use other types and are not timecycle data.
constexpr int kMotionBlurLightScene = 2;

// GTA VC 1.0 globals not exposed in plugin-sdk's CWeather.h / CClock.h headers.
constexpr uintptr_t kAddr_LightningDuration = 0x00A0CFE8; // int32_t (0..20)
constexpr uintptr_t kAddr_WeatherRain       = 0x00975340; // float (0..1)
constexpr uintptr_t kAddr_WeatherRainbow    = 0x00A0D05C; // float (0..1)
constexpr uintptr_t kAddr_ClockHours        = 0x00A10B6B; // uint8_t (0..23)
constexpr uintptr_t kAddr_VanillaRainbowJe  = 0x00540C4A; // je 0x540E1C in CClouds::Render (0F 84 CC 01 00 00)
constexpr float kPi = 3.14159265358979323846f;
// GTA VC RTX Remix scale: rtx.sceneScale=0.01 (1 unit=1m), rtx.atmosphere.worldScale=0.2 -> 200 world units / NUMOS km.
constexpr float kWorldUnitsPerNumosKm = 200.0f;
// Cloud base (~1.3 km + 15% of ~3.5 km depth) minus camera cloud-frame altitude (~0.55 km with cloudVerticalOffsetWorldUnits=-100).
constexpr float kStrikeCloudHeightOffsetUnits = 255.0f;

class LightningSyncPublisher {
public:
    void resetForLoad() {
        m_prevBurst = CWeather::LightningBurst;
        m_prevLightningStart = static_cast<uint32_t>(CWeather::LightningStart);
        m_wasHurricane = false;
        m_nextHurricaneStrikeMs = 0;
    }

    void update(bool enabled, bool hurricaneEnabled) {
        if (!g_remixInitialized || !g_remixInterface.SetGameValue) return;

        // Publish __sky.lightningFromGame mode transitions ("1" disables out-of-sync random NUMOS strikes).
        const int desiredMode = enabled ? 1 : 0;
        if (m_publishedFromGame != desiredMode) {
            const auto st = g_remixInterface.SetGameValue("__sky.lightningFromGame", enabled ? "1" : "0");
            if (st != REMIXAPI_ERROR_CODE_SUCCESS) return;
            m_publishedFromGame = desiredMode;
            m_prevBurst = CWeather::LightningBurst;
            m_prevLightningStart = static_cast<uint32_t>(CWeather::LightningStart);
            m_wasHurricane = false;
            OutputDebugStringA(enabled
                ? "[WeatherBridge] Lightning sync enabled (__sky.lightningFromGame=1).\n"
                : "[WeatherBridge] Lightning sync disabled (__sky.lightningFromGame=0).\n");
        }
        if (!enabled) return;
        if (CTimer::m_UserPause || CTimer::m_CodePause) return;

        const short oldWeather = CWeather::OldWeatherType;
        const short newWeather = CWeather::NewWeatherType;
        const bool burst = CWeather::LightningBurst;
        const uint32_t lightningStart = static_cast<uint32_t>(CWeather::LightningStart);
        const uint32_t nowMs = static_cast<uint32_t>(CTimer::m_snTimeInMilliseconds);

        m_rngState ^= (nowMs * 2654435761u) ^ (lightningStart << 7) ^ (GetTickCount() & 0xFFFFu);

        // 1) Vanilla Weather 2 (WEATHER_RAINY / VC_rainstorm): 1:1 mirror of GTA VC's native LightningBurst.
        // CWeather::Update flips LightningBurst 0->1 first and arms WhenToPlayLightningSound (SOUND_LIGHTNING 0xB7)
        // when the burst finishes, so firing on burst start locks NUMOS flashes to vanilla thunder audio.
        const bool burstStarted = burst && (!m_prevBurst || lightningStart != m_prevLightningStart);
        m_prevBurst = burst;
        m_prevLightningStart = lightningStart;

        if (burstStarted && (nowMs - m_lastStrikeMs >= 300u)) {
            m_lastStrikeMs = nowMs;
            emitStrike("vanilla_weather2", newWeather, randRange(1.75f, 2.85f), -1);
        }

        // 2) Weather 5 (WEATHER_HURRICANE / VC_thunderstorm):
        // Vanilla CWeather::Update skips generating LightningBurst in weather 5, while its thunder playback block
        // (WhenToPlayLightningSound -> SOUND_LIGHTNING 0xB7) still runs unconditionally for all weathers.
        const bool isHurricane = hurricaneEnabled && oldWeather == 5 && newWeather == 5 && CGame::currArea == 0;
        if (isHurricane) {
            if (!m_wasHurricane) {
                m_wasHurricane = true;
                m_nextHurricaneStrikeMs = nowMs + static_cast<uint32_t>(randRange(2000.0f, 4200.0f));
            } else if (static_cast<int32_t>(nowMs - m_nextHurricaneStrikeMs) >= 0) {
                m_nextHurricaneStrikeMs = nowMs + static_cast<uint32_t>(randRange(4200.0f, 9200.0f));
                if (nowMs - m_lastStrikeMs >= 1000u) {
                    m_lastStrikeMs = nowMs;
                    const float distKm = randRange(1.55f, 2.75f);
                    const float t = (distKm - 1.55f) / (2.75f - 1.55f); // 0 = close, 1 = far
                    int32_t duration = 20 - static_cast<int32_t>(t * 14.0f + 0.5f);
                    if (duration < 6) duration = 6;
                    if (duration > 20) duration = 20;
                    const int32_t delayMs = (20 - duration) * 150 + 250; // 250..2350 ms after flash

                    emitStrike("hurricane_weather5", newWeather, distKm, delayMs);

                    if (CWeather::WhenToPlayLightningSound == 0) {
                        *reinterpret_cast<int32_t*>(kAddr_LightningDuration) = duration;
                        CWeather::WhenToPlayLightningSound = static_cast<int32_t>(nowMs) + delayMs;
                    }
                }
            }
        } else {
            m_wasHurricane = false;
        }
    }

private:
    float rand01() {
        uint32_t x = m_rngState;
        if (x == 0) x = 0x51A7BEEFu;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        m_rngState = x;
        return static_cast<float>(x >> 8) * (1.0f / 16777216.0f);
    }

    float randRange(float lo, float hi) {
        return lo + (hi - lo) * rand01();
    }

    void emitStrike(const char* sourceTag, short weatherId, float distKm, int32_t thunderDelayMs) {
        CVector camPos = TheCamera.pos;
        if (!std::isfinite(camPos.x) || !std::isfinite(camPos.y) || !std::isfinite(camPos.z)) {
            camPos = CVector(0.0f, 0.0f, 12.0f);
        }
        // In GTA VC's Z-up CMatrix, `up` is the camera forward direction.
        float fwdX = TheCamera.up.x;
        float fwdY = TheCamera.up.y;
        const float fwdLen = std::sqrt(fwdX * fwdX + fwdY * fwdY);
        if (std::isfinite(fwdLen) && fwdLen > 1e-4f) {
            fwdX /= fwdLen;
            fwdY /= fwdLen;
        } else {
            fwdX = 0.0f;
            fwdY = -1.0f;
        }

        const float yawOffsetRad = randRange(-28.0f, 28.0f) * (kPi / 180.0f);
        const float c = std::cos(yawOffsetRad);
        const float s = std::sin(yawOffsetRad);
        const float dirX = fwdX * c - fwdY * s;
        const float dirY = fwdX * s + fwdY * c;

        const float distWorld = distKm * kWorldUnitsPerNumosKm;
        const float strikeX = camPos.x + dirX * distWorld;
        const float strikeY = camPos.y + dirY * distWorld;
        const float strikeZ = camPos.z + kStrikeCloudHeightOffsetUnits;

        ++m_strikeCounter;
        char payload[128] = {};
        std::snprintf(payload, sizeof(payload), "%llu %.2f %.2f %.2f",
                      static_cast<unsigned long long>(m_strikeCounter),
                      strikeX, strikeY, strikeZ);

        const auto st = g_remixInterface.SetGameValue("__sky.lightningStrike", payload);
        if (st != REMIXAPI_ERROR_CODE_SUCCESS) {
            char msg[192] = {};
            sprintf_s(msg, "[WeatherBridge] __sky.lightningStrike rejected (%s w=%d d=%.2fkm delay=%dms status=%u).\n",
                      sourceTag, int(weatherId), distKm, int(thunderDelayMs), unsigned(st));
            OutputDebugStringA(msg);
        }
    }

    int m_publishedFromGame = -1;
    uint64_t m_strikeCounter = 0;
    uint32_t m_lastStrikeMs = 0;
    bool m_prevBurst = false;
    uint32_t m_prevLightningStart = 0;
    bool m_wasHurricane = false;
    uint32_t m_nextHurricaneStrikeMs = 0;
    uint32_t m_rngState = 0x51A7BEEFu;
};

LightningSyncPublisher g_lightningSync;

class RainbowSyncPublisher {
public:
    void setSuppressVanillaBars(bool suppress) {
        if (m_vanillaSuppressed == suppress) return;
        auto* site = reinterpret_cast<uint8_t*>(kAddr_VanillaRainbowJe);
        static constexpr uint8_t kOrigBytes[6]  = { 0x0F, 0x84, 0xCC, 0x01, 0x00, 0x00 }; // je 0x540E1C
        static constexpr uint8_t kPatchBytes[6] = { 0xE9, 0xCD, 0x01, 0x00, 0x00, 0x90 }; // jmp 0x540E1C; nop
        const uint8_t* expected = suppress ? kOrigBytes : kPatchBytes;
        const uint8_t* desired  = suppress ? kPatchBytes : kOrigBytes;
        if (std::memcmp(site, expected, 6) != 0) return;

        DWORD oldProtect = 0;
        if (!VirtualProtect(site, 6, PAGE_EXECUTE_READWRITE, &oldProtect)) return;
        std::memcpy(site, desired, 6);
        DWORD tmp = 0;
        VirtualProtect(site, 6, oldProtect, &tmp);
        FlushInstructionCache(GetCurrentProcess(), site, 6);
        m_vanillaSuppressed = suppress;
    }

    void resetForLoad() {
        m_recentRainMs = 0.0f;
        m_postRainActive = false;
        m_postRainElapsedSec = 0.0f;
        m_hasLastTime = false;
        publishValue(0.0f, true);
    }

    void update(bool enabled, float postRainDurationSec) {
        setSuppressVanillaBars(enabled);
        if (!g_remixInitialized || !g_remixInterface.SetGameValue) return;
        if (!enabled) {
            publishValue(0.0f, false);
            return;
        }
        if (CTimer::m_UserPause || CTimer::m_CodePause) return;

        const uint32_t nowMs = static_cast<uint32_t>(CTimer::m_snTimeInMilliseconds);
        float dtSec = 0.0f;
        if (m_hasLastTime) {
            const uint32_t deltaMs = nowMs - m_lastTimeMs;
            if (deltaMs < 5000u) {
                dtSec = static_cast<float>(deltaMs) * 0.001f;
            }
        }
        m_lastTimeMs = nowMs;
        m_hasLastTime = true;

        const short oldWeather = CWeather::OldWeatherType;
        const short newWeather = CWeather::NewWeatherType;
        const float rain = *reinterpret_cast<const float*>(kAddr_WeatherRain);
        const float vanillaRainbow = *reinterpret_cast<const float*>(kAddr_WeatherRainbow);
        const uint8_t hour = *reinterpret_cast<const uint8_t*>(kAddr_ClockHours);
        const bool outdoors = (CGame::currArea == 0);
        const bool daytime = (hour >= 6 && hour <= 20);

        const bool isRainingNow = (oldWeather == 2 || newWeather == 2 || oldWeather == 5 || newWeather == 5 || rain >= 0.20f);
        if (isRainingNow) {
            m_recentRainMs = 180000.0f; // Remember rain for 3 minutes so clearing weather spawns a post-rain rainbow.
            m_postRainActive = false;
            m_postRainElapsedSec = 0.0f;
        } else if (m_recentRainMs > 0.0f) {
            m_recentRainMs -= dtSec * 1000.0f;
            if (m_recentRainMs < 0.0f) m_recentRainMs = 0.0f;
        }

        const bool clearingSky = (newWeather == 0 || newWeather == 1 || newWeather == 4);
        const float duration = postRainDurationSec > 15.0f ? postRainDurationSec : 15.0f;
        if (!m_postRainActive && !isRainingNow && m_recentRainMs > 0.0f && clearingSky && daytime && outdoors) {
            m_postRainActive = true;
            m_postRainElapsedSec = 0.0f;
        }

        float postRainIntensity = 0.0f;
        if (m_postRainActive) {
            m_postRainElapsedSec += dtSec;
            if (!daytime || !outdoors || m_postRainElapsedSec >= duration) {
                m_postRainActive = false;
                m_recentRainMs = 0.0f;
                postRainIntensity = 0.0f;
            } else {
                const float fadeIn = 10.0f;
                const float fadeOut = 22.0f;
                float a = 1.0f;
                if (m_postRainElapsedSec < fadeIn) {
                    const float t = m_postRainElapsedSec / fadeIn;
                    a = t * t * (3.0f - 2.0f * t);
                } else if (m_postRainElapsedSec > duration - fadeOut) {
                    const float t = (duration - m_postRainElapsedSec) / fadeOut;
                    a = t * t * (3.0f - 2.0f * t);
                }
                postRainIntensity = a;
            }
        }

        float target = 0.0f;
        if (outdoors && daytime) {
            const float clampedVanilla = (vanillaRainbow > 0.0f) ? (vanillaRainbow < 1.0f ? vanillaRainbow : 1.0f) : 0.0f;
            target = (clampedVanilla > postRainIntensity) ? clampedVanilla : postRainIntensity;
        }
        publishValue(target, false);
    }

private:
    void publishValue(float intensity, bool force) {
        if (!g_remixInitialized || !g_remixInterface.SetGameValue) return;
        const bool zeroTransition = (intensity <= 0.001f && m_lastPublished > 0.001f) || (intensity > 0.001f && m_lastPublished <= 0.001f);
        if (!force && m_hasPublished && !zeroTransition && std::fabs(intensity - m_lastPublished) < 0.005f) {
            return;
        }
        char buf[32] = {};
        if (intensity <= 0.001f) {
            std::snprintf(buf, sizeof(buf), "0");
            intensity = 0.0f;
        } else {
            std::snprintf(buf, sizeof(buf), "%.3f", intensity);
        }
        if (g_remixInterface.SetGameValue("__sky.rainbowIntensity", buf) == REMIXAPI_ERROR_CODE_SUCCESS) {
            m_lastPublished = intensity;
            m_hasPublished = true;
        }
    }

    bool m_vanillaSuppressed = false;
    bool m_hasLastTime = false;
    uint32_t m_lastTimeMs = 0;
    float m_recentRainMs = 0.0f;
    bool m_postRainActive = false;
    float m_postRainElapsedSec = 0.0f;
    bool m_hasPublished = false;
    float m_lastPublished = -1.0f;
};

RainbowSyncPublisher g_rainbowSync;

void PublishPostFxTint(bool cameraReady)
{
    if (!g_remixInitialized || !g_remixInterface.SetGameValue) return;
    const bool valid = cameraReady && TheCamera.m_nBlurType == kMotionBlurLightScene;
    static RemixQueuedFrameState s_tintChannel;
    g_postFxTintPublisher.update(valid, TheCamera.m_nBlurRed, TheCamera.m_nBlurGreen, TheCamera.m_nBlurBlue,
        [](const char* key, const char* value) {
            return s_tintChannel.Send(g_remixInterface, key, value, "__vc.queuedGameValues.version") == REMIXAPI_ERROR_CODE_SUCCESS;
        });
}
} // namespace

void WeatherBridge_LoadConfig()
{
    char path[MAX_PATH] = {};
    gameroot::copyDirA(path, sizeof(path));
    strcat_s(path, "VCRTXRemix\\RTXLights.ini");
    g_wbEnabled = coreini::readIntA("WeatherBridge", "Enabled", 0, path) != 0;
    g_wbLightningSync = coreini::readIntA("WeatherBridge", "LightningSync", 1, path) != 0;
    g_wbHurricaneLightning = coreini::readIntA("WeatherBridge", "HurricaneLightning", 1, path) != 0;
    g_wbRainbowSync = coreini::readIntA("WeatherBridge", "RainbowSync", 1, path) != 0;
    {
        char buf[32] = {};
        coreini::readStringA("WeatherBridge", "PostRainRainbowSeconds", "90", buf, sizeof(buf), path);
        const float parsed = static_cast<float>(std::atof(buf));
        g_wbPostRainRainbowSec = (parsed >= 15.0f && parsed <= 600.0f) ? parsed : 90.0f;
    }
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
    g_lightningSync.resetForLoad();
    g_rainbowSync.resetForLoad();
    PublishPostFxTint(false);
}

void WeatherBridge_Update()
{
    // The tint, lightning and rainbow feeds are independent of the optional NUMOS weather preset bridge.
    PublishPostFxTint(true);
    g_lightningSync.update(g_wbLightningSync, g_wbHurricaneLightning);
    g_rainbowSync.update(g_wbRainbowSync, g_wbPostRainRainbowSec);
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
