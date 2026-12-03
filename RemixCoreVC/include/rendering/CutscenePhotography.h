#pragma once

namespace cutscene_photography {
inline constexpr char lightingSection[] = "CutscenePhotography";
inline constexpr char lightingKey[] = "Lighting";

// The next RenderWare drawing callback applies this request before submitting lights.
void requestLighting(bool enabled);
}
