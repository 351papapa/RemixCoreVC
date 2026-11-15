#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace nativeipl::patch {
struct Edit {
    unsigned char* address;
    std::vector<unsigned char> expected, replacement;
};
inline bool readable(const void* address, size_t length) {
    MEMORY_BASIC_INFORMATION mbi{};
    auto p = reinterpret_cast<uintptr_t>(address);
    if (!length || p + length < p || !VirtualQuery(address, &mbi, sizeof(mbi))) return false;
    return mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
        p + length <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}
// All signatures and all page protections are acquired before the first edit.
// Intended only for the pre-world startup game thread, never live patching.
inline bool transaction(const std::vector<Edit>& edits, std::string& error) {
    SYSTEM_INFO si{}; GetSystemInfo(&si);
    struct Page { void* address; DWORD protection=0; bool writable=false; };
    std::vector<Page> pages;
    for (const auto& e : edits) {
        if (e.expected.empty() || e.expected.size()!=e.replacement.size() ||
            !readable(e.address,e.expected.size()) ||
            std::memcmp(e.address,e.expected.data(),e.expected.size())!=0) {
            error="Hook signature conflict; no patches applied"; return false;
        }
        auto begin=reinterpret_cast<uintptr_t>(e.address);
        auto end=begin+e.expected.size()-1;
        for(auto p=begin&~(uintptr_t(si.dwPageSize)-1); p<=end; p+=si.dwPageSize) {
            bool found=false; for(const auto& x:pages) if(x.address==reinterpret_cast<void*>(p)) found=true;
            if(!found) pages.push_back({reinterpret_cast<void*>(p)});
        }
    }
    for(auto& p:pages) {
        if(!VirtualProtect(p.address,si.dwPageSize,PAGE_EXECUTE_READWRITE,&p.protection)) {
            for(auto& q:pages) if(q.writable) {DWORD ignored; VirtualProtect(q.address,si.dwPageSize,q.protection,&ignored);}
            error="Could not acquire all patch pages; no patches applied"; return false;
        }
        p.writable=true;
    }
    // Repeat after acquiring write access, in case an earlier loader changed a site.
    bool ok=true;
    for(const auto& e:edits) if(std::memcmp(e.address,e.expected.data(),e.expected.size())!=0) ok=false;
    if(ok) {
        for(const auto& e:edits) std::memcpy(e.address,e.replacement.data(),e.replacement.size());
        ok=FlushInstructionCache(GetCurrentProcess(),nullptr,0)!=FALSE;
        if(!ok) for(const auto& e:edits) std::memcpy(e.address,e.expected.data(),e.expected.size());
    }
    bool protectionOk=true;
    for(auto& p:pages) {DWORD ignored; if(!VirtualProtect(p.address,si.dwPageSize,p.protection,&ignored)) protectionOk=false;}
    if(!protectionOk && ok) {
        // Roll back while preserving the original protection per page.
        bool reacquired=true;
        for(auto& p:pages) {DWORD ignored; if(!VirtualProtect(p.address,si.dwPageSize,PAGE_EXECUTE_READWRITE,&ignored)) reacquired=false;}
        if(reacquired) for(const auto& e:edits) std::memcpy(e.address,e.expected.data(),e.expected.size());
        FlushInstructionCache(GetCurrentProcess(),nullptr,0);
        for(auto& p:pages) {DWORD ignored; VirtualProtect(p.address,si.dwPageSize,p.protection,&ignored);}
        error=reacquired?"Patch protection restore failed; original bytes restored":"Patch rollback failed; fatal protection error";
        return false;
    }
    if(!ok) {FlushInstructionCache(GetCurrentProcess(),nullptr,0); error="Patch transaction failed; original bytes retained/restored";}
    return ok;
}
inline std::vector<unsigned char> branch(uintptr_t from, uintptr_t to, size_t size, unsigned char op) {
    std::vector<unsigned char> bytes(size,0x90); bytes[0]=op;
    const uint32_t rel=uint32_t(to-from-5); std::memcpy(bytes.data()+1,&rel,4); return bytes;
}
}
