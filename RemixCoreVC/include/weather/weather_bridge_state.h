#pragma once

#include <array>
#include <cstdio>
#include <string>

namespace weatherbridge {
inline bool validWeather(int weather) { return weather >= 0 && weather < 6; }

struct Mapping {
    std::array<int, 6> current {{0, 1, 2, 3, 4, 5}};
    std::array<int, 6> fallback {{0, 1, 2, 3, 0, 2}};
    std::string format(int weather) const {
        char value[64];
        std::snprintf(value, sizeof(value), "%d, %d", current[weather], fallback[weather]);
        return value;
    }
};

class Publisher {
    int m_current = -1;
    int m_outgoing = -1;
    bool m_modeSent = false;
    bool m_failed = false;
    // A new game / save load is not a weather change inside the game world. The
    // runtime otherwise blends from the previous session's sky state into the
    // loaded preset over weather.transitionSeconds (15 s in the VC presets),
    // which shows up as a wrong/black NUMOS sky that only recovers later.
    // The first report after a reset therefore publishes a game-owned blend of
    // 1.0 (instant), and the very next report restores -1 so ordinary in-game
    // weather changes keep the user's configured transition.
    bool m_snapPending = true;
    bool m_snapActive = false;
public:
    void reset() { *this = Publisher{}; }
    bool failed() const { return m_failed; }

    // The runtime owns the preset transition. Only transient weather identifiers are published.
    template<typename Send>
    bool update(int current, int outgoing, const Mapping& mapping, Send&& send) {
        if (m_failed || !validWeather(current)) return false;
        if (!validWeather(outgoing)) outgoing = current;
        if (m_modeSent && m_current == current && m_outgoing == outgoing && !m_snapActive) return true;
        auto publish = [&](const char* key, const char* value) {
            if (!send(key, value)) { m_failed = true; return false; }
            return true;
        };
        if (!m_modeSent) {
            // gameWeatherBlend >= 0 makes the runtime follow the game's own
            // blend factor and return the incoming preset without a timed
            // transition; 1.0 selects the incoming weather outright.
            if (m_snapPending) {
                if (!publish("rtx.weather.gameWeatherBlend", "1")) return false;
                m_snapActive = true;
                m_snapPending = false;
            } else {
                if (!publish("rtx.weather.gameWeatherBlend", "-1")) return false;
            }
            m_modeSent = true;
        } else if (m_snapActive) {
            if (!publish("rtx.weather.gameWeatherBlend", "-1")) return false;
            m_snapActive = false;
        }
        if (m_outgoing != outgoing) {
            if (!publish("rtx.weather.gameWeatherOutgoing", mapping.format(outgoing).c_str())) return false;
            m_outgoing = outgoing;
        }
        if (m_current != current) {
            if (!publish("rtx.weather.gameWeather", mapping.format(current).c_str())) return false;
            m_current = current;
        }
        return true;
    }
};
}
