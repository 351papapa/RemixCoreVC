// Compile the existing capture engine into RemixCoreVC; no independent ASI or
// exported-function discovery is involved. The embedded variant starts only
// through an explicit panel request and does not register legacy hotkeys.
#define REMIX_CORE_HOST 1
#define DFF_CAPTURE_EMBEDDED 1
#include "Main.cpp"
#undef REMIX_CORE_HOST
