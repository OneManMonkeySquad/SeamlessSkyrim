#pragma once

#include "Render/DoorwayPlanes.h"

struct IDXGISwapChain;

// Runs the door portals: picks the load door the player is approaching, keeps the cell behind it
// alive (RemoteCell), shows it in the doorway (merged into the world, or drawn by PortalRender)
// and carries the player through without a loading screen when they walk in (Travel).
namespace Portal
{
	class RemoteCell;

	// An exterior cell's place in its worldspace's grid.
	struct GridPlace
	{
		std::int32_t x, y;
	};
}

namespace Portal::Manager
{
	struct Active
	{
		RE::FormID         sourceDoor;  // in the player's space
		RE::FormID         linkedDoor;  // in the remote cell
		RE::TESObjectCELL* cell;
		std::uint32_t      generation;  // changes whenever the remote cell is (re)attached
	};

	// Reads Data/SKSE/Plugins/SeamlessSkyrim.ini ([Portals] bEnabled, on by default) and hooks
	// the events the manager reacts to. Call at kDataLoaded.
	void Install();

	// Switching on only works when the hooks were installed at startup (HooksInstalled).
	void SetEnabled(bool a_enabled);
	[[nodiscard]] bool Enabled();
	// Portals were on in the ini at startup, or this is an agent session.
	[[nodiscard]] bool HooksInstalled();

	// Main thread, every frame (PlayerCharacter::Update hook).
	void Update(float a_delta);
	// Main thread, a loading screen about to close: the other side of a city gate, or the room behind a
	// door, the player comes out next to is loaded first. a_waitForLoads: the engine's own wait for its
	// loader.
	void LoadNearestInLoadScreen(void (*a_waitForLoads)());
	// The image space blended across the doorway, for where the camera is now. Update does it too;
	// a crossing calls it again once it has placed the camera in the new space, where the engine's
	// own image space is still the space's just left (a_engineHasSpace false).
	void UpdateImageSpace(bool a_engineHasSpace = false, float a_delta = 0.0f);

	// Release before anything that must not see a foreign attached cell (save, load).
	// a_holdoff: seconds before a portal may attach again (e.g. while a save is being written).
	// a_handOver: the player is crossing into the remote (exterior) cells right now; see
	// RemoteCell::Release.
	// a_keepRooms: the rooms kept behind the other doors of the space left stay attached, out of
	// sight (the player is walking into or out of a building).
	void ReleaseAll(std::string_view a_reason, float a_holdoff = 0.0f, bool a_handOver = false, bool a_keepRooms = false);
	// Before a load: the doors held open or left swinging by stand-ins are let go. Kept, their
	// state already matched after the load, so nothing was applied to the doors' new 3D (the box
	// behind a panel left standing in the doorway), and the old 3D was kept alive.
	void ForgetDoors();
	// The world is about to be replaced (a save loaded) or torn down (quitting to the main menu):
	// every space, cell kept attached across a crossing, door, walk and hold of ours is let go while
	// the world they are in still stands.
	void LetGoOfWorld(std::string_view a_reason);
	// Main thread: the open or close sound of a door pair, from the one in the player's space.
	void DoorSound(RE::FormID a_door, RE::FormID a_linked, bool a_open);

	// Saving while walking in a room walked into from outdoors: the player is outdoors, inside the
	// walls of the room's house, on the room's copied collision. Before the save (kSaveGame): where
	// they are in the room is noted, for the SKSE co-save. After loading that save (kPostLoadGame)
	// they are carried into the room itself, to that place. Nothing is noted when the player isn't
	// in such a room.
	void NoteRoomForSave();
	void SaveRoom(SKSE::SerializationInterface* a_interface);
	void LoadRoom(SKSE::SerializationInterface* a_interface);
	void ForgetRoom();
	void EnterRoomAfterLoad();

	// A seamless crossing through a_door begins: scripts and other mods' sinks are told of the
	// player's activation of it, unless the player's use of it already did for this trip.
	void TellOfCrossing(RE::TESObjectREFR* a_door);

	// After a seamless crossing has arrived: the space just left may be attached again at once
	// (it is still loaded), so the door behind the player shows it instead of a hole.
	void EndHoldoff(float a_seconds = 0.0f);

