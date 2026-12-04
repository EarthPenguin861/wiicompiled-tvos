#pragma once

// The game's own 30 fps race mode for one- and two-player races (hle/race_half_rate.cpp), chosen
// in the settings bar ([video] race_30fps; MKW_RACE_30FPS=0/1 replaces the saved value as the
// starting value for that launch, like MKW_NO_SHADOWS). A change takes effect when the next race
// starts. Turning it off needs no reset: every race setup calls GameScene::SetFramerate with the
// game's own choice, which stores the RKSystem flag and retrace count before the override runs,
// and the game leaves the 3-4 player 30 fps mode on its own when a race ends.
namespace RaceHalfRate {
bool Enabled();
// Applies the value at once (from the next race) and saves it; false when saving failed.
bool SetEnabled(bool enabled);
} // namespace RaceHalfRate
