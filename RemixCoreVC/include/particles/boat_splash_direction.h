#pragma once
#include <cmath>
#include <cstdint>
namespace boatparticles {
struct Direction { float x{}, y{}, z{}; };
inline int hullSide(int type, uintptr_t caller) {
    if (type != 47) return 0;
    return caller == 0x5a376c ? 1 : caller == 0x5a42fc ? -1 : 0;
}
// A mirrored hull-local fan, ten degrees forward of perpendicular. Keep the
// native vertical component and horizontal speed: this changes azimuth only.
inline bool redirectHullJet(const Direction& forward, const Direction& right,
    const Direction& native, int side, Direction& result) {
    if ((side != -1 && side != 1) ||
        !std::isfinite(forward.x) || !std::isfinite(forward.y) ||
        !std::isfinite(right.x) || !std::isfinite(right.y) ||
        !std::isfinite(native.x) || !std::isfinite(native.y) || !std::isfinite(native.z)) return false;
    const float forwardSq=forward.x*forward.x+forward.y*forward.y;
    const float horizontalSq=native.x*native.x+native.y*native.y;
    if (!std::isfinite(forwardSq) || !std::isfinite(horizontalSq) ||
        forwardSq < 1.e-8f || horizontalSq < 1.e-12f) return false;
    const float invForward=1.f/std::sqrt(forwardSq);
    const float fx=forward.x*invForward, fy=forward.y*invForward;
    float rx=fy, ry=-fx;
    const float handedness=rx*right.x+ry*right.y;
    if (!std::isfinite(handedness) || std::abs(handedness)<1.e-4f) return false;
    if (handedness<0.f) {rx=-rx;ry=-ry;}
    constexpr float outward=.984807753012208f, ahead=.173648177666930f;
    const float speed=std::sqrt(horizontalSq);
    result={speed*(float(side)*outward*rx+ahead*fx),
            speed*(float(side)*outward*ry+ahead*fy),native.z};
    return true;
}
}