	// After a seamless crossing has arrived, the player placed: they stand in the doorway of the door
	// at a_center, come out of it. a_behind: horizontal, from this space into what is behind that
	// door. What closes the doorway there is kept out of their way until they have left it.
	void ArrivedThrough(RE::FormID a_door, const RE::NiPoint3& a_center, const RE::NiPoint3& a_behind, float a_halfWidth, float a_halfHeight);

	// Approaching the portal's doorway: how far the camera may trail behind the player this frame.
	[[nodiscard]] std::optional<float> CameraLimit();

	// For the renderer: the portal to draw this frame, if any (none while merged).
	[[nodiscard]] std::optional<Active> ActivePortal();
	// The active portal's pass is shown in its doorway; not while its room waits to be merged
	// (drawn then only for the capture camera's picture).
	[[nodiscard]] bool PortalPassShown();
	// The portal's door stands (at least partly) open; shut, the portal isn't drawn on it.
	[[nodiscard]] bool DoorwayOpen();
	// Main thread: the player is indoors and the portal's door opens onto the outdoors, standing
	// (at least partly) open: the middle of its doorway, how far it stands open (0..1) and the door
	// of the pair outside.
	struct OutdoorsDoorway
	{
		RE::NiPoint3       center;
		float              open;
		RE::TESObjectREFR* outside;
		bool               isCave = false;
	};
	[[nodiscard]] std::optional<OutdoorsDoorway> DoorwayToOutdoors();
	// Main thread: the interior the player is in shows the sky's dome only for the street merged
	// into it, not of its own (see ShowSkyDome).
	[[nodiscard]] bool SkyDomeLent();
	// Main thread: what using the door does, for its prompt: nothing (it stands open), shut it
	// (someone opened it, DoorUse), open it, or the engine's (not a seamless door: it loads).
	enum class DoorPrompt
	{
		kOpen,
		kClose,
		kNone,
		kEngine,
	};
	[[nodiscard]] DoorPrompt Prompt(RE::FormID a_door);
	// Diagnostics: the image-space blend across the doorway is on (UpdateTone).
	[[nodiscard]] bool ToneBlendOn();
	// The portal whose other side is ready, drawn by the portal pass or merged.
	[[nodiscard]] std::optional<Active> ReadyPortal();
	// The door pair in use, merged or not, loaded or not.
	[[nodiscard]] std::optional<Active> CurrentPortal();
	struct DoorPair
	{
		RE::FormID sourceDoor;  // in the player's space
		RE::FormID linkedDoor;
	};
	// Main thread: the nearest door within a_radius that would be a portal, switched off in the
	// menu or not, climbed (Doors::IsClimbed) or not. The menu finds a switched-off door with it,
	// which never becomes CurrentPortal.
	[[nodiscard]] std::optional<DoorPair> NearestDoorPair(float a_radius);
	// Main thread: the pair of the doorway the player is at, for the menu. The portal's while in
	// the room walked into, or while its door is the nearest; else the nearest door within
	// a_radius. The portal's alone, the menu showed a shop's other door (holding the portal from up
	// to ReleaseRadius away) at a door switched off, which then couldn't be switched back on.
	[[nodiscard]] std::optional<DoorPair> DoorPairAt(float a_radius);

	// Targeted portal (crosshair ray first, fallback nearest within 600) for editor + green overlay.
	struct PortalTarget
	{
		RE::FormID              sourceDoor = 0;
		RE::FormID              linkedDoor = 0;
		bool                    lookingAt = false;
		::Render::Doorway::Door shape{};
		bool                    hasShape = false;
	};
	[[nodiscard]] std::optional<PortalTarget> TargetedPortal(float a_maxDist = 1400.0f, std::optional<RE::FormID> a_lockedSource = std::nullopt);
	// Static/world object currently under the crosshair or along an arbitrary ray (skips player, actors, doors).
	[[nodiscard]] RE::TESObjectREFR*          PickBlockingObjectAlongRay(const RE::NiPoint3& a_from, const RE::NiPoint3& a_dir, float a_maxDist = 1800.0f);
	[[nodiscard]] RE::TESObjectREFR*          PickBlockingObjectUnderCrosshair(float a_maxDist = 1200.0f);
	// Immediately apply/restore hidden blocking objects for a portal key.
	void                                      SyncHiddenObjects(RE::FormID a_key);
	void                                      RestoreHiddenObjectNow(RE::FormID a_ref);
	// Doors::ResetAllForDoor, and what was hidden or protected for the pair back at once.
	void                                      ResetDoor(RE::FormID a_key, RE::FormID a_other);
	// Immediately sync/clear protected occluding rock shapes for a portal key.
	void                                      SyncProtectedObjects(RE::FormID a_key);
	void                                      ClearProtectedObjectsNow();
	// Scans foreground entrance rocks/arches framing a_shape and marks them protected (skipping unlit plugs, doors, actors, clutter, and floor).
	// Returns newly added FormIDs for single-step Undo.
	std::vector<RE::FormID>                   AutoProtectEntranceRocks(RE::FormID a_key, RE::FormID a_source, const ::Render::Doorway::Door& a_shape);

