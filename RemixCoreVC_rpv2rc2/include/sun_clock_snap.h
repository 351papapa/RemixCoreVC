#pragma once

#include <cmath>

namespace sunclock {

// Distinguishes the normal game-clock progression from a scripted time jump.
// The threshold is in game minutes and stays above any sane per-frame advance.
class SnapTracker {
  float m_lastMinutes = -1.0f;

public:
  bool update(float minutesOfDay, float jumpThresholdMinutes = 2.0f) {
    bool jumped = false;
    if (m_lastMinutes >= 0.0f) {
      float delta = minutesOfDay - m_lastMinutes;
      if (delta > 720.0f) delta -= 1440.0f;
      if (delta < -720.0f) delta += 1440.0f;
      jumped = std::fabs(delta) > jumpThresholdMinutes;
    }
    m_lastMinutes = minutesOfDay;
    return jumped;
  }

  void reset() { m_lastMinutes = -1.0f; }
};

}  // namespace sunclock
