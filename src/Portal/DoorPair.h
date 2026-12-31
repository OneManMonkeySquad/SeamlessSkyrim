#pragma once

#include "Portal/PortalManager.h"
#include "Render/DoorwayPlanes.h"

// Geometry of a load door pair: where the doorway is and how space in front of the source door
// maps to space in front of the linked door. Shared by the renderer (portal camera, quad) and the
// travel code (where the player comes out).
namespace Portal::Doors
{
	// The door reference, or throws if it has no 3D (not loaded).
	RE::TESObjectREFR* Door(RE::FormID a_id);

	// The door panel's corners in its cell's space (closed, as measured from the mesh: the leaves
	// its opening animation moves, between their faces). Corner index bits: 1 = max x, 2 = max y,
	// 4 = max z, in the door's model space.
	std::array<RE::NiPoint3, 8> Corners(RE::TESObjectREFR* a_door);
	RE::NiPoint3                Center(RE::TESObjectREFR* a_door);

	struct PanelSize
	{
		float halfWidth = 0;
		float halfDepth = 0;  // half the panel's thickness
		float halfHeight = 0;
	};
	[[nodiscard]] PanelSize Size(RE::TESObjectREFR* a_door);

	// The doorway as a flat quad just off the door panel (as measured closed): in front of it on
	// the viewer's side, or with a_behindPanel just behind its far face. a_wholeMesh: as wide and
	// high as all of the door's mesh (a frame included), not only its leaves.
	std::array<RE::NiPoint3, 4> Quad(RE::TESObjectREFR* a_door, const RE::NiPoint3& a_viewer, bool a_behindPanel = false, bool a_wholeMesh = false);
	// The same where the door is drawn: a cell merged into the player's space has its 3D moved,
	// and a picture or a swing direction in its own coordinates landed at the cell's unmoved place.
	// a_viewer is in the player's space. Identical to Quad and Center for any other door.
	std::array<RE::NiPoint3, 4> ShownQuad(RE::TESObjectREFR* a_door, const RE::NiPoint3& a_viewer, bool a_behindPanel = false, bool a_wholeMesh = false);
	RE::NiPoint3                ShownCenter(RE::TESObjectREFR* a_door);
	// The door's cell's own coordinates to where it is drawn (identity-like for an unmoved cell).
	RE::NiTransform             ToShown(RE::TESObjectREFR* a_door);

	struct Mapping
	{
		RE::NiTransform toLinked;      // source side -> linked side
		RE::NiPoint3    sourceCenter;  // middle of the source door panel
		RE::NiPoint3    inward;        // horizontal unit vector pointing through the source door
		float           yawDelta = 0;  // how much a heading turns when mapped
		float           halfWidth = 0; // half the doorway's width
		float           halfDepth = 0; // half the door's thickness: a city gate's is a step's worth
		float           halfHeight = 0;
	};

	// Throws if a door has no 3D or no teleport marker.
	Mapping Compute(const Manager::Active& a_portal);
	// Nothing while a door of the pair has no 3D: loading, or unloaded under a portal that is about
	// to be let go. Every frame's work on a door pair waits for both doors this way.
	std::optional<Mapping> TryCompute(const Manager::Active& a_portal);

	// A point against a mapping's doorway, in the source side's coordinates.
	struct At
	{
		float depth;  // > 0: beyond the door plane, the linked side
		float side;
		float up;  // above the doorway's bottom
	};
	[[nodiscard]] At Locate(const Mapping& a_mapping, const RE::NiPoint3& a_point);
	// Within the opening, seen along the door's normal (a little below its bottom too: a thing on
	// the floor of the threshold).
	[[nodiscard]] bool InOpening(const Mapping& a_mapping, const At& a_at);

