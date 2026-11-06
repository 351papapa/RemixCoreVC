#pragma once
#include <stdint.h>
// x86, game-thread ABI. DffDrawInfo is declared by the original DrawObserver.h.
// Phase 0 asks whether this draw requires tracing; return nonzero to request.
// Phase 1 delivers the chosen identity ONLY to requesters. An existing owner
// keeps its session/token; otherwise the converter supplies a broker identity.
// Phase 2 is a cheap interest query (draw=nullptr) before COM state queries.
// Return 0 outside an active atomic capture to avoid per-draw COM overhead.
struct DffTraceEvent {
  uint32_t size, phase;
  const DffDrawInfo* draw;
  uint32_t session, token;
  uint32_t pixelShader, texcoordIndex, textureTransformFlags;
};
typedef uint32_t (__cdecl *DffPassiveDrawObserver)(void*, const DffTraceEvent*);
typedef uint32_t (__stdcall *DffSubscribeDrawObserver)(DffPassiveDrawObserver, void*);
typedef void (__stdcall *DffUnsubscribeDrawObserver)(uint32_t);
