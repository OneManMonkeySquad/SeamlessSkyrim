#pragma once

#include "Portal/LightScene.h"
#include "Portal/PortalManager.h"

// The space behind a portal door, which the player is *not* in, kept alive by the engine under
// the portal's private root: attached, its NPCs in high process, its lights in the portal light
// scene, an interior's Havok world stepped by us. Behind an exterior door: the door's cell and
// its loaded neighbours. All engine calls are the ones reversed from TES::SetCurrentCell
// (AE 1.7.104), see docs/ENGINE.md, "Cells and spaces".
namespace Portal
{
	// Bounds that don't follow a subtree moved for a merge. Multibound shapes (BSMultiBoundNode, an
	// interior's rooms, a city's house blocks) keep theirs in world coordinates, and nodes flagged
	// kFixedBound (a cell's node, its land and statics nodes) never recompute theirs: moved, they
	// were culled against where they used to be (a room's walls missing seen from inside it, a
	// street's buildings and ground from indoors).
	class MovedBounds
	{
	public:
		// Before a_root is moved (its local transform set, or its parent's) and updated: its multibounds
		// kept as they are, what they go back to, and its fixed bounds unfixed, so that the update
		// computes them (one update of the whole cell, not a second one to unfix them after).
		void BeforeMove(RE::NiAVObject* a_root);
		void BeforeMoveOne(RE::NiAVObject* a_object);  // for a walk of the caller's own
		// After a_root was moved by a_move and updated: bounds recomputed, and the boxes captured
		// that the scene update didn't move along are moved by hand.
		void Move(RE::NiAVObject* a_root, const RE::NiTransform& a_move);
		// While moved: nodes the engine fixed since (land and statics attached as their cell finished
		// loading) are unfixed too. Their bound, fixed where it was computed, stayed in the moved
		// space after the move back: the land in front of the Bannered Mare, seen from the street,
		// was culled against the inn's own coordinates.
		void Unfix(RE::NiAVObject* a_root);
		// After everything moved is back in place and updated with its bounds still unfixed.
		void Restore();
		[[nodiscard]] std::size_t Multibounds() const { return moved.size(); }
		[[nodiscard]] std::size_t Fixed() const { return fixed.size(); }

	private:
		struct Saved
		{
			RE::NiPointer<RE::BSMultiBoundShape> shape;
			RE::NiPoint3                         center;
			RE::NiPoint3                         size;
			RE::NiMatrix3                        rotation;
		};
		std::vector<Saved>                         moved;
		std::size_t                                unmoved = 0;  // moved[unmoved..]: captured, not moved yet
		std::vector<RE::NiPointer<RE::NiAVObject>> fixed;
	};

	class RemoteCell
	{
	public:
		// Main thread. False if the cell can't be used (current cell, engine-attached, ...).
		// a_toMerge: the cell is merged into the player's space as soon as it is ready, not drawn
		// through the portal pass. a_show: its light scene is the one drawn (Show) from the start;
		// otherwise it is kept attached out of sight until shown. a_radius: how many cells around it
		// come too, outdoors; a_centre: around this place instead (Manager::GateCentre).
		bool Attach(RE::TESObjectCELL* a_cell, bool a_toMerge = false, bool a_show = true, int a_radius = kNeighbourRadius, std::optional<GridPlace> a_centre = {});
		// Called each frame before Attach until it returns true: reads the cells Attach will take
		// from the plugin files, one a frame. Read in the attach itself they were most of its frame
		// (the land outside a city gate just walked through: 24 ms of 38).
		[[nodiscard]] static bool Read(RE::TESObjectCELL* a_cell, int a_radius = kNeighbourRadius, std::optional<GridPlace> a_centre = {});
		// What the cells attached lie around; outdoors only.
		[[nodiscard]] GridPlace Centre() const { return centre; }
		// The worldspace's cell at these coordinates, read from the plugin files if it isn't in memory;
		// null where the files have none (round a city's edge).
		[[nodiscard]] static RE::TESObjectCELL* CellAt(RE::TESWorldSpace* a_world, int a_x, int a_y);
		// Main thread, each frame: lets go of the references CellAt holds once their attach has been.
		static void ReleaseAppliedRefs();
		// Main thread: this space's light scene becomes the one drawn and lit (LightScene::Show).
		void Show();
		[[nodiscard]] bool Shown() const { return LightScene::Shown(scene.get()); }
		// The light scene this space's lights are in (registered or not).
		[[nodiscard]] RE::ShadowSceneNode* Scene() const { return scene.get(); }
		// Merged and not drawn: its cells left out of every cull until shown again (a room merged
		// beside the shown one whose doorway is no longer among those shown). Release shows it.
		void SetParked(bool a_parked);
		[[nodiscard]] bool Parked() const { return !parked.empty(); }
		// Set by the manager every frame for a kept space nobody can see: once loaded, Update leaves
		// its Havok world unstepped and its lights unanimated and not taken in (see Update).
		void SetPaused(bool a_paused) { paused = a_paused; }
		[[nodiscard]] bool Paused() const { return paused; }
		// a_handOver: the player is about to arrive in these (exterior) cells. They are given to
		// the engine attached, under its own root, instead of detached: the arrival's grid update
		// attaches only cells that are merely loaded (ID 13317 attaches kUnattached cells only), and attaching the
		// same cells again was most of the frame of walking out.
		void Release(bool a_handOver = false);

