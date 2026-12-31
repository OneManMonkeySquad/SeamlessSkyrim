#include "Portal/MergedCull.h"

#include "Portal/NpcTravel.h"
#include "Portal/PortalManager.h"
#include "Portal/StreetGrass.h"
#include "Render/DoorwayPlanes.h"

#include "Hooks.h"

namespace Portal::MergedCull
{
	namespace
	{
		using Render::Doorway::Plane;
		using Render::Doorway::Side;
		using Render::Doorway::SideOf;

		Mode                mode = Mode::kShapes;
		Mode                streetMode = Mode::kOff;
		std::vector<Room>   rooms;  // main thread, as is the view

		// Shown again after the view; only what was shown before, so the cull never undoes another
		// part's hiding (blockers in the doorway, shapes with stray bones).
		std::vector<RE::NiPointer<RE::NiAVObject>> hidden;
		bool                                       viewOpen = false;

		// The objects to leave alone, and every node above one (those can't be hidden whole).
		std::unordered_set<const RE::NiAVObject*> keep;
		std::unordered_set<const RE::NiAVObject*> aboveKept;

		Plane                  planes[Render::Doorway::kMaxPortalPlanes];
		int                    planeCount = 0;
		std::span<const Plane> current;  // what Classify tests: the doorway's, or a room's seen through portals

		// An interior built of rooms joined by portals (Understone Keep) is culled through them, as
		// the engine does when it is the current cell: the rooms seen through the doorway (or from
		// the room the camera stands in) and on through their portals are drawn, each tested
		// against what is seen of it; the other rooms not at all. Drawn whole within the doorway's
		// view, the keep's halls behind walls cost half the frame.
		bool roomCull = true;
		struct SeenRoom
		{
			const RE::BSMultiBoundRoom* room;
			std::vector<Plane>          planes;   // the door plane (seen through the doorway) and the edges of the last portal seen through
			bool                        several;  // reached more than one way: tested as the rest of the cell
		};
		std::vector<SeenRoom>                     seenRooms;   // this view, the room being culled
		std::vector<const RE::BSMultiBoundRoom*>  graphRooms;  // its cells' rooms; empty: no room is culled
		std::unordered_set<const RE::NiAVObject*> aboveRooms;  // never drawn whole without looking at the rooms below
		constexpr std::size_t                     kMaxRoomVisits = 256;
		std::size_t                               roomVisits = 0;
		std::string                               lastRoomsWhy;
		std::uint32_t                             lastRoomsSeen = 0;
		std::uint32_t                             lastRoomsTotal = 0;

		// A bound this big or this far from the door is no bound of the room as merged (one the
		// engine fixed in the cell's own coordinates and not yet moved, see RemoteCell::MoveBounds):
		// it says nothing, so the node is looked into and a shape left drawn.
		constexpr float kImplausible = 20000.0f;
		RE::NiPoint3    doorCenter;

		// Skinned shapes' bounds follow their bones only loosely; a person is tested as a whole,
		// generously, and never shape by shape.
		constexpr float kPersonRadius = 160.0f;
		constexpr float kPersonCentreHeight = 70.0f;

		struct Stats
		{
			std::uint64_t views = 0;
			std::uint64_t cameraInside = 0;
			std::uint64_t noneSeen = 0;  // everything hidden
			std::uint64_t shapeCulls = 0;
			std::uint32_t lastTested = 0;
			std::uint32_t lastHidden = 0;
			std::string   lastWhy;
			// Last 120 views: CPU time of the whole player view (cull included) and of the cull.
			std::array<float, 120> viewMs{};
			std::array<float, 120> cullMs{};
			std::size_t            index = 0;
		} stats;
		std::chrono::steady_clock::time_point viewStarted;
		float                                 lastCullMs = 0.0f;

		// The rooms of the merged cells (from their portal graphs; a few dozen at most), for
		// RoomCullHook. Compared, never followed. Written and read like mergedCellRoots: no lock.
		std::vector<const RE::NiAVObject*> mergedRooms;

		bool IsMergedRoom(const RE::NiAVObject* a_node)
		{
			return std::ranges::find(mergedRooms, a_node) != mergedRooms.end();
		}

		// The merged cells' 3D. Written by Set on the main thread between views, read by the cull's
		// jobs during one, for every object culled: no lock.
		std::array<const RE::NiAVObject*, 64> mergedCellRoots{};
		std::size_t                           mergedCellRootCount = 0;

		bool IsMergedCellRoot(const RE::NiAVObject* a_node)
		{
			return a_node && std::ranges::find(mergedCellRoots.begin(), mergedCellRoots.begin() + mergedCellRootCount, a_node) != mergedCellRoots.begin() + mergedCellRootCount;
		}

		// A merged cell's root, one of its nodes (actors, statics...) or what hangs directly in one:
		// the main view's cull hands a cell's nodes and what they hold to its jobs (ID 36643), so the
		// cull doesn't always start at the cell's root.
		bool InMergedCell(const RE::NiAVObject* a_object)
		{
			return IsMergedCellRoot(a_object) || (a_object->parent && (IsMergedCellRoot(a_object->parent) || IsMergedCellRoot(a_object->parent->parent)));
		}

		// Set on the thread of a merged room culling the shared geometry of its portals (RoomCullHook).
		thread_local bool cullingShared = false;

		bool UnderMergedCell(const RE::NiAVObject* a_object)
		{
			for (auto* up = a_object->parent; up; up = up->parent) {
				if (IsMergedCellRoot(up)) {
					return true;
				}
			}
			return false;
		}

		// With a street merged into an interior, each casts shadows only in its own light:
		// - The sun's shadow maps are for the street alone (the interior's shapes are drawn without them).
		//   The interior, larger than its house, laid a shadow over the street far beyond the house's own,
		//   which went in one frame on walking out. Its people still cast, as from the house's doorstep.
		// - The interior's lamps stand outside its windows, behind the walls of the house in the street:
		//   those shut out the patch of light a window throws on the floor.
		// Written by Set, read by the cull's jobs, like mergedCellRoots.
		struct Host
		{
			std::vector<const RE::NiAVObject*> above;   // from the node the street hangs in up to the interior's 3D
			std::vector<const RE::NiAVObject*> street;  // what of the street hangs there
			const RE::NiAVObject*              actors = nullptr;
			std::vector<const RE::NiCamera*>   streetLights;  // the shadow maps' cameras, the sun's too
			std::vector<const RE::NiCamera*>   roomLights;
		} host;

		// With a city gate's other side merged in, the world's sun and lamps throw no shadows of it:
		// it has shadow maps of its own (PortalRender's RenderMergedSun). People throw theirs on both
		// sides, as they walk from one to the other. Written by Set, like host.
		struct Gate
		{
			std::vector<const RE::NiAVObject*> cells;  // the other side's
			const RE::NiCamera*                sun = nullptr;
			std::vector<const RE::NiCamera*>   lamps;
		} gate;

		template <class T>
		bool In(const std::vector<const T*>& a_list, const T* a_item)
		{
			return std::ranges::find(a_list, a_item) != a_list.end();
		}

