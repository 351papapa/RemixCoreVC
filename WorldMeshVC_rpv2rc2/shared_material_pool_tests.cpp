#include "shared_material_pool.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <set>
#include <stdexcept>
#include <tuple>
#include <vector>
int main() {
  using Key=std::tuple<uint64_t,unsigned,unsigned>;
  using Pool=vcmesh::SharedMaterialPool<Key,uint64_t>;
  Pool pool;
  uint64_t serial=0;unsigned creates=0,destroys=0,checks=0;
  std::set<uint64_t> live;
  auto check=[&](bool value){++checks;if(!value)throw std::runtime_error("ownership check failed");};
  auto create=[&](uint64_t& out){out=++serial;++creates;check(live.insert(out).second);return true;};
  auto destroy=[&](uint64_t handle){++destroys;check(live.erase(handle)==1);};
  bool reused=false;
  const Key common{0x1234,1,1};
  auto first=pool.acquire(common,create,destroy,reused);check(first&&!reused&&creates==1);
  std::vector<Pool::Lease> groups;
  for(unsigned i=0;i<256;++i){groups.push_back(pool.acquire(common,create,destroy,reused));check(reused&&groups.back()->handle==first->handle);}
  first.reset();check(destroys==0);
  groups.erase(groups.begin(),groups.begin()+128);check(destroys==0);
  auto differentWrap=pool.acquire(Key{0x1234,0,1},create,destroy,reused);check(!reused&&creates==2);
  auto differentTexture=pool.acquire(Key{0x9876,1,1},create,destroy,reused);check(!reused&&creates==3);
  groups.clear();check(destroys==1&&live.size()==2);
  pool.prune();check(pool.size()==2);
  auto recreated=pool.acquire(common,create,destroy,reused);check(!reused&&creates==4&&recreated->handle==4);
  auto failed=pool.acquire(Key{99,1,1},[&](uint64_t& out){create(out);return false;},destroy,reused);
  check(!failed&&destroys==2&&pool.size()==3);
  auto empty=pool.acquire(Key{100,1,1},[](uint64_t&){return true;},destroy,reused);check(!empty&&destroys==2);
  bool threw=false;
  try{pool.acquire(Key{101,1,1},[&](uint64_t& out)->bool{create(out);throw std::runtime_error("create failure");},destroy,reused);}
  catch(const std::runtime_error&){threw=true;}
  check(threw&&destroys==3&&pool.size()==3);
  // A later group's rollback must not destroy a material still used by an earlier mesh.
  {
    std::vector<Pool::Lease> rollback;
    rollback.push_back(pool.acquire(common,create,destroy,reused));check(reused);
    rollback.push_back(pool.acquire(Key{102,1,1},create,destroy,reused));check(!reused);
  }
  check(live.count(recreated->handle)==1&&destroys==4);
  differentWrap.reset();differentTexture.reset();recreated.reset();pool.prune();
  check(live.empty()&&creates==destroys&&pool.size()==0);
  // Disabled sharing retains the original one-resource-per-acquisition behavior.
  auto unshared1=Pool::create(create,destroy),unshared2=Pool::create(create,destroy);
  check(unshared1->handle!=unshared2->handle);unshared1.reset();unshared2.reset();
  for(unsigned round=0;round<200;++round) {
    std::vector<Pool::Lease> batch;
    for(unsigned i=0;i<31;++i)batch.push_back(pool.acquire(Key{i%7,1,1},create,destroy,reused));
    check(live.size()==7);batch.clear();pool.prune();check(live.empty()&&pool.size()==0);
  }
  check(creates==destroys);
  std::printf("Shared material ownership: %u checks passed; %u creates balanced by %u destroys\n",checks,creates,destroys);
}

