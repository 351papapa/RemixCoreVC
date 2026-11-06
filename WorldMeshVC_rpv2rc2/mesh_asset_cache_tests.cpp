#include "mesh_asset_key.h"
#include <cstdio>
#include <cstdlib>
#include <set>
#include <new>
static bool failNew=false;
void* operator new(size_t n){if(failNew)throw std::bad_alloc();if(auto p=std::malloc(n?n:1))return p;throw std::bad_alloc();}
void operator delete(void* p)noexcept{std::free(p);}
void operator delete(void* p,size_t)noexcept{std::free(p);}
unsigned checks=0;
#define CHECK(v) do{++checks;if(!(v)){std::printf("FAIL %d: %s\n",__LINE__,#v);std::exit(1);}}while(0)
int main(){
  vcasset::Cache<int> cache;std::set<int> live;int serial=0;
  auto acquire=[&](){live.insert(++serial);return std::vector<int>{serial};};
  auto destroy=[&](int handle){CHECK(live.erase(handle)==1);};
  size_t payload=0;
  auto a=acquire();CHECK(cache.put({1,2},a,10,1,20,destroy));CHECK(a.empty());CHECK(cache.bytes()==10);
  auto duplicate=acquire();CHECK(!cache.put({1,2},duplicate,10,2,20,destroy));CHECK(duplicate.size()==1);destroy(duplicate[0]);duplicate.clear();
  auto b=acquire();CHECK(cache.put({2,3},b,10,2,20,destroy));
  auto c=acquire();CHECK(cache.put({3,4},c,10,3,20,destroy));CHECK(cache.size()==2);CHECK(!cache.take({1,2},a,payload));
  CHECK(cache.take({2,3},b,payload));CHECK(payload==10&&b.size()==1&&cache.bytes()==10);destroy(b[0]);b.clear();
  auto d=acquire();failNew=true;bool inserted=cache.put({4,5},d,5,4,20,destroy);failNew=false;
  CHECK(!inserted&&d.size()==1&&cache.bytes()==10);destroy(d[0]);d.clear();
  auto oversized=acquire();CHECK(!cache.put({4,5},oversized,21,4,20,destroy));destroy(oversized[0]);oversized.clear();
  cache.clear(destroy);CHECK(live.empty()&&cache.bytes()==0&&cache.size()==0);
  for(int i=0;i<400;++i){
    auto handles=acquire();CHECK(cache.put({uint64_t(i),8},handles,1,uint64_t(i),17,destroy));CHECK(handles.empty());CHECK(cache.bytes()<=17);
    if(i%3==0){CHECK(cache.take({uint64_t(i),8},handles,payload));CHECK(payload==1);destroy(handles[0]);}
  }
  cache.trim(0,destroy);CHECK(live.empty()&&cache.size()==0);
  struct Material{uint32_t addressing=1;bool textured=true;};
  std::vector<vclegacy::DrawCapture> draws(1);auto& q=draws[0];q.vertices.resize(3);q.indices={0,1,2};q.legacyDrawHash=10;q.legacyGeometryHash=20;q.textureHash=30;q.sourceFvf=0x152;
  std::vector<Material> materials(1);
  const auto key=vcasset::Fingerprint(44,100,true,true,draws,materials);
  CHECK(key==vcasset::Fingerprint(44,100,true,true,draws,materials));
  CHECK(key!=vcasset::Fingerprint(45,100,true,true,draws,materials));CHECK(key!=vcasset::Fingerprint(44,101,true,true,draws,materials));
  CHECK(key!=vcasset::Fingerprint(44,100,false,true,draws,materials));CHECK(key!=vcasset::Fingerprint(44,100,true,false,draws,materials));
  auto original=draws;
  q.vertices[0].position[0]=1;CHECK(key!=vcasset::Fingerprint(44,100,true,true,draws,materials));draws=original;
  draws[0].vertices[0].normal[0]=1;CHECK(key!=vcasset::Fingerprint(44,100,true,true,draws,materials));draws=original;
  draws[0].vertices[0].uv[0]=1;CHECK(key!=vcasset::Fingerprint(44,100,true,true,draws,materials));draws=original;
  draws[0].vertices[0].color=1;CHECK(key!=vcasset::Fingerprint(44,100,true,true,draws,materials));draws=original;
  draws[0].indices[0]=1;CHECK(key!=vcasset::Fingerprint(44,100,true,true,draws,materials));draws=original;
  draws[0].blend.tFactor=1;CHECK(key!=vcasset::Fingerprint(44,100,true,true,draws,materials));draws=original;
  draws[0].textureHash=31;CHECK(key!=vcasset::Fingerprint(44,100,true,true,draws,materials));draws=original;
  draws[0].legacyGeometryHash=21;CHECK(key!=vcasset::Fingerprint(44,100,true,true,draws,materials));draws=original;
  draws[0].cullMode=1;CHECK(key!=vcasset::Fingerprint(44,100,true,true,draws,materials));draws=original;
  materials[0].addressing=2;CHECK(key!=vcasset::Fingerprint(44,100,true,true,draws,materials));materials[0].addressing=1;
  materials[0].textured=false;CHECK(key!=vcasset::Fingerprint(44,100,true,true,draws,materials));materials[0].textured=true;
  // Pointer/token identity is intentionally excluded: streaming reallocates those.
  draws[0].session=999;draws[0].token=123;CHECK(key==vcasset::Fingerprint(44,100,true,true,draws,materials));
  std::printf("Mesh asset cache: %u ownership, eviction, allocation failure and content identity checks passed\n",checks);
}
