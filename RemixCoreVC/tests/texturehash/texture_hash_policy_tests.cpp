#include "texture_hash_policy.h"
#include <cassert>

int main() {
  using namespace texturehash_detail;
  assert(normalizeTxd("  GENERIC.TxD ")=="generic");
  assert(normalizeTxd("Generic")=="generic");
  assert(normalizeTxd("").empty() && normalizeTxd("../generic.txd").empty());
  assert(normalizeTxd("C:\\game\\generic.txd").empty());
  assert(normalizeTxd("abcdefghijklmnopqrst.txd")=="abcdefghijklmnopqrst");
  assert(normalizeTxd("abcdefghijklmnopqrstu.txd").empty());
  assert(validStreamingRange(6000,6000,6000,7000,999,1000));
  assert(!validStreamingRange(6000,6001,6000,7000,5,1000));
  assert(!validStreamingRange(6000,6000,6000,7000,1000,1000));
  assert(!validStreamingRange(6000,6000,6000,6500,500,1000));
  assert(!validStreamingRange(0,0,0,1000,0,1000));
  assert(recordedHash("fe7c8d99c66707ef,road2_256,generic",true)==UINT64_C(0xFE7C8D99C66707EF));
  assert(recordedHash("\xEF\xBB\xBF" "1234567890ABCDEF,legacy",true)==UINT64_C(0x1234567890ABCDEF));
  assert(recordedHash("hash,texture_name,txd_name",true)==0);
  assert(recordedHash("1234567890ABCDEG,invalid",true)==0);
  assert(recordedHash(R"(2026-11-13 00:06:15.620,realtime,0,"a,b","roa""d","",FE7C8D99C66707EF,256,256,ok,0)",false)
    ==UINT64_C(0xFE7C8D99C66707EF));
  assert(recordedHash(R"(2026-11-13 00:06:15.620,txd,1,"a","road","",,256,256,hash_unavailable,1)",false)==0);
  assert(recordedHash(R"(2026-11-13 00:06:15.620,txd,1,"a","road","",FE7C8D99C66707EF,256,256,ok)",false)==0);
  assert(recordedHash(R"(2026-11-13 00:06:15.620,txd,1,"a","road","",0000000000000000,256,256,ok,0)",false)==0);
  BoundedQueue<int,2> queue;
  assert(queue.push(10) && queue.push(20) && !queue.push(30));
  int value=0;
  assert(queue.pop(value) && value==10);
  assert(queue.push(30) && queue.pop(value) && value==20);
  queue.clear();
  assert(queue.empty() && !queue.pop(value));
}
