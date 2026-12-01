#pragma once

// The street's rain heard through an open doorway from indoors: the weather's own rain loops, as
// loud as outdoors in the doorway, fading deeper into the room and as the door swings shut.
// Indoors the sky plays the weather's sounds only in an interior that shows the sky (dome-only
// mode), all through it, and judges each sound's conditions on the player: audio mods keep their
// outdoor rain to IsInInterior == 0 (Audio Overhaul for Skyrim) and add a muffled one indoors
// (Reverb Interior Sounds Expansion). Through the doorway the outdoors is heard, so a sound's
// conditions are judged on the door outside instead.
namespace Portal::WeatherSounds
{
	void Install();
	// Main thread, every frame after Manager::Update.
	void Update();
	// Diagnostics (the bridge's "precip").
	[[nodiscard]] json Describe();
}
