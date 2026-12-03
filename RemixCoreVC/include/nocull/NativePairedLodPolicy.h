#pragma once

namespace nativePairedLod {

struct Vector {
    float x, y, z;
};

inline float differenceSq(Vector a, Vector b) {
    const float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return x * x + y * y + z * z;
}

// Related model info is shared by every placement. Only an unambiguous
// colocated instance with the same basis can replace a particular near object.
inline constexpr float pivotTolerance = 0.25f;
inline bool samePlacement(Vector a, Vector b, Vector rightA, Vector rightB,
                          Vector upA, Vector upB, Vector atA, Vector atB) {
    constexpr float basisToleranceSq = 0.0004f;
    return differenceSq(a, b) <= pivotTolerance * pivotTolerance &&
           differenceSq(rightA, rightB) <= basisToleranceSq &&
           differenceSq(upA, upB) <= basisToleranceSq &&
           differenceSq(atA, atB) <= basisToleranceSq;
}

enum class Remove { Neither, Near, Lod };

inline Remove submissionToRemove(bool nativeNearVisible, bool nearInNativeList, bool lodInNativeList) {
    if (!nearInNativeList || !lodInNativeList) return Remove::Neither;
    return nativeNearVisible ? Remove::Lod : Remove::Near;
}

}
