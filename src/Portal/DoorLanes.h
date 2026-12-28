#pragma once

#include "Portal/DoorPair.h"

// NPCs use a wide doorway across its width. To the engine a load door is one point on each side, its
// marker, so everyone walked up to a city gate's middle and out of the other's, one behind the other.
namespace Portal::DoorLanes
{
	// At kDataLoaded, with the portal hooks: whoever's way leads through a shown doorway gets a lane
	// of their own through it.
	void Install();

	// Main thread, every frame: a_pair is a shown doorway (once per doorway, all of them each frame
	// between Begin and End).
	void Begin();
	void Add(const Manager::Active& a_pair, const Doors::Mapping& a_mapping, const std::vector<RE::TESObjectCELL*>& a_cells);
	void End();

	// Where the engine puts whoever goes through a_door: on the other side.
	const RE::NiPoint3& MarkerBehind(RE::FormID a_door);

	// Main thread: where someone who entered the doorway at a_start, seen from the side they come out
	// on, comes out; a_marker is where the engine put them. a_wentIn: from the player's space into the
	// one behind the door.
	RE::NiPoint3 Exit(RE::FormID a_door, bool a_wentIn, const RE::NiPoint3& a_start, const RE::NiPoint3& a_marker);

	json Status();
}
