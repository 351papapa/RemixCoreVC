#pragma once

void WeatherBridge_LoadConfig();
// A save/restart can keep the same VC weather id while the runtime has lost
// the previous GameStateStore target. Force the next frame to publish it again.
void WeatherBridge_ResetForLoad();
void WeatherBridge_Update();
