#pragma once

// WetTagProbe (Milestone 0 - REMOVE AFTER VERIFICATION)
// Publishes the per-frame wet tag to RTXSphere.asi (ColorFix_SetWetTag),
// which owns the RwD3D8 draw hooks and writes the tag into reserved
// renderstate 210 per drawcall. Pairs with I:\0822\DrawcallWetnessTag_PORT_GUIDE.md
void WetTagProbe_Update();
