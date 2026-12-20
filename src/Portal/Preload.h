#pragma once

// Rooms behind the doors around the player read into memory before anyone reaches for the door,
// by the engine's own background load of a cell (its cell loader, the one that reads the cells
// ahead of a walk outdoors): the references and their 3D come from disk on the loader's threads
// and the room is left in the engine's buffer of recent interiors, as one the player walked out
// of. It hangs in no scene and nothing of it runs. Attached later behind its door, it has nothing
// left to read: a room first read when its door was used kept the doorway shut for as long as the
// disk and the mods' models took.
//
// The engine has this as a feature of its own, off unless bPreloadLinkedInteriors is set
// (ENGINE.md, Preloading); it goes by distance alone and unloads every other buffered room.
namespace Portal::Preload
{
	// Once at startup. a_enabled: [Portals] bPreloadRooms.
	void Install(bool a_enabled);

	// Once at startup, with the other hooks: a fight's search doesn't wait for a room another thread
	// holds while it reads or attaches it (a freeze at Pinewatch; see Preload.cpp).
	void InstallSearchHook();

	// Main thread, every frame. a_wanted: the interiors behind the doors around the player, the
	// likeliest to be walked into first. a_hold: nothing new is begun (a space attached
	// behind a door is still loading).
	void Update(const std::vector<RE::FormID>& a_wanted, bool a_hold, float a_delta);

	// Main thread, right before the player's view. A reference's light is made as its 3D loads,
	// in the world's light scene, whether or not its cell is attached: the lights of a room read
	// into memory burned at the room's coordinates in the space the player is in (indoors, most
	// rooms lie around the origin: the player's room lit by the next one's fires). Taken out
	// before the scene's light update makes them live.
	void BeforeView();

	// a_cell is still being read: the cell loader has it queued or is reading it on its thread
	// (attached now, the main thread would read the same cell beside it), or, read by us, its
	// references' 3D is still coming. Attached then, it was taken for a room read beforehand and
	// merged the frame it was attached with the 3D it had: Dragonsreach's hall without its walls.
	[[nodiscard]] bool Reading(const RE::TESObjectCELL* a_cell);

	json Describe();
}