		// Per frame while attached: adopt late-created lights, pick the world to step, track readiness.
		void Update(float a_delta);

		// Once at startup: step the remote cell's Havok world inside the engine's step job.
		// a_enabled false: the hook is installed but never steps a second world.
		static void InstallStepHook(bool a_enabled);
		// Once at startup: the arrival's grid check accepts the cells handed over (Release), and the
		// engine's buffer of recent interiors doesn't unload a cell held attached (Holds).
		static void InstallGridHook();
		// Main thread: a_cell is attached by one of the spaces behind a door.
		[[nodiscard]] static bool Holds(const RE::TESObjectCELL* a_cell);
		static inline bool stepEnabled = true;
		// false: a room's world is stepped on the main thread at the end of the frame instead
		// (StepAtEndOfFrame), for setups where a second world in the step job deadlocks. A street's
		// is stepped there either way.
		static inline bool stepInJob = true;
		// Wait before a just-left exterior is drawn behind the door (settable from the bridge).
		static inline float kQuietSecondsLeftCell = 0.3f;
		// The street seen from indoors: its people raised to the high process and its world stepped
		// (end of frame only). Unstepped, they hung in a falling pose and moved in a jump every few
		// seconds. ([Portals] bStepExteriorFromInside; the long frames after walking out, 100-200 ms
		// about every other time, happen with and without it: measured alternating, 8 round trips.)
		static inline bool stepExterior = true;
		// Actor::MoveToHigh (ID 37621), but not for someone already in the high process: there it
		// looks up again what their hands hold and passes over bows and crossbows (ID 16091, kind
		// 0x20). An archer fighting as the player crossed drew their bow and never let an arrow go.
		static void RaiseToHigh(RE::Actor* a_actor);
		// [Portals] bHandOverStreet (see Release).
		static inline bool handOverStreet = true;
		// Walking from a street into a building: set by the crossing for its teleport, the engine's
		// grid cells then stay attached (GridDetachHook) and the street attached behind the door come
		// through takes them as they are (Attach). The engine detached all of them (uGridsToLoad
		// squared, 25) and the nine round the door were attached again a few frames later: 18 ms
		// and 19 ms of the frame of walking in, and each reference's detach and attach event to
		// every mod listening (DynDOLOD: most of that time). Walking out again, the engine attached
		// the other sixteen anew.
		static inline bool keepGridOnEntry = false;
		// Through a city gate: set by the crossing for its teleport to the cell of the gate walked
		// through. The change of worldspace (TES::SetWorldSpace) neither detaches the cells round it,
		// as many as the view back shows (keepGateRadius), nor lets go of the 3D of their large
		// references (GateSideDetachHook, GateSideLargeRefHook), and that view takes them as they are.
		// Taken half apart, they were purged and read from the files again: the player was held in
		// the gate for ~4 s walking back.
		static inline RE::TESObjectCELL* keepGateSide = nullptr;
		static inline int                keepGateRadius = 0;
		static inline GridPlace          keepGateCentre{};  // what they lie around
		// Set by the crossing through a merged gate for its teleport: the engine sets the player's grid
		// up around this place, not the player's, so that the side entered keeps the cells it was shown with.
		static inline std::optional<GridPlace> arrivalCentre;
		// The change of worldspace also takes the large references standing outside those cells out of the
		// world, one body after the other: 24 ms of the frame of walking into Riften. Set by the crossing
		// for its teleport, they go once the gate doesn't show that side any more (LetGoLargeRefs), as the
		// engine lets go of some itself when the player walks away from them.
		static inline bool deferLargeRefs = false;
		// End of a frame: a few of them. True if any went: they are waiting to be deleted.
		static bool LetGoLargeRefs();
		// Another crossing begins: those of the worldspace gone back to stay, the others go now.
		static void SettleLargeRefs(const RE::TESWorldSpace* a_to);
		// End of frame: logs how many cells the engine meant to unload meanwhile. A line for each of a
		// gate's 25 cells made the crossing's frame a millisecond or two longer.
		static void TellKept();
		static void                      TakeGateSideLights();
		// From one worldspace into another, before the teleport: the world scene's portal graph becomes
		// that of the cells handed over. The engine's attach of a cell installs it, and with all of them
		// attached there is none: the scene kept the graph of the worldspace left, whose people and loose
		// things alone were drawn. Before the teleport, which makes the entered cells' lights anew: a
		// change of graph drops them all.
		static void                      InstallHandedGraph();
		// Those cells until a street takes them; DropKeptGrid detaches what none took.
		[[nodiscard]] static bool GridKept() { return !keptGrid.empty(); }
		static void               DropKeptGrid();
		// The street's lights change scene with it (LightScene::Take): before the teleport into a
		// building they come out of the world scene (which the teleport empties), and the street
		// attached behind the door takes its cells' (Attach); after the teleport out, the ones
		// Release took from our scene go into the world's.
		// The interior on the other side of a crossing stays attached as well.
		// Walking out: set by the crossing for its teleport; the engine's detach of the interior
		// (ID 13317 + 0x82) and the demotion of its actors (+0x1F3) are skipped, and the space attached
		// behind the door come out of takes the cell as it is (Attach).
		// Walking in: Release hands the room to the engine attached (a_handOver), and the engine's
		// attach of the cell it makes the player's (TES::SetCurrentCell + 0x66B, + 0x6AA) only does
		// what a cell already attached still needs (RoomAttachHook).
		// Detached and attached again by the engine and by us, each of its references' events went
		// to every mod's sink twice per crossing and its lights were made anew.
		static inline bool keepInteriorOnExit = false;
		static inline bool keepInterior = true;    // diagnostics (travel_options)
		// The first walk out after loading a game indoors sets the grid up anew and attaches the
		// cells beyond the nine the street hands over: ~20 ms of the crossing's frame, most of it
		// other mods' work on each reference's attach (DynDOLOD). Set by the crossing for its
		// teleport: those on the grid's edge are attached one a frame afterwards
		// (AttachDeferredGrid), nearest first; the distant land stands in for them meanwhile.
		static inline bool deferGridEdge = false;
		static inline bool deferGrid = true;  // diagnostics (travel_options)
		// One cell a frame; a_all: every one now (another crossing begins).
		static void AttachDeferredGrid(bool a_all);
		// A save loaded or a loading screen: the grid is set up anew by the engine.
		static void ForgetDeferredGrid();
		// Outdoor cells let go of while the player stays in a space they aren't part of: detached one a
		// frame, hanging in no scene until then. All 25 behind a city gate, detached in the frame another
		// door came nearer, were a hitch of 30 ms.
		// a_all: every one now, before anything that attaches outdoor cells or loads them anew.
		static void DetachLeaving(bool a_all);
		static inline bool spreadDetach = true;  // diagnostics (travel_options): off, all at once
		// After the teleport: a room handed over that the engine never took is given back detached.
		static void ReturnHandedRoom();
		static inline bool moveLights = true;  // diagnostics (travel_options): off, lights are made anew
		static void TakeStreetLights();
		static void GiveStreetLights();
		static void GiveEnteredLights();  // through a city gate, once the graph is installed (enteredLights)
		// Per frame: a few of the lights given back walk the world scene again (LightScene::Refresh).
		static void RefreshStreetLights();
		// The engine queues each light moved in as it was to walk once more, all of them in the frame of
		// the crossing: ~4 ms for Whiterun's 38. Taken out of that queue, they walk a few a frame.
		static void SpreadRefresh(RE::BSTArray<RE::NiPointer<RE::BSLight>>& a_queue);
		static void StepAtEndOfFrame();