		bool BehindGateFrom(const RE::NiCamera* a_light, const RE::NiAVObject* a_object)
		{
			const bool lamp = In(gate.lamps, a_light);
			if (!lamp && a_light != gate.sun) {
				return false;
			}
			// The sun's cull starts at a cell's nodes, or at what hangs directly in one; a lamp's is
			// handed shapes. Of a cell's nodes the first holds its people.
			const auto* node = a_object;
			for (int level = 0; node->parent && (lamp || level < 2); ++level, node = node->parent) {
				if (In<RE::NiAVObject>(gate.cells, node->parent)) {
					return node != node->parent->GetChildren()[0].get();
				}
			}
			return false;
		}

		bool OtherSpacesLight(const RE::BSCullingProcess* a_process, const RE::NiAVObject* a_object)
		{
			if (gate.sun && BehindGateFrom(a_process->camera, a_object)) {
				return true;
			}
			if (host.above.empty()) {
				return false;
			}
			const RE::NiCamera* camera = a_process->camera;
			if (In(host.roomLights, camera)) {
				// A lamp's cull is handed the shapes it lights one by one (sceneAccumArray).
				for (const auto* up = a_object; up; up = up->parent) {
					if (In(host.street, up)) {
						return true;
					}
				}
				return false;
			}
			if (!In(host.streetLights, camera)) {
				return false;
			}
			// The sun's cull starts at a cell's 3D, at one of its nodes or at what hangs directly in one.
			const auto* top = a_object;
			if (top->parent && !In<RE::NiAVObject>(host.above, top->parent) && !In(host.above, top)) {
				top = top->parent;
			}
			return top->parent && In<RE::NiAVObject>(host.above, top->parent) && !In(host.above, top) && !In(host.street, top) && top != host.actors;
		}

		// What both sides of a merged city gate show alike (Portal::Manager::IsSharedOutdoors) hangs in the
		// player's space, whose occluders shut the gateway too: seen from inside a city the hills outside
		// were missing, with their distant trees standing in the air. Of that, what shows in the gateway is
		// culled against the view only; not the rest, or all the land behind the city's walls is drawn.
		// With the camera through the gate already (third person), the gateway shows the player's space, and
		// those occluders stand between nothing. Written before each view, read by its jobs.
		struct Gateway
		{
			bool                                 merged = false;
			const RE::NiCamera*                  camera = nullptr;  // null: this view doesn't see it
			bool                                 beyond = false;    // the camera is through it
			Plane                                planes[Render::Doorway::kMaxPortalPlanes];
			int                                  planeCount = 0;
			std::array<const RE::NiAVObject*, 2> shared{};
		} gateway;
		// Asked at every level: below an object culled here, the mode is this cull's own.
		thread_local bool askedAbove = false, sharedAbove = false;

		// The main view hands the sky cell to its jobs node by node, like any cell.
		bool IsShared(const RE::NiAVObject* a_object)
		{
			for (int level = 0; a_object && level < 4; ++level, a_object = a_object->parent) {
				if (a_object == gateway.shared[0] || a_object == gateway.shared[1]) {
					return true;
				}
			}
			return false;
		}

		bool ShowsInGateway(const RE::NiAVObject* a_object)
		{
			for (int i = 0; i < gateway.planeCount; ++i) {
				if (SideOf(gateway.planes[i], a_object->worldBound) == Side::kOutside) {
					return false;
				}
			}
			return true;
		}

		// The occlusion planes and boxes of the player's space (the cliffs and walls around a door)
		// know nothing of doorways, and a merged room lies behind them. The per-object cull (ID 76553,
		// BSCullingProcess's Process) tests each object against the process's compound frustum,
		// which holds them (ID 76821): most of the Warrens seen from Markarth's mines wasn't drawn,
		// only its floor by the door and the sky beyond. A merged cell and the nodes in it (the main
		// view hands a cell's nodes to its jobs one by one, ID 36643) are culled ignoring multibounds,
		// which leaves the compound frustum out and tests against the view only; MergedCull itself
		// culls them against the doorway. Until the remote attach stopped changing the world scene's
		// graph, each one emptied the occluder list as a side effect (ENGINE.md, SetPortalGraph),
		// which hid this.
		struct ProcessHook
		{
			static void Thunk(RE::BSCullingProcess* a_process, RE::NiAVObject* a_object, std::int32_t a_alphaGroupIndex)
			{
				using Type = RE::BSCullingProcess::BSCPCullingType;
				if (OtherSpacesLight(a_process, a_object)) {
					return;
				}
				// What straddles a merged room's portals is the room's to cull (RoomCullHook), in the
				// modes it does that in. The walk down the cell reached the same BSPortalSharedNode in
				// some views too (the frames right after Fort Greymoor's prison was merged), and
				// ignoring multibounds it culled the children a second time: their passes went into
				// the view's lists twice, which then ran in a circle (the game froze) or kept freed
				// passes (a crash drawing the sun's shadow map).
				if (!cullingShared && mergedCellRootCount && (a_process->cullMode.get() == Type::kNormal || a_process->cullMode.get() == Type::kIgnoreMultiBounds) &&
					netimmerse_cast<RE::BSPortalSharedNode*>(a_object) && UnderMergedCell(a_object)) {
					return;
				}
				const auto wanted = a_process->cullMode.get();
				if (!mergedCellRootCount || (wanted != Type::kNormal && !askedAbove)) {
					func(a_process, a_object, a_alphaGroupIndex);
					return;
				}
				if (gateway.camera && a_process->camera == gateway.camera) {
					const bool shared = sharedAbove || IsShared(a_object);
					if (shared || (gateway.beyond && !InMergedCell(a_object))) {
						const bool aboveAsked = std::exchange(askedAbove, true), aboveShared = std::exchange(sharedAbove, shared);
						a_process->cullMode = (gateway.beyond && shared) || ShowsInGateway(a_object) ? Type::kIgnoreMultiBounds : Type::kNormal;
						func(a_process, a_object, a_alphaGroupIndex);
						a_process->cullMode = wanted;
						askedAbove = aboveAsked;
						sharedAbove = aboveShared;
						return;
					}
				}
				if (!InMergedCell(a_object)) {
					func(a_process, a_object, a_alphaGroupIndex);
					return;
				}
				a_process->cullMode = Type::kIgnoreMultiBounds;
				func(a_process, a_object, a_alphaGroupIndex);
				a_process->cullMode = wanted;
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};

		// Lamps that shine all around are culled by a class with a Process of its own
		// (BSParabolicCullingProcess): the street's walls and trees put out a room's hearth.
		struct ParabolicProcessHook
		{
			static void Thunk(RE::BSCullingProcess* a_process, RE::NiAVObject* a_object, std::int32_t a_alphaGroupIndex)
			{
				if (!OtherSpacesLight(a_process, a_object)) {
					func(a_process, a_object, a_alphaGroupIndex);
				}
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};