	// Some interiors are a little turned against the outside they belong to (the doors' markers
	// don't quite agree); the player can correct that by hand (the in-game menu). The correction
	// belongs to the pair and is stored under one of its doors, the outdoor one where there is
	// one: degrees the inside is turned around its door. The mod's own in SeamlessSkyrim_Doors.ini,
	// the player's in SeamlessSkyrim_Doors_User.ini, which replaces all of a door's shipped settings.
	[[nodiscard]] RE::TESObjectREFR* CorrectionDoor(RE::TESObjectREFR* a_source, RE::TESObjectREFR* a_linked);
	// The same by IDs and the sides' kinds: the linked door needn't be loaded.
	[[nodiscard]] RE::FormID CorrectionDoor(RE::FormID a_source, bool a_sourceOutdoors, RE::FormID a_linked, bool a_linkedOutdoors);
	[[nodiscard]] float              Correction(RE::FormID a_door);
	void                             SetCorrection(RE::FormID a_door, float a_degrees);
	// Everything the menu sets for the pair (turn, shift, hinge, window, hidden objects and the switches)
	// at once: the menu applies each live and keeps it only on "Save for this door", so trying a setting out
	// doesn't change the file.
	// a_other: the pair's other door. Each side can have a window of its own, stored under its door.
	void                             SaveCorrection(RE::FormID a_door, RE::FormID a_other);
	// Back to the built-in settings, both sides; kept only by SaveCorrection, like any change.
	void                             ResetAllForDoor(RE::FormID a_door, RE::FormID a_other);
	// The inside moved against the outside, in the outdoor door's frame: x to the right (seen
	// walking in), y further in, z up; in game units. Stored with the turn. Up, without a height of the
	// pair's own (0), as far as makes the floors meet (MeetFloors).
	[[nodiscard]] RE::NiPoint3       Shift(RE::FormID a_door);
	void                             SetShift(RE::FormID a_door, const RE::NiPoint3& a_shift);

	// A pair's panels are mapped middle on middle, which puts the floors on one another only where
	// both stand in their floor alike. Many don't: Cracked Tusk Keep's street door is sunk into the
	// ground, and from inside one looked under the street, 50 units up. Measured once a session with
	// both sides loaded, before the pair is first merged; true then: a mapping computed before is out of
	// date. Not a gate's pair: its two sides are fitted by their size (Compute).
	bool MeetFloors(const Manager::Active& a_portal);
	// Diagnostics: what was measured for the pair of this CorrectionDoor, null before.
	[[nodiscard]] json DescribeFloors(RE::FormID a_key);
	// The doorway's middle on the floor of a_door's side if the pair's floors were made to meet, else
	// the panel's middle: the point that stays when a side is drawn larger.
	[[nodiscard]] RE::NiPoint3 Pivot(RE::TESObjectREFR* a_door, RE::TESObjectREFR* a_linked);

	// Per-portal window frame, shape polygon, and far-side rock clipping (Native renderer).
	enum class PortalShape : int
	{
		kRectangle = 0,
		kArch = 1,
		kOval = 2,
		kCustom = 3,
		kFreeform = 4  // 7 freely movable vertices (auto-convex-hulled)
	};

	struct WindowTune
	{
		float       frameX = 0.0f;       // sideways in frame (-500..500)
		float       frameY = 0.0f;       // deeper/closer in frame (-800..800)
		float       frameZ = 0.0f;       // up/down (-400..400)
		float       frameYaw = 0.0f;     // degrees (-60..60)
		float       framePitch = 0.0f;   // forward/backward tilt degrees (-60..60)
		float       leftDelta = 0.0f;    // edge expansion (-250..400)
		float       rightDelta = 0.0f;
		float       topDelta = 0.0f;
		float       bottomDelta = 0.0f;
		PortalShape shape = PortalShape::kRectangle;
		float       topLeftCut = 0.0f;     // 0..0.95
		float       topRightCut = 0.0f;    // 0..0.95
		float       bottomLeftCut = 0.0f;  // 0..0.95
		float       bottomRightCut = 0.0f; // 0..0.95
		float       farClipExtra = 0.0f;   // 0..400 (slices blocking exterior rocks)
		bool        freeformInit = false;
		float       ptU[7]{};              // normalized [-1.8..+1.8] relative to halfWidth
		float       ptV[7]{};              // normalized [-1.8..+1.8] relative to halfHeight

		[[nodiscard]] bool IsDefault() const
		{
			return frameX == 0.0f && frameY == 0.0f && frameZ == 0.0f && frameYaw == 0.0f && framePitch == 0.0f &&
			       leftDelta == 0.0f && rightDelta == 0.0f && topDelta == 0.0f && bottomDelta == 0.0f &&
			       shape == PortalShape::kRectangle && topLeftCut == 0.0f && topRightCut == 0.0f &&
			       bottomLeftCut == 0.0f && bottomRightCut == 0.0f && farClipExtra == 0.0f && !freeformInit;
		}
	};

