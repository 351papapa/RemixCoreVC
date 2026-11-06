#pragma once
#include <cstdint>
#include <string>

// UI calls only exchange value objects. All model-table, streaming and RW work
// is performed by the module's game callbacks, never by the panel caller.
namespace vc_dff_capture {
enum class Mode { Single, Range };
struct Request {
  Mode mode = Mode::Single;
  int modelId = -1;
  std::string modelName;
  int firstId = 0, lastId = 0;
};
struct Snapshot {
  bool installed = false, ready = false, running = false, queued = false;
  bool paused = false;
  bool observerAvailable = false;
  int modelCount = 0, currentId = -1, meshIndex = 0, meshCount = 0;
  unsigned modelsInSession = 0, drawCalls = 0, observedHashes = 0, stableSkinHashes = 0;
  std::string currentName, status, outputDirectory;
  std::uint64_t lookupSerial = 0;
  bool lookupValid = false;
  int lookupId = -1;
  std::string lookupName, lookupError;
};
// Call from initRwEvent. Idempotent; registers callbacks but never starts capture.
void install();
Snapshot snapshot();
std::uint64_t lookupById(int id);
std::uint64_t lookupByName(const std::string& name);
bool requestStart(const Request& request);
void requestStop();
bool requestPaused(bool paused);
bool requestNextMesh();
} // namespace vc_dff_capture
