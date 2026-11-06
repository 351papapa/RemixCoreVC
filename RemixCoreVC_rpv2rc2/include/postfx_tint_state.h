#pragma once

#include <array>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string>

namespace postfxtint {

class Publisher {
    std::array<int, 3> m_rgb {};
    bool m_valid = false;
    bool m_sent = false;
public:
    void reset() { *this = Publisher{}; }

    // Publish validity and RGB in one bridge transaction, only when the effective value changes.
    template<typename Send>
    bool update(bool valid, int red, int green, int blue, Send&& send) {
        std::array<int, 3> rgb {{red, green, blue}};
        for (int channel : rgb) {
            valid = valid && channel >= 0 && channel <= 255;
        }
        if (!valid) rgb = {};
        if (m_sent && m_valid == valid && m_rgb == rgb) return true;

        std::ostringstream stream;
        stream.imbue(std::locale::classic());
        stream << (valid ? 1 : 0) << std::setprecision(9);
        for (int channel : rgb) {
            stream << ' ' << (channel / 255.0f);
        }
        const std::string payload = stream.str();
        if (!send("__postfx.tint_v1", payload.c_str())) return false;
        m_rgb = rgb;
        m_valid = valid;
        m_sent = true;
        return true;
    }
};

} // namespace postfxtint