		// An interior built of room bounds (Mistveil Keep) is culled through its portal graph, which
		// the world's scene doesn't have. Merged, the main view (ID 36643) missed two parts of it:
		// - A room's cull (ID 75886) walks into its children only when the culling process's graph
		//   lists the room, or when the process ignores multibounds. Nothing of the room was drawn
		//   but its particles (those come from the light scene, not the cull): the land behind the
		//   house showed through the doorway.
		// - What straddles a portal between two rooms (the great hall's walls) hangs under the
		//   portal's BSPortalSharedNode, in the first child of the cell's sixth node, which the main
		//   view leaves out: the graph culls it through the portals of the rooms seen.
		// For a merged room, kNormal processes ignore multibounds within the room, as the portal
		// pass does throughout (RenderPortal), and the room culls the shared geometry of its
		// portals, each portal from one of its two rooms only (so it is drawn once). Rooms are
		// always drawn (kAlwaysDraw), so every room of the cell gets here in every cull.
		struct RoomCullHook
		{
			static void Thunk(RE::BSMultiBoundRoom* a_room, RE::NiCullingProcess& a_process, std::int32_t a_alphaGroupIndex)
			{
				using Type = RE::BSCullingProcess::BSCPCullingType;
				// The engine's own function reads it as a BSCullingProcess, whichever process it is.
				auto& process = static_cast<RE::BSCullingProcess&>(a_process);
				// Also when ProcessHook has already switched the merged cell to ignoring multibounds:
				// passed on as it was, the room culled its children but not what straddles its
				// portals, and Mistveil Keep's hall stood without walls and ceiling.
				const auto mode = process.cullMode.get();
				if ((mode != Type::kNormal && mode != Type::kIgnoreMultiBounds) || !IsMergedRoom(a_room)) {
					func(a_room, a_process, a_alphaGroupIndex);
					return;
				}
				process.cullMode = Type::kIgnoreMultiBounds;
				func(a_room, a_process, a_alphaGroupIndex);
				for (auto* portal : a_room->portalList) {
					auto* shared = portal ? portal->portalSharedNode.get() : nullptr;
					if (!shared) {
						continue;
					}
					// A room left out by the cull through portals (Walk) has no OnVisible; the room on
					// the portal's other side draws what straddles it then.
					const auto drawn = [](const RE::BSMultiBoundRoom* a_side) { return a_side && IsMergedRoom(a_side) && !a_side->GetAppCulled(); };
					const auto* owner = drawn(portal->entranceRoom) ? portal->entranceRoom : portal->exitRoom;
					if (owner == a_room) {
						static REL::Relocation<void (*)(RE::NiAVObject*, RE::NiCullingProcess&, std::uint32_t)> cull{ REL::RelocationID(68916, 70267) };
						cullingShared = true;
						cull(shared, a_process, static_cast<std::uint32_t>(a_alphaGroupIndex));
						cullingShared = false;
					}
				}
				process.cullMode = mode;
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};

		// Grass and distant trees are drawn in groups (BSMultiStreamInstanceTriShape), each culled by a
		// box of its own. The engine makes that box from the shape's local position alone (AddGroup, ID
		// 76323), in world coordinates only while nothing above the shape is moved: of a street moved
		// into an interior, every group was culled against where it lies outdoors, and no tree or
		// blade of grass was seen. The box is moved as it is tested rather than once at the merge: the
		// engine makes and frees groups all the time, on its LOD job's thread too.
		thread_local const RE::NiTransform* groupsMovedBy = nullptr;

		// Both sides of a merged city gate have grass, and their shapes no bound to be culled by whole.
		enum class Groups
		{
			kAll,
			kInGateway,
			kOutsideGateway,
		};
		thread_local Groups groupsWanted = Groups::kAll;

		bool Wanted(const RE::BSMultiBoundAABB& a_box)
		{
			if (groupsWanted == Groups::kAll) {
				return true;
			}
			const auto sideOf = [&](const Plane& a_plane) { return SideOf(a_plane, a_box.center, a_box.size.Length()); };
			bool       anyOutside = false;
			bool       allInside = true;
			for (int i = 0; i < gateway.planeCount; ++i) {
				const auto s = sideOf(gateway.planes[i]);
				anyOutside |= s == Side::kOutside;
				allInside &= s == Side::kInside;
			}
			return groupsWanted == Groups::kInGateway ? !anyOutside : !allInside;
		}

		struct GroupBoxHook
		{
			static bool Thunk(const RE::BSMultiBoundAABB* a_box, const RE::NiFrustumPlanes& a_planes)
			{
				if (!groupsMovedBy) {
					return func(a_box, a_planes) && Wanted(*a_box);
				}
				// A copy: another cull may be testing the same group.
				alignas(RE::BSMultiBoundAABB) std::byte copy[sizeof(RE::BSMultiBoundAABB)];
				std::memcpy(copy, a_box, sizeof(copy));
				auto*       box = reinterpret_cast<RE::BSMultiBoundAABB*>(copy);
				const auto& r = groupsMovedBy->rotate;
				const auto  size = a_box->size * groupsMovedBy->scale;
				box->center = *groupsMovedBy * a_box->center;
				for (int k = 0; k < 3; ++k) {
					box->size[k] = std::abs(r.entry[k][0]) * size.x + std::abs(r.entry[k][1]) * size.y + std::abs(r.entry[k][2]) * size.z;
				}
				return func(box, a_planes) && Wanted(*box);
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};

		struct GroupsCullHook
		{
			static void Thunk(RE::BSMultiStreamInstanceTriShape* a_shape, RE::NiCullingProcess& a_process, std::int32_t a_alphaGroupIndex)
			{
				groupsMovedBy = GroupsMovedBy(*a_shape);
				const bool playersView = a_process.camera == RE::Main::WorldRootCamera();
				// Outdoors no light culls them for its shadows. Hung in an interior, the lamps' and the sun's
				// culls reach them, after the main view's: a group has one flag for being seen, and the
				// grass was drawn where a lamp of the room looked instead of where the player did.
				if (groupsMovedBy && !playersView) {
					groupsMovedBy = nullptr;
					return;
				}
				if (gateway.merged && playersView && StreetGrass::IsGrass(a_shape)) {
					if (StreetGrass::IsMerged(a_shape) == gateway.beyond) {
						groupsWanted = gateway.camera ? Groups::kOutsideGateway : Groups::kAll;
					} else if (gateway.camera) {
						groupsWanted = Groups::kInGateway;
					} else {
						groupsMovedBy = nullptr;
						return;
					}
				}
				func(a_shape, a_process, a_alphaGroupIndex);
				groupsMovedBy = nullptr;
				groupsWanted = Groups::kAll;
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};

		// A candle's flame is no shape of its cell: every candle loaded feeds one particle system of
		// the game's (BSMasterParticleSystem, mpscandleflame01.nif), which lists the candles' add-on
		// nodes as its emitters (emitterObjs) and is drawn with the player's space. Hiding the cell
		// and the doorway mask don't reach it: the Arcanaeum's candles burned in the air of the Hall
		// of the Elements it is merged into. A candle not seen through the doorway is taken off the
		// list (as the engine takes a hidden one off, ID 76896) and put back when it is.
		struct Flame
		{
			RE::NiPointer<RE::BSValueNode>            node;
			RE::NiPointer<RE::BSMasterParticleSystem> system;
			bool                                      off = false;
		};
		struct CellFlames
		{
			RE::TESObjectCELL* cell;
			std::vector<Flame> flames;
			int                age = 0;      // views since the cell's 3D was searched
			bool               seen = false;  // culled in this view
		};
		std::vector<CellFlames> cellFlames;
		std::vector<RE::TESObjectCELL*> unshown;  // SetUnshown
		// A cell's references load over seconds after its attach.
		constexpr int   kFlameSearchViews = 60;
		constexpr float kFlameRadius = 40.0f;

