// Compile the capture engine into RemixCoreVC. It has no standalone ASI entry
// point and is controlled exclusively through the panel command queue.
#define DFF_CAPTURE_EMBEDDED 1
#include "Main.cpp"
