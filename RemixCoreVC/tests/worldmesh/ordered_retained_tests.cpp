#include "retained_catalog.h"
#include "opaque_groups.h"
#include <cstdio>
#include <cstdlib>
#include <vector>
static unsigned checks=0, upsertCalls=0, drawCalls=0;
static bool failUpsert=false,failDraw=false;
static std::vector<uint64_t> sentIds,drawnIds;
static void check(bool ok){++checks;if(!ok){printf("FAIL ordered check %u\n",checks);exit(1);}}
static remixapi_ErrorCode REMIXAPI_CALL upsert(uint64_t epoch,uint32_t count,const remixapi_RetainedInstance* records){
  check(epoch==7);++upsertCalls;sentIds.clear();for(uint32_t i=0;i<count;++i)sentIds.push_back(records[i].id);
  return failUpsert?REMIXAPI_ERROR_CODE_GENERAL_FAILURE:REMIXAPI_ERROR_CODE_SUCCESS;
}
static remixapi_ErrorCode REMIXAPI_CALL draw(uint64_t epoch,uint32_t count,const uint64_t* ids){
  check(epoch==7);++drawCalls;drawnIds.assign(ids,ids+count);
  return failDraw?REMIXAPI_ERROR_CODE_GENERAL_FAILURE:REMIXAPI_ERROR_CODE_SUCCESS;
}
int main(){
  vclegacy::DrawCapture d;d.legacyDrawHash=1;d.legacyGeometryHash=2;d.cullMode=1;
  d.blend.writeMask=15;d.blend.alphaTestCompareOp=7;
  auto over=d;over.blend.alphaBlendEnabled=1;over.blend.srcColorBlendFactor=6;over.blend.dstColorBlendFactor=7;
  over.blend.srcAlphaBlendFactor=1;over.blend.dstAlphaBlendFactor=7;
  std::vector<vclegacy::DrawCapture> source={d,over,d};for(unsigned i=0;i<3;++i)source[i].ordinal=i;
  std::vector<vcgroup::Plan> plan;
  check(!vcgroup::PlanObserved(source,plan,true));
  check(vcgroup::PlanObserved(source,plan,true,true));check(plan.size()==3);
  for(unsigned i=0;i<3;++i)check(plan[i].first==i&&plan[i].count==1);
  source[1].blend.dstColorBlendFactor=1;check(!vcgroup::PlanObserved(source,plan,true,true));
  check(plan.size()==3); // Invalid blend must not replace the accepted plan.
  vcmesh::RetainedCatalog catalog;remixapi_RetainedInterface api{};api.BatchUpsert=upsert;api.DrawOrdered=draw;
  std::vector<remixapi_RetainedInstance> records(3);
  for(unsigned i=0;i<3;++i){records[i].mesh=i+1;records[i].flags=REMIXAPI_RETAINED_ORDERED;records[i].transform.matrix[0][0]=1;}
  uint64_t changes=0;catalog.begin();check(catalog.observeGroups(100,2,records));
  failUpsert=true;check(!catalog.submitOrdered(100,2,3,api,7,changes));check(drawCalls==0&&changes==0);
  failUpsert=false;failDraw=true;check(!catalog.submitOrdered(100,2,3,api,7,changes));
  check(catalog.prepare().upserts.size()==3&&changes==0);
  failDraw=false;check(catalog.submitOrdered(100,2,3,api,7,changes));check(changes==3&&sentIds==drawnIds);
  const auto ids=drawnIds;check(catalog.prepare().upserts.empty());
  const auto calls=upsertCalls;
  for(unsigned i=0;i<1000;++i){catalog.begin();check(catalog.touchGroups(100,2,3,records[0].transform,0,0));check(catalog.submitOrdered(100,2,3,api,7,changes));check(drawnIds==ids);}
  check(upsertCalls==calls&&changes==3);
  records[1].wetTag=123;catalog.begin();check(catalog.observeGroups(100,2,records));
  check(catalog.submitOrdered(100,2,3,api,7,changes));check(changes==4&&sentIds==std::vector<uint64_t>{ids[1]}&&drawnIds==ids);
  auto draws=drawCalls;check(!catalog.submitOrdered(100,2,2,api,7,changes));check(drawCalls==draws);
  catalog.forgetMesh(2);check(!catalog.submitOrdered(100,2,3,api,7,changes));check(drawCalls==draws);
  catalog.begin();auto delta=catalog.prepare();check(delta.removals.size()==3);
  printf("PASS %u ordered coverage, atomic failure, reuse, update, retirement checks\n",checks);
}