		void Burn(Flame& a_flame, bool a_on)
		{
			if (a_flame.off != a_on) {
				return;
			}
			auto& emitters = a_flame.system->GetMasterParticleSystemRuntimeData().emitterObjs;
			if (a_on) {
				emitters.push_back(RE::NiPointer<RE::NiAVObject>(a_flame.node.get()));
			} else {
				const auto at = std::ranges::find(emitters, a_flame.node.get(), [](const RE::NiPointer<RE::NiAVObject>& a_emitter) { return a_emitter.get(); });
				if (at == emitters.end()) {
					return;  // the engine has let it go
				}
				emitters.erase(at);
			}
			a_flame.off = !a_on;
		}

		// a_planes: the space seen through the doorway. a_none: nothing is seen; a_all: everything is
		// (the camera stands in the room).
		void CullFlames(RE::TESObjectCELL* a_cell, RE::NiAVObject* a_root, std::span<const Plane> a_planes, bool a_none, bool a_all)
		{
			auto found = std::ranges::find(cellFlames, a_cell, &CellFlames::cell);
			if (found == cellFlames.end()) {
				found = cellFlames.insert(cellFlames.end(), CellFlames{ a_cell });
				found->age = kFlameSearchViews;
			}
			found->seen = true;
			if (++found->age > kFlameSearchViews) {
				found->age = 0;
				RE::BSVisit::TraverseScenegraphObjects(a_root, [&](RE::NiAVObject* a_object) {
					auto* node = netimmerse_cast<RE::BSValueNode*>(a_object);
					auto* system = node ? node->associatedObject.get() : nullptr;
					if (system && std::ranges::find(found->flames, node, [](const Flame& a_flame) { return a_flame.node.get(); }) == found->flames.end()) {
						found->flames.push_back({ RE::NiPointer(node), RE::NiPointer(system) });
					}
					return RE::BSVisit::BSVisitControl::kContinue;
				});
			}
			for (auto& flame : found->flames) {
				Burn(flame, a_all || !a_none && std::ranges::none_of(a_planes, [&](const Plane& a_plane) { return SideOf(a_plane, flame.node->world.translate, kFlameRadius) == Side::kOutside; }));
			}
		}

		// The cells not culled in this view (let go, walked into, the cull off) have their flames back.
		void ForgetFlames()
		{
			std::erase_if(cellFlames, [](CellFlames& a_cell) {
				if (std::exchange(a_cell.seen, false)) {
					return false;
				}
				for (auto& flame : a_cell.flames) {
					Burn(flame, true);
				}
				return true;
			});
		}

		void Hide(RE::NiAVObject* a_object)
		{
			if (!a_object->GetAppCulled()) {
				a_object->SetAppCulled(true);
				hidden.emplace_back(a_object);
			}
		}

		void HideAll(RE::NiAVObject* a_object)
		{
			++stats.lastTested;
			if (keep.contains(a_object)) {
				return;
			}
			if (!aboveKept.contains(a_object)) {
				Hide(a_object);
				return;
			}
			if (auto* node = a_object->AsNode()) {
				for (auto& child : node->GetChildren()) {
					if (child) {
						HideAll(child.get());
					}
				}
			}
		}

		// Wholly outside X (hide), wholly inside (draw as it is), or neither.
		Side Classify(const RE::NiPoint3& a_center, float a_radius)
		{
			if (a_radius <= 0.0f || a_radius > kImplausible || a_center.GetDistance(doorCenter) > kImplausible) {
				return Side::kCrosses;
			}
			bool within = true;
			for (const auto& plane : current) {
				const auto side = SideOf(plane, a_center, a_radius);
				if (side == Side::kOutside) {
					return Side::kOutside;
				}
				within &= side == Side::kInside;
			}
			return within ? Side::kInside : Side::kCrosses;
		}

		void WalkChildren(RE::NiAVObject* a_object);

		void Walk(RE::NiAVObject* a_object)
		{
			++stats.lastTested;
			if (keep.contains(a_object)) {
				return;
			}
			const bool guarded = aboveKept.contains(a_object);
			auto*      owner = a_object->GetUserData();
			if (auto* actor = owner ? owner->As<RE::Actor>() : nullptr; actor && actor->Get3D() == a_object) {
				const auto at = actor->GetPosition() + RE::NiPoint3{ 0.0f, 0.0f, kPersonCentreHeight };
				if (!guarded && Classify(at, std::max(kPersonRadius, a_object->worldBound.radius)) == Side::kOutside &&
					Classify(a_object->worldBound.center, a_object->worldBound.radius) == Side::kOutside) {
					Hide(a_object);
				}
				return;
			}
			if (auto* room = netimmerse_cast<RE::BSMultiBoundRoom*>(a_object); room && std::ranges::find(graphRooms, room) != graphRooms.end()) {
				const auto seen = std::ranges::find(seenRooms, room, &SeenRoom::room);
				if (seen == seenRooms.end()) {
					if (!guarded) {
						Hide(a_object);
						return;
					}
				} else if (!seen->several) {
					const auto outer = std::exchange(current, std::span<const Plane>(seen->planes));
					WalkChildren(a_object);
					current = outer;
					return;
				}
			}
			const auto side = Classify(a_object->worldBound.center, a_object->worldBound.radius);
			if (side == Side::kInside && !aboveRooms.contains(a_object)) {
				return;
			}
			// Not a room whole: it culls its portals' shared geometry (RoomCullHook), which may be
			// seen when the room's bound isn't. Nor any other multibound node: the engine's update
			// sets its bound from its box, not from what it holds. An interior cell's box is a
			// placeholder (the Warrens': 6144 square and flat at the cell's corner), which merged in
			// front of the Markarth mines' door lay beside the room: the whole cell was hidden and
			// the sky showed through the doorway. Its contents are looked at one by one instead.
			if (side == Side::kOutside && !guarded && !a_object->AsMultiBoundNode()) {
				Hide(a_object);
				return;
			}
			WalkChildren(a_object);
		}

		void WalkChildren(RE::NiAVObject* a_object)
		{
			if (auto* node = a_object->AsNode()) {
				for (auto& child : node->GetChildren()) {
					if (child) {
						Walk(child.get());
					}
				}
			}
		}

