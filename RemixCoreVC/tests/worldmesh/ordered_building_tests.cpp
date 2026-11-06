#include "ordered_building.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <utility>

static unsigned checks;
static void require(bool ok) {
  ++checks;
  if(!ok){std::fprintf(stderr,"FAIL ordered building check %u\n",checks);std::exit(1);}
}

static void jump(uint8_t* from,const void* to) {
  const auto offset=static_cast<int32_t>(reinterpret_cast<uintptr_t>(to)-reinterpret_cast<uintptr_t>(from)-5);
  from[0]=0xe9;std::memcpy(from+1,&offset,4);
}
template<size_t N>
static void put(uint8_t* dest,const uint8_t (&source)[N]) {std::memcpy(dest,source,N);}

int main() {
  using namespace vcordered;
  std::array<uint8_t,256> road{};
  std::array<uint8_t,64> entity{};
  std::array<uint8_t,12> roadOriginal{},entityOriginal{};
  std::array<uint8_t,sizeof(SetupLighting)> setup;
  std::array<uint8_t,sizeof(RemoveLighting)> remove;
  put(road.data(),NonRoadEntry);put(road.data()+0x25,SetupCall);put(road.data()+0x48,VehicleCheck);
  put(road.data()+0x9a,RenderCall);put(road.data()+0xcc,RemoveCall);put(entity.data(),EntityRender);
  put(setup.data(),SetupLighting);put(remove.data(),RemoveLighting);
  std::memcpy(roadOriginal.data(),road.data(),7);jump(roadOriginal.data()+7,road.data()+7);
  std::memcpy(entityOriginal.data(),entity.data(),7);jump(entityOriginal.data()+7,entity.data()+7);
  const auto hook=road.data()+230;
  jump(road.data(),hook);jump(entity.data(),entity.data()+60);
  StockPath path{road.data(),roadOriginal.data(),reinterpret_cast<uintptr_t>(hook),entity.data(),entityOriginal.data(),setup.data(),remove.data()};
  require(stockPath(path));
  // Every reachable NonRoad instruction, both native trampolines, the dispatch
  // and its no-op lighting routines must still match. A changed vehicle-only
  // branch is not used to decide ownership of a stock building.
  for(auto span : {std::pair<uint8_t*,size_t>{road.data(),sizeof(NonRoadEntry)},
      {road.data()+0x25,sizeof(SetupCall)},{road.data()+0x48,sizeof(VehicleCheck)},
      {road.data()+0x9a,sizeof(RenderCall)},{road.data()+0xcc,sizeof(RemoveCall)},
      {roadOriginal.data(),12},{entityOriginal.data(),12},{entity.data()+5,sizeof(EntityRender)-5},
      {setup.data(),setup.size()},{remove.data(),remove.size()}}) {
    for(size_t i=0;i<span.second;++i){span.first[i]^=1;require(!stockPath(path));span.first[i]^=1;}
  }
  road[0x65]^=1;require(stockPath(path));
  path.entityOriginal=nullptr;require(!stockPath(path));

  struct Group{uintptr_t mesh;};
  struct Entry {bool retiring=false,capturing=false,direct=false;uint64_t captureGeneration=1;
    int model=41;bool needsOrder=true;std::vector<int> stamps{1};std::vector<Group> groups{{3},{5},{7}};
    size_t plannedGroups=3;} e;
  require(ownsOrderedGroups(&e,41));require(!ownsOrderedGroups(&e,42));
  auto reject=[&](auto change){auto invalid=e;change(invalid);require(!ownsOrderedGroups(&invalid,41));};
  reject([](auto& v){v.retiring=true;});reject([](auto& v){v.capturing=true;});
  reject([](auto& v){v.direct=true;});reject([](auto& v){v.captureGeneration=0;});
  reject([](auto& v){v.needsOrder=false;});reject([](auto& v){v.stamps.clear();});
  reject([](auto& v){v.groups[1].mesh=0;});reject([](auto& v){v.plannedGroups=2;});
  reject([](auto& v){v.groups.clear();});reject([](auto& v){v.groups.resize(65,{4});v.plannedGroups=65;});
  const auto atImageBase=silentWrapper(0x10000000),relocated=silentWrapper(0x6db10000);
  require(atImageBase.size()==169 && relocated[0x6e]==0xff && relocated[0x6f]==0x15);
  for(size_t offset : {6u,0x15u,0x2cu,0x5au,0x70u,0x7cu}){
    uint32_t a,b;std::memcpy(&a,atImageBase.data()+offset,4);std::memcpy(&b,relocated.data()+offset,4);
    require(b-a==0x5db10000);
  }
  uint8_t thunk[]={0x53,0x8b,0xd9,0x83,0x7b,0x4c,0x00,0xff,0x25,0x4c,0x66,0xb4,0x6d};
  require(silentStockThunk(thunk,0x6db4664c,0x4887d7));
  require(!silentStockThunk(thunk,0x6db46650,0x4887d7));require(!silentStockThunk(thunk,0x6db4664c,0x4887d0));
  for(auto& byte:thunk){byte^=1;require(!silentStockThunk(thunk,0x6db4664c,0x4887d7));byte^=1;}

  int slot=1,cull=3;std::vector<int> sequence;
  auto exchange=[&](int expected,int desired){const int old=slot;if(old==expected)slot=desired;return old;};
  // The foreign wrapper still sees its input state, changes cull and later
  // restores it. The synthetic original-body slot runs while that state is live.
  require(scopedSlot(1,2,exchange,[&]{
    sequence.push_back(cull);cull=1;require(slot==2);
    sequence.push_back(cull);cull=3;sequence.push_back(cull);
  }));
  require(slot==1 && sequence==std::vector<int>({3,1,3}));
  slot=3;require(!scopedSlot(1,2,exchange,[]{std::abort();}));require(slot==3);
  slot=1;require(scopedSlot(1,2,exchange,[&]{slot=3;}));require(slot==3);
  slot=1;
  try{scopedSlot(1,2,exchange,[]{throw 7;});}catch(int){}
  require(slot==1);
  int first=0,second=0;int* nativeOnly=nullptr;uint64_t failures=0;unsigned nativeCalls=0;
  // Complete ownership suppresses native. An ordinary admission rejection
  // preserves the native proxy; an API error forces exactly one native draw.
  dispatchNonRoad(&first,nativeOnly,failures,[](bool& sent){sent=true;return true;},[&]{++nativeCalls;});
  require(nativeCalls==0 && !nativeOnly && !failures);
  dispatchNonRoad(&first,nativeOnly,failures,[](bool&){return false;},
      [&]{require(!nativeOnly);++nativeCalls;});
  require(nativeCalls==1 && !failures);
  auto failed=[](bool& sent){sent=true;return false;};
  dispatchNonRoad(&first,nativeOnly,failures,failed,[&]{
      require(nativeOnly==&first);++nativeCalls;
      dispatchNonRoad(&second,nativeOnly,failures,failed,[&]{require(nativeOnly==&second);++nativeCalls;});
      require(nativeOnly==&first);
  });
  require(nativeCalls==3 && !nativeOnly && failures==2);
  std::printf("PASS %u stock render path and complete ordered building proof checks\n", checks);
}