	// Seed the 7 freeform control points from a preset: 0=oval/circle, 1=arch, 2=rectangle/octagon.
	void                                  SeedFreeformPoints(WindowTune& a_tune, int a_preset);
	[[nodiscard]] WindowTune              Window(RE::FormID a_door);
	void                                  SetWindow(RE::FormID a_door, const WindowTune& a_tune);
	// Per-side overrides so outside & inside of the same cave can have completely different shapes.
	[[nodiscard]] bool                    HasSeparateSideWindow(RE::FormID a_source);
	[[nodiscard]] WindowTune              SideWindow(RE::FormID a_source, RE::FormID a_key);
	void                                  SetSeparateSideWindow(RE::FormID a_source, RE::FormID a_key, bool a_separate);
	void                                  SetSideWindow(RE::FormID a_source, RE::FormID a_key, const WindowTune& a_tune);
	// Returns the opposite side's window mirrored onto the current side (for 1-click Copy from other side).
	[[nodiscard]] WindowTune              MirroredOtherSideWindow(RE::FormID a_otherSource, RE::FormID a_key);
	// Build the final world-space doorway shape (polygon + frame shifts + far-side clip margin).
	[[nodiscard]] ::Render::Doorway::Door BuildDoorwayShape(const Mapping& a_mapping, RE::FormID a_source, RE::FormID a_key, bool a_shut, bool a_cameraInside);

	// Per-portal hidden blocking objects (rocks/plugs hidden while this portal is active).
	[[nodiscard]] std::vector<RE::FormID> HiddenObjects(RE::FormID a_door);
	void                                  AddHiddenObject(RE::FormID a_door, RE::FormID a_ref);
	void                                  RemoveHiddenObject(RE::FormID a_door, RE::FormID a_ref);
	void                                  ClearHiddenObjects(RE::FormID a_door);

	// Per-portal protected occluding objects (rocks/arches left uncut so they naturally occlude the portal).
	[[nodiscard]] std::vector<RE::FormID> ProtectedObjects(RE::FormID a_door);
	void                                  AddProtectedObject(RE::FormID a_door, RE::FormID a_ref);
	void                                  RemoveProtectedObject(RE::FormID a_door, RE::FormID a_ref);
	void                                  ClearProtectedObjects(RE::FormID a_door);

	// Open cave (AutoLoadDoor) global auto-fit settings.
	[[nodiscard]] bool  IsAutoCave(RE::TESObjectREFR* a_door);
	void                SetCaveInsetPercent(float a_percent);
	[[nodiscard]] float CaveInsetPercent();
	void                SetCaveWidthScale(float a_scale);
	[[nodiscard]] float CaveWidthScale();
	void                SetCaveHeightScale(float a_scale);
	[[nodiscard]] float CaveHeightScale();
	void                InvalidateAutoCaves();

	// How far the pair's door leaves turn, fully open (the menu, stored with the correction): less
	// where the wall beside the doorway is closer than a leaf is wide, or the leaf ends up in it.
	constexpr float     kSwingDegrees = 95.0f;
	[[nodiscard]] float SwingDegrees(RE::FormID a_door);
	void                SetSwingDegrees(RE::FormID a_door, float a_degrees);

	// Where the pair's door leaves stand open (the menu, stored with the correction), in game units,
	// moved as far as they have swung: the door on the player's side swings into the other side's
	// frame, made for the other door, and can stand in it.
	struct LeafShift
	{
		float middle = 0.0f;   // each leaf from its hinge towards the doorway's middle
		float further = 0.0f;  // into the side the door opens into
	};
	[[nodiscard]] LeafShift LeavesShifted(RE::FormID a_door);
	void                    SetLeavesShifted(RE::FormID a_door, const LeafShift& a_shift);

	// The pair's portal switched off (the menu, stored with the correction): an ordinary door
	// again, with its loading screen. Either door of the pair may be passed.
	[[nodiscard]] bool PortalOff(RE::FormID a_door);
	void               SetPortalOff(RE::FormID a_door, bool a_off);

	// A door that is climbed, not walked through, so it never is a portal: one lying in a floor or a
	// ceiling (a trapdoor, a hatch, a floor grate), a ladder, or one whose far door hangs out of reach
	// of who stands before it. Told from the base object's bounds as the reference is placed, so an
	// unloaded door (the far end of a pair) is told as well. Asked of both ends of a pair.
	[[nodiscard]] bool IsClimbed(RE::TESObjectREFR* a_door);

	// A door's panel and the floor in front of it, by the reference alone: loaded or not, for every door
	// of the load order. In its cell's own coordinates.
	struct Standing
	{
		RE::NiPoint3 middle;  // of the panel
		float        halfHeight = 0.0f;
		RE::NiPoint3 arrival;  // where the pair's other door lets people out: on the floor, mostly near by
	};
	// The model may have to be read from disk.
	[[nodiscard]] Standing StandingOf(RE::TESObjectREFR* a_door);