		// Some part of the doorway's rectangle may be in the camera's view: false only when all four
		// corners lie beyond one side of the view frustum. In camera space, not on screen: a corner
		// behind the camera has no meaningful screen position, and looking away from the door all
		// four are behind it.
		bool DoorwayInView(const Render::Doorway::Door& a_door)
		{
			auto* camera = RE::Main::WorldRootCamera();
			if (!camera) {
				return true;
			}
			const auto& frustum = camera->GetRuntimeData2().viewFrustum;
			if (frustum.bOrtho) {
				return true;
			}
			// A camera looks along its local X, with Y up and Z to the right.
			const auto&        m = camera->world.rotate;
			const RE::NiPoint3 forward{ m.entry[0][0], m.entry[1][0], m.entry[2][0] };
			const RE::NiPoint3 upward{ m.entry[0][1], m.entry[1][1], m.entry[2][1] };
			const RE::NiPoint3 rightward{ m.entry[0][2], m.entry[1][2], m.entry[2][2] };
			// Widened, so a doorway at the edge of the screen never pops.
			constexpr float kWiden = 1.15f;
			constexpr float kSlack = 30.0f;
			unsigned        outside = ~0u;  // bit per frustum side that every corner is beyond
			std::vector<RE::NiPoint3> corners;
			Render::Doorway::WorldPolygon(a_door, corners);
			for (const auto& corner : corners) {
				const auto  offset = corner - camera->world.translate;
				const float f = offset.Dot(forward);
				const float u = offset.Dot(upward);
				const float r = offset.Dot(rightward);
				unsigned    beyond = 0;
				beyond |= f < -kSlack ? 1u : 0u;
				beyond |= r < frustum.fLeft * kWiden * f - kSlack ? 2u : 0u;
				beyond |= r > frustum.fRight * kWiden * f + kSlack ? 4u : 0u;
				beyond |= u < frustum.fBottom * kWiden * f - kSlack ? 8u : 0u;
				beyond |= u > frustum.fTop * kWiden * f + kSlack ? 16u : 0u;
				outside &= beyond;
			}
			return outside == 0;
		}

		using Polygon = std::vector<RE::NiPoint3>;

		// What of a_polygon (convex) lies on the kept side of a_plane.
		Polygon Clip(const Polygon& a_polygon, const Plane& a_plane)
		{
			Polygon kept;
			for (std::size_t i = 0; i < a_polygon.size(); ++i) {
				const auto&  a = a_polygon[i];
				const auto&  b = a_polygon[(i + 1) % a_polygon.size()];
				const double atA = a_plane.At(a);
				const double atB = a_plane.At(b);
				if (atA >= 0.0) {
					kept.push_back(a);
				}
				if ((atA >= 0.0) != (atB >= 0.0)) {
					kept.push_back(a + (b - a) * static_cast<float>(atA / (atA - atB)));
				}
			}
			return kept;
		}

		// A portal's rectangle where the room is drawn. BSOcclusionPlane::corners is all zeros in
		// a loaded cell; the rectangle is its local XZ plane, size its half width and half height
		// (Understone Keep's portals across corridors: rotation identity or a quarter turn about Z),
		// in the cell's own coordinates, which RemoteCell::Merge moves to the door with the cell's 3D.
		Polygon PortalPolygon(const RE::BSPortal& a_portal, const RE::NiTransform& a_toWorld)
		{
			Polygon polygon;
			for (const auto& [x, z] : { std::pair{ -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, 1.0f } }) {
				const RE::NiPoint3 local{ x * a_portal.size.x, 0.0f, z * a_portal.size.y };
				polygon.push_back(a_toWorld * (a_portal.translation + a_portal.rotation * local));
			}
			return polygon;
		}

		// a_base: the door plane, seen through the doorway; none from inside the room.
		void SeeRoom(const RE::BSMultiBoundRoom* a_room, const std::vector<Plane>& a_planes, const std::optional<Plane>& a_base, const RE::NiPoint3& a_eye,
			const RE::NiTransform& a_toWorld, std::vector<const RE::BSPortal*>& a_path)
		{
			if (++roomVisits > kMaxRoomVisits) {
				return;
			}
			if (const auto seen = std::ranges::find(seenRooms, a_room, &SeenRoom::room); seen != seenRooms.end()) {
				seen->several = true;
			} else {
				seenRooms.push_back({ a_room, a_planes, false });
			}
			for (const auto* portal : a_room->portalList) {
				const auto* next = portal->entranceRoom == a_room ? portal->exitRoom : portal->entranceRoom;
				if (!next || std::ranges::find(graphRooms, next) == graphRooms.end() || std::ranges::find(a_path, portal) != a_path.end()) {
					continue;
				}
				auto polygon = PortalPolygon(*portal, a_toWorld);
				for (const auto& plane : a_planes) {
					polygon = Clip(polygon, plane);
					if (polygon.size() < 3) {
						break;
					}
				}
				if (polygon.size() < 3) {
					continue;
				}
				// Seen through the part of the portal that is seen: the base plane, and a plane through
				// the camera and each edge of that part. No plane of the portal itself: a room's
				// shapes reach past its portals.
				RE::NiPoint3 middle;
				for (const auto& corner : polygon) {
					middle += corner;
				}
				middle = middle / static_cast<float>(polygon.size());
				std::vector<Plane> through;
				if (a_base) {
					through.push_back(*a_base);
				}
				for (std::size_t i = 0; i < polygon.size(); ++i) {
					const auto& a = polygon[i];
					const auto& b = polygon[(i + 1) % polygon.size()];
					// An edge in line with the camera gives no plane; leaving it out sees more.
					if ((a - a_eye).Cross(b - a).Length() > 1.0f) {
						through.push_back(Render::Doorway::EdgePlane(a_eye, a, b - a, middle));
					}
				}
				a_path.push_back(portal);
				SeeRoom(next, through, a_base, a_eye, a_toWorld, a_path);
				a_path.pop_back();
			}
		}

		// The camera's view frustum, widened a little as in DoorwayInView.
		std::optional<std::vector<Plane>> ViewPlanes(const RE::NiCamera& a_camera)
		{
			const auto& frustum = a_camera.GetRuntimeData2().viewFrustum;
			if (frustum.bOrtho) {
				return std::nullopt;
			}
			// A camera looks along its local X, with Y up and Z to the right.
			const auto&        m = a_camera.world.rotate;
			const RE::NiPoint3 forward{ m.entry[0][0], m.entry[1][0], m.entry[2][0] };
			const RE::NiPoint3 upward{ m.entry[0][1], m.entry[1][1], m.entry[2][1] };
			const RE::NiPoint3 rightward{ m.entry[0][2], m.entry[1][2], m.entry[2][2] };
			constexpr float    kWiden = 1.15f;
			const auto&        eye = a_camera.world.translate;
			const auto         corner = [&](float a_right, float a_up) { return eye + forward + rightward * (a_right * kWiden) + upward * (a_up * kWiden); };
			const RE::NiPoint3 corners[] = { corner(frustum.fLeft, frustum.fBottom), corner(frustum.fRight, frustum.fBottom), corner(frustum.fRight, frustum.fTop),
				corner(frustum.fLeft, frustum.fTop) };
			std::vector<Plane> view;
			for (std::size_t i = 0; i < std::size(corners); ++i) {
				const auto& a = corners[i];
				const auto& b = corners[(i + 1) % std::size(corners)];
				view.push_back(Render::Doorway::EdgePlane(eye, a, b - a, eye + forward));
			}
			return view;
		}

