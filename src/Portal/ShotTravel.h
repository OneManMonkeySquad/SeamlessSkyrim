#pragma once

#include "Portal/ItemTravel.h"

// Arrows, bolts and spells in flight through a doorway whose other side is merged: shot into a
// room from the porch, or out of it at someone in the street.
//
// A shot moves by casting its phantom (a small shape without a body) along each frame's step in
// the Havok world of its cell, and stops at what it meets. The two sides of a doorway are two
// cells in two worlds, each closed off behind its door (the house's volume behind a street door,
// the box behind a room's), so a shot met that and stopped in the doorway. One heading through the
// opening is cast in its own world up to a little short of the door plane, flown on by hand
// through the doorway, and put into the other side's cell and world a little past it, where it
// flies on as any other.
namespace Portal::ShotTravel
{
	// At kDataLoaded, with the portal hooks.
	void Install();

	// Main thread, every frame: the merged doorways (only open ones are passed). Shots that came
	// through since the last frame are put on their new side.
	void Update(const std::vector<ItemTravel::Doorway>& a_doorways);

	// Main thread: a_space is about to be let go (unmerged). Shots on their way into or out of it
	// stay on the side they are on.
	void SpaceLetGo(RemoteCell& a_space);

	json Status();
}