	// Open cave support (AutoLoadDoor) and green portal highlight overlay settings.
	void               SetSeamlessCaves(bool a_enabled);
	[[nodiscard]] bool SeamlessCaves();
	void               SetPortalHighlightOverlay(bool a_enabled);
	[[nodiscard]] bool PortalHighlightOverlay();
	void               SetMenuOverlayActive(bool a_active);
	[[nodiscard]] bool MenuOverlayActive();
	void               SetMouseEditorKey(int a_vk);
	[[nodiscard]] int  MouseEditorKey();
	void               SetVerboseLog(bool a_enabled);
	[[nodiscard]] bool VerboseLog();
	// Real exterior world grid radius behind interior/cave doors: 1=3x3 (9), 2=5x5 (25), 3=7x7 (49).
	void               SetExteriorGridRadius(int a_radius);
	[[nodiscard]] int  ExteriorGridRadius();
	// Skip flat blurred fallback doorway pictures (always wait for the real 3D space).
	void               SetSkipFallbackPictures(bool a_skip);
	[[nodiscard]] bool SkipFallbackPictures();
	// Experimental: walk into rooms without switching cell on the threshold.
	void               SetWalkIntoRooms(bool a_enabled);
	[[nodiscard]] bool WalkIntoRooms();
	// Doorway lighting and eye adaptation, cave ambient and wind audio.
	void               SetSmoothLightTransition(bool a_enabled);
	[[nodiscard]] bool SmoothLightTransition();
	void               SetSmoothCaveAudio(bool a_enabled);
	[[nodiscard]] bool SmoothCaveAudio();
	// The remote cells are merged into the world scene right now.
	[[nodiscard]] bool Merged();
	// Main thread: the street is merged into the interior the player is in.
	[[nodiscard]] bool StreetMerged();
	// Main thread, while StreetMerged: the street's coordinates to the interior's, as it is drawn.
	[[nodiscard]] const RE::NiTransform& StreetPlacement();
	// Main thread: the same for a_object when it hangs in a node of the worldspace merged beside the
	// street's cells (persistent references, a worldspace's own rooms).
	[[nodiscard]] std::optional<RE::NiTransform> StreetNodePlacement(const RE::NiAVObject* a_object);
	// Render: how bright a room's own lights and ambient are drawn right now, merged behind a_door
	// and seen from the street: as an eye used to the street sees it (its brightness against the
	// street's, Portal::Snapshot), as from inside within a few steps of the doorway.
	[[nodiscard]] float RoomLightScale(RE::FormID a_door);
	// Diagnostics (portal_merge): the brightness of the view and of the rooms merged, and their scales.
	[[nodiscard]] json DescribeAdaptation();
	// Diagnostics: false draws rooms seen from the street as from inside, to compare.
	void SetStreetEye(bool a_on);
	// [Portals] fDoorwayLight: how strongly two interiors joined by an open door light each other
	// through it (1: the light as measured, 0: not at all).
	void SetDoorwayLight(float a_scale);
	// [Portals] fStreetDoorwayLight: how strongly the street lights a room through its open doorway,
	// seen from inside or from close by outside (1: the street as drawn).
	void SetStreetDoorwayLight(float a_scale);
	// [Portals] bMergeInteriors, for A/B comparisons: off, a room behind a door between two interiors
	// is drawn by the portal pass.
	void SetMergeInteriors(bool a_on);
	// [Portals] bMergeGates, likewise for city gates (from the next time their other side is attached).
	void SetMergeGates(bool a_on);
	[[nodiscard]] bool MergeGates();
	[[nodiscard]] bool MergeInteriors();
	// A space merged behind a door: its doorway (corners, centre, and the direction into the space)
	// and the two spaces, for measuring the light each gives off (Snapshot::MeasureSpaces). A space
	// is an interior's cell or the outdoors' worldspace: the street measured through a doorway from
	// inside and all round from its steps is one light. With several merged, each in turn, one a call.
	struct MeasuredDoorway
	{
		std::array<RE::NiPoint3, 4> corners;
		RE::NiPoint3                center;
		RE::NiPoint3                inward;
		RE::FormID                  here = 0;
		RE::FormID                  behind = 0;
		bool                        outdoors = false;  // the player in the street, the room merged into it
		// The other merged rooms' doorways: what they show is their rooms', not the player's space.
		std::vector<std::array<RE::NiPoint3, 4>> others;
	};
	[[nodiscard]] std::optional<MeasuredDoorway> MergedDoorway();
	// Render: the door whose room waits to be merged until the portal pass has drawn its doorway
	// picture with the capture camera (Portal::Snapshot::CameraPictureWanted), or 0.
	[[nodiscard]] RE::FormID PictureWanted();