		// The rooms of a_cell seen from the camera, through the doorway or (a_inside) from the room
		// it stands in: graphRooms, seenRooms. False when its rooms aren't culled (no room graph, or
		// no room to start from).
		bool SeeRooms(RE::TESObjectCELL* a_cell, const Render::Doorway::Door& a_door, const RE::NiCamera& a_camera, bool a_inside)
		{
			const auto& eye = a_camera.world.translate;
			auto* loaded = a_cell->GetRuntimeData().loadedData;
			auto* graph = loaded ? loaded->portalGraph.get() : nullptr;
			auto* cell3D = loaded ? loaded->cell3D.get() : nullptr;
			if (!graph || !cell3D || graph->rooms.empty()) {
				return false;
			}
			for (const auto& room : graph->rooms) {
				graphRooms.push_back(room.get());
			}
			// The rooms the camera stands in, or those the doorway opens into: a little way into the
			// merged space.
			std::vector<const RE::BSMultiBoundRoom*> entrances;
			const auto enter = [&](const RE::NiPoint3& a_probe) {
				for (const auto& room : graph->rooms) {
					if (room->QPointWithin(a_probe) && std::ranges::find(entrances, room.get()) == entrances.end()) {
						entrances.push_back(room.get());
					}
				}
			};
			if (a_inside) {
				enter(eye);
			} else {
				for (const float depth : { 16.0f, 64.0f, 160.0f }) {
					enter(a_door.center + a_door.normal * depth);
				}
			}
			const auto start = a_inside ? ViewPlanes(a_camera) : std::optional(std::vector<Plane>(std::begin(planes), std::end(planes)));
			if (entrances.empty() || !start) {
				lastRoomsWhy = a_inside ? "the camera in none of the rooms" : "the door in none of the rooms";
				graphRooms.clear();
				return false;
			}
			const auto                       base = a_inside ? std::nullopt : std::optional<Plane>(planes[0]);
			std::vector<const RE::BSPortal*> path;
			for (const auto* entrance : entrances) {
				SeeRoom(entrance, *start, base, eye, cell3D->world, path);
			}
			if (roomVisits > kMaxRoomVisits) {
				lastRoomsWhy = "too many ways through the portals";
				graphRooms.clear();
				seenRooms.clear();
				return false;
			}
			for (const auto* room : graphRooms) {
				for (auto* up = room->parent; up; up = up->parent) {
					aboveRooms.insert(up);
				}
			}
			lastRoomsWhy = std::format("{} {} room(s), {} way(s) through portals", entrances.size(), a_inside ? "camera" : "entrance", roomVisits);
			lastRoomsSeen += static_cast<std::uint32_t>(seenRooms.size());
			lastRoomsTotal += static_cast<std::uint32_t>(graph->rooms.size());
			return true;
		}

		void ForgetRooms()
		{
			graphRooms.clear();
			seenRooms.clear();
			aboveRooms.clear();
			roomVisits = 0;
			current = planes;
		}

		bool HasRooms(const Room& a_room)
		{
			return std::ranges::any_of(a_room.cells, [](RE::TESObjectCELL* a_cell) {
				auto* loaded = a_cell->GetRuntimeData().loadedData;
				return loaded && loaded->portalGraph && !loaded->portalGraph->rooms.empty();
			});
		}

		// Whether the engine's grid holds a cell at a_cell's place (a city shares its land's coordinates).
		bool InPlayersGrid(RE::TESObjectCELL* a_cell)
		{
			const auto* at = a_cell->GetCoordinates();
			const auto* grid = RE::TES::GetSingleton()->gridCells;
			return std::ranges::any_of(std::span(grid->cells, grid->length * grid->length), [&](RE::TESObjectCELL* a_held) {
				const auto* held = a_held ? a_held->GetCoordinates() : nullptr;
				return held && held->cellX == at->cellX && held->cellY == at->cellY;
			});
		}

		// Why this view sees nothing of a_room through its doorway; nullptr: it does (planes is what it sees).
		const char* Unseen(const Room& a_room, const Render::Doorway::Door& a_door, const RE::NiCamera& a_camera)
		{
			if (a_room.doorShut) {
				planeCount = 0;
				current = {};
				return "door shut";
			}
			planeCount = Render::Doorway::Planes(a_door, a_camera.world.translate, planes, a_door.farClipExtra);
			if (planeCount == 0) {
				current = {};
				return "camera behind the door plane";
			}
			current = std::span<const Plane>(planes, static_cast<std::size_t>(planeCount));
			return !DoorwayInView(a_door) ? "doorway off screen" : nullptr;
		}

		// Drawn whatever is seen of it, the street's far part cost 4 ms a frame anywhere in the house.
		void CullBeyond(const Room& a_room, const Render::Doorway::Door& a_door, const RE::NiCamera& a_camera)
		{
			const bool none = Unseen(a_room, a_door, a_camera) != nullptr;
			doorCenter = a_door.center;
			current = planes;
			for (auto& node : a_room.beyond->GetChildren()) {
				if (!node) {
					continue;
				}
				for (auto& child : node->AsNode()->GetChildren()) {
					if (!child) {
						continue;
					}
					const auto& bound = child->worldBound;
					// A cliff tall enough for its shadow to reach the doorway (the sun under 14 degrees)
					// stays: the sunlight in the room would change with where the player looks.
					const bool tall = bound.radius * 8.0f > bound.center.GetDistance(a_door.center);
					if (bound.radius > 0.0f && !tall && (none || Classify(bound.center, bound.radius) == Side::kOutside)) {
						Hide(child.get());
					}
				}
			}
		}

