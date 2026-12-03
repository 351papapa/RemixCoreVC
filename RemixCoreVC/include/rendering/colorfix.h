#pragma once

bool ColorFix_OwnsEntityRender();
unsigned int __cdecl ColorFix_GetSubmissionWetTag();

extern "C"
{
    __declspec(dllexport) void ColorFix_Install();
    __declspec(dllexport) void ColorFix_SetScorchedFlag(bool scorched);
    __declspec(dllexport) void ColorFix_SetForcedColor(unsigned char r, unsigned char g, unsigned char b, unsigned char a);
    // WetTagProbe (M1/M2): per-drawcall wetness channel (reserved renderstate 210).
    // ColorFix_SetWetTag: rain strength 0..255 published by RTXLights.asi per frame.
    // ColorFix_SetRenderClass: 1 = vehicle, 2 = world/road, set per render window
    // (vehicleRenderEvent vs scene events). Final tag = (class << 24) | strength.
    __declspec(dllexport) void ColorFix_SetWetTag(unsigned int strength);
    // ColorFix_SetAreaTag: current VC CGame::currArea, published through
    // reserved render state 211 (0 = exterior, nonzero = interior area).
    __declspec(dllexport) void ColorFix_SetAreaTag(unsigned int area);
    __declspec(dllexport) void ColorFix_SetRenderClass(unsigned int cls);
}
