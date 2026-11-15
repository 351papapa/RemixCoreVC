#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace nativeipl::resources::detail {
// Audited vehmod_retail.dll SHA256, including both entry wrappers, their
// handlers and the bounded MVL-only ID lookup. PE HIGHLOW operands alone move.
inline constexpr char mvlSha256[]="e77c85ccfd0b713f1829733ef17fc2ec8ce65ec1fc7de03c6bfbfe7d60210b7f";
struct MvlCode {uint32_t rva;const char* hex;std::array<unsigned,4> reloc;unsigned relocCount;};
inline constexpr MvlCode mvlCode[]={
    {0x934A0,"8b442404a308c71d10608b0d08c71d10e8bbfaffff0fb6c085c0740261c3618b4c240453c70510f7141015e34000ff2510f71410",{5,12,38,48},4},
    {0x934E0,"8b442404a3f8c61d10608b0df8c61d10e89bfaffff0fb6c085c0740261c361538b5c2408c70510f71410e5d64000ff2510f71410",{5,12,38,48},4},
    {0x92F70,"8b0d08c71d10e865d2ffff85c00f95c0c3",{2,0,0,0},1},
    {0x92F90,"8b0df8c61d10e845d2ffff85c00f95c0c3",{2,0,0,0},1},
    {0x901E0,"2b0d340a1310e8d5ffffff85c07405833800750233c0c3",{2,0,0,0},1},
    {0x901C0,"85c978103b0d300a13107d088b048d70471510c333c0c3cccccccccccccccccc",{6,15,0,0},2}
};
inline std::vector<unsigned char> relocatedMvlCode(const MvlCode& s,uint32_t base) {
    const size_t n=std::strlen(s.hex)/2;std::vector<unsigned char> bytes(n);
    auto nibble=[](char ch){return ch<='9'?ch-'0':ch-'a'+10;};
    for(size_t i=0;i<n;++i)bytes[i]=static_cast<unsigned char>((nibble(s.hex[2*i])<<4)|nibble(s.hex[2*i+1]));
    for(unsigned i=0;i<s.relocCount;++i){uint32_t value;std::memcpy(&value,bytes.data()+s.reloc[i],4);value+=base-0x10000000u;std::memcpy(bytes.data()+s.reloc[i],&value,4);}
    return bytes;
}
inline bool mvlCodeMatches(const MvlCode& s,uint32_t base,const unsigned char* bytes,size_t size) {
    const auto expected=relocatedMvlCode(s,base);
    return size==expected.size()&&!std::memcmp(bytes,expected.data(),size);
}
inline bool validResourceCapacities(int models,int streamTxds,int poolCapacity,int poolSize) {
    return models>0&&streamTxds>0&&poolCapacity>0&&poolSize>0&&
        poolCapacity<=1000000&&poolSize<=poolCapacity&&streamTxds<=poolCapacity&&models<=1000000-streamTxds;
}
inline bool nativeTxdSlot(int slot,int poolSize,int streamCapacity) {
    return slot>=0&&slot<poolSize&&slot<streamCapacity;
}
}
