#pragma once

#include <algorithm>
#include <cmath>

namespace vehremix {
namespace lightbasis {
    struct Vector { float x, y, z; };
    struct Basis { Vector direction, xAxis, yAxis; };

    inline float Dot(const Vector& a, const Vector& b) {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    inline bool Normalize(Vector& v) {
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) return false;
        const float scale = (std::max)(std::fabs(v.x), (std::max)(std::fabs(v.y), std::fabs(v.z)));
        if (scale == 0.f) return false;
        v.x /= scale; v.y /= scale; v.z /= scale;
        const float length = std::sqrt(Dot(v, v));
        v.x /= length; v.y /= length; v.z /= length;
        return true;
    }

    inline bool Build(Vector direction, Vector rightHint, Basis& result) {
        if (!Normalize(direction)) return false;
        const bool validHint = Normalize(rightHint);
        const float projection = validHint ? Dot(rightHint, direction) : 0.f;
        Vector right = validHint
            ? Vector{rightHint.x - projection * direction.x, rightHint.y - projection * direction.y, rightHint.z - projection * direction.z}
            : Vector{0.f, 0.f, 0.f};
        if (Dot(right, right) < 1e-8f) {
            // A parallel or missing hint has no usable roll; choose the least-aligned world axis.
            const float x = std::fabs(direction.x), y = std::fabs(direction.y), z = std::fabs(direction.z);
            right = x <= y && x <= z ? Vector{1.f, 0.f, 0.f}
                : y <= z ? Vector{0.f, 1.f, 0.f} : Vector{0.f, 0.f, 1.f};
            const float dot = Dot(right, direction);
            right.x -= dot * direction.x; right.y -= dot * direction.y; right.z -= dot * direction.z;
        }
        Normalize(right);
        Vector up{direction.y * right.z - direction.z * right.y,
                  direction.z * right.x - direction.x * right.z,
                  direction.x * right.y - direction.y * right.x};
        Normalize(up);
        // Rebuild the projected axis to remove cancellation error for nearly parallel hints.
        right = {up.y * direction.z - up.z * direction.y,
                 up.z * direction.x - up.x * direction.z,
                 up.x * direction.y - up.y * direction.x};
        Normalize(right);
        result = {direction, right, up};
        return true;
    }
}
}
