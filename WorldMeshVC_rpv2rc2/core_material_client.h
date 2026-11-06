#pragma once
#include <cstdint>

namespace vccorematerial {
// Resolve once alongside RemixCoreVC_ClassifyEntityV1. Color is four RW RGBA
// bytes. This contract deliberately has no SDK-dependent structures/pointers.
using Evaluate = int(__cdecl*)(unsigned,const void*,unsigned,unsigned*);
struct Snapshot {
  unsigned size=28,version=1,rgba=0,colored=0,scorched=0,wetClass=0,wetSurfaceFlags=0;
};
static_assert(sizeof(Snapshot)==28);
using Begin=int(__cdecl*)(unsigned,Snapshot*);
using Restore=int(__cdecl*)(unsigned,const Snapshot*);
using Pending=int(__cdecl*)(unsigned,unsigned*);
using Complete=int(__cdecl*)(unsigned);
enum : unsigned { Scorched = 1, Vehicle = 2 };
}
