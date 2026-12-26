#pragma once

#include "Portal/PortalManager.h"

// NPCs using a door whose space behind it is shown: the portal's, or a room's merged beside it.
// The engine moves an NPC that takes a load door from where it stood in front of the door to the
// door's marker on the other side. With both sides alive and visible that is a jump you can watch. Here the NPC is put where it would be had it simply kept
// walking: its last position mapped through the door pair, like the player's crossing.
namespace Portal::NpcTravel
{
	// At kDataLoaded, with the portal hooks: NPCs walk through a door standing open without reaching
	// for it, and reaching for a shut one opens it (DoorUse).
	void Install();

	// A door pair and the cells of the space shown behind it.
	struct Doorway
	{
		Manager::Active                 pair;
		std::vector<RE::TESObjectCELL*> cells;
	};

	// Main thread, every frame a portal is active: the portal's doorway and those of the rooms
	// merged beside it.
	void Update(const std::vector<Doorway>& a_doorways);

	// Main thread, every frame: whoever has no ground under them yet stays where they are instead of
	// falling through the world. a_shown: the cells of the space shown behind the door.
	void KeepOnGround(const std::vector<RE::TESObjectCELL*>& a_shown);

	// Main thread: a_actor is being walked through a doorway now.
	bool Walking(RE::Actor* a_actor);

	// Main thread, right before Update: a_actor is put through a door now, however far from it they
	// stand.
	void Expect(RE::Actor* a_actor);

	// No portal: forget what was tracked.
	void Reset();

	// A save about to be loaded, or the world torn down for the main menu: walks under way are
	// dropped, not finished (their coordinates are the old world's).
	void Forget();

	// Main thread, right before the world is drawn: actors passing the doorway stay opaque (the
	// engine fades them out and in around its transition, later in the frame than Update runs).
	void BeforeRender();

	// Main thread: the references of a_cell (just walked into, or loaded behind a door) are shown
	// at once for a_seconds, whatever fade-in the engine starts for them.
	void ShowAtOnce(RE::TESObjectCELL* a_cell, float a_seconds);

	// While an NPC is walked through a merged doorway it is drawn with the space it is seen in,
	// not the one its cell belongs to: on the porch with the world (the merged room is only shown
	// behind the door plane), behind the plane with the room. The 3D of the actors walked through
	// a_door that are, right now, the other way round than their cell says.
	void MergedOverrides(RE::FormID a_door, std::vector<RE::NiAVObject*>& a_withWorld, std::vector<RE::NiAVObject*>& a_withRoom);

	json Status();
}
