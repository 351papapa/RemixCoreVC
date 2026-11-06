#pragma once
#include <stdint.h>
// Versioned, x86-only ABI shared by the ASI and the standalone converter.
struct DffDrawInfo {
  uint32_t size, kind, primitiveType;
  int32_t baseVertex;
  uint32_t minVertex, numVertices, start, primitiveCount, stride, vertexShader;
  uint32_t vertexBuffer, indexBuffer, texture;
  uint32_t alphaBlend, srcBlend, dstBlend, alphaTest, zWrite, cullMode;
};
typedef uint32_t (__cdecl *DffDrawObserver)(const DffDrawInfo*);
typedef void (__stdcall *DffSetDrawObserver)(DffDrawObserver, uint32_t);