		// Diagnostics: the cached render passes of the remote cells' shapes; a_drop forgets the
		// lists that hold passes already returned to the pool.
		nlohmann::json RenderPasses(bool a_drop);
		// Diagnostics (bridge command portal_debug): bit mask of attach steps to leave out.
		static inline std::uint32_t debugSkip = 0;
		// Testing ([Portals] iSlowLoadMs): a space counts as loaded only this long after it was
		// attached, as on a slow computer, to see what the doorway does meanwhile.
		static inline int slowLoadMs = 0;

		// Read by the step job, written on the main thread; the lock keeps a release from
		// detaching a cell while its world is being stepped. One entry per space kept attached, by
		// its door's cell (a RemoteCell is moved between the manager's slots, the cell stays).
		static inline std::mutex                                                    stepLock;
		static inline std::vector<std::pair<const RE::TESObjectCELL*, RE::bhkWorld*>> stepWorlds;
		static inline std::atomic<std::uint64_t>                                    steppedFrames = 0;
		// Diagnostics, of the last frame: people of other spaces whose ragdolls were driven at its end.
		static inline std::atomic<int> drivenRagdolls = 0;
		// Diagnostics: the world the engine itself stepped last, the player's.
		static inline std::atomic<const RE::bhkWorld*> engineStepped = nullptr;