	// A doorway to fill with a stand-in picture (Portal::Snapshot) or one to photograph.
	struct DoorwayFill
	{
		RE::FormID door;      // in the player's space
		bool       outdoors;  // what is behind the door is outdoors
		bool       gate;      // outdoors on both sides
		float      alpha;     // 1 while the space behind isn't there; fading out once it is
	};
	// Main thread: the doors swung open before the space behind them is there (or fading out after).
	[[nodiscard]] std::vector<DoorwayFill> StandIns();
	// Main thread, render: the doorway shows the real space, fully open and settled.
	[[nodiscard]] std::optional<DoorwayFill> SnapshotChance();

	// For the in-game menu (main thread).
	void                SetStepExterior(bool a_step);
	[[nodiscard]] bool  StepExterior();
	// How close (game units) the player comes before the space behind a door loads (300 units
	// further out) and the door can be walked through. [Portals] iDoorOpenDistance.
	[[nodiscard]] float DoorOpenDistance();
	void                SetDoorOpenDistance(float a_distance);
	// How many rooms behind doors are active at once, the nearest door's included ([Portals]
	// iShownRooms; 1 = that one only): the others are the interiors behind the nearest other doors,
	// kept loaded so they open at once, and those whose door is open are drawn in it, merged beside
	// the shown one, as many as the render backend can mask (Render::Backend::MergedRooms: 1 on the
	// game's own shaders, where the others stay loaded out of sight).
	[[nodiscard]] int ShownRooms();
	void              SetShownRooms(int a_count);
	inline constexpr int kMaxShownRooms = 4;
	// [Portals] bPauseUnseenRooms (on by default): a kept room nobody can see is paused (not
	// simulated, its lights not updated, not drawn) until its doorway comes into view.
	[[nodiscard]] bool PauseUnseenRooms();
	void               SetPauseUnseenRooms(bool a_pause);
	// Main thread: every cell merged into the world and drawn now, the shown room's and those beside
	// it (not paused ones).
	[[nodiscard]] std::vector<RE::TESObjectCELL*> MergedCells();
	// Main thread: the same by space, each with how far the door it is seen through stands open (0..1)
	// and how far the camera is from it.
	struct MergedSpace
	{
		std::vector<RE::TESObjectCELL*> cells;
		float                           open;
		float                           away;
		bool                            isCave = false;
	};
	[[nodiscard]] std::vector<MergedSpace> MergedSpaces();
	// Any thread: which merged room a shape is in, by its slot with the render backend (0 the shown
	// room), or -1.
	[[nodiscard]] int MergedRoomOf(const RE::BSGeometry* a_shape);
	// Main thread: the slot of the room merged behind a_door, or -1.
	[[nodiscard]] int MergedRoomBehind(RE::FormID a_door);
	// Any thread: the light scene of the merged room in a_slot.
	[[nodiscard]] RE::ShadowSceneNode* MergedRoomScene(int a_slot);
	// Main thread, right before the player's view: the rooms merged beside the shown one get the
	// light update the engine gives registered light scenes only (LightScene::PrepareUnshownForView).
	void BeforePlayerView();
	// Main thread: what the player carries for light (a torch, a spell in hand), while a space is
	// merged. The engine has them in the light scene of the player's side, where they light nothing of the
	// other: the wall around a doorway lit up as the player went through.
	[[nodiscard]] const std::vector<RE::NiPointer<RE::BSLight>>& PlayerLights();
	// Main thread: someone entered or left the space merged behind a_door; its shapes are listed
	// anew at once.
	void RefreshMergedShapes(RE::FormID a_door);
	// Main thread: a_root's shapes are masked as the room merged behind a_door's (0: as the player's
	// space's) from now on, not from its shapes' next listing: a shot come through the doorway or
	// launched in the room, which is too quick for that.
	void ListShapes(RE::NiAVObject* a_root, RE::FormID a_door);
	[[nodiscard]] nlohmann::json RemoteRenderPasses(bool a_drop);
	// Any thread: the cell is on screen behind a door right now (merged into the world, or drawn
	// by the portal pass).
	[[nodiscard]] bool IsShownRemoteCell(const RE::TESObjectCELL* a_cell);
	// Main thread: the shape is part of the player.
	[[nodiscard]] bool IsPlayerShape(const RE::BSGeometry* a_shape);
	// Main thread: the shape is drawn on both sides of a merged doorway, not masked there: the
	// player's, and the leaves of the door the doorway is in (the player's side's, swung across it).
	[[nodiscard]] bool IsUnmaskedShape(const RE::BSGeometry* a_shape);
	// Main thread: a city gate's other side is merged, and the shape is one both sides show alike: the
	// distant land, what stands out there in full, the weather's rain and snow. False with anything
	// else merged.
	[[nodiscard]] bool IsSharedOutdoors(const RE::BSGeometry* a_shape);
	// Everything the engine draws of the land beyond the loaded cells. What it calls the root of it
	// holds the ground and the objects only; the trees and the water hang beside that.
	[[nodiscard]] RE::NiNode* DistantLand();
	// How many cells round a gate's far door its side is shown with (RemoteCell::Attach).
	[[nodiscard]] int GateRadius(const Active& a_portal);
	// The place in the grid both sides of a merged gate have their cells around, the same seen from
	// either: Solitude's two gates stand in neighbouring cells, and with each side around its own gate the
	// view back lacked a row at every crossing, and wasn't there until it was read (0.3 s). nullopt: not merged.
	[[nodiscard]] std::optional<Portal::GridPlace> GateCentre(const Active& a_portal);
	// A city gate whose other side is merged into the player's outdoors, not drawn by the portal pass.
	[[nodiscard]] bool MergesGate(const Active& a_portal);

