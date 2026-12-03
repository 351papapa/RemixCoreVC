#include "NativePairedLodPolicy.h"
#include <cassert>
#include <limits>

int main() {
    using namespace nativePairedLod;
    constexpr Vector east{1.0f, 0.0f, 0.0f}, north{0.0f, 1.0f, 0.0f}, up{0.0f, 0.0f, 1.0f};
    constexpr Vector coastHd{-740.43884f, 160.25192f, -6.445358f};
    constexpr Vector coastLod{-740.43903f, 160.252f, -6.445f};
    assert(samePlacement(coastHd, coastLod, east, east, north, north, up, up));
    assert(!samePlacement(coastHd, {-740.43884f, 160.7f, -6.445f}, east, east, north, north, up, up));
    assert(!samePlacement(coastHd, {-740.43884f, 160.25192f, -5.8f}, east, east, north, north, up, up));
    assert(!samePlacement(coastHd, coastLod, east, north, north, east, up, up));
    assert(!samePlacement(coastHd, coastLod, east, east, north, north, up, {0.0f, 0.0f, 0.95f}));
    assert(!samePlacement(coastHd, {std::numeric_limits<float>::quiet_NaN(), 0, 0}, east, east, north, north, up, up));
    assert(submissionToRemove(false, true, true) == Remove::Near);
    assert(submissionToRemove(true, true, true) == Remove::Lod);
    assert(submissionToRemove(false, true, false) == Remove::Neither);
    assert(submissionToRemove(true, true, false) == Remove::Neither);
    assert(submissionToRemove(false, false, true) == Remove::Neither);
    assert(submissionToRemove(true, false, false) == Remove::Neither);
}