		[[nodiscard]] bool               Attached() const { return !cells.empty(); }
		[[nodiscard]] bool               Healthy() const;
		// All references' 3D finished loading once since the attach. Before that, loader threads are
		// still building geometry and shader properties, and drawing it from the portal pass crashed.
		[[nodiscard]] bool               FullyLoaded() const;
		// How much of that has loaded, 0 to 1.
		[[nodiscard]] float              Progress() const { return mostQueued ? 1.0f - static_cast<float>(lastQueued) / static_cast<float>(mostQueued) : 0.0f; }
		// This frame's Update showed every reference of every cell at full fade (still loading).
		[[nodiscard]] bool               FadeForced() const { return fadeForced; }
		[[nodiscard]] bool               Whole() const { return whole; }
		// The cell the portal door leads into (the neighbours only fill the view).
		[[nodiscard]] RE::TESObjectCELL* Cell() const { return cells.empty() ? nullptr : cells.front(); }
		[[nodiscard]] RE::NiAVObject*    Cell3D() const;
		[[nodiscard]] const std::vector<RE::TESObjectCELL*>& Cells() const { return cells; }

		json Describe() const;

		// Render-merge: hang the remote cells into the world scene, moved so that the far door
		// coincides with the near one, to be drawn by the game's main pass.
		// Where: a_placement.toSource, which follows from the door pair the space is seen through
		// and that pair's hand corrections. The space remembers those with its place, so whoever
		// shows it next (through another of its doors, as the shown room or beside it) can tell
		// that it stands somewhere else.
		struct Placement
		{
			RE::NiTransform toSource;
			RE::FormID      sourceDoor = 0;
			float           turn = 0.0f;
			RE::NiPoint3    shift;

			[[nodiscard]] bool SamePlace(const Placement& a_other) const { return sourceDoor == a_other.sourceDoor && turn == a_other.turn && shift == a_other.shift; }
		};
		// a_parent: where the cells hang; null: beside the player's cell (the world scene's objects
		// root). An interior draws only what hangs in its own 3D (Manager's InteriorBranch).
		json Merge(const Placement& a_placement, RE::NiNode* a_parent = nullptr);
		// Merged: the cells placed anew (a door correction changed while looking at them, or the
		// space is now seen through another of its doors). a_parent: hung into an interior, the node
		// they hang in now (Manager's InteriorBranch of the door).
		void Remap(const Placement& a_placement, RE::NiNode* a_parent = nullptr);
		// Merged: back under its own root where it was attached, still attached. A room kept while the
		// player is in another building is merged again when they are back in its street.
		void Unmerge();
		[[nodiscard]] const Placement& Placed() const { return placed; }
		// Merged, for walking into the room without leaving the world: copies of its fixed collision
		// (walls, floors, furniture) put into a_world where its 3D is drawn (a_toSource). The originals
		// stay in the room's own world, under its NPCs. a_skip: a reference left out (its door, open).
		// Replaces any copies made before.
		// a_doorCenter, a_inward: the room's door and the direction into the room, in the room's
		// coordinates; what lies wholly behind that door (the box behind it) is left out.
		void MergeCollision(const RE::NiTransform& a_toSource, RE::bhkWorld* a_world, RE::FormID a_skip, const RE::NiPoint3& a_doorCenter, const RE::NiPoint3& a_inward);
		void UnmergeCollision();
		[[nodiscard]] bool CollisionMerged() const { return !mergedBodies.empty(); }
		// The copies that stand across the room's doorway (its wall with the doorway in it, which
		// also holds the box behind the door) taken out of the world while the player passes
		// through: walked out of the room, the box's inner wall stopped them just outside the door.
		void SetDoorwayPiecesPresent(bool a_present);
		// A city gate: the cells of both worldspaces share one Havok world, and the other one's
		// buildings stand in the player's way at the gate (Tamriel's gatehouse has a raised floor
		// where Whiterun's passage is). Bodies of the attached cells near the doorway, on the
		// player's side of it (a_inward points away from the player), out of the world until
		// RestorePassage (Release does it too).
		void ClearPassage(const RE::NiPoint3& a_center, const RE::NiPoint3& a_inward, float a_halfWidth, float a_halfHeight);
		void RestorePassage();
		// Before a load of a save (Doors::HoldBodiesForLoad): not put back, the engine does when it
		// attaches their cells again.
		void ForgetPassage();
		// Per frame while the room's collision is copied: the player and the room's people are in
		// different Havok worlds and walked through each other. Each gets a stand-in in the other's
		// world (a copy of one of its body's bones, kept where that bone is, mapped), which the other
		// side's character controllers bump into. a_world: the player's.
		void UpdateStandIns(const RE::NiTransform& a_toSource, RE::bhkWorld* a_world);
		void ClearStandIns();
		// Per frame while merged: the bodies of whoever has just gone limp here (killed, knocked down)
		// go from where they are drawn to the space's own coordinates.
		void SettleLimp();
		struct StandIn
		{
			RE::NiPointer<RE::bhkRigidBody> copy;
			RE::NiPointer<RE::bhkRigidBody> original;  // the bone body it follows
		};
		bool merged = false;
		// The manager's, for a space kept out of sight behind a door: the space that door is in (an
		// interior's cell, or a worldspace for its outdoors), and how long that space has been neither
		// the player's nor shown behind the door they came in through.
		RE::FormID keptBehind = 0;
		float      keptAway = 0.0f;
		// Collision objects switched to "visual only" while merged (see Merge), with their flags and
		// whether their body was asleep then (see Unmerge).
		// The collision object is kept as it was stilled: the one Pristine recorded, given its flags
		// back even if the node has another by then.
		struct Stilled
		{
			RE::NiPointer<RE::NiAVObject>           object;
			RE::NiPointer<RE::bhkNiCollisionObject> collision;
			std::uint32_t                           flags;
			bool                                    asleep;
		};
		std::vector<Stilled> stilledClutter;
		void                 Still(RE::NiAVObject* a_object, RE::bhkNiCollisionObject* a_collision);
		void                 StillUnder(RE::NiAVObject* a_root);
		void                 StillOne(const RE::NiAVObject* a_root, RE::NiAVObject* a_object);
		// The persistent references' nodes hung beside the cells (AdoptPersistent) into the cells they
		// stand in, to be merged, culled and listed with them: a city seen through its gate is mostly
		// these. Before the merge, and now and then while merged, for the ones loaded since; the end of
		// the merge puts them back.
		void HangPersistentInCells();
		// A street merged into the interior walked into: the land and statics of the cells beyond the
		// nine (outer, the sky cell with the large references among them), hung under a_root, which the
		// caller moves with the street. The engine leaves out the distant land wherever a cell is
		// attached: with neither, trees, houses and rocks were missing from the first cell beyond on.
		void ShowOuter(RE::NiNode* a_root);
		// Back into their cells; a_root back in its place and updated before.
		void HideOuter();
		[[nodiscard]] const RE::NiPointer<RE::NiNode>& OuterShown() const { return outerShown; }
		// The people and the loose things of a cell hang in two nodes of their own, which the main view
		// leaves out of the cells it goes over: it draws them from a list of its scene's portal graph,
		// and the attach puts them on that of the cell's own worldspace (ENGINE.md, Culling). As long as
		// the cells are merged through a city gate they are on the player's. Each frame: cells come in
		// one by one.
		void ListAlwaysDrawn();
		// A loose thing that came into this space through its doorway (ItemTravel), its collision
		// object made visual only already: it gets a_flags back with the rest.
		void Adopt(RE::NiAVObject* a_object, std::uint32_t a_flags);
		// One that left the same way: no longer this space's to give its flags back, which are returned.
		std::optional<std::uint32_t> Disown(RE::NiAVObject* a_object);

