#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace vcordered {
// VC 1.0 x86. Only instructions actually reachable for a standard building
// are compared in RenderOneNonRoad. Vehicle and ped branches are independent.
inline constexpr uint8_t EntityRender[]{
    0x53, 0x89, 0xcb, 0x83, 0x7b, 0x4c, 0x00, 0x56, 0x75, 0x06, 0x5e, 0x5b,
    0xc3, 0x8d, 0x40, 0x00, 0x8a, 0x43, 0x54, 0x24, 0xfd, 0x0c, 0x02, 0x88,
    0x43, 0x54, 0x8b, 0x73, 0x4c, 0x80, 0x3e, 0x01, 0x75, 0x06, 0x56, 0xff,
    0x56, 0x48, 0xeb, 0x06, 0x56, 0xe8, 0xb2, 0x84, 0x1b, 0x00, 0x59, 0x8a,
    0x43, 0x54, 0x24, 0xfd, 0x88, 0x43, 0x54, 0x5e, 0x5b, 0xc3
};
inline constexpr uint8_t NonRoadEntry[]{
    0x53, 0x56, 0x57, 0x55, 0x83, 0xec, 0x08, 0x8b, 0x5c, 0x24, 0x1c, 0x8a,
    0x43, 0x50, 0x24, 0x07, 0x3c, 0x03, 0x75, 0x11
};
inline constexpr uint8_t SetupCall[]{
    0x89, 0xd9, 0x8b, 0x31, 0xff, 0x56, 0x38, 0x88, 0x44, 0x24, 0x04, 0x8a,
    0x43, 0x50, 0x24, 0x07, 0x3c, 0x02, 0x75, 0x0f
};
inline constexpr uint8_t VehicleCheck[]{
    0x8a, 0x43, 0x50, 0x24, 0x07, 0x3c, 0x02, 0x75, 0x49
};
inline constexpr uint8_t RenderCall[]{
    0x89, 0xd9, 0x8b, 0x29, 0xff, 0x55, 0x34, 0x8a, 0x43, 0x50, 0x24, 0x07,
    0x3c, 0x02, 0x75, 0x22
};
inline constexpr uint8_t RemoveCall[]{
    0x89, 0xd9, 0x8b, 0x29, 0xff, 0x74, 0x24, 0x04, 0xff, 0x55, 0x3c, 0x83,
    0xc4, 0x08, 0x5d, 0x5f, 0x5e, 0x5b, 0xc3
};
inline constexpr uint8_t SetupLighting[]{
    0x83, 0xec, 0x08, 0x89, 0x4c, 0x24, 0x04, 0x30, 0xc0, 0x83, 0xc4, 0x08,
    0xc3
};
inline constexpr uint8_t RemoveLighting[]{
    0x83, 0xec, 0x08, 0x89, 0x4c, 0x24, 0x04, 0x83, 0xc4, 0x08, 0xc2, 0x04,
    0x00
};

inline bool jumpsTo(const uint8_t* instruction, uintptr_t target) {
    if (!instruction || instruction[0] != 0xe9) return false;
    int32_t offset;
    std::memcpy(&offset, instruction + 1, sizeof(offset));
    return reinterpret_cast<uintptr_t>(instruction) + 5 + offset == target;
}

// Both stock prologues contain seven bytes of whole, position-independent
// instructions. MinHook overwrites the first five and appends a jump back.
template<size_t N>
bool nativeTrampoline(const uint8_t* entry, const uint8_t* trampoline, const uint8_t (&stock)[N]) {
    static_assert(N >= 7);
    return entry && trampoline && std::memcmp(entry + 5, stock + 5, N - 5) == 0 &&
        std::memcmp(trampoline, stock, 7) == 0 &&
        jumpsTo(trampoline + 7, reinterpret_cast<uintptr_t>(entry + 7));
}

struct StockPath {
    const uint8_t* nonRoad;
    const uint8_t* nonRoadOriginal;
    uintptr_t nonRoadHook;
    const uint8_t* entity;
    const uint8_t* entityOriginal;
    const uint8_t* setup;
    const uint8_t* remove;
};

inline bool stockOuter(const StockPath& p) {
    return jumpsTo(p.nonRoad, p.nonRoadHook) &&
        nativeTrampoline(p.nonRoad, p.nonRoadOriginal, NonRoadEntry) &&
        std::memcmp(p.nonRoad + 0x25, SetupCall, sizeof(SetupCall)) == 0 &&
        std::memcmp(p.nonRoad + 0x48, VehicleCheck, sizeof(VehicleCheck)) == 0 &&
        std::memcmp(p.nonRoad + 0x9a, RenderCall, sizeof(RenderCall)) == 0 &&
        std::memcmp(p.nonRoad + 0xcc, RemoveCall, sizeof(RemoveCall)) == 0 &&
        std::memcmp(p.setup, SetupLighting, sizeof(SetupLighting)) == 0 &&
        std::memcmp(p.remove, RemoveLighting, sizeof(RemoveLighting)) == 0;
}

inline bool stockPath(const StockPath& p) {
    return stockOuter(p) && nativeTrampoline(p.entity, p.entityOriginal, EntityRender);
}

