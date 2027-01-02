#pragma once

#include "Portal/DoorPair.h"

// Two outdoor spaces share one Havok world, and each has things standing unseen in the other's way.
// The collision filter, asked which worldspace each body belongs to, keeps them from touching, for
// people as for the player.
//
// A dungeon built as a worldspace has coordinates of its own, and some overlap the land in front of
// its door: Darkwater Pass' halls lay across the slope outside its upper door. Through such a door
// nothing of one space touches anything of the other.
//
// A city has Tamriel's coordinates, and Tamriel a stand-in for the city, not always where the city
// has its walls: one ran through Windhelm's market from end to end. Nobody walking touches what
// stands fixed in the other space. Anything else does on that space's own side of the gate: an arrow
// shot out through the gate stays the city's, and is to hit what it meets outside.
namespace Portal::SpacesApart
{
	// At kDataLoaded, with the portal hooks.
	void Install();

	enum class Door
	{
		kRoom,       // one of the two is an interior, with a Havok world of its own
		kGate,       // one gate's two sides, in the same coordinates
		kWorldspace  // each side in coordinates of its own
	};

	// Main thread, before the space behind a door is attached. Holds until the next one, also after
	// walking through.
	void Between(RE::TESObjectCELL* a_here, RE::TESObjectCELL* a_behind, Door a_door);
	// Tests: false leaves the two spaces in each other's way, from the next attach on.
	inline bool enabled = true;

	// The worldspace a body is taken to belong to, 0 if not known.
	[[nodiscard]] RE::FormID SpaceOf(const RE::hkpCollidable& a_body);

	// Tests: while it lives, rays cast on this thread meet only what belongs to one worldspace.
	// Two spaces' walls standing on one another can't be told apart otherwise: a ray names one of them.
	struct RaysOf
	{
		RaysOf(RE::FormID a_world, const std::vector<RE::TESObjectCELL*>& a_behind);
		~RaysOf();
	};

	// Main thread, every frame, after people were carried through doors: Havok asks the filter only
	// when two bodies come near each other, so whoever changed spaces is asked about anew, and
	// everyone when other land is attached. a_behind: the cells behind the door; a_gate: where a gate
	// stands, once both its doors are loaded.
	void Update(const std::vector<RE::TESObjectCELL*>& a_behind, const std::optional<Doors::Mapping>& a_gate);
}
