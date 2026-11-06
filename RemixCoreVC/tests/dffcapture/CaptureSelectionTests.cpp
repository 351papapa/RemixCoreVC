#include "../../include/dffcapture/CaptureSelection.h"
#include <cassert>
#include <iostream>

int main() {
  using namespace dff_selection;
  assert(normalizedName("  Buffalo.DfF\t") == "buffalo");
  assert(normalizedName("BRIDGE_01") == "bridge_01");
  assert(normalizedName("\t \r\n").empty());
  assert(!validName(normalizedName(".DFF")));
  assert(validName(normalizedName("bridge_01.dff")));
  assert(!validName(normalizedName("models/bridge_01.dff")));
  assert(!validName(normalizedName("C:\\bridge_01.dff")));
  assert(!validName(".."));
  assert(!validName("bad\nname"));
  assert(validName(std::string(21, 'a')));
  assert(!validName(std::string(22, 'a')));
  assert(validRange(0, 0, 1));
  assert(validRange(49, 49, 50));
  assert(validRange(0, 999999, 1000000));
  assert(!validRange(-1, 4, 50));
  assert(!validRange(5, 4, 50));
  assert(!validRange(0, 50, 50));
  assert(!validRange(0, 0, 0));
  assert(!validRange(0, 0, 1000001));
  assert(!validRange(0, 2147483647, 50));
  std::cout << "20 DFF selection checks passed\n";
}
