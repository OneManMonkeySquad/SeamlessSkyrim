#pragma once

// The sounds of a space shown behind a doorway (the river outside a house, the fire inside an
// inn), heard through it. A reference's looping sound is started where its cell has it, when its
// 3D loads; a merged space is drawn elsewhere, the player's own coordinates being another
// space's, so its sounds were out of earshot: the river stopped at the step through the door, and
// started again on the way out. They are placed where their space is drawn, and are as loud as
// its door stands open.
namespace Portal::SpaceSounds
{
	// Main thread, every frame after Manager::Update.
	void Update(float a_delta);
	// Diagnostics (the bridge's "sounds").
	[[nodiscard]] json Describe();
}