	// [Portals] bMerge (on by default): from outside, draw the interior merged into the world.
	void SetMergeEnabled(bool a_enabled);
	[[nodiscard]] bool MergeEnabled();
	// Diagnostics: false lights the merged space like the world (no own directional / ambient).
	void SetMergedOwnLighting(bool a_own);

	// Main thread: the space attached behind a_sourceDoor (the portal's, or a room's merged beside
	// it), or null.
	[[nodiscard]] RemoteCell* SpaceBehind(RE::FormID a_sourceDoor);
	// Main thread: every cell kept alive behind the portal (the door's cell first).
	[[nodiscard]] const std::vector<RE::TESObjectCELL*>& RemoteCells();

	json Status();

	// Diagnostics: merge the current portal's cell now, see RemoteCell::Merge.
	json MergeTest();
	// Tests: still things (statics, trees, furniture...) within a_radius of the player in the player's
	// own space, and of the door in the merged space, that hang nowhere or aren't drawn where they
	// belong; the merged street's land and distant LOD the same. "ok": none found.
	json SceneCheck(float a_radius);
	// Diagnostics: merged shapes (or their skin bones) farther than a_far from a_near.
	json MergedShapesReport(const RE::NiPoint3& a_near, float a_far);
	[[nodiscard]] bool IsMergedShape(const RE::BSGeometry* a_shape);
}
