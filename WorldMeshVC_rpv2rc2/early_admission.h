#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace vcearly {
enum class Origin { NonRoad, Entity, Count };
inline const char* Name(Origin origin) { return origin==Origin::NonRoad?"nonroad":"entity"; }
enum class Gate {
  Disabled, Classifier, Scene, Mode, Api, Nested, Entity, Type, Atomic,
  Callback, Pipeline, Pass, Draw, Exception, Count
};
inline const char* Name(Gate gate) {
  static constexpr const char* names[]={"disabled","classifier","scene","mode","api","nested",
    "entity","type","atomic","callback","pipeline","pass","draw","exception"};
  return names[size_t(gate)];
}
// D3D render-state identifiers, shared with the CPU-only admission test.
// Preserve the old directPassSupported predicates; never substitute defaults.
inline constexpr std::array<uint32_t,8> StateIds{{14,7,23,15,25,24,168,52}};
enum class PassGate { None, Read, ZWrite, ZTest, ZFunction, ColorWrite, Stencil, Alpha, Count };
inline const char* Name(PassGate gate) {
  static constexpr const char* names[]={"none","read","zwrite","ztest","zfunc","colorwrite","stencil","alpha"};
  return names[size_t(gate)];
}
struct PassState {
  std::array<uint32_t,8> raw{},effective{};
  uint32_t fallbackMask=0,failedMask=0;
};
template<class ReadRaw,class ResolveUnset>
PassState ReadPass(ReadRaw readRaw,ResolveUnset resolveUnset) {
  PassState state;
  for(size_t i=0;i<StateIds.size();++i) {
    readRaw(StateIds[i],state.raw[i]);state.effective[i]=state.raw[i];
    if(state.raw[i]!=UINT32_MAX)continue;
    state.fallbackMask|=1u<<i;
    if(!resolveUnset(StateIds[i],state.effective[i]))state.failedMask|=1u<<i;
  }
  return state;
}
template<class Alpha255Passes>
PassGate Evaluate(const PassState& state,Alpha255Passes alpha255Passes) {
  if(state.failedMask)return PassGate::Read;
  const auto& s=state.effective;
  if(s[0]!=1)return PassGate::ZWrite;
  if(s[1]!=1)return PassGate::ZTest;
  if(s[2]!=4)return PassGate::ZFunction; // D3DCMP_LESSEQUAL
  if(s[6]!=15)return PassGate::ColorWrite;
  if(s[7]!=0)return PassGate::Stencil;
  if(s[3] && !alpha255Passes(s[4],s[5]))return PassGate::Alpha;
  return PassGate::None;
}
struct Counts {
  uint64_t visits=0,attempts=0,handled=0,fallbackReads=0;
  uint64_t budgetBeforePass=0,budgetAfterPass=0;
  std::array<uint64_t,size_t(Gate::Count)> gates{};
  std::array<uint64_t,size_t(PassGate::Count)> pass{};
};
struct TimingSample {
  bool valid=false,hasAtomic=false;
  uintptr_t entity=0;
  uint64_t frame=0;
  int model=-1;
  PassGate gate=PassGate::None;
  PassState early,atomic;
};
}
