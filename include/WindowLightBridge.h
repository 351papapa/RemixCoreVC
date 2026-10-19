#pragma once

// Window lighting bridge: publishes the game clock, the in-game day counter and
// the "bad weather" flag to the Remix window-lighting module through the
// game-state store (remixapi_SetGameValue). The renderer owns all of the
// lighting logic (start/end hours, the lit-ratio ramp, the daily seed and the
// street lamp gate); this file only reports the raw game state.
void WindowLightBridge_Update();

// A save load / new game restarts the clock and the day counter. Force the next
// update to republish even when the raw values happen to match the previous run.
void WindowLightBridge_ResetForLoad();
