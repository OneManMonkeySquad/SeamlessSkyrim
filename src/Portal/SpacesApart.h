#pragma once

// Two outdoor spaces share one Havok world. A city's worldspace has Tamriel's coordinates, so its
// walls stand where they are seen from outside. A dungeon built as a worldspace has its own, and
// some overlap the land in front of its door: Darkwater Pass' halls lay unseen across the slope
// outside its upper door, and the player walked into them and on their floors.
//
// Through such a door nothing of one space touches anything of the other (the collision filter asked
// which worldspace each body belongs to), on either side and for people as for the player.
namespace Portal::SpacesApart
{
	// At kDataLoaded, with the portal hooks.
	void Install();

	// Main thread, before the space behind a door is attached: a_apart, whether the two have
	// coordinates of their own. Holds until the next one, also after walking through.
	void Between(RE::TESObjectCELL* a_here, RE::TESObjectCELL* a_behind, bool a_apart);
	[[nodiscard]] bool On();
	// Tests: false leaves the two spaces in each other's way, from the next attach on.
	inline bool enabled = true;

	// The worldspace a body is taken to belong to, 0 if not known.
	[[nodiscard]] RE::FormID SpaceOf(const RE::hkpCollidable& a_body);

	// Main thread, every frame, after people were carried through doors: Havok asks the filter only
	// when two bodies come near each other, so whoever changed spaces is asked about anew, and
	// everyone when other land is attached. a_behind: the cells behind the door.
	void Update(const std::vector<RE::TESObjectCELL*>& a_behind);
}
