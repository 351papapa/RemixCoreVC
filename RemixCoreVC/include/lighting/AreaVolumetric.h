#pragma once


// AREA 0 is outdoor and AREA 13 is everywhere. Any other light area is an
// interior, and any non-zero current area means the player is inside.
inline float RemixLights_AreaVolumetricScale(
    int lightAreaId, int currentAreaId, float requestedScale) {
    const bool interiorLight = lightAreaId != 0 && lightAreaId != 13;
    const bool playerIndoors = currentAreaId != 0;
    return interiorLight || playerIndoors ? 0.0f : requestedScale;
}