		// New on every attach, unique among all spaces; the renderer starts fresh render state when
		// it changes.
		[[nodiscard]] std::uint32_t Generation() const { return generation; }

		// Exterior cells around the door's (1 = the 3x3 block).
		static constexpr int kNeighbourRadius = 1;
		// As many as the engine keeps around the player (uGridsToLoad): the other side of a city gate
		// merged into the player's, which walking through must find as it was seen.
		[[nodiscard]] static int GridRadius();

	private:
		std::uint32_t                      generation = 0;
		static inline std::uint32_t        lastGeneration = 0;
		RE::NiPointer<RE::ShadowSceneNode> scene;  // the root the cells hang under; see LightScene
		RE::bhkWorld*                      stepping = nullptr;  // this space's entry in stepWorlds
		void                               StepWorld(RE::bhkWorld* a_world);
		static constexpr float kQuietSecondsRequired = 1.5f;
		static constexpr float kQuietSecondsPreloaded = 0.0f;  // drawn the frame it is attached
		static constexpr float kQuietSecondsQueued = 0.1f;     // an interior whose queue was seen filled
		float                  quietRequired = kQuietSecondsRequired;
		GridPlace              centre{};

		static RE::NiAVObject* Cell3D(const RE::TESObjectCELL* a_cell);
		static bool            Attachable(const RE::TESObjectCELL* a_cell);
		void                   AttachOne(RE::TESObjectCELL* a_cell);
		// The worldspace's persistent references that may stand in a_cells: those that do, and every
		// actor (they walk). One pass over the worldspace's persistent cell (thousands of references
		// in a city); a reference placed there later is missed until the next attach.
		struct PersistentCandidates
		{
			std::vector<RE::TESObjectCELL*>              cells;  // the cells they were found for
			std::vector<RE::NiPointer<RE::TESObjectREFR>> refs;    // standing in them then
			std::vector<RE::NiPointer<RE::TESObjectREFR>> actors;  // all of them
		};
		PersistentCandidates persistentCandidates;
		void                 FindPersistent(const std::vector<RE::TESObjectCELL*>& a_cells);
		// FormIDs of the candidates with 3D standing in each of their cells.
		using PersistentByCell = std::unordered_map<const RE::TESObjectCELL*, std::vector<RE::FormID>>;
		// Those without 3D are queued for loading, each once (persistentQueued); returns how many
		// were queued now in a_newlyQueued.
		PersistentByCell               PersistentIn(int& a_newlyQueued);
		std::unordered_set<RE::FormID> persistentQueued;     // since the attach
		std::unordered_set<RE::FormID> persistentLoadTried;  // since the attach: loaded on the main thread, once
		// Returns how many were hung under a_cell anew.
		int                    AdoptPersistent(RE::TESObjectCELL* a_cell, const PersistentByCell& a_persistent);
		float                  persistentCheck = 0.0f;  // seconds until the next round (Update)
		std::size_t            roundNext = 0;           // cells of the round still to be looked over
		PersistentByCell       roundPersistent;         // as found when the round began
		bool                   fadeForced = false;      // every cell's references shown this frame
		// Every cell taken over attached, as the player left it: nothing in it is still to load.
		bool                   whole = false;
		// Merged since the last update: no bound can have been fixed since (UnfixNewBounds).
		bool                   justMerged = false;