	// Which way the pair's door opens (the menu, stored with the correction): outwards, into the
	// street, unless set to open inwards (between two interiors "outwards" is the correction
	// door's side). The same seen from either side. SwingingDoor: of the two doors standing in the
	// doorway, the one in the space it opens into. A house door's pair shows only the player's side's
	// door, swung into that space; a city gate swings that one, the other hidden while it is open.
	[[nodiscard]] bool       OpensInward(RE::FormID a_door);
	void                     SetOpensInward(RE::FormID a_door, bool a_inward);
	[[nodiscard]] RE::FormID SwingingDoor(RE::FormID a_source, bool a_sourceOutdoors, RE::FormID a_linked, bool a_linkedOutdoors);

	// Door drive (DoorDriveApi.h): the pair pushed open from one side swings into the
	// space of a_into (one of the pair's doors) until cleared, whatever OpensInward says. Pushed
	// from either side, a door opens away from whoever pushes it. a_into 0 clears.
	void                     LatchSwing(RE::FormID a_door, RE::FormID a_linked, RE::FormID a_into);
	[[nodiscard]] RE::FormID LatchedSwing(RE::FormID a_door, RE::FormID a_linked);

	// Door drive: each leaf of the door as it stands closed, in world space (where the door is
	// drawn): its hinge edge and its free edge at the leaf's middle height.
	struct LeafEdge
	{
		RE::NiPoint3 hinge;
		RE::NiPoint3 freeEnd;
		float        halfHeight = 0.0f;
		float        halfThickness = 0.0f;
	};
	[[nodiscard]] std::vector<LeafEdge> LeafEdges(RE::TESObjectREFR* a_door);

	// The door at the other end of a_door (a door with or without its 3D) if the pair can be a
	// doorway to walk through, going by the two references alone. From any thread.
	[[nodiscard]] RE::NiPointer<RE::TESObjectREFR> DoorwayTo(RE::TESObjectREFR* a_door);

	// The pair's two doors made to hinge on the same jamb. Where the other side's door is hung the
	// other way (both hinged on the right, each seen walking through it), the one that isn't the
	// correction door is mirrored and swings around its leaf's other end (Swing, LeafEdges), so the
	// door doesn't jump across the doorway as the player crosses and the door drawn changes. Single
	// leaves only. Main thread, before the pair swings: mostly done already as the doors' 3D was
	// loaded (InstallCloneHook), cheap then.
	void MatchHinges(const Manager::Active& a_portal);
	// Tests: the 3Ds mirrored right now. It has to go down again as doors unload.
	[[nodiscard]] std::size_t MirroredDoors();
	// The pair hinges on the other jamb (the menu, stored with the correction): each of its doors
	// swings around the other end than MatchHinges left it, mirrored or not to suit. Where the two
	// are hung on opposite jambs, this picks which of them is the mirrored one. A door whose hinge
	// can't be told from its mesh (double doors, an unanimated one without a clear handle) only
	// swings around its other end: for a hinge guessed wrong.
	[[nodiscard]] bool HingeSwapped(RE::FormID a_door);
	void               SetHingeSwapped(RE::FormID a_door, bool a_swapped);

	// The pair's doorway stands open whatever the player's distance (the menu, stored with the
	// correction), shown by its picture while the space behind isn't there (Snapshot).
	[[nodiscard]] bool                    AlwaysOpen(RE::FormID a_door);
	void                                  SetAlwaysOpen(RE::FormID a_door, bool a_open);
	[[nodiscard]] std::vector<RE::FormID> AlwaysOpenDoors();

	// A city gate shows its doorway picture while the city behind isn't there; before it has one,
	// with this set (the menu, stored with the correction), the plain colour. Without it the
	// gateway shows the player's own worldspace then, which in most cities holds a simple copy of
	// the other side (Whiterun's, Riften's houses); Solitude's gatehouse is walled up behind its
	// gate on both sides.
	[[nodiscard]] bool PictureFromAfar(RE::FormID a_door);
	void               SetPictureFromAfar(RE::FormID a_door, bool a_picture);

