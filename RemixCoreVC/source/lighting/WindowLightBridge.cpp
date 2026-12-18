#include "WindowLightBridge.h"
#include "config.h"
#include "CClock.h"
#include "CStats.h"
#include "CWeather.h"
#include "remix_queued_frame_state.h"

#include <windows.h>
#include <climits>
#include <cstdio>

// ============================================================
// VC game clock -> Remix window lighting.
//
// The runtime's rtx.windowLight module (window_light_args.h) needs three values
// it cannot read itself:
//   __window.hour        in-game hour, 0..24 as a float (19:30 -> "19.5000")
//   __window.day         in-game day counter (CStats::DaysPassed, +1 at midnight)
//   __window.badweather  "1" while raining / storming / foggy, otherwise "0"
//
// Everything else - the night window, the lit-ratio fade, the daily reseed and
// the street lamp gate - is computed by the renderer from these values, so this
// file stays a thin sensor and the runtime module stays game-agnostic.
//
// Values are only pushed when they change, so the per-frame cost is a few
// comparisons and the bridge writes at most once per in-game minute.
// ============================================================

namespace {

const char* const kHourKey = "__window.hour";
const char* const kDayKey = "__window.day";
const char* const kBadWeatherKey = "__window.badweather";

bool  g_wlbWarnedNoInterface = false;
int   g_wlbLastMinuteOfDay = -1;
int   g_wlbLastDay = INT_MIN;
int   g_wlbLastBadWeather = -1;

// VC weather ids (reVC Weather.h):
//   0 SUNNY, 1 CLOUDY, 2 RAINY, 3 FOGGY, 4 EXTRA_SUNNY, 5 HURRICANE (storm)
bool IsBadWeather(short weatherType)
{
    return weatherType == 2 || weatherType == 3 || weatherType == 5;
}

bool PushGameValue(const char* key, const char* value)
{
    if (!g_remixInitialized || !g_remixInterface.SetGameValue)
        return false;
    static RemixQueuedFrameState s_channel;
    return s_channel.Send(g_remixInterface, key, value, "__vc.queuedGameValues.version") == REMIXAPI_ERROR_CODE_SUCCESS;
}

} // namespace

void WindowLightBridge_ResetForLoad()
{
    g_wlbLastMinuteOfDay = -1;
    g_wlbLastDay = INT_MIN;
    g_wlbLastBadWeather = -1;
}

void WindowLightBridge_Update()
{
    if (!g_remixInitialized || !g_remixInterface.SetGameValue) {
        if (!g_wlbWarnedNoInterface) {
            g_wlbWarnedNoInterface = true;
            OutputDebugStringA("[WindowLightBridge] remix interface has no SetGameValue - window lighting keeps its fallback behaviour.\n");
        }
        return;
    }

    const int hour = static_cast<int>(CClock::ms_nGameClockHours);
    const int minute = static_cast<int>(CClock::ms_nGameClockMinutes);
    const int minuteOfDay = hour * 60 + minute;
    if (minuteOfDay != g_wlbLastMinuteOfDay) {
        char value[32];
        _snprintf_s(value, sizeof(value), _TRUNCATE, "%.4f", hour + minute / 60.0f);
        if (PushGameValue(kHourKey, value)) {
            g_wlbLastMinuteOfDay = minuteOfDay;
        }
    }

    const int day = static_cast<int>(CStats::DaysPassed);
    if (day != g_wlbLastDay) {
        char value[24];
        _snprintf_s(value, sizeof(value), _TRUNCATE, "%d", day);
        if (PushGameValue(kDayKey, value)) {
            g_wlbLastDay = day;
        }
    }

    const bool badWeather = IsBadWeather(CWeather::NewWeatherType);
    if (static_cast<int>(badWeather) != g_wlbLastBadWeather) {
        if (PushGameValue(kBadWeatherKey, badWeather ? "1" : "0")) {
            g_wlbLastBadWeather = static_cast<int>(badWeather);
        }
    }
}