		// A street behind a door or a city gate: what the engine's change into it on the way through
		// would read from disk, read beforehand, one piece a frame once the space is ready (Prewarm).
		std::vector<std::pair<std::int16_t, std::int16_t>> prewarmCells;  // the engine's grid around the door's cell
		bool                                               prewarmModel = false;
		RE::TESObjectCELL*                                 prewarmLand = nullptr;  // its land next
		RE::NiPointer<RE::NiNode>                          worldMapClouds;
		static inline RE::NiPointer<RE::NiNode>            handedWorldMapClouds;  // see Release
		void                                               Prewarm();

		// What straddles an interior's portals hangs in one node, which the main view leaves out of the
		// player's cell because the portals cull it. It goes by the node's place, the first (ID 36643).
		// In a cell read into memory before its attach, references can have taken that place: once the
		// player was inside, the node was culled both ways, and the game crashed drawing a pass listed
		// twice (the water of Skybound Watch).
		void SharedGeometryFirst(RE::TESObjectCELL* a_cell);

		// An interior's "always render" objects (BSPortalGraph::alwaysRenderChildren: Mistveil Keep's
		// steps up to the jarl's dais) hang nowhere: the engine culls them one by one from its portal
		// graph, which a remote cell's scene doesn't have. They are hung under a node of their cell's
		// 3D here, as long as the cell is ours (see Release).
		void                                    HangAlwaysRender(RE::TESObjectCELL* a_cell);
		void                                    UnhangAlwaysRender();
		std::vector<RE::NiPointer<RE::NiNode>> alwaysRenderHolders;

