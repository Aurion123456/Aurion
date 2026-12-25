// Background ambient loop for Settings -> Appearance -> Music.
// Generates a seamless 4-second soft chord once under themes\ambient.wav and
// plays it through MCI so volume and focus-mute work without extra assets.
#pragma once

namespace AurionMusic
{
// Applies the current settings: starts/stops the loop, updates volume, and
// pauses while the window is unfocused when muteWhenUnfocused is set.
void Refresh(bool enabled, int volume, bool muteWhenUnfocused, bool windowFocused);
void Shutdown();
} // namespace AurionMusic
