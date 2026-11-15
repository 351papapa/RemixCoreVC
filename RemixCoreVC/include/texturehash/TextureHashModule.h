#pragma once
#include <cstdint>
namespace texturehash {
enum class RequestState { Idle, Queued, Loading, Recording, Complete, Partial,
  InvalidName, NotFound, NotStreamable, UnsupportedLayout, TimedOut, IoError };
struct Snapshot {
  bool hooksReady = false, apiReady = false, realtime = false, busy = false, ioError = false;
  RequestState requestState = RequestState::Idle;
  std::uint64_t requestId = 0, realtimeWritten = 0, realtimeKnown = 0, realtimeDropped = 0;
  unsigned found = 0, written = 0, known = 0, unavailable = 0, pending = 0;
  char txd[21]{};
};
// Called once by the host lifecycle constructor. No thread or second DllMain.
void registerEvents();
// Session-only capture, initially off. Disabling removes pending automatic work.
void setRealtime(bool enabled);
bool realtime();
// One explicit request at a time; independent of the automatic capture switch.
// A currently unloaded TXD is requested alone via the game's streaming system.
bool requestTxd(const char* name);
Snapshot snapshot();
}
