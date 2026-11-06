#include "../../include/texturehash/texture_hash_policy.h"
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
  BoundedQueue<int,2> queue;
  assert(queue.push(10) && queue.push(20) && !queue.push(30));
  int value=0;
  assert(queue.pop(value) && value==10);
  assert(queue.push(30) && queue.pop(value) && value==20);
  queue.clear();
  assert(queue.empty() && !queue.pop(value));
}
