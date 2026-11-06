#include "../include/sky/sun_clock_snap.h"

#include <cassert>

int main() {
  sunclock::SnapTracker tracker;
  assert(!tracker.update(600.0f));
  assert(!tracker.update(600.01f));
  assert(!tracker.update(600.02f));

  assert(tracker.update(720.0f));
  assert(!tracker.update(720.01f));

  assert(tracker.update(540.0f));
  assert(!tracker.update(540.01f));

  // Midnight wrap is continuous, not a backwards time jump.
  tracker.reset();
  assert(!tracker.update(1439.99f));
  assert(!tracker.update(0.01f));

  tracker.reset();
  assert(!tracker.update(300.0f));
  return 0;
}
