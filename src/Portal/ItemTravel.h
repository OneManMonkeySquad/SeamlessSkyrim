#pragma once

#include "Portal/DoorPair.h"
#include "Portal/PortalManager.h"

// Loose things (an apple, a sword, a basket: anything with one physics body that isn't a person)
// through a doorway whose other side is merged: thrown, rolling, or held by the player.
//
// The two sides are two cells in two Havok worlds with unrelated coordinates, joined only in the
// picture, and each world is closed behind its door (the house's shell, the wall and box behind a
// room's door). A thing heading into an open doorway is taken out of its world a little short of
// the door plane, flown through by hand, and put into the other side's cell and world a little
// past it. On the far side its body lives in that space's own coordinates while its 3D is drawn
// with the merged space, so its 3D is placed from the body by hand.
//
// A thing the player holds stays in the player's world, passing through whatever closes the
// doorway; let go of beyond the door plane it goes over then, and it goes with the player when
// they walk through.
namespace Portal
{
	class RemoteCell;
}

namespace Portal::ItemTravel
{
	// A door pair whose other side is merged, and that side.
	struct Doorway
	{
		Manager::Active pair;
		RemoteCell*     space;
		bool            open;  // the door stands open far enough to pass
	};

	void Install();

	// Main thread, every frame.
	void Update(const std::vector<Doorway>& a_doorways, float a_delta);

	// Main thread: a_space is about to be put back where it was attached (unmerged, let go). Things
	// on their way through its doorway are set down on the side they were heading for.
	void SpaceLetGo(RemoteCell& a_space);

	// A seamless crossing, before the spaces are let go for it: the thing the player holds goes into
	// the cell they are walking into, where they hold it.
	void BeforeCrossing(const Manager::Active& a_portal, const Doors::Mapping& a_mapping);
	// After its teleport: held again.
	void AfterCrossing();

	// Main thread, every space let go, a save about to be loaded or the world torn down for the main
	// menu: nothing held is taken hold of again in the next world.
	void Forget();

	// Main thread: the shape is drawn on both sides of a merged doorway (a thing passing through it).
	[[nodiscard]] bool IsUnmaskedShape(const RE::BSGeometry* a_shape);
	// Main thread: a_root's shapes are, for a_frames frames more (a shot passing through, ShotTravel).
	void ShowUnmasked(RE::NiAVObject* a_root, int a_frames);
	// Main thread: the cell a thing at a_position belongs in: among a_cells (a merged space's, in its
	// own coordinates), or of the player's space.
	[[nodiscard]] RE::TESObjectCELL* CellAt(const std::vector<RE::TESObjectCELL*>& a_cells, const RE::NiPoint3& a_position);
	[[nodiscard]] RE::TESObjectCELL* PlayerCellAt(const RE::NiPoint3& a_position);

	// Tests: the player takes hold of a_ref as with the grab key, or lets go.
	void Hold(RE::TESObjectREFR* a_ref);
	void LetGo();
	// Tests: a_ref's body set moving (game units per second).
	void Push(RE::TESObjectREFR* a_ref, const RE::NiPoint3& a_velocity);

	json Status();
}
