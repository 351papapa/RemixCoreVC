#pragma once
#include <cmath>
namespace contactfx {
// Native default-surface branch only creates water spray, and checks WetRoads
// itself. Grass/gravel/mud/sand take different branches and stay unchanged.
inline bool continueWheelWaterAtSpeed(unsigned belowEffectSpeed,unsigned surface,float speed) {
    return !belowEffectSpeed && std::isfinite(speed) && speed>=.035f &&
        surface!=2 && surface!=3 && surface!=4 && surface!=18 && surface!=33;
}
}
