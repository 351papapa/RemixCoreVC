#include "AreaVolumetric.h"

#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <limits>


int main() {
    constexpr float requested = 0.75f;
    if (RemixLights_AreaVolumetricScale(0, 0, requested) != requested) {
        return 1;
    }
    if (RemixLights_AreaVolumetricScale(13, 0, requested) != requested) {
        return 2;
    }
    for (int area : {1, 2, 10, 17}) {
        if (RemixLights_AreaVolumetricScale(area, 0, requested) != 0.0f) {
            return 3;
        }
    }
    for (int area : {0, 13}) {
        if (RemixLights_AreaVolumetricScale(area, 1, requested) != 0.0f) {
            return 4;
        }
    }
    if (RemixLights_AreaVolumetricScale(1, 1, std::numeric_limits<float>::quiet_NaN()) != 0.0f) {
        return 5;
    }
    if (!std::isnan(RemixLights_AreaVolumetricScale(
            0, 0, std::numeric_limits<float>::quiet_NaN()))) {
        return 6;
    }

    std::printf("PASS area-aware volumetric scale checks\n");
    return 0;
}
