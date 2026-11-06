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
public:
    void reset() { *this = Publisher{}; }
    bool failed() const { return m_failed; }

    // The runtime owns the preset transition. Only transient weather identifiers are published.
    template<typename Send>
    bool update(int current, int outgoing, const Mapping& mapping, Send&& send) {
        if (m_failed || !validWeather(current)) return false;
        if (!validWeather(outgoing)) outgoing = current;
        if (m_current == current && m_outgoing == outgoing && m_modeSent) return true;
        auto publish = [&](const char* key, const std::string& value) {
            if (!send(key, value.c_str())) { m_failed = true; return false; }
            return true;
        };
        if (!m_modeSent) {
            if (!publish("rtx.weather.gameWeatherBlend", "-1")) return false;
            m_modeSent = true;
        }
        if (m_outgoing != outgoing) {
            if (!publish("rtx.weather.gameWeatherOutgoing", mapping.format(outgoing))) return false;
            m_outgoing = outgoing;
        }
        if (m_current != current) {
            if (!publish("rtx.weather.gameWeather", mapping.format(current))) return false;
            m_current = current;
        }
        return true;
    }
};
}