	// A door standing open for a portal: its collision off (the collision objects sit on child
	// nodes of the door's 3D, so each one is switched) and optionally its panel not drawn.
	// a_passable: its bodies out of the Havok world as well. The layer change leaves a city gate
	// solid, which is right only while there is nothing to walk through to.
	// a_solid: its collision kept (a doorway shown open before the space behind it is there).
	struct OpenState
	{
		RE::FormID door = 0;
		bool       hidden = false;
		bool       passable = false;
		bool       solid = false;
	};
	void Open(RE::TESObjectREFR* a_door, OpenState& a_state, bool a_hide, bool a_passable = false, bool a_solid = false);
	void Close(OpenState& a_state);
	// Before and after a load of a save: the bodies of passable doors are put back once it is done, into
	// the doors that still have the same 3D. While a load begins, the Havok world only queues what is
	// added (ENGINE.md): the engine let go of the door first, and its bodies then stood in the gateway,
	// seen by nobody, for the rest of the session.
	void HoldBodiesForLoad();
	void PutBodiesBackAfterLoad();

	// Main thread: how far open (Swing's a_amount) the door's own animation has it at swing progress
	// a_t (0 shut .. 1 open; shutting runs it down), opening or shutting, and how long each takes: a door the portal swings moves
	// as the game moves it. The game plays its "Open" and "Close", not one backwards.
	[[nodiscard]] float SwingAmount(RE::TESObjectREFR* a_door, float a_t, bool a_opening);
	[[nodiscard]] float SwingSeconds(RE::TESObjectREFR* a_door, bool a_opening);
	// Main thread: the door's leaves swung open around their hinges, a_amount from 0 (closed) to 1
	// (open), towards a_room (a horizontal world direction: the side it opens into); its frame
	// stays. Placement and everything derived from it keep using the closed door. a_settings: the
	// pair's correction door, whose angle it takes.
	void Swing(RE::TESObjectREFR* a_door, const RE::NiPoint3& a_room, float a_amount, RE::FormID a_settings);
	// Main thread: the panel back where it was.
	void Unswing(RE::FormID a_door);
	// Main thread: with the door's leaves swung (Swing) away from a_viewer, the plane beyond which
	// none of them stands, where the door is drawn: xyz its normal (the side they swing into), w its
	// offset (dot with a point on it). Nothing while they aren't swung, or swing towards a_viewer.
	[[nodiscard]] std::optional<std::array<float, 4>> SwungAwayPlane(RE::TESObjectREFR* a_door, const RE::NiPoint3& a_viewer);
	// Main thread: the shapes of the door's leaves (what Swing turns), into a_out.
	void LeafShapes(RE::TESObjectREFR* a_door, std::vector<const RE::BSGeometry*>& a_out);
	// A leaf of a door swung by Swing, where it stands now (where the door is drawn): an upright box.
	struct LeafBox
	{
		RE::NiPoint3 center;
		RE::NiPoint3 across;  // horizontal unit vector, along its width
		float        halfWidth = 0.0f;
		float        halfThickness = 0.0f;
		float        halfHeight = 0.0f;
	};
	// Main thread: none while it isn't swung.
	[[nodiscard]] std::vector<LeafBox> SwungLeaves(RE::FormID a_door);

	// Main thread, now and then: forgets the measurements of doors whose 3D has gone. The cache holds
	// the 3D it measured, and kept every door ever approached in memory with its mesh.
	void ForgetUnloaded();

	// Main thread: the door is held open by a portal right now.
	[[nodiscard]] bool IsOpen(RE::FormID a_door);
	// Main thread: the door's leaves are turned by Swing (not put back by Unswing).
	[[nodiscard]] bool IsSwung(RE::FormID a_door);
	// Main thread: the door is held open passable (Open), its collision out of the Havok world.
	[[nodiscard]] bool BodiesHidden(RE::FormID a_door);
	// Main thread, tests (Manager::SceneCheck): the door's shapes hidden that no opener hid.
	[[nodiscard]] std::uint32_t HiddenByNoOpener(RE::TESObjectREFR* a_door);

	// Once at startup: doors to be mirrored are, as their 3D is loaded.
	void InstallCloneHook();

	// Once at startup: an open doorway shows no "Open ..." prompt, or "Close ..." when it can be
	// shut (Manager::Prompt). a_nameDoor: a seamless door's prompt names the door ("Open Door"),
	// not where it leads.
	void InstallPromptHook(bool a_nameDoor);

	// Main thread, every frame: has the HUD ask for the prompt again when the door under the
	// crosshair changes what using it does, and takes it off while that door stands open and
	// can't be shut. Returns how often the engine asked for a door's text.
	std::uint32_t UpdatePrompt();
}