#pragma once

// A room merged into the world (RemoteCell::Merge) is drawn by the engine's main pass, which culls
// only against the camera's view; the doorway mask then throws away every pixel of it not seen
// through the doorway. Looking at the house, the whole room behind its wall was set up and drawn
// for nothing. This leaves out, for the length of the player's view, what the mask would throw
// away whole: everything when no line of sight passes the doorway, otherwise the parts lying
// wholly outside the space seen through it (Render/DoorwayPlanes.h). An interior built of rooms is
// also culled through its portals, as the engine culls the current cell.
#include "Render/DoorwayPlanes.h"

namespace Portal::MergedCull
{
	struct Room
	{
		float                                  door[12]{};  // as sent to Render::Backend::SetMergedDoor
		std::optional<::Render::Doorway::Door> doorShape;   // full polygon + far-side clip extra (optional)
		RE::FormID                                  sourceDoor = 0;  // the door in the player's space it is merged behind
		std::vector<RE::TESObjectCELL*>             cells;       // merged; their 3D is culled
		bool                                       doorShut = false;
		// The street merged into an interior (its distant land and persistent references in roots),
		// culled at most as far as SetStreetMode allows.
		bool                                        street = false;
		std::vector<RE::NiPointer<RE::NiAVObject>> roots;
		// Among the roots: what stands in its cells beyond the nine (RemoteCell::ShowOuter). Always culled.
		RE::NiPointer<RE::NiNode> beyond;
		// A city gate's other side: only its cells where the engine shows the player's side in full
		// too. Beyond, the distant land they share is drawn, as after walking through.
		bool                                        gate = false;
	};

	enum class Mode
	{
		kOff,
		kWhole,     // only all or nothing
		kShapes,    // and shape by shape
		kHideAll,   // diagnostics: the room hidden whatever is seen (what is to be won)
	};

	// kDataLoaded: the engine's cull of room bounds, opened for merged rooms (see RoomCullHook).
	void Install();

	// Main thread, every frame: the rooms merged now (the shown one and those merged beside it),
	// none when nothing is.
	void Set(std::vector<Room> a_rooms);
	// Main thread, before BeforeView: a room's doorway as it is by now (Room::door).
	void SetDoor(RE::FormID a_sourceDoor, const std::array<float, 12>& a_door);
	void SetDoorShape(RE::FormID a_sourceDoor, const ::Render::Doorway::Door& a_shape);
	// Main thread, before BeforeView: the cells of the merged city gate's other side, if this view
	// sees any of it.
	[[nodiscard]] std::vector<RE::TESObjectCELL*> SeenBehindGate();
	// Grass and distant trees keep the boxes of their groups in the coordinates of the land they stand
	// on. Where that is drawn, if elsewhere; else null.
	[[nodiscard]] const RE::NiTransform* GroupsMovedBy(const RE::BSMultiStreamInstanceTriShape& a_shape);

	// Main thread, every frame: the cells kept attached that are not drawn (a room kept out of sight
	// behind its door, a space not yet merged). Their candles' flames are put out: the cells lie at
	// their own coordinates, and their flames burned in the air of the interior the player is in.
	void SetUnshown(std::vector<RE::TESObjectCELL*> a_cells);

	// Around the engine's player view (Main::RenderPlayerView). What BeforeView hides, AfterView
	// shows again, so nothing hidden outlives the view: saves, crossings and the rest of the frame
	// see the room as it was.
	void BeforeView();
	void AfterView();

	void                 SetMode(Mode a_mode);
	// On by default: an interior's rooms culled through their portals (see Walk). Off for comparing.
	void                 SetRoomCull(bool a_on);
	// kOff (the default), kWhole or kShapes. Diagnostics: both change the sun's shadows, see Cull.
	void                 SetStreetMode(Mode a_mode);
	[[nodiscard]] json   Describe();
}
