#pragma once
#include <cctype>
#include <cstdint>
#include <deque>
#include <string>

namespace texturehash_detail {
inline std::string normalizeTxd(const char* input) {
  if(!input)return {};
  std::string name(input);
  const auto first=name.find_first_not_of(" \t\r\n");
  if(first==std::string::npos)return {};
  name=name.substr(first,name.find_last_not_of(" \t\r\n")-first+1);
  for(auto& c:name) {
    const auto value=static_cast<unsigned char>(c);
    if(value<32 || value>126 || c=='/' || c=='\\' || c==':' || c=='"' || c=='*' || c=='?')return {};
    c=static_cast<char>(std::tolower(value));
  }
  if(name.size()>4 && name.compare(name.size()-4,4,".txd")==0)name.resize(name.size()-4);
  if(name.empty() || name.size()>20 || name=="." || name=="..")return {};
  return name;
}

template<class T, std::size_t Capacity> class BoundedQueue {
  std::deque<T> values;
public:
  bool push(const T& value) { if(values.size()==Capacity)return false;values.push_back(value);return true; }
  bool pop(T& value) { if(values.empty())return false;value=values.front();values.pop_front();return true; }
  void clear() { values.clear(); }
  bool empty() const { return values.empty(); }
  std::size_t size() const { return values.size(); }
};

inline bool validStreamingRange(int baseA,int baseB,int baseC,int total,int slot,int poolSize) {
  return baseA>0 && baseA==baseB && baseA==baseC && total>baseA && total<=1000000 &&
    poolSize>0 && poolSize<=65536 && slot>=0 && slot<poolSize &&
    static_cast<std::int64_t>(baseA)+slot<total;
}
}