// SilentPatchVC 71eaf21c, RVA 90b0. Material/cull model selection and both
// state callbacks are executed by the real wrapper. Match its relocations too.
using SilentWrapper = std::array<uint8_t,169>;
inline SilentWrapper silentWrapper(uint32_t base) {
    SilentWrapper bytes{{
        0x55, 0x8b, 0xec, 0x6a, 0xff, 0x68, 0x38, 0x64, 0x02, 0x10, 0x64, 0xa1,
        0x00, 0x00, 0x00, 0x00, 0x50, 0x83, 0xec, 0x08, 0xa1, 0x08, 0x50, 0x03,
        0x10, 0x33, 0xc5, 0x89, 0x45, 0xf0, 0x56, 0x50, 0x8d, 0x45, 0xf4, 0x64,
        0xa3, 0x00, 0x00, 0x00, 0x00, 0x8b, 0xf1, 0xa1, 0xf0, 0x63, 0x03, 0x10,
        0x8d, 0x4d, 0xec, 0x51, 0xc7, 0x45, 0xec, 0x00, 0x00, 0x00, 0x00, 0x6a,
        0x14, 0x8b, 0x00, 0x8b, 0x40, 0x24, 0xff, 0xd0, 0x83, 0xc4, 0x08, 0x8b,
        0xce, 0xc7, 0x45, 0xfc, 0x00, 0x00, 0x00, 0x00, 0xe8, 0xeb, 0xfd, 0xff,
        0xff, 0x84, 0xc0, 0x74, 0x13, 0xa1, 0xf0, 0x63, 0x03, 0x10, 0x6a, 0x01,
        0x6a, 0x14, 0x8b, 0x00, 0x8b, 0x40, 0x20, 0xff, 0xd0, 0x83, 0xc4, 0x08,
        0x8b, 0xce, 0xff, 0x15, 0x6c, 0x57, 0x03, 0x10, 0xc7, 0x45, 0xfc, 0xff,
        0xff, 0xff, 0xff, 0xa1, 0xf0, 0x63, 0x03, 0x10, 0xff, 0x75, 0xec, 0x6a,
        0x14, 0x8b, 0x00, 0x8b, 0x40, 0x20, 0xff, 0xd0, 0x83, 0xc4, 0x08, 0x8b,
        0x4d, 0xf4, 0x64, 0x89, 0x0d, 0x00, 0x00, 0x00, 0x00, 0x59, 0x5e, 0x8b,
        0x4d, 0xf0, 0x33, 0xcd, 0xe8, 0xd5, 0xb7, 0x00, 0x00, 0x8b, 0xe5, 0x5d,
        0xc3
    }};
    for (size_t offset : {6u, 0x15u, 0x2cu, 0x5au, 0x70u, 0x7cu}) {
        uint32_t value;
        std::memcpy(&value, bytes.data()+offset, 4);
        value += base-0x10000000u;
        std::memcpy(bytes.data()+offset, &value, 4);
    }
    return bytes;
}

inline bool silentStockThunk(const uint8_t* thunk, uint32_t indirectSlot, uint32_t resume) {
    constexpr uint8_t stock[]{0x53, 0x8b, 0xd9, 0x83, 0x7b, 0x4c, 0x00, 0xff, 0x25};
    uint32_t operand;
    std::memcpy(&operand, thunk+sizeof(stock), sizeof(operand));
    return std::memcmp(thunk, stock, sizeof(stock)) == 0 && operand == indirectSlot && resume == 0x4887d7;
}

// Install only during this synchronous wrapper invocation. If another hook
// takes ownership, leave its pointer untouched. Never expose a partial group.
template<class Pointer, class CompareExchange, class Body>
bool scopedSlot(Pointer stock, Pointer ours, CompareExchange exchange, Body body) {
    if (exchange(stock, ours) != stock) return false;
    struct Restore {
        Pointer stock, ours;
        CompareExchange& exchange;
        ~Restore() { exchange(ours, stock); }
    } restore{stock, ours, exchange};
    body();
    return true;
}

template<class Entry>
bool ownsOrderedGroups(const Entry* e, int model) {
    if (!e || e->retiring || e->capturing || e->direct || !e->captureGeneration ||
        e->model != model || !e->needsOrder || e->stamps.empty() ||
        e->groups.empty() || e->groups.size() != e->plannedGroups || e->groups.size() > 64) return false;
    for (const auto& group : e->groups) if (!group.mesh) return false;
    return true;
}
// A rejected packet must reach native once. The classified entity hook reads
// the scoped pointer so it cannot send the packet again through its atomic proxy.
template<class Entity, class Try, class Native>
void dispatchNonRoad(Entity* entity, Entity*& nativeOnly, uint64_t& nativeAfterError, Try attempt, Native native) {
    bool packetAttempted = false;
    if (attempt(packetAttempted)) return;
    if (!packetAttempted) { native(); return; }
    struct Restore {
        Entity*& slot;
        Entity* previous;
        ~Restore() { slot = previous; }
    } restore{nativeOnly, nativeOnly};
    ++nativeAfterError;
    nativeOnly = entity;
    native();
}
} // namespace vcordered
