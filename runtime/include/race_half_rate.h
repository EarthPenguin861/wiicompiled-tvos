#pragma once

// The game's own 30 fps race mode for one- and two-player races (hle/race_half_rate.cpp), chosen
// in the settings bar ([video] race_30fps; MKW_RACE_30FPS=0/1 overrides it at launch). A change
// takes effect when the next race starts.
namespace RaceHalfRate {
bool Enabled();
void SetEnabled(bool enabled);
} // namespace RaceHalfRate
