// The check that a piece of the game's memory can be read, made before a structure new to us is read from it. Windows
// is asked (VirtualQuery: 30 to 60 us a question in the game's process), and what it answers is kept, so the next
// check of the same memory needs no question.
//
// Windows answers about the stretch of like pages from the asked page UP to the stretch's end, never below it. A data
// file's resources are listed downward through one stretch of 40 to 65 MB, so keeping only what was answered asked
// once a page: 300 to 700 questions a file, 10 to 30 ms in one frame at each zone entry. The stretch's start is
// therefore looked for once, among its allocation's stretches from the allocation's first page (three of them in that
// memory), and the stretch is kept whole: about four questions a file. The answers are the same as before.
#pragma once
#include <windows.h>
#include <cstddef>
#include <cstdint>

namespace xi12::native {
// The `bytes` at `address` can be read: Windows is asked about each stretch they cross, and nothing is kept (for a check
// made a few times, where MemoryReader below would keep answers for nothing).
inline bool readable(uintptr_t address,size_t bytes) {
    if (!address || bytes > UINTPTR_MAX-address) return false;
    const auto end=address+bytes;
    while(address<end) {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(reinterpret_cast<const void *>(address),&info,sizeof info) || info.State!=MEM_COMMIT ||
            (info.Protect & (PAGE_NOACCESS|PAGE_GUARD))) return false;
        const uintptr_t next=uintptr_t(info.BaseAddress)+uintptr_t(info.RegionSize);
        if(next<=address) return false;
        address=next<end ? next : end;
    }
    return true;
}
struct MemoryReader {
    static constexpr unsigned kMostStretches=16;   // of an allocation, walked to find one stretch's start
    struct Region { uintptr_t base=0,end=0; } regions[32];
    unsigned next=0;
    unsigned *asked=nullptr;   // where set: counts the questions to Windows
    uintptr_t patchy=0;        // an allocation of more stretches than that: its pages are kept as Windows answers
    // The `size` bytes at `p` lie in one stretch of pages that can be read.
    bool operator()(uintptr_t p,size_t size) {
        for(const Region &r:regions) if(p>=r.base && p<r.end) return p+size<=r.end;   // (past its end: another stretch)
        const auto ask=[this](uintptr_t at,MEMORY_BASIC_INFORMATION &m) {
            if(asked) ++*asked;
            return VirtualQuery(reinterpret_cast<const void *>(at),&m,sizeof m)!=0;
        };
        const auto readable=[](const MEMORY_BASIC_INFORMATION &m) { return m.State==MEM_COMMIT && !(m.Protect&(PAGE_NOACCESS|PAGE_GUARD)); };
        MEMORY_BASIC_INFORMATION m{};
        if(!p || !ask(p,m) || !readable(m)) return false;
        Region &r=regions[next++%32];
        r.base=uintptr_t(m.BaseAddress);r.end=r.base+m.RegionSize;
        const uintptr_t allocation=uintptr_t(m.AllocationBase);
        uintptr_t at=allocation;
        for(unsigned n=0;allocation!=patchy && at<r.base;++n) {
            MEMORY_BASIC_INFORMATION s{};
            if(n==kMostStretches || !ask(at,s) || uintptr_t(s.AllocationBase)!=allocation) { patchy=allocation;break; }
            at=uintptr_t(s.BaseAddress)+s.RegionSize;
            if(at>r.base) { if(readable(s)) r.base=uintptr_t(s.BaseAddress);break; }   // the asked page's own stretch
        }
        return p+size<=r.end;
    }
};
}