		// The rooms are culled one after the other, each against its own doorway; they are disjoint
		// subtrees, so what one keeps says nothing about another.
		// a_unseen: no line of sight reaches the room (the camera stands in another one).
		void CullRoom(const Room& a_room, bool a_unseen)
		{
			const auto* room = &a_room;
			const auto  door = room->doorShape.value_or(Render::Doorway::Door::From(room->door));
			// The camera stands in the room: it is the space seen everywhere, but for its rooms the
			// camera can't see into.
			const bool inside = door.cameraMerged && mode != Mode::kHideAll;
			if (inside) {
				++stats.cameraInside;
				stats.lastWhy = "camera in the room";
				if (!roomCull || !HasRooms(a_room)) {
					return;
				}
			}
			if (room->beyond && !inside && mode != Mode::kHideAll) {
				CullBeyond(*room, door, *RE::Main::WorldRootCamera());
			}
			// The street casts the sun's shadows (Interior Sun), into the room too: hidden whole while
			// the doorway was off screen, the sunlit patches on the room's walls changed; shape by
			// shape, a porch beam's shadow seen through the doorway thinned. Off unless asked for.
			const auto wanted = room->street && mode != Mode::kHideAll ? std::min(mode, streetMode) : mode;
			if (wanted == Mode::kOff) {
				stats.lastWhy = "street: not culled";
				return;
			}
			auto* camera = RE::Main::WorldRootCamera();
			if (!camera) {
				return;
			}
			doorCenter = door.center;
			const char* none = inside                 ? nullptr :
			                   mode == Mode::kHideAll ? "hidden by hand" :
			                   a_unseen               ? "camera in another room" :
			                                            Unseen(*room, door, *camera);
			if (!none && wanted == Mode::kWhole) {
				stats.lastWhy = inside ? "camera in the room" : "doorway seen";
				return;
			}
			keep.clear();
			aboveKept.clear();
			std::vector<RE::NiAVObject*> withWorld, withRoom;
			Portal::NpcTravel::MergedOverrides(room->sourceDoor, withWorld, withRoom);
			const auto keepObject = [](const RE::NiAVObject* a_object) {
				keep.insert(a_object);
				for (auto* up = a_object->parent; up; up = up->parent) {
					aboveKept.insert(up);
				}
			};
			// People walking in from the street, drawn with it until they pass the door plane.
			for (auto* object : withWorld) {
				keepObject(object);
			}
			auto* here = RE::PlayerCharacter::GetSingleton()->GetParentCell();
			const auto merged = Portal::Manager::MergedCells();
			for (auto* cell : room->cells) {
				// Only cells still merged: a room the player has just walked into is theirs now.
				if (cell == here || std::ranges::find(merged, cell) == merged.end()) {
					continue;
				}
				auto* loaded = cell->GetRuntimeData().loadedData;
				if (auto* root = loaded ? loaded->cell3D.get() : nullptr) {
					if (!room->street) {
						CullFlames(cell, root, std::span<const Plane>(planes, static_cast<std::size_t>(planeCount)), none != nullptr, inside);
					}
					if (none || (room->gate && !InPlayersGrid(cell))) {
						HideAll(root);
						// The people and loose things are drawn from the scene's list, whatever becomes of
						// the cell above them (RemoteCell::ListAlwaysDrawn).
						if (room->gate) {
							for (auto& child : root->AsNode()->GetChildren()) {
								if (child) {
									HideAll(child.get());
								}
							}
						}
					} else {
						if (roomCull) {
							SeeRooms(cell, door, *camera, inside);
						}
						// From inside, only rooms are culled: the engine culls the rest against the view.
						if (inside) {
							current = {};
						}
						Walk(root);
						ForgetRooms();
					}
				}
			}
			for (const auto& root : inside ? std::span<const RE::NiPointer<RE::NiAVObject>>() : std::span(room->roots)) {
				if (none) {
					HideAll(root.get());
				} else {
					Walk(root.get());
				}
			}
			stats.lastWhy = none ? none : inside ? "camera in the room" : "doorway seen";
			++(none ? stats.noneSeen : stats.shapeCulls);
		}

		void LookThroughGate()
		{
			gateway.camera = nullptr;
			const auto behind = std::ranges::find_if(rooms, &Room::gate);
			gateway.merged = behind != rooms.end() && mode != Mode::kOff && mode != Mode::kHideAll;
			if (!gateway.merged) {
				return;
			}
			const auto  door = behind->doorShape.value_or(Render::Doorway::Door::From(behind->door));
			gateway.beyond = door.cameraMerged;
			const auto* camera = RE::Main::WorldRootCamera();
			if (door.cameraMerged) {
				planeCount = Render::Doorway::Planes(door, camera->world.translate, planes, 0.0f);
				if (planeCount == 0) {
					return;
				}
				current = std::span<const Plane>(planes, static_cast<std::size_t>(planeCount));
			} else if (Unseen(*behind, door, *camera) != nullptr) {
				return;
			}
			gateway.camera = camera;
			gateway.planeCount = planeCount;
			for (int i = 0; i < planeCount; ++i) {
				gateway.planes[i] = planes[i];
			}
			gateway.shared = { Manager::DistantLand(), RE::TES::GetSingleton()->GetRuntimeData2().worldSpace->GetSkyCell()->GetRuntimeData().loadedData->cell3D.get() };
		}

		void Cull()
		{
			LookThroughGate();
			stats.lastTested = 0;
			lastRoomsSeen = lastRoomsTotal = 0;
			lastRoomsWhy = roomCull ? "no room graph" : "off";
			for (auto* cell : unshown) {
				auto* loaded = cell->GetRuntimeData().loadedData;
				if (auto* root = loaded ? loaded->cell3D.get() : nullptr) {
					CullFlames(cell, root, {}, true, false);
				}
			}
			if (rooms.empty() || mode == Mode::kOff) {
				stats.lastWhy = rooms.empty() ? "nothing merged" : "off";
				ForgetFlames();
				return;
			}
			++stats.views;
			std::string why;
			const bool  cameraInRoom = std::ranges::any_of(rooms, [](const Room& a_room) { return Render::Doorway::Door::From(a_room.door).cameraMerged; });
			for (const auto& room : rooms) {
				CullRoom(room, cameraInRoom && !Render::Doorway::Door::From(room.door).cameraMerged);
				why += (why.empty() ? "" : "; ") + stats.lastWhy;
			}
			ForgetFlames();
			stats.lastWhy = std::move(why);
		}
	}

	void Install()
	{
		REL::Relocation<std::uintptr_t> vtable{ REL::RelocationID(287733, 238170) };
		Hooks::RequireVfunc(vtable.address(), 0x34, REL::RelocationID(74147, 75886), "portal: BSMultiBoundRoom's OnVisible (ID 75886)");
		Hooks::RedirectVfunc(RoomCullHook::func, vtable.address(), 0x34, RoomCullHook::Thunk);
		REL::Relocation<std::uintptr_t> groupsVtable{ REL::RelocationID(287975, 238363) }, boxVtable{ REL::RelocationID(232112, 188239) };
		Hooks::RequireVfunc(groupsVtable.address(), 0x34, REL::RelocationID(74602, 76330), "portal: grass and distant trees' OnVisible (ID 76330)");
		Hooks::RequireVfunc(boxVtable.address(), 0x29, REL::RelocationID(74179, 75915), "portal: a group's box against the view (ID 75915)");
		Hooks::RedirectVfunc(GroupsCullHook::func, groupsVtable.address(), 0x34, GroupsCullHook::Thunk);
		Hooks::RedirectVfunc(GroupBoxHook::func, boxVtable.address(), 0x29, GroupBoxHook::Thunk);
		// BSCullingProcess's and BSGeometryListCullingProcess's (the main view's, ID 415022) share it.
		for (const auto vtableId : { REL::RelocationID(288074, 238422), REL::RelocationID(242858, 196460) }) {
			REL::Relocation<std::uintptr_t> processVtable{ vtableId };
			Hooks::RequireVfunc(processVtable.address(), 0x16, REL::RelocationID(74804, 76553),
				std::format("portal: a culling process's Process (vtable ID {}, ID 76553)", vtableId.id()));
			Hooks::RedirectVfunc(ProcessHook::func, processVtable.address(), 0x16, ProcessHook::Thunk);
		}
		REL::Relocation<std::uintptr_t> parabolicVtable{ REL::RelocationID(305922, 255528) };
		Hooks::RequireVfunc(parabolicVtable.address(), 0x16, REL::RelocationID(101597, 108600), "portal: a round lamp's culling process's Process (ID 108600)");
		Hooks::RedirectVfunc(ParabolicProcessHook::func, parabolicVtable.address(), 0x16, ParabolicProcessHook::Thunk);
	}

