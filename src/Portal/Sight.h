#pragma once

#include "Portal/DoorPair.h"

// People see through an open doorway whose other side is merged: an enemy in a room notices the
// player on the porch, a guard in the street the fight inside.
//
// To the engine the two sides are spaces that have nothing to do with each other: detection gives
// up on a target in another space before it looks (its distance is "infinite"), and a line of
// sight is one ray in the world the player is in. Here a target behind an open doorway is placed
// where it is seen through the doorway, and the line of sight is cast in both sides' own Havok
// worlds, through the opening.
namespace Portal::Sight
{
	// At kDataLoaded, with the portal hooks.
	void Install();

	struct Doorway
	{
		RE::TESObjectCELL* here;     // a cell of the player's space
		RE::TESObjectCELL* behind;   // a cell of the space merged behind the door
		RE::FormID         hereDoor;
		RE::FormID         behindDoor;
		Doors::Mapping     mapping;  // from the player's space
		RE::NiTransform    drawn;    // the space behind: its own coordinates to where it is drawn
	};
	// Main thread, every frame: the merged doorways whose doors stand open.
	void Update(const std::vector<Doorway>& a_doorways);
	// Main thread, before NpcTravel::Update: the fighters at a doorway go through after their target.
	void UseDoors();

	// Tests: the doorways, and the last detections worked out across one.
	json Status();
	// Tests, main thread: a_observer's line of sight to a_target worked out now, with what each
	// step found: where the line passes the doorway, and what each side's ray met.
	json Explain(RE::Actor* a_observer, RE::Actor* a_target);
}
