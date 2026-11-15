#include "NativeIplPatch.h"
#include <cstdio>
#include <cstdlib>
using namespace nativeipl::patch;
void expect(bool ok,const char* name) { if(!ok){std::fprintf(stderr,"FAIL %s\n",name); std::exit(1);} std::printf("PASS %s\n",name); }
int main() {
    auto page=static_cast<unsigned char*>(VirtualAlloc(nullptr,8192,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE));
    expect(page!=nullptr,"allocate fixture");
    std::memset(page,0x90,8192); page[0]=0x53; page[4096]=0x56;
    DWORD ignored; expect(VirtualProtect(page,8192,PAGE_EXECUTE_READ,&ignored)!=FALSE,"protect fixture RX");
    std::string error;
    std::vector<Edit> edits={{page,{0x53},{0x55}},{page+4096,{0x57},{0x58}}};
    expect(!transaction(edits,error),"reject later-site foreign owner");
    expect(page[0]==0x53 && page[4096]==0x56,"preflight failure leaves every site original");
    MEMORY_BASIC_INFORMATION mbi{};VirtualQuery(page,&mbi,sizeof(mbi));
    expect(mbi.Protect==PAGE_EXECUTE_READ,"preflight keeps original protection");
    edits[1].expected={0x56};
    expect(transaction(edits,error),"commit all validated sites");
    expect(page[0]==0x55 && page[4096]==0x58,"both sites updated");
    VirtualQuery(page,&mbi,sizeof(mbi));expect(mbi.Protect==PAGE_EXECUTE_READ,"first page restored RX");
    VirtualQuery(page+4096,&mbi,sizeof(mbi));expect(mbi.Protect==PAGE_EXECUTE_READ,"second page restored RX");
    expect(!transaction(edits,error),"reject duplicate installation");
    auto jump=branch(0x48B050,0x12345678,10,0xE9);uint32_t rel;std::memcpy(&rel,jump.data()+1,4);
    expect(jump.size()==10 && jump[0]==0xE9 && uint32_t(0x48B055+rel)==0x12345678 && jump.back()==0x90,"relative branch and whole prologue padding");
    std::vector<Edit> invalid={{page+8192,{0},{1}}};
    expect(!transaction(invalid,error),"reject inaccessible patch address");
    VirtualFree(page,0,MEM_RELEASE);
    return 0;
}
