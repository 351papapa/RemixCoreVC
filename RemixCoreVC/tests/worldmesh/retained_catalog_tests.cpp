#include "retained_catalog.h"
#include <cstdio>
#include <cstdlib>
static int checks=0;
static void expect(bool b){++checks;if(!b){std::printf("Failed check %d\n",checks);std::exit(1);}}
int main(){
  vcmesh::RetainedCatalog c;
  remixapi_RetainedInstance a{};a.mesh=5;a.transform.matrix[0][0]=1;
  c.begin();c.observe(100,a);c.observe(200,a);
  auto d=c.prepare();expect(d.upserts.size()==2);expect(d.removals.empty());
  const auto id=d.upserts[0].id;expect(id!=d.upserts[1].id);c.acknowledge();
  for(int i=0;i<1000;++i){c.begin();c.observe(100,a);c.observe(200,a);d=c.prepare();expect(d.upserts.empty()&&d.removals.empty());c.acknowledge();}
  c.begin();a.wetTag=0x020002ff;c.observe(100,a);c.observe(200,a);d=c.prepare();expect(d.upserts.size()==2);expect(d.upserts[0].id==id);c.acknowledge();
  c.begin();c.observe(100,a);d=c.prepare();expect(d.upserts.empty());expect(d.removals.size()==1);c.acknowledge();
  c.begin();a.transform.matrix[0][3]=12;c.observe(100,a);d=c.prepare();expect(d.upserts.size()==1);expect(d.upserts[0].id==id);
  c.resynchronize();d=c.prepare();expect(d.upserts.size()==1);c.acknowledge();
  c.forgetMesh(5);d=c.prepare();expect(d.removals.size()==1);expect(c.size()==0);c.acknowledge();
  c.begin();c.observe(100,a);d=c.prepare();expect(d.upserts.size()==1);expect(d.upserts[0].id>id);c.acknowledge();
  c.clear();expect(c.size()==0);d=c.prepare();expect(d.upserts.empty()&&d.removals.empty());
  c.begin();c.observe(1,a);c.forgetMesh(5);d=c.prepare();expect(d.upserts.empty()&&d.removals.empty());
  std::printf("Passed %d retained-catalog checks\n",checks);
}