		std::vector<RE::TESObjectCELL*> cells;  // [0] = the door's cell
		// Cells beyond the nine still to be attached, one a frame.
		std::vector<std::pair<std::int16_t, std::int16_t>> ringPending;
		// A street walked in from: the rest of the engine's grid, beyond the cells round the door.
		// Attached as the engine left them but hanging in no scene (outerRoot), so neither drawn nor
		// moved with a merge; given back attached on walking out (Release).
		std::vector<RE::TESObjectCELL*> outer;
		RE::NiPointer<RE::NiNode>       outerRoot;
		// ShowOuter: where they hang, and each node with the empty one that keeps its place in the
		// cell. The engine finds those nodes by their slot, for a reference whose 3D comes meanwhile.
		struct OuterNode
		{
			RE::NiPointer<RE::NiNode> cell3D;
			RE::NiPointer<RE::NiNode> node;
			RE::NiPointer<RE::NiNode> standIn;
			std::uint32_t             slot;
		};
		RE::NiPointer<RE::NiNode> outerShown;
		std::vector<OuterNode>    outerNodes;
		// The persistent references standing in them, drawn with the street (see AdoptPersistent).
		RE::NiPointer<RE::NiNode>                  outerPersistent;
		std::vector<RE::NiPointer<RE::NiAVObject>> outerPersistentRefs;
		static inline std::vector<RE::TESObjectCELL*> keptGrid;  // see keepGridOnEntry
		static inline RE::NiPointer<RE::NiNode>       keptRoot;  // their 3D hangs here meanwhile
		static inline std::vector<RE::TESObjectCELL*> leaving;   // see DetachLeaving
		static inline RE::NiPointer<RE::NiNode>       leavingRoot;
		// The street's lights between two scenes (see TakeStreetLights), and those given back to
		// the world scene that have yet to walk it again.
		static inline std::vector<RE::NiPointer<RE::BSLight>> handedLights;
		static inline std::vector<RE::NiPointer<RE::BSLight>> lightsToRefresh;
		// Through a city gate both sides' lights change scene in one trip: those of the side entered.
		static inline std::vector<RE::NiPointer<RE::BSLight>> enteredLights;
		// An interior's lights between two scenes. Its shadow casters go the engine's way (AddLight),
		// which sets their shadow maps up; they keep their culling process.
		static inline std::vector<RE::NiPointer<RE::BSLight>> handedRoomLights;
		static inline std::vector<RE::NiPointer<RE::BSLight>> handedRoomShadowLights;
		static inline RE::TESObjectCELL*                      handedRoom = nullptr;    // see Release
		static inline RE::TESObjectCELL*                      roomTaken = nullptr;     // between the two walk-in hooks
		static void                                           GiveToWorld(std::vector<RE::NiPointer<RE::BSLight>>& a_lights);
		static RE::NiNode*                                    KeptRoot();
		static void                                           TakeRoomLights(RE::ShadowSceneNode* a_scene, const RE::NiAVObject* a_cell3D);
		// The lights of the outer cells, in no scene while the player is indoors.
		std::vector<RE::NiPointer<RE::BSLight>> outerLights;
		// An interior just walked out of: its shadow casters, taken in one per frame rather than all at
		// once (Update). Each builds its shadow maps' culling processes (ID 76551): all four of
		// Belethor's in the frame of arrival were ~4 ms, for a room behind the player's back.
		std::vector<RE::NiPointer<RE::BSLight>> lateLights;
		static bool                     TakeKept(RE::TESObjectCELL* a_cell);
		[[nodiscard]] std::vector<RE::TESObjectCELL*> WithOuter() const;  // cells, then outer
		friend struct GridDetachHook;
		friend struct GateSideDetachHook;
		friend struct WorldLightsClearedHook;
		friend struct InteriorDetachHook;
		friend struct InteriorDemoteHook;
		friend struct RoomAttachHook;
		friend struct RoomFinishHook;
		std::vector<RE::NiPointer<RE::NiAVObject>> parked;  // cells' 3D hidden by SetParked
		bool                                       paused = false;
		std::vector<RE::NiPointer<RE::bhkRigidBody>> mergedBodies;  // see MergeCollision
		MovedBounds             movedBounds;  // the merged cells'
		// The cells Merge moved itself; the others (the engine's, walked in from the street) move
		// with the LOD root (Manager's MergeLOD).
		std::vector<RE::TESObjectCELL*> movedCells;
		// Who moves by animation in them, and where they last were, in the space's coordinates (SettleLimp).
		std::unordered_map<RE::FormID, RE::NiPoint3> animated;
		Placement                       placed;  // while merged
		// Merged into an interior: the nodes holding the cells' portals' shared geometry, hidden (see Merge).
		std::vector<RE::NiPointer<RE::NiNode>> sharedHolders;
		struct Hung
		{
			RE::NiPointer<RE::NiAVObject> node;
			RE::NiPointer<RE::NiNode>     holder;
		};
		std::vector<Hung> hungInCells;  // see HangPersistentInCells
		std::vector<RE::NiPointer<RE::NiAVObject>> listedNodes;  // see ListAlwaysDrawn
		RE::NiPointer<RE::BSPortalGraph>           listedWith;
		std::size_t                                listedCells = 0;  // of cells, from the first
		bool                                   hungIndoors = false;  // Merge was given a parent
		void                    MoveBounds(const RE::NiTransform& a_toSource);

	public:
		// While merged, now and then: see MovedBounds::Unfix.
		void UnfixNewBounds();
		void UnfixNewBounds(const RE::TESObjectCELL* a_cell);

	private:
		void                    RestoreBounds();
		std::vector<RE::NiPointer<RE::bhkRigidBody>> doorwayPieces;  // of mergedBodies, see SetDoorwayPiecesPresent
		RE::bhkWorld*                                mergedWorld = nullptr;
		bool                                         doorwayPiecesPresent = true;
		std::unordered_map<RE::FormID, StandIn> actorStandIns;  // the room's people, in the player's world
		StandIn                                 playerStandIn;  // the player, in the room's world
		// The last cells handed over attached (Release), until the engine has taken them (TellScriptsOfStreet).
		static inline std::vector<RE::TESObjectCELL*> handedOver;
		// Of those, the cells Papyrus hasn't been told of yet (TellScriptsOfStreet).
		static inline std::vector<RE::FormID> scriptsToTell;
		static inline std::size_t             toldOfStreet = 0;
		// Persistent references whose own 3D was ours when the street was let go (Release).
		static inline std::vector<RE::FormID> handedPersistent;
		// Every cell attached by any space behind a door (see Holds).
		static inline std::vector<RE::TESObjectCELL*> held;