	void Set(std::vector<Room> a_rooms)
	{
		rooms = std::move(a_rooms);
		// Not the room the player has walked into: the engine culls it with its own graph then.
		auto*                              here = RE::PlayerCharacter::GetSingleton()->GetParentCell();
		std::vector<const RE::NiAVObject*> found;
		std::vector<const RE::NiAVObject*> roots;
		for (const auto& room : rooms) {
			for (auto* cell : room.cells) {
				auto* loaded = cell != here ? cell->GetRuntimeData().loadedData : nullptr;
				// Not a street merged into an interior: hung in the room at its door, it is culled through
				// that room's portals, which the compound frustum holds (Riften's jail).
				if (auto* root = loaded && !room.street ? loaded->cell3D.get() : nullptr) {
					roots.push_back(root);
				}
				if (auto* graph = loaded ? loaded->portalGraph.get() : nullptr) {
					for (const auto& node : graph->rooms) {
						found.push_back(node.get());
					}
				}
			}
		}
		host = {};
		gate = {};
		for (const auto& room : rooms) {
			const auto& lights = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0]->GetRuntimeData();
			auto*       sun = lights.sunShadowDirLight;
			if (room.gate) {
				for (auto* cell : room.cells) {
					if (auto* loaded = cell->GetRuntimeData().loadedData; loaded && loaded->cell3D) {
						gate.cells.push_back(loaded->cell3D.get());
					}
				}
				gate.sun = sun->GetShadowDirectionalLightRuntimeData().fullFrustumCamera.get();
				for (const auto& light : lights.activeShadowLights) {
					for (const auto& map : light->GetRuntimeData().shadowmapDescriptors) {
						if (light.get() != sun) {
							gate.lamps.push_back(map.camera.get());
						}
					}
				}
			}
			// The player just walked out: the interior is no longer around the street.
			if (!room.street || !here->IsInteriorCell() || !sun) {
				continue;
			}
			auto* here3D = here->GetRuntimeData().loadedData->cell3D.get();
			for (auto* cell : room.cells) {
				if (auto* loaded = cell->GetRuntimeData().loadedData; loaded && loaded->cell3D) {
					host.street.push_back(loaded->cell3D.get());
				}
			}
			for (const auto& root : room.roots) {
				host.street.push_back(root.get());
			}
			for (const auto* up = host.street.empty() ? nullptr : host.street.front()->parent; up; up = up->parent) {
				host.above.push_back(up);
				if (up == here3D) {
					break;
				}
			}
			// Not hung in the interior (yet).
			if (host.above.empty() || host.above.back() != here3D) {
				host = {};
				continue;
			}
			host.actors = here3D->AsNode()->GetChildren()[0].get();
			host.streetLights.push_back(sun->GetShadowDirectionalLightRuntimeData().fullFrustumCamera.get());
			for (const auto& light : lights.activeShadowLights) {
				if (light.get() == sun) {
					continue;
				}
				bool ofStreet = false;
				for (const auto* up = light->light ? light->light->parent : nullptr; up && !ofStreet; up = up->parent) {
					ofStreet = In<RE::NiAVObject>(host.street, up);
				}
				for (const auto& map : light->GetRuntimeData().shadowmapDescriptors) {
					(ofStreet ? host.streetLights : host.roomLights).push_back(map.camera.get());
				}
			}
		}
		mergedCellRootCount = std::min(roots.size(), mergedCellRoots.size());
		std::copy_n(roots.begin(), mergedCellRootCount, mergedCellRoots.begin());
		mergedRooms = std::move(found);
	}

	void SetDoor(RE::FormID a_sourceDoor, const std::array<float, 12>& a_door)
	{
		for (auto& room : rooms) {
			if (room.sourceDoor == a_sourceDoor) {
				std::ranges::copy(a_door, room.door);
				room.doorShape.reset();
			}
		}
	}

	void SetDoorShape(RE::FormID a_sourceDoor, const Render::Doorway::Door& a_shape)
	{
		for (auto& room : rooms) {
			if (room.sourceDoor == a_sourceDoor) {
				float arr[12]{};
				a_shape.ToArray(arr);
				std::ranges::copy(arr, room.door);
				room.doorShape = a_shape;
			}
		}
	}

	const RE::NiTransform* GroupsMovedBy(const RE::BSMultiStreamInstanceTriShape& a_shape)
	{
		if (const auto* aside = StreetGrass::MovedBy(&a_shape)) {
			return aside;
		}
		const auto* parent = a_shape.parent;
		return parent && parent->world != RE::NiTransform{} ? &parent->world : nullptr;
	}

	std::vector<RE::TESObjectCELL*> SeenBehindGate()
	{
		const auto behind = std::ranges::find_if(rooms, &Room::gate);
		if (behind == rooms.end()) {
			return {};
		}
		const auto door = Render::Doorway::Door::From(behind->door);
		return door.cameraMerged || !Unseen(*behind, door, *RE::Main::WorldRootCamera()) ? behind->cells : std::vector<RE::TESObjectCELL*>{};
	}

	void SetUnshown(std::vector<RE::TESObjectCELL*> a_cells)
	{
		unshown = std::move(a_cells);
	}

	void BeforeView()
	{
		viewStarted = std::chrono::steady_clock::now();
		if (viewOpen) {
			AfterView();  // not closed last time; the hidden must not stay hidden
		}
		viewOpen = true;
		Cull();
		stats.lastHidden = static_cast<std::uint32_t>(hidden.size());
		lastCullMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - viewStarted).count();
	}

	void AfterView()
	{
		for (auto& object : hidden) {
			object->SetAppCulled(false);
		}
		hidden.clear();
		if (std::exchange(viewOpen, false)) {
			const auto slot = stats.index++ % stats.viewMs.size();
			stats.viewMs[slot] = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - viewStarted).count();
			stats.cullMs[slot] = lastCullMs;
		}
	}

	void SetRoomCull(bool a_on)
	{
		roomCull = a_on;
		stats.index = 0;
	}

	void SetMode(Mode a_mode)
	{
		mode = a_mode;
		// The view times are compared per mode.
		stats.index = 0;
	}

	void SetStreetMode(Mode a_mode)
	{
		streetMode = a_mode;
		stats.index = 0;
	}

	json Describe()
	{
		const auto count = std::min(stats.index, stats.viewMs.size());
		const auto summary = [&](const std::array<float, 120>& a_ms) -> json {
			if (!count) {
				return nullptr;
			}
			std::vector<float> sorted(a_ms.begin(), a_ms.begin() + count);
			std::ranges::sort(sorted);
			return { { "avg", std::accumulate(sorted.begin(), sorted.end(), 0.0f) / count }, { "median", sorted[count / 2] }, { "p95", sorted[count * 95 / 100] },
				{ "max", sorted.back() } };
		};
		return {
			{ "mode", static_cast<int>(mode) },
			{ "streetMode", static_cast<int>(streetMode) },
			{ "merged", rooms.size() },
			{ "views", stats.views },
			{ "cameraInside", stats.cameraInside },
			{ "noneSeen", stats.noneSeen },
			{ "shapeCulls", stats.shapeCulls },
			{ "lastWhy", stats.lastWhy },
			{ "lastTested", stats.lastTested },
			{ "lastHidden", stats.lastHidden },
			{ "viewMs", summary(stats.viewMs) },
			{ "cullMs", summary(stats.cullMs) },
			{ "rooms", { { "on", roomCull }, { "seen", lastRoomsSeen }, { "of", lastRoomsTotal }, { "why", lastRoomsWhy } } },
		};
	}
}
