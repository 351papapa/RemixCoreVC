#pragma once
#include <charconv>
#include <cctype>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>

namespace texturehash_detail {
inline std::uint64_t hexHash(std::string_view field) {
  if(field.size()!=16)return 0;
  std::uint64_t hash=0;
  const auto end=field.data()+field.size();
  const auto result=std::from_chars(field.data(),end,hash,16);
  return result.ec==std::errc{} && result.ptr==end ? hash : 0;
}

inline std::string_view nextCsvField(std::string_view& row) {
  if(row.empty())return {};
  std::size_t start=0;
  std::size_t end=row.find(',');
  std::size_t separator=end;
  if(row.front()=='"') {
    start=1;
    end=row.find('"',start);
    while(end!=std::string_view::npos && end+1<row.size() && row[end+1]=='"')
      end=row.find('"',end+2);
    if(end==std::string_view::npos || (end+1<row.size() && row[end+1]!=',')) {
      row={};
      return {};
    }
    separator=end+1;
  }
  const auto field=row.substr(start,end==std::string_view::npos?end:end-start);
  row=separator<row.size()?row.substr(separator+1):std::string_view{};
  return field;
}

inline std::uint64_t recordedHash(std::string_view row,bool legacy) {
  if(row.substr(0,3)=="\xEF\xBB\xBF")row.remove_prefix(3);
  if(!row.empty() && row.back()=='\r')row.remove_suffix(1);
  if(legacy)return hexHash(row.substr(0,row.find(',')));
  for(unsigned i=0;i<6;++i)nextCsvField(row);
  const auto hash=hexHash(nextCsvField(row));
  nextCsvField(row);
  nextCsvField(row);
  if(nextCsvField(row)!="ok" || row!="0")return 0;
  return hash;
}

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
