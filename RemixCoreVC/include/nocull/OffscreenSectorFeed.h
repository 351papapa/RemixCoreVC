#pragma once

#include <cstdint>
#include <cstring>

namespace sectorfeed {
constexpr unsigned groupCount = 8;
inline unsigned group(int x, int y) {
    return (unsigned(x) * 7u + unsigned(y) * 3u) % groupCount;
}

enum class NativeMode : unsigned { Off, Shadow, Reuse };
inline NativeMode nativeModeFor(unsigned groups, bool enabled, char overrideMode) {
    if (groups != groupCount || overrideMode == '0') return NativeMode::Off;
    if (overrideMode == '1') return NativeMode::Shadow;
    if (overrideMode == '2') return NativeMode::Reuse;
    return enabled ? NativeMode::Reuse : NativeMode::Off;
}

struct NativeContext {
    const void* candidate{};
    bool reuse{}, consumed{};
    int observed = -1;
};
// One instance per render thread. Another scan cannot replace or consume an
// outstanding prediction for a different object.
struct NativeScope {
    NativeContext* active{};
    unsigned suspended{};
    bool enter(NativeContext* request) {
        if (active || !request || !request->candidate) return false;
        active = request;
        return true;
    }
    NativeContext* consume(const void* entity) {
        if (!active || suspended || active->consumed || active->candidate != entity) return nullptr;
        active->consumed = true;
        return active;
    }
    void leave(NativeContext* request) {
        if (active == request) active = nullptr;
    }
};

inline bool registeredOnce(unsigned before, unsigned after, unsigned short entityScan, unsigned short worldScan) {
    return after > before && after - before == 1u && entityScan == worldScan;
}
inline bool nativeFlagsMatch(unsigned before, unsigned after) {
    // Only ScanSectorList's bOffscreen clear is expected (byte 0x55, bit 2).
    return after == (before & ~(4u << 24));
}

struct NativeProof {
    unsigned frame{};
    bool valid{};
    bool allows(NativeMode mode, unsigned current, unsigned groupIndex, unsigned phase) const {
        return valid && mode == NativeMode::Reuse && groupIndex != phase && current - frame < groupCount;
    }
    void confirm(unsigned current) { frame = current; valid = true; }
};

// A recycled pool entry, a newly resident atomic, a transform change or a gap
// in supplemental coverage needs fresh consecutive submissions to qualify for
// Remix's off-camera instance retention.
struct History {
    const void* entity{};
    const void* atomic{};
    const void* geometry{};
    unsigned model{}, epoch{}, lastVisit{}, lastAccepted{}, streak{};
    unsigned deferredScan{};
    NativeProof native{};
    float transform[4][3]{};

    void visit(const void* owner, const void* rw, const void* mesh, unsigned id,
               const float* matrix, unsigned generation, unsigned frame) {
        bool same = entity == owner && atomic == rw && geometry == mesh && model == id &&
                    epoch == generation && frame - lastVisit <= 1u;
        for (unsigned i = 0; same && i != 4; ++i)
            same = std::memcmp(transform[i], matrix + i * 4, sizeof(transform[i])) == 0;
        if (!same) {
            entity = owner;
            atomic = rw;
            geometry = mesh;
            model = id;
            epoch = generation;
            streak = 0;
            native.valid = false;
            deferredScan = 0;
            for (unsigned i = 0; i != 4; ++i)
                std::memcpy(transform[i], matrix + i * 4, sizeof(transform[i]));
        }
        lastVisit = frame;
    }
    bool ready(unsigned frame) const {
        return streak == 2 && frame - lastAccepted <= groupCount;
    }
    void record(unsigned frame, bool accepted) {
        if (!accepted) {
            streak = 0;
            native.valid = false;
            return;
        }
        if (!streak || frame - lastAccepted > groupCount)
            streak = 1;
        else if (streak == 1 && frame - lastAccepted == 1)
            streak = 2;
        lastAccepted = frame;
    }
};
}