	public:
		[[nodiscard]] static const std::vector<RE::TESObjectCELL*>& HandedOver() { return handedOver; }
		// After walking out into cells handed over attached: Papyrus is told of their references as
		// the engine's attach, skipped for them, would have told it (see TellScriptsOfArrival).
		static void TellScriptsOfStreet();
		// Every frame: the next of those cells.
		static void TellScriptsPending();
		static void ForgetScriptsToTell() { scriptsToTell.clear(); }
		// After walking out into a street let go (Release), handed over or the engine's way: the
		// persistent references whose 3D we loaded are hung into their cells as the engine's attach
		// of a cell does, each once its cell is attached.
		static void HangHandedPersistent();
		[[nodiscard]] static bool PersistentToHang() { return !handedPersistent.empty(); }
		// Main thread, a save about to be loaded or the world torn down for the main menu, every space
		// let go: every exterior cell still loaded, not attached and not held by the engine is unloaded.
		static void UnloadDetachedExteriors();
		// Persistent references' 3D hung under our exterior cells (see AttachOne).
		std::vector<RE::NiPointer<RE::NiAVObject>> borrowedPersistent;
		// Bodies ClearPassage took out of the world, and that world.
		std::vector<RE::NiPointer<RE::bhkWorldObject>> passageCleared;
		RE::bhkWorld*                                  passageWorld = nullptr;
		std::chrono::steady_clock::time_point          passageLooked{};  // ClearPassage's last look
		int                adoptedLights = 0;
		// Cells whose land is built in the frames after the attach, one a frame (Update): built in
		// the attach, nine lands were ~10 ms of its frame. The space isn't ready before.
		std::vector<RE::TESObjectCELL*> landPending;
		float              quietSeconds = 0.0f;  // how long the load queues have stayed empty
		int                lastQueued = 0;       // queued references last frame, all cells
		int                mostQueued = 0;       // the most of them so far
		float              stuckSeconds = 0.0f;  // how long that count hasn't moved
		bool               ready = false;        // see FullyLoaded; set once per attach
		std::chrono::steady_clock::time_point attachedAt{};  // see slowLoadMs
		float              readySeconds = 0.0f;  // since ready
		bool               itemsChecked = false;  // CheckLooseItems ran for this attach

		// Loose items lying in the remote cells (weapons, food: inventory objects placed in the
		// world) were missing from the street seen from indoors. Logs which have no 3D (or 3D far
		// from where the item is, i.e. fallen), and loads the 3D of those the engine isn't loading.
		void CheckLooseItems();

		// The street seen from indoors: its loose objects' collision made visual only, as for a
		// merged room (see Merge). Their bodies aren't placed in the Havok world for it; synced from
		// them, weapons and food lying around jumped to the world's origin (Whiterun's centre) a few
		// frames after the street was attached. Restored on release (stilledClutter).
		void StillLooseObjects(RE::TESObjectCELL* a_cell, int& a_stilled, int& a_replaced);

		// An exterior's Havok world is only stepped from indoors once this finds ground under the
		// street's NPCs and loose items (see Update).
		bool  GroundUnderStreet();
		bool  groundFound = false;
		float groundCheck = 0.0f;  // seconds until the next look
	};

	// The scene update of a subtree moved as a whole into the space it is drawn in (a street into a
	// room, a room into a street) or back, without its blend collision objects' part (the bones of
	// people and animals, the weapons they carry: ~500 in Whiterun's market, none of them anything
	// else). A blend object's update (ID 78910) sets its body's
	// transform in Havok from the node (ID 78178) and the broadphase moves the body across the whole
	// world (ID 61802 -> 64680): 80% of the update, ~6 ms of walking in and ~8 ms of walking out
	// for Whiterun's nine cells. The bodies belong where their space is simulated, not where it is
	// drawn; a person's are set from the bones again by their own next update.
	void UpdateMoved(RE::NiAVObject* a_root);
	inline bool moveBodies = false;  // diagnostics (travel_options): the update as it was
	inline bool skipAttached = true;  // diagnostics: false, the grid attaches a cell handed over attached again

	// After moving a_root as a whole: each object's previous transform set to the current one, so
	// the motion vectors don't reach back to where it came from (see RemoteCell.cpp).
	void SettleMotion(RE::NiAVObject* a_root);

	// Every model under a_root shown fully faded in: each BSFadeNode not below another one. The
	// engine fades only those in, a model's own root; walking the shapes inside them too was ~2 ms a
	// frame for the seconds after walking into a building.
	void ShowFadedIn(RE::NiAVObject* a_root);

	// Every bound under a_root computed anew from where its shapes are now, fixed ones included.
	// A scene update leaves them: a city's land, moved into an interior and back, kept the bounds
	// it had there.
	void RecomputeBounds(RE::NiAVObject* a_root);
	// a_into grown to hold a_other too.
	void MergeBound(RE::NiBound& a_into, const RE::NiBound& a_other);
}
