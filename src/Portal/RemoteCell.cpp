#include "Portal/RemoteCell.h"

#include "Portal/Havok.h"
#include "Portal/ItemTravel.h"
#include "Portal/ShotTravel.h"

#include "Bridge/Perf.h"
#include "Hooks.h"
#include "Portal/DoorPair.h"
#include "Portal/LightScene.h"
#include "Portal/Pristine.h"
#include "Portal/Preload.h"
#include "Probe.h"

namespace
{
	using CellState = RE::TESObjectCELL::CellState;

	// Set around our own attach of a remote cell (RemoteCell::AttachOne, AttachGraphHook).
	bool attachingRemote = false;

	// Set around our own detach of a cell (KeepHeld).
	bool detachingRemote = false;

	// Set around Prewarm's attach and detach of a cell (QuietAttachEventHook).
	thread_local bool prewarming = false;

	// The engine's detach (ID 19130), for a cell we let go of while the player stays where they are.
	void DetachCell(RE::TESObjectCELL* a_cell, bool a_arg)
	{
		static REL::Relocation<void (*)(RE::TESObjectCELL*, bool)> detach{ REL::RelocationID(18655, 19130) };
		detachingRemote = true;
		detach(a_cell, a_arg);
		detachingRemote = false;
		// The engine takes a cell's grass off as the grid moves on, and this one isn't in the grid.
		if (a_cell->IsExteriorCell()) {
			RE::BGSGrassManager::GetSingleton()->RemoveCellGrass(a_cell);
		}
	}

	// The grid's edge cells left for after a walk out (RemoteCell::deferGridEdge). ring: how far
	// from the grid's centre, in cells along x plus along y.
	struct DeferredGridCell
	{
		RE::TESObjectCELL* cell;
		RE::NiNode*        root;
		int                ring;
		bool               water = false;  // its auto water left for its attach (GridWaterHook)
	};
	std::vector<DeferredGridCell> deferredGrid;

	DeferredGridCell* Deferred(const RE::TESObjectCELL* a_cell)
	{
		const auto it = std::ranges::find(deferredGrid, a_cell, &DeferredGridCell::cell);
		return it != deferredGrid.end() ? &*it : nullptr;
	}

	// An edge cell dropped unattached gets its auto water from whoever attaches it next: the engine
	// makes it only while the cell's flag says it hasn't been made, and set it when we skipped it.
	void DropDeferred(const DeferredGridCell& a_entry)
	{
		if (a_entry.water) {
			a_entry.cell->autoWaterLoaded = false;
		}
	}

	std::vector<RE::Actor*> ActorsIn(const RE::TESObjectCELL* a_cell)
	{
		std::vector<RE::Actor*> actors;
		a_cell->ForEachReference([&](RE::TESObjectREFR* a_ref) {
			auto* actor = a_ref ? a_ref->As<RE::Actor>() : nullptr;
			if (actor && !actor->IsPlayerRef()) {
				actors.push_back(actor);
			}
			return RE::BSContainer::ForEachResult::kContinue;
		});
		return actors;
	}

	// The land's own fade-in: BSLightingShaderProperty + 0x108 of each land quad, which the depth
	// prepass takes as the strength of its dithered alpha mask (ID 107762 + 0xB84, AlphaTestRef.w,
	// for multi-texture landscape). The engine raises it from 0 only for the cells of its own grid.
	// At 0 the prepass dithered the whole quad away and the lighting pass (depth test EQUAL) drew
	// nothing there: through the doorway the distant land showed where the street's ground was.
	void ShowLand(RE::TESObjectCELL* a_cell)
	{
		auto* land = a_cell && a_cell->IsExteriorCell() ? a_cell->GetRuntimeData().cellLand : nullptr;
		auto* data = land ? land->loadedData : nullptr;
		// Set on every land built while the player is indoors: the engine asks whether the player's
		// worldspace has distant land to blend into (ID 18791). Drawn with it, the street's ground was
		// black from inside.
		const bool blends = data && a_cell->GetRuntimeData().worldSpace->GetTerrainManager();
		for (int quad = 0; data && quad < 4; ++quad) {
			if (!data->mesh[quad]) {
				continue;
			}
			RE::BSVisit::TraverseScenegraphGeometries(data->mesh[quad], [blends](RE::BSGeometry* a_shape) {
				if (auto* property = netimmerse_cast<RE::BSLightingShaderProperty*>(a_shape->GetGeometryRuntimeData().shaderProperty.get())) {
					property->unk108 = 1.0f;
					property->SetFlags(RE::BSShaderProperty::EShaderPropertyFlag8::kNoLODLandBlend, !blends);
				}
				return RE::BSVisit::BSVisitControl::kContinue;
			});
		}
	}

	void BuildLand(RE::TESObjectCELL* a_cell)
	{
		auto* land = a_cell->GetRuntimeData().cellLand;
		land->LoadVertices(true, true);
		// While a loading screen is up it leaves out the meshes and their collision (it goes by the
		// screen's flag, ID 400336): a gate attached under the screen opened on a hole where the
		// ground was, filled a cell at a time by Prewarm. Its step that makes them doesn't ask.
		if (!land->loadedData->mesh[0]) {
			static REL::Relocation<void (*)(RE::TESObjectLAND*, bool)> buildMeshes{ REL::RelocationID(18334, 18750) };
			buildMeshes(land, true);
		}
		// The engine puts a cell's land collision into the Havok world as it attaches the cell (IDs
		// 18976, 19063), when this land wasn't built yet. Left out, no ground was found under the
		// street, which was never simulated: its people stood in their bind pose.
		static REL::Relocation<void (*)(RE::TESObjectCELL*)> addLandCollision{ REL::RelocationID(18537, 18996) };
		addLandCollision(a_cell);
		ShowLand(a_cell);
	}

	// Whether the engine animates a_cell's references itself: only for the interior the player is
	// in, or else for the grid's cells (TES, ID 13325).
	bool AnimatedByEngine(const RE::TESObjectCELL* a_cell)
	{
		auto* tes = RE::TES::GetSingleton();
		if (tes->interiorCell) {
			return a_cell == tes->interiorCell;
		}
		for (std::uint32_t x = 0; x < tes->gridCells->length; ++x) {
			for (std::uint32_t y = 0; y < tes->gridCells->length; ++y) {
				if (tes->gridCells->GetCell(x, y) == a_cell) {
					return true;
				}
			}
		}
		return false;
	}

	// What the engine does each frame for the cells the player is in, over the cell's animated
	// references (LOADED_CELL_DATA +0x40): their animation graphs (ID 18900), and a selective update
	// of their 3D by the frame's time, which runs their controllers. Without it the fire in Understone
	// Keep's braziers stood still behind the doorway (SE) or never started (AE). The engine's
	// per-reference update (ID 18894) isn't called for that: it skipped these references (it also
	// checks the 3D's room against the player's visible rooms).
	//
	// The particle systems aren't moved by the update itself: it returns flag 0x100 for a 3D that has
	// some, and ID 18894 then queues it (ID 19366) for the jobs that simulate them (ID 19387). Without
	// the queue the room's particles stood where they were when it was merged, still and out of
	// the doorway: no flames in the Bannered Mare's hearth seen from the street.
	void AnimateReferences(RE::TESObjectCELL* a_cell)
	{
		if (AnimatedByEngine(a_cell)) {
			return;
		}
		static REL::Relocation<void (*)(RE::TESObjectCELL*)> animate{ REL::RelocationID(18469, 18900) };
		static REL::Relocation<const float*>                 frameTime{ REL::RelocationID(514188, 400333) };
		static REL::Relocation<void (*)(RE::NiAVObject*)>    queueParticles{ REL::RelocationID(18952, 19366) };
		animate(a_cell);
		for (const auto& handle : a_cell->GetRuntimeData().loadedData->unk040) {
			const auto ref = handle.get();
			if (auto* object = ref ? ref->Get3D2() : nullptr) {
				// Anew for each, with ID 18894's flags: the update writes flags back into it.
				RE::NiUpdateData data{ *frameTime, RE::NiUpdateData::Flag::kNone };
				reinterpret_cast<std::uint32_t&>(data.flags) = 2;
				object->UpdateSelectedDownwardPass(data, 0);
				if (reinterpret_cast<std::uint32_t&>(data.flags) & 0x100) {
					queueParticles(object);
				}
			}
		}
	}
}

namespace Portal
{
	namespace
	{
		void Recenter(RE::bhkWorld* a_world, const RE::TESObjectCELL* a_cell);
	}

	RE::NiAVObject* RemoteCell::Cell3D(const RE::TESObjectCELL* a_cell)
	{
		auto* loaded = a_cell ? a_cell->GetRuntimeData().loadedData : nullptr;
		return loaded ? loaded->cell3D.get() : nullptr;
	}

	RE::NiAVObject* RemoteCell::Cell3D() const
	{
		return Cell3D(Cell());
	}

	bool RemoteCell::Attachable(const RE::TESObjectCELL* a_cell)
	{
		// Attached/Attaching by the engine means it's (becoming) a current cell; never steal it.
		// Except one the engine left attached for us on walking in (keptGrid).
		const auto state = a_cell ? a_cell->cellState.get() : CellState::kAttached;
		if (a_cell && state == CellState::kAttached && std::ranges::find(keptGrid, a_cell) != keptGrid.end()) {
			return true;
		}
		return a_cell && a_cell != RE::PlayerCharacter::GetSingleton()->GetParentCell() && state != CellState::kAttached && state != CellState::kAttaching &&
		       state != CellState::kDetaching;
	}

	std::vector<RE::TESObjectCELL*> RemoteCell::WithOuter() const
	{
		auto all = cells;
		all.insert(all.end(), outer.begin(), outer.end());
		return all;
	}

	void RemoteCell::RaiseToHigh(RE::Actor* a_actor)
	{
		auto* process = a_actor->GetActorRuntimeData().currentProcess;
		if (!process || !process->InHighProcess()) {
			a_actor->MoveToHigh();
		}
	}

	bool RemoteCell::TakeKept(RE::TESObjectCELL* a_cell)
	{
		return std::erase(keptGrid, a_cell) != 0;
	}

	void RemoteCell::DropKeptGrid()
	{
		if (keptGrid.empty()) {
			return;
		}
		// As the engine would have on the way in (TES::SetCurrentCell + 0x50E, + 0x58E) or out (ID 13317
		// + 0x82, + 0x1F3), their 3D under its root.
		REL::Relocation<void (*)(RE::TESObjectCELL*, bool, bool)> demoteActors{ REL::RelocationID(18577, 19046) };
		for (auto* cell : keptGrid) {
			RE::NiPointer<RE::NiAVObject> cell3D(Cell3D(cell));
			if (cell->cellState.get() == CellState::kAttached && cell3D->parent == keptRoot.get()) {
				keptRoot->DetachChild(cell3D.get());
				RE::TES::GetSingleton()->objRoot->AttachChild(cell3D.get(), true);
				if (cell->IsInteriorCell()) {
					DetachCell(cell, true);
					demoteActors(cell, true, false);
				} else {
					DetachCell(cell, cell->GetRuntimeData().worldSpace->GetSkyCell() == cell);
				}
			}
		}
		logger::info("portal: {} cell(s) kept attached across a crossing detached: no space behind a door took them", keptGrid.size());
		keptGrid.clear();
		LightScene::Dispose(handedLights);
		LightScene::Dispose(handedRoomLights);
		handedRoomShadowLights.clear();
	}

	RE::NiNode* RemoteCell::KeptRoot()
	{
		if (!keptRoot) {
			keptRoot.reset(RE::NiNode::Create(0));
		}
		return keptRoot.get();
	}

	void RemoteCell::TakeRoomLights(RE::ShadowSceneNode* a_scene, const RE::NiAVObject* a_cell3D)
	{
		LightScene::Dispose(handedRoomLights);
		handedRoomShadowLights.clear();
		// Not the player's own (a torch, a spell in hand): the engine makes those where the player is.
		auto*      player = RE::PlayerCharacter::GetSingleton();
		const auto ofRoom = [&](const RE::BSLight* a_light) {
			return LightScene::LightUnder(a_light, a_cell3D) && !LightScene::LightUnder(a_light, player->Get3D(false)) && !LightScene::LightUnder(a_light, player->Get3D(true));
		};
		handedRoomLights = LightScene::Take(a_scene, ofRoom);
		// Left in the scene, whose own removal lets go of their shadow maps.
		for (auto& light : a_scene->GetRuntimeData().activeShadowLights) {
			if (light && ofRoom(light.get())) {
				handedRoomShadowLights.emplace_back(light.get());
			}
		}
	}

	void RemoteCell::ReturnHandedRoom()
	{
		auto* cell = std::exchange(handedRoom, nullptr);
		roomTaken = nullptr;
		if (!cell) {
			return;
		}
		RE::NiPointer<RE::NiAVObject> cell3D(Cell3D(cell));
		if (cell->cellState.get() == CellState::kAttached && cell3D->parent == keptRoot.get()) {
			keptRoot->DetachChild(cell3D.get());
			RE::TES::GetSingleton()->objRoot->AttachChild(cell3D.get(), true);
			DetachCell(cell, true);
		}
		LightScene::Dispose(handedRoomLights);
		handedRoomShadowLights.clear();
		logger::warn("portal: {} handed over attached wasn't taken by the engine; detached", Probe::DescribeCell(cell));
	}

	namespace
	{
		// One of the cells kept round the gate walked through (RemoteCell::keepGateSide).
		bool OnGateSide(const RE::TESWorldSpace* a_world, std::int32_t a_x, std::int32_t a_y)
		{
			const auto* gate = RemoteCell::keepGateSide;
			return gate && a_world == gate->GetRuntimeData().worldSpace && std::abs(a_x - RemoteCell::keepGateCentre.x) <= RemoteCell::keepGateRadius &&
			       std::abs(a_y - RemoteCell::keepGateCentre.y) <= RemoteCell::keepGateRadius;
		}

		bool OnGateSide(RE::TESObjectCELL* a_cell)
		{
			const auto* at = a_cell->IsExteriorCell() ? a_cell->GetCoordinates() : nullptr;
			return at && OnGateSide(a_cell->GetRuntimeData().worldSpace, at->cellX, at->cellY);
		}

		// The grid's lights under the cells a_which picks, out of the world scene. Not the player's
		// own (a torch, a spell in hand): those go where the player goes.
		template <class F>
		std::vector<RE::NiPointer<RE::BSLight>> TakeGridLights(F&& a_which)
		{
			auto* world = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
			auto* player = RE::PlayerCharacter::GetSingleton();
			auto* grid = RE::TES::GetSingleton()->gridCells;
			std::vector<const RE::NiAVObject*> cells;
			for (std::uint32_t i = 0; grid && i < grid->length * grid->length; ++i) {
				auto* cell = grid->cells[i];
				auto* loaded = cell && a_which(cell) ? cell->GetRuntimeData().loadedData : nullptr;
				if (auto* cell3D = loaded ? loaded->cell3D.get() : nullptr) {
					cells.push_back(cell3D);
				}
			}
			return LightScene::Take(world, [&](const RE::BSLight* a_light) {
				return !LightScene::LightUnder(a_light, player->Get3D(false)) && !LightScene::LightUnder(a_light, player->Get3D(true)) &&
				       std::ranges::any_of(cells, [&](const RE::NiAVObject* a_cell3D) { return LightScene::LightUnder(a_light, a_cell3D); });
			});
		}
	}

	void RemoteCell::TakeStreetLights()
	{
		LightScene::Dispose(handedLights);
		lightsToRefresh.clear();
		handedLights = TakeGridLights([](RE::TESObjectCELL*) { return true; });
	}

	void RemoteCell::TakeGateSideLights()
	{
		// What Release put there: the lights of the side about to be entered.
		enteredLights = std::move(handedLights);
		lightsToRefresh.clear();
		handedLights = TakeGridLights([](RE::TESObjectCELL* a_cell) { return OnGateSide(a_cell); });
	}

	void RemoteCell::InstallHandedGraph()
	{
		REL::Relocation<RE::BSPortalGraph* (*)(RE::TESWorldSpace*)> worldGraph{ REL::RelocationID(20070, 20513) };
		auto* graph = worldGraph(handedOver.front()->GetRuntimeData().worldSpace);
		SEAMLESS_ASSERT(graph);
		auto* scene = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
		// The change frees the list of occlusion planes of the graph taken out, which only the attach of
		// its cells fills. Those at a city gate stay attached for the way back: kept aside for the call.
		auto*                                                left = scene->GetRuntimeData().portalGraph;
		std::array<std::byte, sizeof(left->occlusionShapes)> planes{};
		if (left) {
			std::memcpy(planes.data(), &left->occlusionShapes, planes.size());
			std::memset(&left->occlusionShapes, 0, planes.size());
		}
		scene->SetPortalGraph(graph);
		if (left) {
			std::memcpy(&left->occlusionShapes, planes.data(), planes.size());
		}
	}

	void RemoteCell::GiveStreetLights()
	{
		GiveToWorld(handedLights);
	}

	void RemoteCell::GiveEnteredLights()
	{
		GiveToWorld(enteredLights);
	}

	void RemoteCell::GiveToWorld(std::vector<RE::NiPointer<RE::BSLight>>& a_lights)
	{
		if (a_lights.empty()) {
			return;
		}
		auto*      world = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
		const auto held = a_lights.size();
		auto       given = a_lights;
		const int  taken = LightScene::Give(world, a_lights, [](const RE::BSLight*) { return true; });
		std::erase_if(given, [&](const RE::NiPointer<RE::BSLight>& a_light) { return std::ranges::find(a_lights, a_light) != a_lights.end(); });
		// The nearest walk first (from the back).
		const auto at = RE::PlayerCharacter::GetSingleton()->GetPosition();
		std::ranges::sort(given, std::greater{}, [&](const RE::NiPointer<RE::BSLight>& a_light) { return a_light->light->world.translate.GetSquaredDistance(at); });
		lightsToRefresh = std::move(given);
		// The rest the world scene has made anew already.
		logger::info("portal: {} of the street's {} light(s) moved into the world scene as they were", taken, held);
		LightScene::Dispose(a_lights);
	}

	void RemoteCell::SpreadRefresh(RE::BSTArray<RE::NiPointer<RE::BSLight>>& a_queue)
	{
		RE::BSTArray<RE::NiPointer<RE::BSLight>> others;
		for (auto& light : a_queue) {
			if (std::ranges::find(lightsToRefresh, light) == lightsToRefresh.end()) {
				others.push_back(light);
			}
		}
		a_queue = std::move(others);
	}

	void RemoteCell::RefreshStreetLights()
	{
		if (!lightsToRefresh.empty()) {
			LightScene::Refresh(RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0], lightsToRefresh, 4);
		}
	}

	namespace
	{
		std::uint64_t CellKey(std::int32_t a_x, std::int32_t a_y)
		{
			return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(a_x)) << 32) | static_cast<std::uint32_t>(a_y);
		}

		std::uint64_t CellKeyAt(const RE::NiPoint3& a_pos)
		{
			return CellKey(static_cast<std::int32_t>(std::floor(a_pos.x / 4096.0f)), static_cast<std::int32_t>(std::floor(a_pos.y / 4096.0f)));
		}
	}

	void RemoteCell::FindPersistent(const std::vector<RE::TESObjectCELL*>& a_cells)
	{
		persistentCandidates.cells = a_cells;
		persistentCandidates.refs.clear();
		persistentCandidates.actors.clear();
		auto* first = a_cells.empty() ? nullptr : a_cells.front();
		auto* world = first && !first->IsInteriorCell() ? first->GetRuntimeData().worldSpace : nullptr;
		if (!world || !world->persistentCell) {
			return;
		}
		std::unordered_set<std::uint64_t> shown;
		for (auto* cell : a_cells) {
			if (auto* coordinates = cell->IsInteriorCell() ? nullptr : cell->GetCoordinates()) {
				shown.insert(CellKey(coordinates->cellX, coordinates->cellY));
			}
		}
		// Everyone, wherever they stand now: a town's people walk into the street and out of it.
		world->persistentCell->ForEachReference([&](RE::TESObjectREFR* a_ref) {
			if (!a_ref) {
				return RE::BSContainer::ForEachResult::kContinue;
			}
			if (a_ref->As<RE::Actor>()) {
				persistentCandidates.actors.emplace_back(a_ref);
			} else if (shown.contains(CellKeyAt(a_ref->GetPosition()))) {
				persistentCandidates.refs.emplace_back(a_ref);
			}
			return RE::BSContainer::ForEachResult::kContinue;
		});
	}

	RemoteCell::PersistentByCell RemoteCell::PersistentIn(int& a_newlyQueued)
	{
		PersistentByCell found;
		std::unordered_map<std::uint64_t, const RE::TESObjectCELL*> byCoordinates;
		for (auto* cell : persistentCandidates.cells) {
			if (auto* coordinates = cell->IsInteriorCell() ? nullptr : cell->GetCoordinates()) {
				byCoordinates.emplace(CellKey(coordinates->cellX, coordinates->cellY), cell);
			}
		}
		// The engine's model loader, as TESObjectREFR::Enable (ID 19800) queues a reference's 3D:
		// read on its loader threads, set on the main thread when done.
		static REL::Relocation<void**>                                                     modelLoader{ REL::RelocationID(514183, 400332) };
		static REL::Relocation<void (*)(void*, RE::TESObjectREFR*, std::uint32_t, bool)> queueReference{ REL::RelocationID(12910, 13057) };
		static REL::Relocation<std::uint32_t (*)(RE::TES*, RE::TESObjectCELL*, std::uint32_t)> loadPriority{ REL::RelocationID(13176, 13321) };
		int queued = 0, loadedHere = 0;
		// The worldspace's people without 3D are most of them, and left out below anyway.
		for (const auto& actor : persistentCandidates.actors) {
			if (actor->Get3D()) {
				if (const auto cell = byCoordinates.find(CellKeyAt(actor->GetPosition())); cell != byCoordinates.end()) {
					found[cell->second].push_back(actor->GetFormID());
				}
			}
		}
		for (const auto& candidate : persistentCandidates.refs) {
			auto* const      ref = candidate.get();
			const RE::FormID id = ref->GetFormID();
			const auto       cell = byCoordinates.find(CellKeyAt(ref->GetPosition()));
			if (cell == byCoordinates.end()) {
				continue;
			}
			// A game loaded indoors after being outdoors in the same session leaves them without 3D
			// (a fresh start doesn't): Belethor's house with its porch, the paving of Whiterun's
			// market were missing from the view out, and with no collision under the door the
			// player walking out was put 135 units down in the stream below the porch. Queued here
			// for the engine's loader: loaded on the main thread, 137 of them around Whiterun's gate
			// stopped the game for 0.8 s. The queue counts each in its cell's queued references
			// (ID 19151), which the readiness in Update waits for, and the loader counts it off when
			// it is done, with 3D or without (a model it can't load).
			// Not doors: merged with the street, a door's 3D stands where the interior shows it, and
			// the doorway mapped from it sent the player walking out of Belethor's to the far side
			// of Whiterun.
			if (!ref->Get3D()) {
				auto* base = ref->GetBaseObject();
				auto* model = base ? base->As<RE::TESModel>() : nullptr;
				if (!model || !model->GetModel() || !model->GetModel()[0] || base->Is(RE::FormType::Door) || ref->IsDisabled() || ref->IsDeleted() ||
					static_cast<RE::TESObject*>(base)->IsMarker()) {
					continue;
				}
				// Once per attach: queued again at every look, one the loader finished without 3D would
				// be counted in its cell anew each time, and the space never counted as loaded.
				// A reference still filed under a cell without loaded data (the worldspace's persistent
				// cell) has nowhere to be counted (ID 19151 crashed on it): loaded here.
				auto* parent = ref->GetParentCell();
				if (parent && parent->GetRuntimeData().loadedData) {
					if (persistentQueued.insert(id).second) {
						queueReference(*modelLoader, ref, loadPriority(RE::TES::GetSingleton(), parent, 0), false);
						++queued;
					}
					continue;
				}
				// Once per attach too: a model that gives no 3D was read from disk again on the main
				// thread four times a second.
				if (!persistentLoadTried.insert(id).second) {
					continue;
				}
				ref->Load3D(false);
				if (!ref->Get3D()) {
					continue;
				}
				++loadedHere;
			}
			found[cell->second].push_back(id);
		}
		a_newlyQueued = queued;
		if (loadedHere) {
			logger::info("portal: 3D of {} persistent reference(s) without a loaded cell loaded at once", loadedHere);
		}
		return found;
	}

	int RemoteCell::AdoptPersistent(RE::TESObjectCELL* a_cell, const PersistentByCell& a_persistent)
	{
		// Outdoors, persistent references (a house, its porch: Riverwood's Trader) belong to the
		// worldspace's persistent cell; the grid attaches their 3D to the cell they stand in. When the
		// player goes inside, the engine takes them off it (some frames after the cell change), and
		// the cell alone left a hole where the building was. Their 3D still exists, unparented:
		// hang it under the cell again. Repeated from Update for the ones taken off later.
		auto* cell3D = Cell3D(a_cell) ? Cell3D(a_cell)->AsNode() : nullptr;
		const auto refs = a_persistent.find(a_cell);
		if (!cell3D || refs == a_persistent.end()) {
			return 0;
		}
		auto* root = scene.get();
		auto* havokWorld = a_cell->GetbhkWorld();
		int   restored = 0;
		int   hung = 0;
		for (const auto id : refs->second) {
			auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
			auto* object = ref ? ref->Get3D() : nullptr;
			if (!object) {
				continue;
			}
			// A town's people are persistent: not in the cell's own list, so not raised to the high
			// process with the cell's actors (AttachOne). Left in the low process the engine gives
			// them while the player is indoors, they moved in a jump every few seconds and didn't
			// animate, seen through the doorway.
			if (auto* actor = ref->As<RE::Actor>(); actor && stepExterior && !actor->IsDead() && !(debugSkip & 256)) {
				RaiseToHigh(actor);
			}
			// The 3D may hang in a node the engine took off the scene as a whole (the persistent
			// cell's own); that node is what goes under the portal root.
			RE::NiAVObject* top = object;
			while (top->parent) {
				top = top->parent;
			}
			// Hung in a cell of the street beyond those shown (outer), which hangs in no scene: the
			// reference alone comes under the portal root. Taken whole, the sixteen cells were drawn
			// and moved with the street. The persistent references standing in those cells are taken
			// too: the city's far walls and houses, which the engine's detach used to leave in one
			// node of their own (seen from the Bannered Mare's door, the mountains showed where
			// Whiterun's wall stands).
			// They hang in one node of ours, as the engine's did: each on its own under the portal root
			// (424 looking out of the Bannered Mare) was merged, unmerged and released one by one.
			if (top == outerRoot.get()) {
				RE::NiPointer<RE::NiAVObject> keep(object);
				object->parent->DetachChild(object);
				if (!outerPersistent) {
					outerPersistent.reset(RE::NiNode::Create(0));
					root->AttachChild(outerPersistent.get(), true);
					borrowedPersistent.emplace_back(outerPersistent);
					++hung;
				}
				// One whose 3D came after the node was merged with the street goes on its own, to be
				// placed and its bounds moved as the node's were then (Manager's MergePersistent).
				if (outerPersistent->parent == root) {
					outerPersistent->AttachChild(object, true);
					outerPersistentRefs.emplace_back(object);
					top = root;
				} else {
					top = object;
				}
			}
			if (top != root && top->AsNode() != RE::Main::WorldRootNode()) {
				root->AttachChild(top, true);
				borrowedPersistent.emplace_back(top);
				++hung;
			}
			// Their collision went with them: the engine took their bodies out of the worldspace's
			// Havok world too. Whiterun's market street is one (WRMainRoadMarket): simulated from
			// indoors, the people walking on it sank through it to the land 100 units below, and
			// were seen up to their heads in the ground, also after walking out. Put back in.
			// Not a door held open passable, whose bodies were taken out on purpose (a city gate's).
			if (havokWorld && !ref->As<RE::Actor>() && !Portal::Doors::BodiesHidden(ref->GetFormID())) {
				RE::BSVisit::TraverseScenegraphObjects(object, [&](RE::NiAVObject* a_object) {
					auto* collision = a_object->collisionObject ? netimmerse_cast<RE::bhkNiCollisionObject*>(a_object->collisionObject.get()) : nullptr;
					auto* body = collision ? collision->body.get() : nullptr;
					// (Nor one kept out of the gate's passage, ClearPassage.)
					if (body && !body->GetWorld1() && std::ranges::none_of(passageCleared, [&](const auto& a_cleared) { return a_cleared.get() == body; })) {
						body->MoveToWorld(havokWorld);
						++restored;
					}
					return RE::BSVisit::BSVisitControl::kContinue;
				});
			}
		}
		if (restored) {
			logger::info("portal: {} collision object(s) of persistent references put back into {:08X}'s Havok world", restored, a_cell->GetFormID());
		}
		return hung;
	}

	void RemoteCell::AttachOne(RE::TESObjectCELL* a_cell)
	{
		// 19111 loads the cell's temporary references (no-op when loaded); 18976 attaches it
		// under a parent node of our choosing; 19063 finishes the attach (state -> Attached).
		REL::Relocation<bool (*)(RE::TESObjectCELL*)>               loadTempData{ REL::RelocationID(18637, 19111) };
		REL::Relocation<void (*)(RE::TESObjectCELL*, RE::NiNode*)> attachCell{ REL::RelocationID(18518, 18976) };
		REL::Relocation<std::uint8_t (*)(RE::TESObjectCELL*, bool)> finishAttach{ REL::RelocationID(18594, 19063) };
		// The engine's attach installs the cell's room/portal occlusion graph in the *world* light
		// scene (ShadowSceneNode::SetPortalGraph on State slot 0). Left there, the main view culled
		// with the remote cell's rooms: actors outside them (the player, every NPC) vanished, and the
		// main view accumulated the remote cell's geometry too, colliding with the portal pass's
		// render passes and crashing. AttachGraphHook keeps the engine from installing it.
		// Deliberately no graph on the portal scene: a light scene with a graph expects the culling process to carry a
		// portal-graph entry (ID 106322), which our cull context doesn't, and it crashed; without
		// one the remote cell's rooms render fine.
		auto* worldScene = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
		auto* worldGraph = worldScene ? worldScene->GetRuntimeData().portalGraph : nullptr;
		if (TakeKept(a_cell)) {
			RE::NiPointer<RE::NiAVObject> cell3D(Cell3D(a_cell));
			cell3D->parent->DetachChild(cell3D.get());
			scene->AttachChild(cell3D.get(), true);
			// Going indoors leaves the street's Havok world inactive. Detached and attached again by the
			// engine's calls it came back active; kept attached it stayed inactive: stepped, it moved
			// nothing, and the street's people stood still or jumped along their paths now and then.
			Havok::Activate(a_cell->GetbhkWorld());
			const auto ofCell = [&](const RE::BSLight* a_light) { return LightScene::LightUnder(a_light, cell3D.get()); };
			adoptedLights += LightScene::Give(scene.get(), handedLights, ofCell);
			adoptedLights += LightScene::Give(scene.get(), handedRoomLights, ofCell);
			std::erase_if(handedRoomShadowLights, [&](const RE::NiPointer<RE::BSLight>& a_light) {
				if (!ofCell(a_light.get())) {
					return false;
				}
				lateLights.push_back(a_light);
				++adoptedLights;
				return true;
			});
		} else {
			if (a_cell->IsExteriorCell()) {
				// The maps a cell's rooms are filed in come with its worldspace's portal graph. The engine
				// makes them on entering the worldspace, before it attaches any cell there; the attach
				// itself only as its last step, after the rooms. The first cell attached of a dungeon the
				// player hadn't been in since the start crashed if it had rooms.
				REL::Relocation<RE::BSPortalGraph* (*)(RE::TESWorldSpace*)> makeWorldGraph{ REL::RelocationID(20071, 20514) };
				makeWorldGraph(a_cell->GetRuntimeData().worldSpace);
			}
			loadTempData(a_cell);
			attachingRemote = true;
			attachCell(a_cell, scene.get());
			finishAttach(a_cell, true);
			attachingRemote = false;
		}
		// The land's meshes are built only when the engine loads a cell into its own grid (IDs 13285
		// and 13427 call this right after 19063), which a remote cell never goes through: a street
		// read from disk while the player is indoors (a game loaded in a room) had no ground through
		// the doorway until the player had been outside once. A land already built is left as it is.
		// Not GetLand(): it makes an empty land for a cell whose own is not loaded, built flat at
		// the engine's "no data" height of -27000 units.
		auto* land = a_cell->IsExteriorCell() ? a_cell->GetRuntimeData().cellLand : nullptr;
		if (land && land->data.flags.any(RE::OBJ_LAND::Flag::kVertexNormals_HeightMap, RE::OBJ_LAND::Flag::kVertexColors, RE::OBJ_LAND::Flag::kLayers, RE::OBJ_LAND::Flag::kMPCD)) {
			if (land->loadedData) {
				BuildLand(a_cell);
			} else {
				landPending.push_back(a_cell);
			}
		}
		ShowLand(a_cell);
		if (worldScene) {
			worldScene->SetPortalGraph(worldGraph);
		}
		cells.push_back(a_cell);
		held.push_back(a_cell);

		// High process so the engine runs full AI, animation and movement for its NPCs; it does
		// not demote them again while the cell stays attached.
		for (auto* actor : ActorsIn(a_cell)) {
			if (!actor->IsDead() && !(debugSkip & 256)) {
				RaiseToHigh(actor);
			}
		}
		// A light ref creates its light when its 3D loads. In a cell that is still loaded from an
		// earlier visit nothing loads, and the lights the engine removed when the player left were
		// never made again: the portal showed it unlit. TES::SetCurrentCell recreates them with
		// ID 19059 (cell, true), which runs ID 19678 (CreatePointLight) for each reference with 3D;
		// they land in the world scene and are adopted like any other.
		REL::Relocation<void (*)(RE::TESObjectCELL*, bool)> attachRefLights{ REL::RelocationID(18590, 19059) };
		if (!(debugSkip & 2)) {
			attachRefLights(a_cell, true);
		}
		if (!(debugSkip & 4)) {
			adoptedLights += LightScene::Adopt(scene.get(), Cell3D(a_cell), lateLights);
		}
	}

	int RemoteCell::GridRadius()
	{
		// Not the setting: looked up by name for every shape drawn, it doubled the frame.
		return static_cast<int>(RE::TES::GetSingleton()->gridCells->length) / 2;
	}

	namespace
	{
		// The game's loader thread, held between two of its tasks while the main thread reads from the
		// files: both note what they are reading in the same globals.
		class LoaderStopped
		{
		public:
			LoaderStopped()
			{
				static REL::Relocation<void (*)(void*)> pause{ REL::RelocationID(73976, 75712) };
				pause(Loader());
			}
			~LoaderStopped()
			{
				static REL::Relocation<void (*)(void*)> resume{ REL::RelocationID(73977, 75713) };
				resume(Loader());
			}
			LoaderStopped(const LoaderStopped&) = delete;
			LoaderStopped& operator=(const LoaderStopped&) = delete;

		private:
			static void* Loader()
			{
				static REL::Relocation<void**> loader{ REL::RelocationID(524542, 411121) };
				return *loader;
			}
		};
	}

	namespace
	{
		// What the save has on the forms of a cell just read waits in a list (BGSSaveLoadGame + 0x318, a
		// BSTArray of pointers) until the next attach applies it (ID 35567). The engine attaches in the same
		// frame. We read frames to seconds before, and a reference the save has as deleted was freed by the
		// engine's garbage collector (ID 36480) meanwhile, the list still pointing at it: a crash at the
		// attach. The collector leaves a reference that is held in its queue. Applied right after the read
		// instead, an actor's animation was asked for with its cell not attached, and the game hung.
		struct WaitingChange
		{
			std::byte    unk00[0x10];
			RE::TESForm* form;
		};
		std::vector<RE::TESObjectREFRPtr> waitingRefs;

		std::span<WaitingChange*> WaitingChanges()
		{
			auto* loader = reinterpret_cast<std::byte*>(RE::BGSSaveLoadGame::GetSingleton());
			return { *reinterpret_cast<WaitingChange***>(loader + 0x318), *reinterpret_cast<std::uint32_t*>(loader + 0x328) };
		}

		// With the loader thread stopped: it adds to the list too.
		void HoldWaitingRefs()
		{
			std::vector<RE::TESObjectREFRPtr> refs;
			for (const auto* change : WaitingChanges()) {
				if (auto* ref = change->form->AsReference()) {
					refs.emplace_back(ref);
				}
			}
			waitingRefs = std::move(refs);  // not emptied first: held throughout
		}
	}

	void RemoteCell::ReleaseAppliedRefs()
	{
		if (!waitingRefs.empty() && WaitingChanges().empty()) {
			waitingRefs.clear();
		}
	}

	RE::TESObjectCELL* RemoteCell::CellAt(RE::TESWorldSpace* a_world, int a_x, int a_y)
	{
		struct Place
		{
			const RE::TESWorldSpace* world;
			int                      x, y;
			bool                     operator==(const Place&) const = default;
		};
		// Asked for a cell the files don't have, the engine goes through all of them each time, 0.5 ms and
		// more: at a gate walked out of, the city's edge kept the city from being there in the first frame.
		static std::vector<Place> without;
		const Place               place{ a_world, a_x, a_y };
		const bool                empty = std::ranges::contains(without, place);
		const auto                x = static_cast<std::int16_t>(a_x), y = static_cast<std::int16_t>(a_y);
		const auto                known = a_world->cellMap.find(RE::CellID{ y, x });
		RE::TESObjectCELL*        cell = nullptr;
		if (known != a_world->cellMap.end() && known->second->cellFlags.any(RE::TESObjectCELL::Flag::kHasTempData)) {
			cell = known->second;
		} else if (!empty) {
			// LoadCell notes the worldspace it reads for in a global (ID 400462) before it stops the loader
			// thread, not after. That thread files the large references it is reading by the same global:
			// those of the land just walked out into, under the city whose cells were looked up meanwhile.
			const LoaderStopped stopped;
			cell = a_world->LoadCell(x, y);
			HoldWaitingRefs();
		}
		// In the player's worldspace the engine makes one up to fill the grid, gone once the player leaves.
		if (!empty && (!cell || cell->IsDynamicForm())) {
			without.push_back(place);
		}
		return cell;
	}

	namespace
	{
		// A trip the engine's way deletes the large references of the worldspace left (ID 18237), while their
		// cells stay in memory. The engine has them read again once the player is back in that worldspace; a
		// cell attached behind a gate before that was without them, Riften's outer gatehouse and road missing
		// until a moment after the player had walked out. Read into their cell with what its loader thread
		// reads them with (ID 15360 ({ reference, cell, place }, result)). Unloading the cell to have it read
		// anew would do too, but one the engine's buffer holds came back without its ground.
		void ReadDeletedLargeRefs(RE::TESObjectCELL* a_cell)
		{
			struct Wanted
			{
				RE::FormID ref, cell;
				RE::CellID place;
			};
			static REL::Relocation<void (*)(const Wanted&, RE::TESObjectREFRPtr&)> read{ REL::RelocationID(15187, 15360) };
			const auto* at = a_cell->GetCoordinates();
			const RE::CellID place{ static_cast<std::int16_t>(at->cellY), static_cast<std::int16_t>(at->cellX) };
			const auto&      byCell = a_cell->GetRuntimeData().worldSpace->largeRefData.cellFormIDMapFiltered;
			const auto       entry = byCell.find(place);
			if (entry == byCell.end() || a_cell->cellState.get() != CellState::kUnattached) {
				return;
			}
			// The array's first number is how many follow.
			for (const auto id : std::span(entry->second + 1, *entry->second)) {
				if (!RE::TESForm::LookupByID(id)) {
					const LoaderStopped  stopped;
					RE::TESObjectREFRPtr ref;
					read(Wanted{ id, a_cell->GetFormID(), place }, ref);
				}
			}
		}
	}

	namespace
	{
		GridPlace PlaceOf(RE::TESObjectCELL* a_cell)
		{
			const auto* at = a_cell->GetCoordinates();
			return { at->cellX, at->cellY };
		}
	}

	bool RemoteCell::Read(RE::TESObjectCELL* a_cell, int a_radius, std::optional<GridPlace> a_centre)
	{
		if (a_cell->IsInteriorCell()) {
			// Being read on the cell loader's thread (Preload): attached once that is done, and its
			// references' 3D with it. The loader's task ended about 3 s before the 3D of Dragonsreach's
			// hall was in, and an attach between found the hall's load queues empty.
			return !Preload::Reading(a_cell);
		}
		// By count, not until every call is quick: a cell that can't be read would be tried forever.
		static RE::FormID of = 0;
		static int        next = 0;
		if (std::exchange(of, a_cell->GetFormID()) != a_cell->GetFormID()) {
			next = 0;
		}
		const int   side = 2 * a_radius + 1;
		auto*       world = a_cell->GetRuntimeData().worldSpace;
		const auto  around = a_centre.value_or(PlaceOf(a_cell));
		while (next < side * side) {
			const auto started = std::chrono::steady_clock::now();
			if (auto* cell = CellAt(world, around.x + next % side - a_radius, around.y + next / side - a_radius)) {
				ReadDeletedLargeRefs(cell);
			}
			++next;
			// A cell in memory is only looked up.
			if (std::chrono::steady_clock::now() - started > std::chrono::microseconds(500)) {
				return false;
			}
		}
		next = 0;
		return true;
	}

	bool RemoteCell::Attach(RE::TESObjectCELL* a_cell, bool a_toMerge, bool a_show, int a_radius, std::optional<GridPlace> a_centre)
	{
		if (!a_cell->IsInteriorCell()) {
			DetachLeaving(true);
		}
		if (!cells.empty() || !Attachable(a_cell)) {
			return false;
		}
		scene = LightScene::Create();
		if (a_show) {
			LightScene::Show(scene.get());
		}
		generation = ++lastGeneration;
		adoptedLights = 0;
		persistentQueued.clear();
		persistentLoadTried.clear();
		persistentCandidates = {};
		persistentCheck = 0.0f;
		roundNext = 0;
		roundPersistent.clear();
		attachedAt = std::chrono::steady_clock::now();
		handedOver.clear();
		// A cell still loaded from the player's visit (they just came through the door) has nothing
		// left to build; the long wait is for cells whose 3D is being loaded now.
		// One read into memory beforehand counts once its references' 3D is there as well. Preload
		// holds its own rooms back until then (Preload::Reading); one let through with 3D still queued
		// (given up on after 5 s without progress, or read by the engine's own preloading) waits like a
		// room being loaded now.
		const auto* loadedData = a_cell->GetRuntimeData().loadedData;
		bool        preloaded = Cell3D(a_cell) != nullptr && a_cell->cellState.get() != CellState::kBuilding3D && loadedData->queuedRefCount == 0 && loadedData->criticalQueuedRefCount == 0;
		// Attaching a cell, and fetching an exterior's neighbours, emptied the world scene of its
		// lights (25 -> 0 in a lit room: seen from inside, every candle and fire went dark for
		// good, since nothing makes them again while the cell stays loaded), through the change of
		// its room graph that AttachGraphHook now prevents. Whatever still goes is put back.
		const auto worldLights = LightScene::WorldLights();
		// The door's cell can be in memory without having been read from the plugin files: a game
		// loaded indoors holds the exterior cells of persistent references (the door) as shells, with
		// no land and no temporary references. Read like its neighbours below (a no-op when it was).
		if (!a_cell->IsInteriorCell() && !(debugSkip & 8)) {
			auto* world = a_cell->GetRuntimeData().worldSpace;
			auto* coordinates = a_cell->GetCoordinates();
			if (world && coordinates && CellAt(world, coordinates->cellX, coordinates->cellY) != a_cell) {
				logger::warn("portal: {} is not the worldspace's cell at its coordinates", Probe::DescribeCell(a_cell));
			}
		}
		const auto keptBefore = keptGrid.size();
		AttachOne(a_cell);
		// Outdoors the doorway looks out over more than the one cell its door is in: an exterior
		// cell's land and objects only reach to its border, so the neighbours are attached too.
		if (!a_cell->IsInteriorCell() && !(debugSkip & 8)) {
			auto* world = a_cell->GetRuntimeData().worldSpace;
			auto* coordinates = a_cell->GetCoordinates();
			if (world && coordinates) {
				centre = a_centre.value_or(PlaceOf(a_cell));
				for (int dy = -a_radius; dy <= a_radius; ++dy) {
					for (int dx = -a_radius; dx <= a_radius; ++dx) {
						const auto x = static_cast<std::int16_t>(centre.x + dx), y = static_cast<std::int16_t>(centre.y + dy);
						if (x == coordinates->cellX && y == coordinates->cellY) {
							continue;
						}
						// Beyond the nine only what is attached already (keepGateSide), the rest one a
						// frame (Update): all in one frame they were most of a hitch at the gate.
						const bool kept = std::ranges::any_of(keptGrid, [&](RE::TESObjectCELL* a_kept) {
							const auto* at = a_kept->GetRuntimeData().worldSpace == world ? a_kept->GetCoordinates() : nullptr;
							return at && at->cellX == x && at->cellY == y;
						});
						if (!kept && std::max(std::abs(dx), std::abs(dy)) > kNeighbourRadius) {
							ringPending.emplace_back(x, y);
							continue;
						}
						// Loaded from disk if needed (a game loaded indoors); the 3D then loads like
						// the door's own cell's, and the portal waits for all of them.
						auto* neighbour = CellAt(world, x, y);
						if (neighbour && Attachable(neighbour)) {
							preloaded &= Cell3D(neighbour) != nullptr;
							AttachOne(neighbour);
						}
					}
				}
			}
		}
		whole = keptBefore - keptGrid.size() == cells.size();
		// The rest of the grid walked in from (see keepGridOnEntry). Behind an interior, or a street of
		// another worldspace, they are nobody's.
		if (!a_cell->IsInteriorCell()) {
			for (auto* cell : keptGrid) {
				if (cell->cellState.get() != CellState::kAttached || cell->GetRuntimeData().worldSpace != a_cell->GetRuntimeData().worldSpace) {
					continue;
				}
				if (!outerRoot) {
					outerRoot.reset(RE::NiNode::Create(0));
				}
				RE::NiPointer<RE::NiAVObject> cell3D(Cell3D(cell));
				cell3D->parent->DetachChild(cell3D.get());
				outerRoot->AttachChild(cell3D.get(), true);
				outer.push_back(cell);
				held.push_back(cell);
			}
			std::erase_if(keptGrid, [&](RE::TESObjectCELL* a_kept) { return std::ranges::find(outer, a_kept) != outer.end(); });
			outerLights = std::move(handedLights);
			handedLights.clear();
		}
		DropKeptGrid();
		prewarmCells.clear();
		prewarmLand = nullptr;
		worldMapClouds.reset();
		handedWorldMapClouds.reset();
		// Also a city's streets behind its gate: the trip through it set the grid up there in a frame
		// of 150-180 ms, a fifth of it reading the cells beyond the nine shown from the files.
		prewarmModel = !a_cell->IsInteriorCell();
		if (prewarmModel) {
			const int radius = GridRadius();
			for (int dy = -radius; dy <= radius; ++dy) {
				for (int dx = -radius; dx <= radius; ++dx) {
					prewarmCells.emplace_back(static_cast<std::int16_t>(centre.x + dx), static_cast<std::int16_t>(centre.y + dy));
				}
			}
		}
		// All the cells' persistent references in one pass over the worldspace's persistent cell
		// (thousands of references in a city): done per cell, it was most of an attach.
		if (!(debugSkip & 1)) {
			const Perf::Scope scope("attach persistent");
			int               newlyQueued = 0;
			const auto        street = WithOuter();
			FindPersistent(street);
			const auto persistent = PersistentIn(newlyQueued);
			if (newlyQueued) {
				logger::info("portal: 3D of {} persistent reference(s) queued for loading", newlyQueued);
			}
			for (auto* cell : street) {
				// Their lights (a lantern on a house) come with them.
				if (AdoptPersistent(cell, persistent) && !(debugSkip & 4)) {
					adoptedLights += LightScene::Adopt(scene.get(), Cell3D(cell), lateLights);
				}
			}
		}
		if (auto* worldScene = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0]) {
			const auto kept = LightScene::WorldLights();
			// A light of the attached cells left the world scene because it was adopted into the
			// portal's (a cell the player left a moment ago can still have its lights there); put
			// back, it would be registered in both.
			const auto ofRemote = [&](const RE::NiPointer<RE::BSLight>& a_light) {
				for (const RE::NiAVObject* node = a_light->light.get(); node; node = node->parent) {
					if (std::ranges::any_of(cells, [&](RE::TESObjectCELL* a_cell) { return Cell3D(a_cell) == node; })) {
						return true;
					}
				}
				return false;
			};
			int restored = 0;
			for (const auto& light : worldLights) {
				if (std::ranges::find(kept, light) == kept.end() && !ofRemote(light)) {
					worldScene->AddLight(light.get());
					++restored;
				}
			}
			if (restored) {
				logger::info("portal: {} world light(s) put back after the attach", restored);
			}
		}
		// An interior is merged and must be there in the frame of arrival (the camera is standing in
		// it). An exterior goes through the portal pass, which has drawn stale render passes of
		// cells attached in the very frame the player left them: it waits a moment. Not so a street
		// merged into the interior just walked into: until it was, the room was lit without the
		// street's houses around it (Warmaiden's with the daylight of the lights outside its door
		// on the floor), and changed half a second after walking in.
		quietRequired = !preloaded ? kQuietSecondsRequired : a_cell->IsInteriorCell() || a_toMerge ? kQuietSecondsPreloaded : kQuietSecondsLeftCell;
		steppedFrames = 0;
		quietSeconds = 0.0f;
		// Per remote space: carried over, a queue the previous cell left stuck at the same count
		// made the next one count as loaded before it had loaded anything.
		lastQueued = 0;
		mostQueued = 0;
		stuckSeconds = 0.0f;
		ready = false;
		readySeconds = 0.0f;
		itemsChecked = false;
		groundFound = false;
		groundCheck = 0.0f;
		logger::info("portal: attached {} (+{} neighbouring cells, {} lights)", Probe::DescribeCell(a_cell), cells.size() - 1, adoptedLights);
		return true;
	}

	// RE::BSVisit's walk without its std::function: a city's cells are walked several times in the
	// frame of a crossing.
	template <class F>
	void EachObject(RE::NiAVObject* a_root, const F& a_visit)
	{
		a_visit(a_root);
		if (auto* node = a_root->AsNode()) {
			for (auto& child : node->GetChildren()) {
				if (child) {
					EachObject(child.get(), a_visit);
				}
			}
		}
	}

	void UpdateMoved(RE::NiAVObject* a_root)
	{
		// A node with a collision object leaves its world transform to that object's update
		// (ID 70539 + 0x8B); without one, it works it out itself. The blend objects are taken off
		// their nodes for the update and put back.
		std::vector<std::pair<RE::NiAVObject*, RE::NiPointer<RE::NiCollisionObject>>> blends;
		if (!moveBodies) {
			RE::BSVisit::TraverseScenegraphObjects(a_root, [&](RE::NiAVObject* a_object) {
				if (a_object->collisionObject && netimmerse_cast<RE::bhkBlendCollisionObject*>(a_object->collisionObject.get())) {
					blends.emplace_back(a_object, std::move(a_object->collisionObject));
				}
				return RE::BSVisit::BSVisitControl::kContinue;
			});
		}
		RE::NiUpdateData update;
		a_root->Update(update);
		for (auto& [object, collision] : blends) {
			object->collisionObject = std::move(collision);
		}
	}

	// Moving a whole cell (merging it, or putting it back) changes every object's world transform
	// in one step, and static objects are never updated again: their "previous" transform, which
	// the shaders turn into motion vectors, stays where the cell came from, tens of thousands of
	// units away. The upscaler then has no history for the room (grainy), and frame generation
	// draws warped, layered copies of it. The previous transform is set to the current one.
	void SettleMotion(RE::NiAVObject* a_root)
	{
		EachObject(a_root, [](RE::NiAVObject* a_object) { a_object->previousWorld = a_object->world; });
	}

	void ShowFadedIn(RE::NiAVObject* a_root)
	{
		if (auto* fade = a_root->AsFadeNode()) {
			fade->GetRuntimeData().currentFade = 1.0f;
			return;
		}
		if (auto* node = a_root->AsNode()) {
			for (auto& child : node->GetChildren()) {
				if (child) {
					ShowFadedIn(child.get());
				}
			}
		}
	}

	bool RemoteCell::Healthy() const
	{
		if (merged) {
			return !cells.empty();
		}
		auto* root = scene.get();
		return root && !cells.empty() && std::ranges::all_of(cells, [&](RE::TESObjectCELL* a_cell) {
			auto* cell3D = Cell3D(a_cell);
			return a_cell->cellState.get() == CellState::kAttached && cell3D && cell3D->parent == root;
		});
	}

	bool RemoteCell::FullyLoaded() const
	{
		return !cells.empty() && ready && (slowLoadMs <= 0 || std::chrono::steady_clock::now() - attachedAt >= std::chrono::milliseconds(slowLoadMs));
	}

	void RemoteCell::ClearPassage(const RE::NiPoint3& a_center, const RE::NiPoint3& a_inward, float a_halfWidth, float a_halfHeight)
	{
		// Looked for twice a second for as long as the passage is held: what loads later is taken
		// out too. Looked for every frame until something was found and never again after, a gate
		// with nothing in its passage walked every reference of the street each frame, and one
		// whose buildings came in after the first was left with them in the way.
		const auto now = std::chrono::steady_clock::now();
		if (cells.empty() || now - passageLooked < std::chrono::milliseconds(500)) {
			return;
		}
		passageLooked = now;
		passageWorld = cells.front()->GetbhkWorld();
		if (!passageWorld) {
			return;
		}
		const auto clearedBefore = passageCleared.size();
		// The passage: from well in front of the doorway (the player's side) to a little past it,
		// as wide and high as the doorway with some room.
		constexpr float kFront = 200.0f, kBehind = 30.0f, kMargin = 60.0f;
		// Told by the 3D's bounds, which stand moved while merged, the bodies where they always are.
		const auto         center = merged ? placed.toSource * a_center : a_center;
		const auto         inward = merged ? placed.toSource.rotate * a_inward : a_inward;
		const RE::NiPoint3 side{ inward.y, -inward.x, 0.0f };
		const auto         touches = [&](const RE::NiBound& a_bound) {
			const auto  offset = a_bound.center - center;
			const float depth = offset.x * inward.x + offset.y * inward.y;
			const float across = std::abs(offset.x * side.x + offset.y * side.y);
			const float up = std::abs(offset.z);
			const float r = a_bound.radius;
			return depth + r > -kFront && depth - r < kBehind && across - r < a_halfWidth + kMargin && up - r < a_halfHeight + kMargin;
		};
		const auto clear = [&](RE::NiAVObject* a_root) {
			RE::BSVisit::TraverseScenegraphObjects(a_root, [&](RE::NiAVObject* a_object) {
				auto* collision = a_object->collisionObject ? a_object->collisionObject->AsBhkNiCollisionObject() : nullptr;
				auto* body = collision ? collision->body.get() : nullptr;
				// Only what stands on the player's side. A piece reaching into the passage from the far
				// side is what the far side's people stand on: Whiterun's road and gate wall, taken out
				// for their bounds touching the passage, let the guards behind the gate fall through.
				const auto  offset = a_object->worldBound.center - center;
				const float depth = offset.x * inward.x + offset.y * inward.y;
				if (body && body->GetWorld1() && depth < 0.0f && touches(a_object->worldBound)) {
					passageCleared.emplace_back(body);
					body->RemoveFromCurrentWorld();
				}
				return RE::BSVisit::BSVisitControl::kContinue;
			});
		};
		for (auto* cell : cells) {
			cell->ForEachReference([&](RE::TESObjectREFR* a_ref) {
				auto* object = a_ref ? a_ref->Get3D() : nullptr;
				// Not the people (they stand on it), nor doors (Doors::Open), nor the land.
				if (object && !a_ref->As<RE::Actor>() && !(a_ref->GetBaseObject() && a_ref->GetBaseObject()->Is(RE::FormType::Door)) && touches(object->worldBound)) {
					clear(object);
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
		}
		for (auto& top : borrowedPersistent) {
			if (top && touches(top->worldBound)) {
				clear(top.get());
			}
		}
		if (passageCleared.size() != clearedBefore) {
			logger::info("portal: {} body(ies) of {} kept out of the gate's passage", passageCleared.size(), Probe::DescribeCell(cells.front()));
		}
	}

	void RemoteCell::ForgetPassage()
	{
		passageCleared.clear();
	}

	void RemoteCell::RestorePassage()
	{
		for (auto& body : passageCleared) {
			if (passageWorld && !body->GetWorld1()) {
				body->MoveToWorld(passageWorld);
			}
		}
		passageCleared.clear();
		passageWorld = nullptr;
		passageLooked = {};
	}

	void RemoteCell::SetParked(bool a_parked)
	{
		if (!a_parked) {
			for (auto& object : parked) {
				object->SetAppCulled(false);
			}
			parked.clear();
			return;
		}
		if (!merged || !parked.empty()) {
			return;
		}
		for (auto* cell : cells) {
			// Only what isn't hidden already, so that showing it again undoes nothing of the engine's.
			if (auto* cell3D = Cell3D(cell); cell3D && !cell3D->GetAppCulled()) {
				cell3D->SetAppCulled(true);
				parked.emplace_back(cell3D);
			}
		}
	}

	void RemoteCell::HangAlwaysRender(RE::TESObjectCELL* a_cell)
	{
		auto* loaded = a_cell->GetRuntimeData().loadedData;
		auto* graph = loaded ? loaded->portalGraph.get() : nullptr;
		auto* cell3D = Cell3D(a_cell) ? Cell3D(a_cell)->AsNode() : nullptr;
		if (!graph || !cell3D) {
			return;
		}
		auto holder = std::ranges::find_if(alwaysRenderHolders, [&](const auto& a_holder) { return a_holder->parent == cell3D; });
		int  hung = 0;
		// Also those still waiting to be taken in: the graph takes in 3D finished after the attach
		// only while it is the scene's (Mistveil Keep's steps, loaded a moment late).
		std::vector<RE::NiAVObject*> objects;
		for (const auto* list : { &graph->alwaysRenderChildren, &graph->pendingAlwaysRenderAdds }) {
			for (const auto& object : *list) {
				objects.push_back(object.get());
			}
		}
		for (const auto& removed : graph->pendingAlwaysRenderRemoves) {
			std::erase(objects, removed.get());
		}
		for (auto* object : objects) {
			if (!object || object->parent) {
				continue;
			}
			if (holder == alwaysRenderHolders.end()) {
				RE::NiPointer<RE::NiNode> node(RE::NiNode::Create());
				node->name = "SeamlessAlwaysRender";
				// At the end: the main view's cull goes by the cell node's slots and leaves some
				// out (ID 36643), a free slot among them.
				cell3D->AttachChild(node.get(), false);
				alwaysRenderHolders.push_back(node);
				holder = std::prev(alwaysRenderHolders.end());
			}
			(*holder)->AttachChild(object, true);
			++hung;
		}
		if (hung) {
			RE::NiUpdateData update;
			(*holder)->Update(update);
			logger::info("portal: {} always-drawn object(s) of {} hung into its 3D", hung, Probe::DescribeCell(a_cell));
		}
	}

	void RemoteCell::SharedGeometryFirst(RE::TESObjectCELL* a_cell)
	{
		auto* loaded = a_cell->GetRuntimeData().loadedData;
		auto* graph = loaded ? loaded->portalGraph.get() : nullptr;
		if (!graph) {
			return;
		}
		for (const auto& room : graph->rooms) {
			for (auto* portal : room->portalList) {
				auto* shared = portal ? portal->portalSharedNode.get() : nullptr;
				auto* holder = shared ? shared->parent : nullptr;
				if (!holder || !holder->parent || holder->parentIndex == 0) {
					continue;
				}
				auto&      siblings = holder->parent->GetChildren();
				const auto from = holder->parentIndex;
				std::swap(siblings[0], siblings[static_cast<std::uint16_t>(from)]);
				holder->parentIndex = 0;
				if (auto* other = siblings[static_cast<std::uint16_t>(from)].get()) {
					other->parentIndex = from;
				}
				logger::info("portal: what straddles the portals of {} moved from place {} of its node to the first", Probe::DescribeCell(a_cell), from);
			}
		}
	}

	void RemoteCell::UnhangAlwaysRender()
	{
		// Back as the engine keeps them, unparented, where they stand in their cell.
		for (auto& holder : alwaysRenderHolders) {
			std::vector<RE::NiPointer<RE::NiAVObject>> children;
			for (auto& child : holder->GetChildren()) {
				if (child) {
					children.push_back(child);
				}
			}
			for (auto& child : children) {
				holder->DetachChild(child.get());
				RE::NiUpdateData update;
				child->Update(update);
			}
			if (holder->parent) {
				holder->parent->DetachChild(holder.get());
			}
		}
		alwaysRenderHolders.clear();
	}

	namespace
	{
		RE::hkpRigidBody* RigidOf(RE::bhkNiCollisionObject* a_collision)
		{
			auto* body = a_collision->body ? a_collision->body->AsBhkRigidBody() : nullptr;
			return body ? body->GetRigidBody() : nullptr;
		}

		bool Asleep(const RE::hkpRigidBody* a_rigid)
		{
			return a_rigid->simulationIsland && !a_rigid->simulationIsland->activeMark;
		}
	}

	void RemoteCell::Unmerge()
	{
		SettleLimp();
		animated.clear();
		auto* root = scene.get();
		auto* here = RE::PlayerCharacter::GetSingleton()->GetParentCell();
		// While the space still stands where its doorway shows it.
		ItemTravel::SpaceLetGo(*this);
		ShotTravel::SpaceLetGo(*this);
		UnmergeCollision();
		static REL::Relocation<void (*)(RE::BSPortalGraph*, RE::NiAVObject*)> unlist{ REL::RelocationID(74416, 76140) };
		for (auto& node : listedNodes) {
			unlist(listedWith.get(), node.get());
		}
		listedNodes.clear();
		listedWith.reset();
		listedCells = 0;
		if (std::exchange(merged, false)) {
			const Perf::Scope scope("release: unmerge cells");
			for (auto& holder : sharedHolders) {
				holder->SetAppCulled(false);
			}
			sharedHolders.clear();
			// Back under the portal root, unmoved, so the normal release below applies.
			for (auto* cell : cells) {
				RE::NiPointer<RE::NiAVObject> cell3D(Cell3D(cell));
				if (cell3D && cell3D->parent && cell3D->parent != root && cell != here) {
					cell3D->parent->DetachChild(cell3D.get());
					cell3D->local = RE::NiTransform();
					root->AttachChild(cell3D.get(), true);
					UpdateMoved(cell3D.get());
					RecomputeBounds(cell3D.get());
					SettleMotion(cell3D.get());
				}
			}
			for (auto& [node, holder] : hungInCells) {
				if (node->parent == holder.get()) {
					holder->DetachChild(node.get());
					root->AttachChild(node.get(), true);
				}
			}
			hungInCells.clear();
		}
		// Only once the cells are back in place. Driven by their bodies again before the move back,
		// the update above read each loose item's body where the merge had put it, thousands of units
		// below the room's floor, and the engine took it for fallen out of the world (ID 19826 ->
		// ID 19799): an item dropped in the room was deleted, its form ID cleared, on walking out
		// and back in.
		// A held item's body is not held: whatever moved it meanwhile (woken while its shelf's
		// collision wasn't in the world yet, so it fell), handed back as it is the engine reads the
		// item's place from it, takes it for fallen out and sets it down on one marker of its cell. A
		// balcony's tables at the College were found in a pile in the yard after walking out of the
		// Hall of Countenance, once, not reproduced. Such a body is put back where its item is, and
		// back to sleep if it was asleep when taken.
		static REL::Relocation<void (*)(RE::hkpEntity*)> deactivate{ REL::RelocationID(60097, 60850) };
		const float                                      scale = RE::bhkWorld::GetWorldScale();
		std::vector<RE::TESObjectREFR*>                  moved;
		std::vector<RE::hkpRigidBody*>                   woken;
		for (auto& [object, stilled, flags, asleep] : stilledClutter) {
			*reinterpret_cast<std::uint32_t*>(&stilled->flags) = flags;
			// Recorded only where its body drove it before: one adopted that was visual only already
			// (ItemTravel) had nothing changed.
			if (flags & std::to_underlying(RE::bhkNiCollisionObject::Flag::kActive)) {
				Pristine::FlagsBack(stilled.get());
			}
			auto* collision = object->collisionObject ? netimmerse_cast<RE::bhkNiCollisionObject*>(object->collisionObject.get()) : nullptr;
			if (collision != stilled.get()) {
				continue;
			}
			auto* rigid = RigidOf(collision);
			if (!rigid) {
				continue;
			}
			RE::hkVector4 at;
			collision->body->AsBhkRigidBody()->GetPosition(at);
			const RE::NiPoint3 bodyAt{ at.quad.m128_f32[0] / scale, at.quad.m128_f32[1] / scale, at.quad.m128_f32[2] / scale };
			// Further than a body's offset from its node (bhkRigidBodyT) can be.
			if (bodyAt.GetDistance(object->world.translate) > 100.0f) {
				auto* ref = RE::TESObjectREFR::FindReferenceFor3D(object.get());
				if (ref && std::ranges::find(moved, ref) == moved.end()) {
					moved.push_back(ref);
				}
			}
			if (asleep && !Asleep(rigid)) {
				woken.push_back(rigid);
			}
		}
		for (auto* ref : moved) {
			ref->Update3DPosition(true);
		}
		if (!woken.empty()) {
			RE::BSWriteLockGuard lock(cells.front()->GetbhkWorld()->worldLock);
			for (auto* rigid : woken) {
				deactivate(rigid);
			}
		}
		if (!moved.empty() || !woken.empty()) {
			logger::info("portal: {} held item(s) whose body had moved put back where they are recorded, {} body/bodies woken meanwhile put back to sleep", moved.size(), woken.size());
		}
		stilledClutter.clear();
		RestoreBounds();
	}

	void RemoteCell::Still(RE::NiAVObject* a_object, RE::bhkNiCollisionObject* a_collision)
	{
		auto* rigid = RigidOf(a_collision);
		stilledClutter.push_back({ RE::NiPointer<RE::NiAVObject>(a_object), RE::NiPointer<RE::bhkNiCollisionObject>(a_collision), a_collision->flags.underlying(), rigid && Asleep(rigid) });
		Pristine::FlagsChanged(a_collision, a_collision->flags.underlying());
		a_collision->flags.reset(RE::bhkNiCollisionObject::Flag::kActive, RE::bhkNiCollisionObject::Flag::kSyncOnUpdate);
	}

	// Loose objects (a mace on a shelf, cheese, plates) take their place from their physics body, in
	// the cell's own coordinates: they stayed behind, tens of thousands of units away, and the shelves
	// of the merged room were empty. While merged their collision objects don't drive the 3D, which
	// then follows the cell like the rest.
	void RemoteCell::StillUnder(RE::NiAVObject* a_root)
	{
		EachObject(a_root, [&](RE::NiAVObject* a_object) { StillOne(a_root, a_object); });
	}

	void RemoteCell::StillOne(const RE::NiAVObject* a_root, RE::NiAVObject* a_object)
	{
		auto* collision = a_object->collisionObject ? netimmerse_cast<RE::bhkNiCollisionObject*>(a_object->collisionObject.get()) : nullptr;
		if (!collision || !collision->flags.any(RE::bhkNiCollisionObject::Flag::kActive)) {
			return;
		}
		for (auto* up = a_object; up && up != a_root->parent; up = up->parent) {
			if (auto* owner = up->GetUserData(); owner && owner->Is(RE::FormType::ActorCharacter)) {
				return;  // skeletons keep their ragdoll and controller ties
			}
		}
		Still(a_object, collision);
	}

	void RemoteCell::ShowOuter(RE::NiNode* a_root)
	{
		SEAMLESS_ASSERT(outerNodes.empty());
		if (outer.empty()) {
			return;  // loaded indoors: the distant land stands there
		}
		outerShown.reset(RE::NiNode::Create(0));
		a_root->AttachChild(outerShown.get(), true);
		for (auto* cell : outer) {
			auto* loaded = cell->GetRuntimeData().loadedData;
			auto* cell3D = loaded->cell3D.get();
			// Not the people and loose things (0, 4): their bodies would have to come along.
			std::vector<std::uint32_t> slots{ 2, 3 };
			if (auto* bounded = loaded->multiBoundNode.get(); bounded && bounded->parent == cell3D && bounded->parentIndex > 4) {
				slots.push_back(bounded->parentIndex);
			}
			for (const auto slot : slots) {
				RE::NiPointer<RE::NiNode> node(cell3D->GetChildren()[static_cast<std::uint16_t>(slot)]->AsNode());
				RE::NiPointer<RE::NiNode> standIn(RE::NiNode::Create(0));
				cell3D->SetAt(slot, standIn.get());
				outerShown->AttachChild(node.get(), true);
				StillUnder(node.get());
				outerNodes.push_back({ RE::NiPointer<RE::NiNode>(cell3D), node, standIn, slot });
			}
		}
	}

	void RemoteCell::HideOuter()
	{
		for (auto& [cell3D, node, standIn, slot] : outerNodes) {
			outerShown->DetachChild(node.get());
			cell3D->SetAt(slot, node.get());
			std::vector<RE::NiPointer<RE::NiAVObject>> come;
			for (auto& child : standIn->GetChildren()) {
				if (child) {
					come.push_back(child);
				}
			}
			for (auto& child : come) {
				standIn->DetachChild(child.get());
				node->AttachChild(child.get(), true);
			}
		}
		outerNodes.clear();
		if (outerShown) {
			outerShown->parent->DetachChild(outerShown.get());
			outerShown.reset();
		}
	}

	void RemoteCell::HangPersistentInCells()
	{
		int taken = 0;
		for (auto& node : borrowedPersistent) {
			if (node->parent != scene.get()) {
				continue;  // in a cell already, or hung there by the engine since
			}
			const auto key = CellKeyAt(node->world.translate);
			const auto standsIn = std::ranges::find_if(cells, [&](RE::TESObjectCELL* a_cell) {
				const auto* at = a_cell->GetCoordinates();
				return CellKey(at->cellX, at->cellY) == key;
			});
			auto* cell3D = Cell3D(standsIn != cells.end() ? *standsIn : cells.front())->AsNode();
			// People in the cell's node for them, its first; the rest where it keeps its statics, the node
			// holding the most.
			auto* owner = node->GetUserData();
			auto* holder = cell3D;
			if (owner && owner->As<RE::Actor>()) {
				holder = cell3D->GetChildren()[0]->AsNode();
			} else {
				for (auto& child : cell3D->GetChildren()) {
					auto* branch = child ? child->AsNode() : nullptr;
					if (branch && (holder == cell3D || branch->GetChildren().size() > holder->GetChildren().size())) {
						holder = branch;
					}
				}
			}
			if (merged) {
				movedBounds.BeforeMove(node.get());
			}
			scene->DetachChild(node.get());
			holder->AttachChild(node.get(), true);
			hungInCells.push_back({ node, RE::NiPointer<RE::NiNode>(holder) });
			if (merged) {
				StillUnder(node.get());
				UpdateMoved(node.get());
				movedBounds.Move(node.get(), placed.toSource);
				SettleMotion(node.get());
			}
			++taken;
		}
		if (taken) {
			logger::info("portal: {} node(s) of persistent references hung in their cells", taken);
		}
	}

	void RemoteCell::ListAlwaysDrawn()
	{
		static REL::Relocation<void (*)(RE::BSPortalGraph*, RE::NiAVObject*)> list{ REL::RelocationID(74415, 76139) };
		auto* graph = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0]->GetRuntimeData().portalGraph;
		SEAMLESS_ASSERT(!listedWith || listedWith.get() == graph);
		listedWith.reset(graph);
		const auto add = [&](RE::NiAVObject* a_node) {
			list(graph, a_node);
			listedNodes.emplace_back(a_node);
		};
		// In a worldspace of fixed dimensions the main view leaves out the land of every cell as well
		// (ID 36643), its quads being on the list.
		const bool land = RE::TES::GetSingleton()->GetRuntimeData2().worldSpace->flags.any(RE::TESWorldSpace::Flag::kFixedDimensions);
		for (; listedCells < cells.size(); ++listedCells) {
			auto& nodes = Cell3D(cells[listedCells])->AsNode()->GetChildren();
			add(nodes[0].get());
			add(nodes[4].get());
			if (land) {
				for (auto& quad : nodes[2]->AsNode()->GetChildren()) {
					add(quad.get());
				}
			}
		}
	}

	void RemoteCell::Adopt(RE::NiAVObject* a_object, std::uint32_t a_flags)
	{
		stilledClutter.push_back({ RE::NiPointer<RE::NiAVObject>(a_object),
			RE::NiPointer<RE::bhkNiCollisionObject>(netimmerse_cast<RE::bhkNiCollisionObject*>(a_object->collisionObject.get())), a_flags, false });
	}

	std::optional<std::uint32_t> RemoteCell::Disown(RE::NiAVObject* a_object)
	{
		const auto found = std::ranges::find(stilledClutter, a_object, [](const Stilled& a_stilled) { return a_stilled.object.get(); });
		if (found == stilledClutter.end()) {
			return std::nullopt;
		}
		const auto flags = found->flags;
		stilledClutter.erase(found);
		return flags;
	}

	void RemoteCell::Release(bool a_handOver)
	{
		if (cells.empty()) {
			return;
		}
		// Hidden, the cell would stay so once the engine has it again (the player walking in).
		SetParked(false);
		// Handed over attached, the engine doesn't build a cell's land either.
		if (a_handOver) {
			std::ranges::for_each(landPending, BuildLand);
		}
		landPending.clear();
		ringPending.clear();
		// Before the cells go: handed over, they are the player's own again.
		RestorePassage();
		UnhangAlwaysRender();
		auto* tes = RE::TES::GetSingleton();
		auto* engineRoot = tes ? tes->objRoot : nullptr;
		// A merged street (merged into the interior being left) is put back under the portal root,
		// unmoved, below and then handed over like any other.
		const bool handOver = a_handOver && handOverStreet && engineRoot && !cells.front()->IsInteriorCell();
		// An interior the player is walking into goes to the engine attached too (see keepInteriorOnExit).
		const bool handRoom = a_handOver && keepInterior && engineRoot && cells.size() == 1 && cells.front()->IsInteriorCell();
		// The step job may be running right now; it must be done with this world first.
		StepWorld(nullptr);
		auto* root = scene.get();
		auto* here = RE::PlayerCharacter::GetSingleton()->GetParentCell();
		Unmerge();
		// Our lights are copies of the cells' light refs; entering a cell normally re-creates them
		// in the world scene, so they must not stay registered here too.
		// A street's lights go back into the world scene with it (GiveStreetLights), as they are.
		if (handOver && moveLights) {
			LightScene::Dispose(handedLights);
			handedLights = LightScene::Take(scene.get(), [](const RE::BSLight*) { return true; });
			handedLights.insert(handedLights.end(), outerLights.begin(), outerLights.end());
			outerLights.clear();
		}
		LightScene::Dispose(outerLights);
		lateLights.clear();
		if (handRoom && moveLights) {
			TakeRoomLights(scene.get(), Cell3D(cells.front()));
		}
		LightScene::Clear(scene.get());
		// Persistent references' 3D goes back to how the engine left it (unparented); the grid
		// attaches it again when the player comes back out. Only if it is still ours: if the
		// engine has hung it into the world again meanwhile (the player came back out another
		// way), taking it off its parent would leave a hole where the building is.
		// Each stays listed until it hangs somewhere again (HangHandedPersistent). The list emptied
		// here and at every attach, the ones still waiting for their cell (those of a worldspace's
		// runtime cell, attached frames after the arrival) were forgotten when the room just left was
		// attached behind its door 3 ms later: Dragonsreach's entrance, its bridge and the walls
		// round it had 3D that hung nowhere, also after loading a save.
		const auto handBack = [](RE::TESObjectREFR* a_ref) {
			if (!std::ranges::contains(handedPersistent, a_ref->GetFormID())) {
				handedPersistent.push_back(a_ref->GetFormID());
			}
		};
		for (auto& object : outerPersistentRefs) {
			if (object->parent == outerPersistent.get()) {
				outerPersistent->DetachChild(object.get());
				if (auto* ref = RE::TESObjectREFR::FindReferenceFor3D(object.get()); ref && ref->Get3D() == object.get()) {
					handBack(ref);
				}
			}
		}
		outerPersistentRefs.clear();
		outerPersistent.reset();
		for (auto& object : borrowedPersistent) {
			if (object->parent == root) {
				root->DetachChild(object.get());
			}
			// A reference's own 3D, not a node of the engine's that holds several: one we loaded
			// (PersistentIn), which the engine's attach of its cell on walking out leaves where it is.
			// Not only when handed over: let go first and then walked out the engine's way (the door
			// walked into before the street was there, or shut and opened again quickly), Riften's
			// canal walk and houses outside Beggar's Row were gone and the player fell into the canal.
			if (auto* ref = RE::TESObjectREFR::FindReferenceFor3D(object.get()); ref && ref->Get3D() == object.get()) {
				handBack(ref);
			}
		}
		borrowedPersistent.clear();
		handedOver.clear();
		if (handOver) {
			handedWorldMapClouds = std::move(worldMapClouds);
		}
		worldMapClouds.reset();
		const Perf::Scope detachScope("release: detach");
		// Not cells of the player's own worldspace: the engine's grid may move onto them any frame, and
		// leaves a cell it finds attached as it is, hanging in no scene.
		const bool spread = spreadDetach && !cells.front()->IsInteriorCell() && here && (here->IsInteriorCell() || here->GetRuntimeData().worldSpace != cells.front()->GetRuntimeData().worldSpace);
		const auto letGo = [&](RE::TESObjectCELL* a_cell, RE::NiAVObject* a_cell3D) {
			if (!spread || a_cell->cellState.get() != CellState::kAttached) {
				DetachCell(a_cell, true);
				return;
			}
			if (!leavingRoot) {
				leavingRoot.reset(RE::NiNode::Create(0));
			}
			leavingRoot->AttachChild(a_cell3D, true);
			leaving.push_back(a_cell);
		};
		for (auto* cell : cells | std::views::reverse) {
			auto* cell3D = Cell3D(cell);
			if (handRoom && cell3D && cell3D->parent == root && cell->cellState.get() == CellState::kAttached && cell != here) {
				// In no scene until the engine hangs it under its root (RoomAttachHook): hung there now,
				// its shapes would wait in the world scene's list of new geometry, which the change of
				// room graph on the way empties, and never be paired with the room's lights.
				RE::NiPointer<RE::NiAVObject> keep(cell3D);
				root->DetachChild(cell3D);
				KeptRoot()->AttachChild(cell3D, true);
				handedRoom = cell;
			} else if (handOver && cell3D && cell3D->parent == root && cell->cellState.get() == CellState::kAttached) {
				RE::NiPointer<RE::NiAVObject> keep(cell3D);
				root->DetachChild(cell3D);
				engineRoot->AttachChild(cell3D, true);
				handedOver.push_back(cell);
			} else if (cell3D && cell3D->parent == root && cell != here) {
				// Off our root *before* the engine detach: detaching with cell3D still under our root
				// crashed seconds later (S2f). If the engine has meanwhile re-parented the cell (the
				// player walked in normally), it owns it now and we only forget it.
				RE::NiPointer<RE::NiAVObject> keep(cell3D);
				root->DetachChild(cell3D);
				letGo(cell, cell3D);
			} else {
				logger::info("portal: forgot {} (taken over by the engine)", Probe::DescribeCell(cell));
			}
		}
		for (auto* cell : outer | std::views::reverse) {
			RE::NiPointer<RE::NiAVObject> cell3D(Cell3D(cell));
			std::erase(held, cell);
			// Otherwise the engine took it over meanwhile, as above.
			if (!cell3D || cell3D->parent != outerRoot.get() || cell->cellState.get() != CellState::kAttached) {
				continue;
			}
			outerRoot->DetachChild(cell3D.get());
			if (handOver) {
				engineRoot->AttachChild(cell3D.get(), true);
				handedOver.push_back(cell);
			} else {
				letGo(cell, cell3D.get());
			}
		}
		outer.clear();
		for (auto* cell : cells) {
			std::erase(held, cell);
		}
		logger::info("portal: released {} (+{} neighbouring cells, {} handed over attached)", Probe::DescribeCell(cells.front()), cells.size() - 1, handedOver.size());
		cells.clear();
		roundNext = 0;
		roundPersistent.clear();
		persistentCandidates = {};
		fadeForced = false;
		adoptedLights = 0;
		LightScene::Retire(std::move(scene));
	}

	void RemoteCell::DetachLeaving(bool a_all)
	{
		if (leaving.empty()) {
			return;
		}
		const Perf::Scope scope("detach leaving");
		do {
			auto*                         cell = leaving.front();
			RE::NiPointer<RE::NiAVObject> cell3D(Cell3D(cell));
			SEAMLESS_ASSERT(cell->cellState.get() == CellState::kAttached && cell3D->parent == leavingRoot.get());
			leavingRoot->DetachChild(cell3D.get());
			DetachCell(cell, true);
			leaving.erase(leaving.begin());
		} while (a_all && !leaving.empty());
	}

	// Loading a save takes the worldspace left down, its portal graph with it, and then moves the
	// actors the save has elsewhere into their cells. A cell still loaded counts for that as one to
	// hang the actor's 3D into (ID 13308), which needs the graph (ID 19165 via ID 19167): an elk
	// that had wandered out of Helgen's street, merged into Helgen Keep, into a cell nobody attached
	// kept its 3D, and loading the next save crashed on it every time. Cells left loaded like that
	// are what a street shown behind a door leaves; unloaded here (ID 13721, as the engine unloads a
	// cell), the load reads them anew.
	void RemoteCell::UnloadDetachedExteriors()
	{
		// Not what the engine itself still holds, in its grid (the street a room was walked into from) or
		// its buffer of exterior cells: the load unloads those as after any trip indoors. Unloaded here
		// and taken out of both, the street came back without the collision of its land, for the rest
		// of the session: loading a save indoors, people and the player outside sank into the ground.
		auto*      tes = RE::TES::GetSingleton();
		auto*      grid = tes->gridCells;
		const auto slots = RE::GetINISetting("uExterior Cell Buffer:General")->data.u;
		const auto heldByEngine = [&](const RE::TESObjectCELL* a_cell) {
			return std::find(grid->cells, grid->cells + grid->length * grid->length, a_cell) != grid->cells + grid->length * grid->length ||
			       std::find(tes->exteriorBuffer, tes->exteriorBuffer + slots, a_cell) != tes->exteriorBuffer + slots;
		};
		std::vector<RE::TESObjectCELL*> detached;
		std::vector<RE::TESObjectCELL*> skyCells;
		for (auto* world : RE::TESDataHandler::GetSingleton()->GetFormArray<RE::TESWorldSpace>()) {
			if (world && world->skyCell) {
				skyCells.push_back(world->skyCell);
			}
		}
		{
			auto [forms, lock] = RE::TESForm::GetAllForms();
			RE::BSReadLockGuard guard(lock);
			for (auto& [id, form] : *forms) {
				auto* cell = form->As<RE::TESObjectCELL>();
				// Not a worldspace's sky cell: the load's change of worldspace (ID 13315 + 0x1EB) gives
				// it the new worldspace's room graph without looking whether it is loaded, when the
				// two worldspaces share it (Windhelm's and Solitude's: a crash loading from Sadri's
				// Used Wares into Solitude).
				if (cell && !cell->IsInteriorCell() && cell->cellState.get() == CellState::kUnattached && std::ranges::find(skyCells, cell) == skyCells.end() && !heldByEngine(cell)) {
					detached.push_back(cell);
				}
			}
		}
		REL::Relocation<void (*)(RE::TES*, RE::TESObjectCELL*)> unloadCell{ REL::RelocationID(13623, 13721) };
		for (auto* cell : detached) {
			unloadCell(tes, cell);
		}
		logger::info("portal: {} detached exterior cell(s) unloaded before the world is replaced", detached.size());
	}

	void RemoteCell::HangHandedPersistent()
	{
		// Loaded by us while the player was indoors (a game loaded in a room after being outdoors in
		// the same session), their 3D hung under the street. Handed over, it hung nowhere: the
		// engine attaching their cell on the way out hangs only the 3D it loads itself, and Markarth's
		// ground and rocks outside the Smelter Overseer's House were gone, only their collision left.
		// ID 19165 is what the engine's cell attach (ID 18976, through ID 19187) puts each one in with.
		REL::Relocation<void (*)(RE::TESObjectCELL*, RE::TESObjectREFR*, bool, bool)> attachRef3D{ REL::RelocationID(18683, 19165) };
		int hung = 0;
		std::erase_if(handedPersistent, [&](RE::FormID a_id) {
			auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_id);
			auto* object = ref ? ref->Get3D() : nullptr;
			if (!object || object->parent) {
				return true;
			}
			// Kept for when the engine has attached it (after its loading screen, some frames on).
			// (ID 19165 crashed on a cell without 3D.)
			auto* cell = ref->GetParentCell();
			if (!Cell3D(cell) || cell->cellState.get() != CellState::kAttached) {
				return false;
			}
			attachRef3D(cell, ref, true, false);
			++hung;
			return true;
		});
		if (hung) {
			logger::info("portal: {} persistent reference(s) hung into their cells after walking out, {} waiting for their cell", hung, handedPersistent.size());
		}
	}

	void RemoteCell::Update(float a_delta)
	{
		const Perf::Scope scope("remote update");
		justMerged = false;
		if (!Healthy()) {
			StepWorld(nullptr);
			return;
		}
		if (!lateLights.empty()) {
			scene->AddLight(lateLights.back().get());
			lateLights.pop_back();
		}
		if (!landPending.empty()) {
			BuildLand(landPending.back());
			landPending.pop_back();
		}
		// The places with no cell (round a city's edge) don't take a frame each: coming out of a gate, they
		// alone kept the side left, attached already, from being merged at once.
		for (bool attached = false; !attached && !ringPending.empty();) {
			const auto [x, y] = ringPending.back();
			ringPending.pop_back();
			if (auto* cell = CellAt(cells.front()->GetRuntimeData().worldSpace, x, y); cell && Attachable(cell)) {
				AttachOne(cell);
				attached = true;
				whole = false;
			}
		}
		// Readiness. refsFullyLoaded is useless here: the engine sets it (ID 19146, which also fires
		// TESCellFullyLoadedEvent) only from its per-frame update of *current* cells (ID 18895). The
		// load queues alone aren't enough either: right after the attach they are still 0 because
		// nothing has been queued yet, and drawing then crashed on half-built geometry. So require
		// them to stay empty for a while.
		// The persistent references queued for their 3D (PersistentIn) are counted in their cells too.
		bool quiet = std::ranges::all_of(cells, [](RE::TESObjectCELL* a_cell) {
			auto* loaded = a_cell->GetRuntimeData().loadedData;
			return loaded && loaded->queuedRefCount == 0 && loaded->criticalQueuedRefCount == 0;
		});
		// A reference can stay queued for good in a cell the player isn't in (seen with actors of
		// a random encounter standing at Whiterun's gate: no 3D, ever); the doorway then never
		// opened. Queues that haven't moved for a while count as done.
		int queued = 0;
		for (auto* cell : cells) {
			if (auto* loaded = cell->GetRuntimeData().loadedData) {
				queued += static_cast<int>(loaded->queuedRefCount) + static_cast<int>(loaded->criticalQueuedRefCount);
			} else {
				queued = -1;
				break;
			}
		}
		stuckSeconds = queued > 0 && queued == lastQueued ? stuckSeconds + a_delta : 0.0f;
		lastQueued = queued;
		mostQueued = std::max(mostQueued, queued);
		quiet |= stuckSeconds > 5.0f;
		// A room queues all of its references in one go: once that was seen, empty queues mean loaded.
		// Not a street, whose cells and land come one after another.
		if (mostQueued > 0 && cells.front()->IsInteriorCell()) {
			quietRequired = std::min(quietRequired, kQuietSecondsQueued);
		}
		quietSeconds = quiet ? quietSeconds + a_delta : 0.0f;
		// Ready once, ready until released. References loading later (someone walking into the
		// street) are drawn once the engine has attached their finished 3D; counting them as "not
		// loaded" again blanked the whole doorway until the queues had been quiet for a while.
		if (!ready && landPending.empty() && ringPending.empty() && quietSeconds >= quietRequired) {
			ready = true;
			logger::info("portal: remote cell ready");
		}
		if (ready && (readySeconds += a_delta) > 2.0f && !std::exchange(itemsChecked, true)) {
			CheckLooseItems();
		}
		int late = 0;
		// Every quarter of a second each cell is looked over (Check, below): one cell per frame,
		// a round at a time. All nine of a street in one frame took ~2 ms, four times a second,
		// felt as judder. While the space is still loading every cell is looked over every frame.
		whole = whole && quiet;
		const bool loading = quietSeconds < 3.0f && !whole;
		fadeForced = loading;
		// Nobody sees it: lights animated and a world stepped for no one were most of what a kept
		// room cost each frame. Still loading, it carries on, or it would be found half-built when
		// woken. Lights created meanwhile are taken in once it is woken.
		if (paused && !loading) {
			StepWorld(nullptr);
			return;
		}
		if (roundNext == 0 && (persistentCheck -= a_delta) <= 0.0f) {
			persistentCheck = 0.25f;
			roundNext = cells.size() + outer.size();
			int newlyQueued = 0;
			if (!(debugSkip & 1)) {
				// The candidates found again only when the street's cells changed: looked for at every
				// round in the worldspace's whole persistent cell (Tamriel's: ~0.8 ms, four times a
				// second).
				if (const auto street = WithOuter(); street != persistentCandidates.cells) {
					FindPersistent(street);
				}
				roundPersistent = PersistentIn(newlyQueued);
			} else {
				roundPersistent.clear();
			}
		}
		RE::TESObjectCELL* checked = nullptr;
		if (roundNext > 0) {
			const auto street = WithOuter();
			checked = street[street.size() - roundNext--];
			AdoptPersistent(checked, roundPersistent);
		}
		int stilled = 0, replaced = 0;
		for (auto* cell : cells) {
			// The engine fades references in only in the cells the player is in; in a remote cell
			// freshly loaded 3D would stay invisible (after loading a game indoors, most of the
			// village outside the door was missing).
			if (cell == checked || loading) {
				if (cell->IsInteriorCell() && cell != RE::PlayerCharacter::GetSingleton()->GetParentCell()) {
					HangAlwaysRender(cell);
					SharedGeometryFirst(cell);
				}
				if (auto* cell3D = Cell3D(cell)) {
					ShowFadedIn(cell3D);
				}
				if (!cell->IsInteriorCell()) {
					StillLooseObjects(cell, stilled, replaced);
					ShowLand(cell);
				}
			}
			// Not in an arrival's extra update: this frame's own follows, and would move them on twice.
			if (a_delta > 0.0f) {
				AnimateReferences(cell);
			}
			// A merged street's lights were adopted before the merge. In the world scene the engine
			// registers one of them anew every frame; taking each into ours, the world scene's queued
			// removal of the one before crashed (ID 106335 -> 106342).
			if (!(debugSkip & 4) && !(merged && !cell->IsInteriorCell())) {
				late += LightScene::Adopt(scene.get(), Cell3D(cell), lateLights);
			}
			// A street merged into an interior hangs in the world scene: the light update there queued
			// a new light in the world's light scene every frame, which was adopted here, and the
			// world scene's queued removal of the one before crashed (ID 106335 -> 106342).
			if ((debugSkip & 16) || (merged && !cell->IsInteriorCell())) {
				continue;
			}
			// The engine only animates the lights of references in current cells; a light that
			// flickers or pulses (most of a Lux interior) starts with a negative fade as "not
			// updated yet" and stays dark until its reference's light update runs.
			cell->ForEachReference([](RE::TESObjectREFR* a_ref) {
				auto* base = a_ref ? a_ref->GetBaseObject() : nullptr;
				if (base && base->Is(RE::FormType::Light) && a_ref->Get3D()) {
					a_ref->UpdateRefLight();
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
		}
		if (stilled || replaced) {
			logger::info("portal: {} collision object(s) made visual only, {} reference(s) placed where they are recorded", stilled, replaced);
		}
		if (late) {
			adoptedLights += late;
			logger::info("portal: adopted {} late light(s), {} in total", late, adoptedLights);
		}
		// The Havok step itself happens in the engine's step job (see StepHook) or at the end of
		// the frame; this only says which world to step. An exterior cell's world is the whole
		// worldspace's, which the engine leaves alone while the player is indoors (see stepExterior).
		auto* primary = cells.front();
		// A street's world's broadphase follows it from the moment it is attached, not from its
		// first step: never stepped indoors (no ground found yet), it lay outside at Winterhold
		// (x 110000), and walked out to, the engine's first steps broke its hanging signs and cart
		// wheels off their constraints. Not the player's own world (through a city gate), which the
		// engine centres on the player.
		auto* here = RE::PlayerCharacter::GetSingleton()->GetParentCell();
		if (!primary->IsInteriorCell() && (!here || primary->GetbhkWorld() != here->GetbhkWorld())) {
			Recenter(primary->GetbhkWorld(), primary);
		}
		// The street seen from indoors is only simulated once there is ground under its NPCs and
		// loose items: stepped from the moment it was attached, they fell through it (people
		// vanishing, weapons and food missing from the street). Looked for twice a second until found.
		if (!primary->IsInteriorCell() && !groundFound && ready && (groundCheck -= a_delta) <= 0.0f) {
			groundCheck = 0.5f;
			groundFound = GroundUnderStreet();
			if (groundFound) {
				logger::info("portal: ground under the street; simulating it");
			}
		}
		// Not in the frames around the merge, which are long already.
		if (ready && readySeconds > 1.0f && (prewarmModel || prewarmLand || !prewarmCells.empty())) {
			Prewarm();
		}
		// Diagnostics (16384): a space kept out of sight isn't simulated.
		const bool simulate = stepEnabled && (Shown() || !(debugSkip & 16384));
		StepWorld(simulate && (primary->IsInteriorCell() || (stepExterior && groundFound)) ? primary->GetbhkWorld() : nullptr);
	}

	void RemoteCell::Prewarm()
	{
		const Perf::Scope scope("prewarm");
		auto* world = cells.front()->GetRuntimeData().worldSpace;
		// The change into an exterior loads the world map's clouds (ID 53142 + 0x272: Demand into a
		// global emptied indoors), ~25 ms from disk on the first walk out. Held here, the engine's
		// demand finds the model in the database. The path as ID 20495 picks it.
		if (std::exchange(prewarmModel, false)) {
			const char* path = R"(Meshes\Sky\SkyrimWorldMapCloudBank.nif)";
			if (auto* parent = world->parentWorld; parent && world->parentUseFlags.any(RE::TESWorldSpace::ParentUseFlag::kUseMapData) && !parent->model.empty()) {
				path = parent->model.c_str();
			} else if (!world->model.empty()) {
				path = world->model.c_str();
			}
			RE::BSModelDB::Demand(path, worldMapClouds, {});
			return;
		}
		// The engine's grid set up around the arrival cell (ID 13317 -> 13430 -> 13427 per cell)
		// reads each cell not yet in memory from the plugin files, attaches it, and loads and
		// builds every cell's land: ~110 ms on the first walk out of a shop after loading a game
		// (a city worldspace's cells take their land from the parent's, which AttachOne leaves
		// unloaded). Done here beforehand, the cell in one frame and its land in the next: 1-13 ms
		// each, depending on the disk. A cell beyond the street's is attached and detached again,
		// as one the player walked past: the engine keeps it loaded (kUnattached) and only
		// attaches it again. Kept attached and handed over, drawn merged into the interior they
		// cost ~7 ms a frame (Belethor's); only read from the files, never attached, the AI update
		// crashed on them (ID 36031, also after loading a game).
		if (auto* cell = std::exchange(prewarmLand, nullptr)) {
			// As 13427 does: GetLand makes the cell's land (from the parent worldspace's, or an
			// empty one where there is none), and LoadVertices leaves a land already built as it is.
			cell->GetLand()->LoadVertices(true, true);
			return;
		}
		const auto [x, y] = prewarmCells.back();
		prewarmCells.pop_back();
		auto* cell = CellAt(world, x, y);
		if (!cell) {
			return;  // beyond the worldspace's edge
		}
		const auto state = cell->cellState.get();
		if (state == CellState::kUnloaded || state == CellState::kDataLoaded) {
			REL::Relocation<bool (*)(RE::TESObjectCELL*)>               loadTempData{ REL::RelocationID(18637, 19111) };
			REL::Relocation<void (*)(RE::TESObjectCELL*, RE::NiNode*)> attachCell{ REL::RelocationID(18518, 18976) };
			REL::Relocation<std::uint8_t (*)(RE::TESObjectCELL*, bool)> finishAttach{ REL::RelocationID(18594, 19063) };
			loadTempData(cell);
			attachingRemote = true;
			prewarming = true;
			attachCell(cell, scene.get());
			finishAttach(cell, true);
			attachingRemote = false;
			// Off our root before the engine's detach, as in Release.
			scene->DetachChild(Cell3D(cell));
			DetachCell(cell, true);
			prewarming = false;
		}
		prewarmLand = cell;
	}

	void RemoteCell::Show()
	{
		// Lights adopted while the scene wasn't registered wait in its add queue; registered, the
		// engine takes them in on its next light update. (Their light-geometry pairs stay empty,
		// unlike a space attached shown; merged rooms are lit by distance in the CS patch, and
		// looked the same.)
		LightScene::Show(scene.get());
	}

	void RemoteCell::StepWorld(RE::bhkWorld* a_world)
	{
		// Only on a change: the lock is held by the step job for as long as it steps, and the main
		// thread waiting on it every frame would wait for the physics.
		if (a_world == stepping || cells.empty()) {
			return;
		}
		std::scoped_lock lock(stepLock);
		std::erase_if(stepWorlds, [&](const auto& a_entry) { return a_entry.first == cells.front(); });
		if (a_world) {
			stepWorlds.emplace_back(cells.front(), a_world);
		}
		stepping = a_world;
	}

	namespace
	{
		using Step_t = void (*)(RE::bhkWorld*, std::uint32_t);

		// The engine has one list of ragdolls to drive before a step and to read back after it, for
		// people in every world, and a step of any world does them all, holding that world's lock
		// alone: fine with one world.
		// The people of a room were driven by the street's step while another thread changed the
		// room's world: a crash or an endless loop in their constraints (Fort Snowhawk). Taking the
		// room's lock there as well froze the game with Precision, which holds a lock of its own as it
		// waits for the room's. So a step does only the people of its own world; the others wait here
		// for the end of the frame, when no job runs.
		struct WaitingRagdoll
		{
			RE::BSTSmartPointer<RE::BShkbAnimationGraph> graph;
			float                                        alpha;
			float                                        timestep;
		};
		std::vector<WaitingRagdoll> waitingRagdolls;
		RE::bhkWorld*               steppedWorld = nullptr;
		bool                        ourStep = false;

		struct DriveRagdollHook
		{
			static void Thunk(RE::BShkbAnimationGraph* a_graph, float a_alpha, float a_timestep, void* a_scratch)
			{
				// Without a world the engine's function does nothing.
				auto* world = a_graph->physicsWorld;
				if (!world || world == steppedWorld) {
					return func(a_graph, a_alpha, a_timestep, a_scratch);
				}
				// A step calls this once for each of its substeps.
				if (std::ranges::find(waitingRagdolls, a_graph, [](const auto& a_waiting) { return a_waiting.graph.get(); }) == waitingRagdolls.end()) {
					waitingRagdolls.push_back({ RE::BSTSmartPointer<RE::BShkbAnimationGraph>(a_graph), a_alpha, a_timestep });
				}
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};

		// Waits along with the drive: read back without one since their last animation, the dead of a
		// street seen from indoors were drawn in their standing pose, hung from a lying body.
		struct ReadRagdollHook
		{
			static void Thunk(RE::BShkbAnimationGraph* a_graph, void* a_scratch)
			{
				auto* world = a_graph->physicsWorld;
				if (!world || world == steppedWorld) {
					func(a_graph, a_scratch);
				}
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};

		// The step itself, of the engine's and of ours: outdoors the engine steps in a job
		// (ID 18870), indoors in TES::Update (ID 18889), and only the step is told the world.
		// One for each class of world, a worldspace's and an interior's.
		template <int kClass>
		struct StepWorldHook
		{
			static void Thunk(RE::bhkWorld* a_world, std::uint32_t a_arg)
			{
				if (!ourStep) {
					// Left from the last frame only in a loading screen, which has no end of frame.
					waitingRagdolls.clear();
					RemoteCell::engineStepped = a_world;
				}
				steppedWorld = a_world;
				func(a_world, a_arg);
				steppedWorld = nullptr;
			}
			static inline REL::Relocation<decltype(Thunk)> func;

			static void Install(REL::VariantID a_vtable)
			{
				REL::Relocation<std::uintptr_t> vtable{ a_vtable };
				Hooks::RequireVfunc(vtable.address(), 0x32, REL::RelocationID(76018, 77851), "portal: the physics step of a world");
				Hooks::RedirectVfunc(func, vtable.address(), 0x32, Thunk);
			}
		};

		void DriveWaitingRagdolls()
		{
			// What the engine gives each call to work in.
			alignas(16) std::byte scratch[0x8000];
			for (auto& waiting : waitingRagdolls) {
				if (auto* world = waiting.graph->physicsWorld) {
					RE::BSWriteLockGuard lock(world->worldLock);
					DriveRagdollHook::func(waiting.graph.get(), waiting.alpha, waiting.timestep, scratch);
					ReadRagdollHook::func(waiting.graph.get(), scratch);
				}
			}
			RemoteCell::drivenRagdolls = static_cast<int>(waitingRagdolls.size());
			waitingRagdolls.clear();
		}

		void Step(RE::bhkWorld* a_world, std::uint32_t a_arg)
		{
			// bhkWorld vfunc 0x32 = per-frame step (the only reader of the world's active flag).
			const auto* vtable = *reinterpret_cast<const std::uintptr_t* const*>(a_world);
			reinterpret_cast<Step_t>(vtable[0x32])(a_world, a_arg);
		}

		// A worldspace's Havok world only holds what lies within its broadphase, ±73728 units around a
		// centre the engine moves along with the player (ID 19196, each frame, for the world it steps).
		// Indoors nothing moved it for the street: at the College of Winterhold (114000, 111000) all of
		// it lay outside, every body overlapping every other and nobody standing on anything; the
		// people walking in the yard seen from the Hall of the Elements fell through it. Moved only
		// once the street is far enough from the centre, as the engine does.
		void Recenter(RE::bhkWorld* a_world, const RE::TESObjectCELL* a_cell)
		{
			using Recenter_t = bool (*)(RE::bhkWorld*, const RE::hkVector4&);
			static REL::Relocation<Recenter_t> recenter{ REL::RelocationID(76759, 78632) };
			const auto* coordinates = const_cast<RE::TESObjectCELL*>(a_cell)->GetCoordinates();
			const float scale = RE::bhkWorld::GetWorldScale();
			recenter(a_world, RE::hkVector4((coordinates->cellX + 0.5f) * 4096.0f * scale, (coordinates->cellY + 0.5f) * 4096.0f * scale, 0.0f, 0.0f));
		}

		// Under stepLock: each remote world once, one after the other (Havok isn't built for two
		// worlds stepping at once), never the one the engine just stepped (a_stepped).
		// A street's world (a whole worldspace's) is stepped at the end of the frame whatever the
		// mode, a room's where the mode says: a_inJob tells which of the two places this is. Left
		// to the mode, the street was stepped only with Precision loaded (the mode it sets), and
		// without it the people seen out there from indoors hung in a falling pose.
		int StepAll(RE::bhkWorld* a_stepped, bool a_inJob)
		{
			std::vector<RE::bhkWorld*> done;
			for (const auto& [cell, world] : RemoteCell::stepWorlds) {
				if ((cell->IsInteriorCell() && RemoteCell::stepInJob) != a_inJob) {
					continue;
				}
				if (world && world != a_stepped && std::ranges::find(done, world) == done.end()) {
					if (!cell->IsInteriorCell()) {
						Recenter(world, cell);
					}
					ourStep = true;
					Step(world, 0);
					ourStep = false;
					done.push_back(world);
				}
			}
			if (!done.empty()) {
				++RemoteCell::steppedFrames;
			}
			return static_cast<int>(done.size());
		}
	}

	// Outdoors the engine steps the player's world in a job (ID 18870; indoors that job doesn't run,
	// and nothing steps a room from here). Stepping the remote cell's world from the player update
	// instead ran it alongside that job; Havok isn't built for two worlds stepping at once, and as
	// soon as clutter in a freshly loaded cell was actually simulated (settling buckets and
	// tankards), memory got corrupted and the portal pass drew render passes that had been freed.
	// Stepping it right after the engine's world, in the same job, keeps the steps serialized.
	struct StepHook
	{
		static void Thunk(RE::bhkWorld* a_world, std::uint32_t a_arg)
		{
			Step(a_world, a_arg);
			std::scoped_lock lock(RemoteCell::stepLock);
			StepAll(a_world, true);
		}
	};

	// With Precision loaded: its hook in the world step loop (ID 77851 + 0x407) takes a lock that
	// its own main-thread update also holds; a second world stepped inside the engine's step job
	// ran into that and the game froze. At the end of the frame (Main::Update after the jobs are
	// done) nothing else is in the physics or in Precision, and the remote world is stepped there.
	nlohmann::json RemoteCell::RenderPasses(bool a_drop)
	{
		static const auto [begin, end] = [] {
			const auto& module = REL::Module::get();
			return std::pair{ module.base(), module.base() + module.segment(REL::Segment::rdata).offset() + module.segment(REL::Segment::rdata).size() };
		}();
		int shapes = 0, lists = 0, passes = 0, stale = 0, foreign = 0, dropped = 0;
		int         ownFade = 0, otherFade = 0;
		std::string sample;
		const auto check = [&](RE::BSShaderProperty::RenderPassArray& a_list, RE::BSGeometry* a_shape) {
			if (!a_list.head) {
				return;
			}
			++lists;
			bool bad = false;
			int  guard = 0;
			for (auto* pass = a_list.head; pass && guard < 64; pass = pass->next, ++guard) {
				++passes;
				const auto vtable = pass->shader ? *reinterpret_cast<const std::uintptr_t*>(pass->shader) : 0;
				if (vtable < begin || vtable >= end) {
					++stale;
					bad = true;
					break;
				}
				if (pass->geometry != a_shape) {
					++foreign;
					bad = true;
					break;
				}
			}
			if (bad && a_drop) {
				a_list.head = nullptr;
				++dropped;
			}
		};
		const auto visit = [&](RE::NiAVObject* a_root) {
			RE::BSVisit::TraverseScenegraphGeometries(a_root, [&](RE::BSGeometry* a_shape) {
				++shapes;
				if (auto* shader = a_shape->GetGeometryRuntimeData().shaderProperty.get()) {
					RE::BSFadeNode* owner = nullptr;
					for (auto* up = a_shape->parent; up && !owner; up = up->parent) {
						owner = up->AsFadeNode();
					}
					if (shader->fadeNode != owner) {
						++otherFade;
						if (sample.empty()) {
							sample = std::format("'{}' fadeNode {:X} owner {:X} '{}'", a_shape->name.c_str(), reinterpret_cast<std::uintptr_t>(shader->fadeNode),
								reinterpret_cast<std::uintptr_t>(owner), owner ? owner->name.c_str() : "");
						}
					} else {
						++ownFade;
					}
					check(shader->renderPassList, a_shape);
					check(shader->debugRenderPassList, a_shape);
				}
				return RE::BSVisit::BSVisitControl::kContinue;
			});
		};
		nlohmann::json tree = nlohmann::json::array();
		for (auto* cell : cells) {
			if (auto* cell3D = Cell3D(cell)) {
				visit(cell3D);
				std::string line = std::format("{:08X} flags {:X} parent '{}'{}:", cell->GetFormID(), cell3D->GetFlags().underlying(), cell3D->parent ? cell3D->parent->name.c_str() : "",
					LightScene::IsOurs(cell3D->parent) ? " (portal scene)" : "");
				if (auto* node = cell3D->AsNode()) {
					for (auto& child : node->GetChildren()) {
						auto* childNode = child ? child->AsNode() : nullptr;
						int below = 0;
						if (child) {
							RE::BSVisit::TraverseScenegraphGeometries(child.get(), [&](RE::BSGeometry*) {
								++below;
								return RE::BSVisit::BSVisitControl::kContinue;
							});
						}
						line += child ? std::format(" [{} {:X} n={} shapes={}]", child->name.c_str(), child->GetFlags().underlying(), childNode ? childNode->GetChildren().size() : 0, below) : " [null]";
					}
				}
				tree.push_back(line);
			}
		}
		for (auto& top : borrowedPersistent) {
			visit(top.get());
		}
		return { { "shapes", shapes }, { "lists", lists }, { "passes", passes }, { "stale", stale }, { "foreign", foreign }, { "dropped", dropped }, { "cells", tree },
			{ "ownFade", ownFade }, { "otherFade", otherFade }, { "sample", sample } };
	}

	void RemoteCell::StillLooseObjects(RE::TESObjectCELL* a_cell, int& a_stilled, int& a_replaced)
	{
		a_cell->ForEachReference([&](RE::TESObjectREFR* a_ref) {
			auto* object = a_ref ? a_ref->Get3D() : nullptr;
			if (!object || a_ref->As<RE::Actor>()) {
				return RE::BSContainer::ForEachResult::kContinue;  // skeletons keep their ragdoll and controller ties
			}
			bool newlyStilled = false;
			RE::BSVisit::TraverseScenegraphObjects(object, [&](RE::NiAVObject* a_object) {
				auto* collision = a_object->collisionObject ? netimmerse_cast<RE::bhkNiCollisionObject*>(a_object->collisionObject.get()) : nullptr;
				if (collision && collision->flags.any(RE::bhkNiCollisionObject::Flag::kActive)) {
					Still(a_object, collision);
					newlyStilled = true;
					++a_stilled;
				}
				return RE::BSVisit::BSVisitControl::kContinue;
			});
			// Where the item is recorded, 3D and body both (a warp moves the body too): already
			// moved by its body before it was stilled, and, handed back to the engine on walking out,
			// the body would carry it off again from wherever it was left.
			// Merged (into an interior), the 3D stands at the mapped place, never at the recorded one.
			if (newlyStilled || (!merged && object->world.translate.GetDistance(a_ref->GetPosition()) > 50.0f)) {
				a_ref->Update3DPosition(true);
				++a_replaced;
			}
			return RE::BSContainer::ForEachResult::kContinue;
		});
	}

	void RemoteCell::CheckLooseItems()
	{
		int total = 0, with3D = 0, fallen = 0, loaded = 0, stillMissing = 0, skippedQueued = 0;
		int details = 0;
		for (auto* cell : cells) {
			auto* data = cell->GetRuntimeData().loadedData;
			// Something still queued for this cell may be these very items, which the engine is about
			// to load: loading them a second time here could leave two 3D behind.
			const bool queued = !data || data->queuedRefCount != 0 || data->criticalQueuedRefCount != 0;
			cell->ForEachReference([&](RE::TESObjectREFR* a_ref) {
				auto* base = a_ref ? a_ref->GetBaseObject() : nullptr;
				if (!base || !base->IsInventoryObject() || a_ref->IsDisabled() || a_ref->IsDeleted()) {
					return RE::BSContainer::ForEachResult::kContinue;
				}
				++total;
				auto*      object = a_ref->Get3D();
				const auto pos = a_ref->GetPosition();
				if (object) {
					++with3D;
					if (!merged && object->world.translate.GetDistance(pos) > 200.0f) {
						++fallen;
						if (details++ < 10) {
							logger::info("portal:   item {:08X} '{}': 3D at ({:.0f},{:.0f},{:.0f}), the item at ({:.0f},{:.0f},{:.0f})", a_ref->GetFormID(), base->GetName(),
								object->world.translate.x, object->world.translate.y, object->world.translate.z, pos.x, pos.y, pos.z);
						}
					}
				} else if (queued) {
					++skippedQueued;
				} else {
					a_ref->Load3D(false);
					a_ref->Get3D() ? ++loaded : ++stillMissing;
					if (details++ < 10) {
						logger::info("portal:   item {:08X} '{}' at ({:.0f},{:.0f},{:.0f}) had no 3D: {}", a_ref->GetFormID(), base->GetName(), pos.x, pos.y, pos.z,
							a_ref->Get3D() ? "loaded now" : "still none");
					}
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
		}
		logger::info("portal: loose items in {}: {} total, {} with 3D ({} of them far from the item), {} loaded now, {} still without 3D, {} left to the engine's queue",
			Probe::DescribeCell(Cell()), total, with3D, fallen, loaded, stillMissing, skippedQueued);

	}

	namespace
	{
		// Whether the Havok world has something to stand on below a_pos (within 200 units).
		bool GroundBelow(RE::bhkWorld* a_world, const RE::NiPoint3& a_pos)
		{
			const float     scale = RE::bhkWorld::GetWorldScale();
			RE::bhkPickData pick;
			pick.rayInput.from = RE::hkVector4(a_pos.x * scale, a_pos.y * scale, (a_pos.z + 50.0f) * scale, 0.0f);
			pick.rayInput.to = RE::hkVector4(a_pos.x * scale, a_pos.y * scale, (a_pos.z - 200.0f) * scale, 0.0f);
			pick.rayInput.filterInfo.SetCollisionLayer(RE::COL_LAYER::kCharController);
			RE::BSReadLockGuard lock(a_world->worldLock);
			return a_world->PickObject(pick) && pick.rayOutput.HasHit();
		}
	}

	bool RemoteCell::GroundUnderStreet()
	{
		auto* world = Cell()->GetbhkWorld();
		if (!world) {
			return false;
		}
		// Where NPCs and loose items are recorded to be: what would fall if the world were stepped.
		// Most of them, not all: one soldier standing where no ray finds ground (a wall walk, a
		// ledge) kept the whole street from ever being simulated.
		int probed = 0, grounded = 0;
		for (auto* cell : cells) {
			cell->ForEachReference([&](RE::TESObjectREFR* a_ref) {
				auto* base = a_ref ? a_ref->GetBaseObject() : nullptr;
				auto* actor = a_ref ? a_ref->As<RE::Actor>() : nullptr;
				// Only what has 3D: four soldiers of the civil war, disabled and without 3D, recorded
				// where no ray found ground (Honningbrew Meadery's road), kept the street from ever being
				// simulated: its guard, never moved by the physics, jumped a few metres every few seconds.
				const bool falls = a_ref && a_ref->Get3D() && !a_ref->IsDisabled() && ((actor && !actor->IsDead()) || (base && base->IsInventoryObject()));
				if (falls) {
					++probed;
					grounded += GroundBelow(world, a_ref->GetPosition()) ? 1 : 0;
				}
				return probed >= 12 ? RE::BSContainer::ForEachResult::kStop : RE::BSContainer::ForEachResult::kContinue;
			});
			if (probed >= 12) {
				break;
			}
		}
		const bool ground = grounded * 4 >= probed * 3;
		if (!ground) {
			logger::info("portal: ground under only {} of {} NPC(s) and item(s) in the street; not simulated yet", grounded, probed);
		}
		return ground;
	}

	void RemoteCell::StepAtEndOfFrame()
	{
		const Perf::Scope scope("remote step");
		std::scoped_lock  lock(stepLock);
		const auto        started = std::chrono::steady_clock::now();
		// Through a city gate both worldspaces' cells are in one world, the player's: the engine
		// has stepped it this frame.
		auto*            here = RE::PlayerCharacter::GetSingleton()->GetParentCell();
		const int        worlds = StepAll(here ? here->GetbhkWorld() : nullptr, false);
		DriveWaitingRagdolls();
		const float      ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count();
		if (ms > 4.0f) {
			logger::info("portal: stepping {} remote world(s) took {:.1f} ms", worlds, ms);
		}
	}

	void RemoteCell::InstallStepHook(bool a_enabled)
	{
		stepEnabled = a_enabled;
		// Two calls: for the list's inline part and for its overflow.
		for (const auto offset : { REL::Relocate(0x95, 0x95), REL::Relocate(0xCB, 0xC9) }) {
			REL::Relocation<std::uintptr_t> site{ REL::RelocationID(62848, 63551), offset };
			Hooks::RequireCall(site.address(), REL::RelocationID(62621, 63562), "portal: a ragdoll driven before the physics step");
			Hooks::RedirectCall(DriveRagdollHook::func, site.address(), DriveRagdollHook::Thunk);
		}
		for (const auto offset : { REL::Relocate(0x7D, 0x6D), REL::Relocate(0xDE, 0xBE) }) {
			REL::Relocation<std::uintptr_t> site{ REL::RelocationID(62829, 63552), offset };
			Hooks::RequireCall(site.address(), REL::RelocationID(62622, 63563), "portal: a ragdoll read back after the physics step");
			Hooks::RedirectCall(ReadRagdollHook::func, site.address(), ReadRagdollHook::Thunk);
		}
		StepWorldHook<0>::Install(RE::VTABLE_bhkWorld[0]);
		StepWorldHook<1>::Install(RE::VTABLE_bhkWorldM[0]);
		// Only where a room's world is stepped in the engine's job. Stepped at the end of the frame
		// (with Precision loaded) the hook did nothing, and its site is one other physics mods patch:
		// a game with Precision stopped at startup over code it never needed.
		if (!stepInJob) {
			return;
		}
		// `call qword ptr [rax+0x190]` (6 bytes) at +0x18 in both jobs; rcx/edx already hold the
		// world and the argument, so a 5-byte call to the thunk plus a nop replaces it.
		for (const auto id : { REL::RelocationID(18440, 18870), REL::RelocationID(18466, 18897) }) {
			REL::Relocation<std::uintptr_t> site{ id, 0x18 };
			static constexpr std::uint8_t   kCall[] = { 0xFF, 0x90, 0x90, 0x01, 0x00, 0x00 };
			Hooks::RequireBytes(site.address(), kCall, std::format("portal: Havok step call in ID {}; [Portals] iStepRemoteHavok=2 in SeamlessSkyrim.ini does without it", id.id()));
			SKSE::GetTrampoline().write_call<5>(site.address(), StepHook::Thunk);
			REL::safe_write(site.address() + 5, std::uint8_t{ 0x90 });
		}
	}

	void RemoteCell::Remap(const Placement& a_placement, RE::NiNode* a_parent)
	{
		SEAMLESS_ASSERT(merged);
		// Hung into an interior, the cells hang in the room of the door they were merged through
		// (Merge's a_parent), which another door may not be in: seen through another door, they move
		// into that one's.
		SEAMLESS_ASSERT(!hungIndoors || a_placement.sourceDoor == placed.sourceDoor || a_parent);
		SettleLimp();
		placed = a_placement;
		const auto& a_toSource = a_placement.toSource;
		RestoreBounds();
		for (auto* cell : movedCells) {
			if (auto* cell3D = Cell3D(cell)) {
				if (hungIndoors && a_parent && cell3D->parent != a_parent) {
					RE::NiPointer<RE::NiAVObject> keep(cell3D);
					cell3D->parent->DetachChild(cell3D);
					a_parent->AttachChild(cell3D, true);
				}
				movedBounds.BeforeMove(cell3D);
				cell3D->local = a_toSource;
				UpdateMoved(cell3D);
				SettleMotion(cell3D);
			}
		}
		MoveBounds(a_toSource);
	}

	// The smallest sphere around both (NiBound::Merge).
	void MergeBound(RE::NiBound& a_into, const RE::NiBound& a_other)
	{
		if (a_other.radius <= 0.0f) {
			return;
		}
		if (a_into.radius <= 0.0f) {
			a_into = a_other;
			return;
		}
		const auto  offset = a_other.center - a_into.center;
		const float distance = offset.Length();
		if (distance + a_other.radius <= a_into.radius) {
			return;
		}
		if (distance + a_into.radius <= a_other.radius) {
			a_into = a_other;
			return;
		}
		const float radius = (distance + a_into.radius + a_other.radius) * 0.5f;
		a_into.center += offset * ((radius - a_into.radius) / distance);
		a_into.radius = radius;
	}

	// By hand: NiNode's own UpdateWorldBound does nothing (the scene update merges the children's
	// bounds as it goes, and leaves fixed ones alone).
	void RecomputeBounds(RE::NiAVObject* a_root)
	{
		if (!a_root) {
			return;
		}
		if (auto* geometry = a_root->AsGeometry()) {
			// A skinned shape is drawn where its bones are, and its model bound is empty: worked out
			// from its own node, a person's body and clothes got a bound of radius 0 beside them,
			// and the first frame in a room walked into was drawn without them (Belethor a head
			// over his counter) until the next animation update made it again. The union of each
			// bone's bound where the bone is. A shape whose bones aren't set yet (the person still
			// loading) is taken as any other.
			auto*      skin = geometry->GetGeometryRuntimeData().skinInstance.get();
			auto*      data = skin ? skin->skinData.get() : nullptr;
			const bool boned = data && data->GetBoneCount() > 0 && skin->bones && std::all_of(skin->bones, skin->bones + data->GetBoneCount(), [](const RE::NiAVObject* a_bone) { return a_bone != nullptr; });
			if (boned) {
				RE::NiBound bound{};
				bool        first = true;
				for (std::uint32_t i = 0; i < data->GetBoneCount(); ++i) {
					const auto&  bone = skin->bones[i]->world;
					const auto&  local = data->GetBoneDataBound(i);
					RE::NiBound  placed{ bone * local.center, local.radius * bone.scale };
					if (std::exchange(first, false)) {
						bound = placed;
					} else {
						MergeBound(bound, placed);
					}
				}
				a_root->worldBound = bound;
				return;
			}
			const auto& model = geometry->GetModelData().modelBound;
			a_root->worldBound.center = a_root->world * model.center;
			a_root->worldBound.radius = model.radius * a_root->world.scale;
			return;
		}
		auto* node = a_root->AsNode();
		if (!node) {
			return;
		}
		RE::NiBound bound{};
		bound.center = a_root->world.translate;
		bound.radius = 0.0f;
		// A switch node (a coin bag, a mushroom: picked or not) updates only the child shown, and the
		// other keeps the world transform it never got, at the origin; the switch node's bound still
		// takes it in. Moved to a door, every such bound, and every room above one, spanned the map
		// from there to the origin, and the engine's walk of the scene for each light it adds (on
		// crossing, ~150 of them in Understone Keep) could skip none of it.
		auto* switchNode = a_root->AsSwitchNode();
		auto  index = 0;
		for (auto& child : node->GetChildren()) {
			if (child && switchNode && index != switchNode->index) {
				RE::NiUpdateData update;
				child->Update(update);
			}
			++index;
			if (child) {
				RecomputeBounds(child.get());
				MergeBound(bound, child->worldBound);
			}
		}
		a_root->worldBound = bound;
	}

	void MovedBounds::BeforeMoveOne(RE::NiAVObject* a_object)
	{
		auto*      node = a_object->AsMultiBoundNode();
		auto*      bound = node ? node->GetRuntimeData().multiBound.get() : nullptr;
		auto*      shape = bound ? bound->data.get() : nullptr;
		const auto type = shape ? shape->GetType() : 0;
		if (type == 1 || type == 2) {  // 1 axis-aligned box, 2 oriented box
			auto* box = static_cast<RE::BSMultiBoundAABB*>(shape);
			Saved saved{ RE::NiPointer<RE::BSMultiBoundShape>(shape), box->center, box->size, {} };
			if (type == 2) {
				saved.rotation = static_cast<RE::BSMultiBoundOBB*>(shape)->rotation;
			}
			moved.push_back(std::move(saved));
		}
		if (a_object->GetFlags().any(RE::NiAVObject::Flag::kFixedBound)) {
			a_object->GetFlags().reset(RE::NiAVObject::Flag::kFixedBound);
			fixed.emplace_back(a_object);
		}
	}

	void MovedBounds::BeforeMove(RE::NiAVObject* a_root)
	{
		EachObject(a_root, [&](RE::NiAVObject* a_object) { BeforeMoveOne(a_object); });
	}

	void MovedBounds::Move(RE::NiAVObject* a_root, const RE::NiTransform& a_move)
	{
		RecomputeBounds(a_root);
		// The scene update puts a cell's box around its contents itself. Captured after an update
		// and moved again, cells' boxes were saved already in the interior's coordinates and put
		// back like that: the street's ground in front of the Bannered Mare was culled from some
		// angles. Boxes it leaves where they were (an interior's rooms) are moved by hand.
		const auto& r = a_move.rotate;
		for (std::size_t i = unmoved; i < moved.size(); ++i) {
			const auto& saved = moved[i];
			auto*       box = static_cast<RE::BSMultiBoundAABB*>(saved.shape.get());
			if (box->center.GetDistance(saved.center) > 0.5f) {
				continue;
			}
			box->center = a_move * saved.center;
			// Scaled too: a street merged into an interior is drawn larger (PlacementOf).
			const auto sz = saved.size * a_move.scale;
			if (saved.shape->GetType() == 2) {
				static_cast<RE::BSMultiBoundOBB*>(saved.shape.get())->rotation = r * saved.rotation;
				box->size = sz;
			} else {
				// An axis-aligned box can't turn: the one around the turned box.
				for (int k = 0; k < 3; ++k) {
					box->size[k] = std::abs(r.entry[k][0]) * sz.x + std::abs(r.entry[k][1]) * sz.y + std::abs(r.entry[k][2]) * sz.z;
				}
			}
		}
		unmoved = moved.size();
	}

	void MovedBounds::Unfix(RE::NiAVObject* a_root)
	{
		bool any = false;
		RE::BSVisit::TraverseScenegraphObjects(a_root, [&](RE::NiAVObject* a_object) {
			if (a_object->GetFlags().any(RE::NiAVObject::Flag::kFixedBound)) {
				a_object->GetFlags().reset(RE::NiAVObject::Flag::kFixedBound);
				fixed.emplace_back(a_object);
				any = true;
			}
			return RE::BSVisit::BSVisitControl::kContinue;
		});
		if (any) {
			RecomputeBounds(a_root);
		}
	}

	void MovedBounds::Restore()
	{
		for (auto& object : fixed) {
			object->GetFlags().set(RE::NiAVObject::Flag::kFixedBound);
		}
		fixed.clear();
		for (auto& saved : moved) {
			auto* box = static_cast<RE::BSMultiBoundAABB*>(saved.shape.get());
			box->center = saved.center;
			box->size = saved.size;
			if (saved.shape->GetType() == 2) {
				static_cast<RE::BSMultiBoundOBB*>(saved.shape.get())->rotation = saved.rotation;
			}
		}
		moved.clear();
		unmoved = 0;
	}

	void RemoteCell::MoveBounds(const RE::NiTransform& a_toSource)
	{
		for (auto* cell : movedCells) {
			if (auto* cell3D = Cell3D(cell)) {
				movedBounds.Move(cell3D, a_toSource);
			}
		}
		if (movedBounds.Multibounds()) {
			logger::info("portal: {} multibound(s) moved with the merged cells", movedBounds.Multibounds());
		}
		if (movedBounds.Fixed()) {
			logger::info("portal: {} fixed bound(s) of the merged cells recomputed", movedBounds.Fixed());
		}
	}

	void RemoteCell::UnfixNewBounds()
	{
		for (auto* cell : cells) {
			UnfixNewBounds(cell);
		}
	}

	void RemoteCell::UnfixNewBounds(const RE::TESObjectCELL* a_cell)
	{
		if (!merged || justMerged) {
			return;
		}
		if (auto* cell3D = Cell3D(a_cell)) {
			movedBounds.Unfix(cell3D);
		}
	}

	void RemoteCell::RestoreBounds()
	{
		movedBounds.Restore();
	}

	namespace
	{
		// a_copy put where a_original is, carried through a_map (one space's coordinates into the other's).
		void PlaceMapped(RE::bhkRigidBody* a_copy, RE::bhkRigidBody* a_original, const RE::NiTransform& a_map)
		{
			const float     scale = RE::bhkWorld::GetWorldScale();
			RE::hkTransform original;
			a_original->GetTransform(original);
			const RE::hkVector4* columns[3] = { &original.rotation.col0, &original.rotation.col1, &original.rotation.col2 };
			float                rotated[3][3];
			for (int column = 0; column < 3; ++column) {
				const auto& c = columns[column]->quad.m128_f32;
				for (int row = 0; row < 3; ++row) {
					rotated[row][column] = a_map.rotate.entry[row][0] * c[0] + a_map.rotate.entry[row][1] * c[1] + a_map.rotate.entry[row][2] * c[2];
				}
			}
			const auto&        t = original.translation.quad.m128_f32;
			const RE::NiPoint3 at = a_map.rotate * RE::NiPoint3{ t[0], t[1], t[2] } + a_map.translate * scale;
			RE::hkVector4      position(at.x, at.y, at.z, 0.0f);
			auto               rotation = Havok::ToQuaternion(rotated);
			a_copy->SetPositionAndRotation(position, rotation);
		}

		// A body of a skeleton's bones to stand in for its owner: the spine's, or any.
		RE::bhkRigidBody* BoneBody(RE::NiAVObject* a_root)
		{
			RE::bhkRigidBody* any = nullptr;
			RE::bhkRigidBody* spine = nullptr;
			if (!a_root) {
				return nullptr;
			}
			RE::BSVisit::TraverseScenegraphObjects(a_root, [&](RE::NiAVObject* a_object) {
				auto* collision = a_object->collisionObject ? netimmerse_cast<RE::bhkNiCollisionObject*>(a_object->collisionObject.get()) : nullptr;
				auto* body = collision && collision->body ? collision->body->AsBhkRigidBody() : nullptr;
				if (!body || !body->GetRigidBody()) {
					return RE::BSVisit::BSVisitControl::kContinue;
				}
				any = any ? any : body;
				if (std::string_view(a_object->name.c_str()).find("Spine") != std::string_view::npos) {
					spine = body;
					return RE::BSVisit::BSVisitControl::kStop;
				}
				return RE::BSVisit::BSVisitControl::kContinue;
			});
			return spine ? spine : any;
		}

		// A copy of a bone's body in a_world, which character controllers there run into like into
		// a door: only the layer, none of the skeleton's own filter groups.
		RemoteCell::StandIn MakeStandIn(RE::bhkRigidBody* a_original, RE::bhkWorld* a_world, const RE::NiTransform& a_map)
		{
			RE::NiPointer<RE::bhkRigidBody> copy(static_cast<RE::bhkRigidBody*>(a_original->Clone()));
			auto*                           rigid = copy ? copy->GetRigidBody() : nullptr;
			if (!rigid) {
				return {};
			}
			const auto motion = rigid->motion.type.get();
			if (motion != RE::hkpMotion::MotionType::kKeyframed && motion != RE::hkpMotion::MotionType::kFixed) {
				return {};  // a body of its own would fall
			}
			*reinterpret_cast<std::uint32_t*>(&rigid->collidable.broadPhaseHandle.collisionFilterInfo) = static_cast<std::uint32_t>(RE::COL_LAYER::kAnimStatic);
			PlaceMapped(copy.get(), a_original, a_map);
			copy->MoveToWorld(a_world);
			return { copy, RE::NiPointer<RE::bhkRigidBody>(a_original) };
		}
	}

	void RemoteCell::UpdateStandIns(const RE::NiTransform& a_toSource, RE::bhkWorld* a_world)
	{
		auto* roomWorld = Cell() ? Cell()->GetbhkWorld() : nullptr;
		if (!roomWorld || !a_world) {
			return;
		}
		// The room's people stand in the room moved to its door (Merge), and their bones' bodies,
		// driven from the bones, are where they are seen: in the player's world's coordinates
		// already. The player's body is mapped into the room's.
		const RE::NiTransform          alreadyThere;
		std::unordered_set<RE::FormID> present;
		for (auto* cell : cells) {
			for (auto* actor : ActorsIn(cell)) {
				auto* body = actor->IsDead() ? nullptr : BoneBody(actor->Get3D());
				if (!body) {
					continue;
				}
				present.insert(actor->GetFormID());
				auto& standIn = actorStandIns[actor->GetFormID()];
				if (standIn.original.get() != body) {
					// New, or the actor's 3D was built anew.
					if (standIn.copy) {
						standIn.copy->RemoveFromCurrentWorld();
					}
					standIn = MakeStandIn(body, a_world, alreadyThere);
					standIn.original.reset(body);  // also when none could be made: not tried again every frame
					const auto* rigid = body->GetRigidBody();
					RE::hkTransform from, to;
					body->GetTransform(from);
					if (standIn.copy) {
						standIn.copy->GetTransform(to);
					}
					const float inv = 1.0f / RE::bhkWorld::GetWorldScale();
					logger::info("portal: stand-in for {:08X} '{}' in the world: {} (bone body motion {}, layer {}) at ({:.0f},{:.0f},{:.0f}) -> ({:.0f},{:.0f},{:.0f}), actor at ({:.0f},{:.0f},{:.0f})",
						actor->GetFormID(), actor->GetDisplayFullName(), standIn.copy ? "made" : "none", rigid ? static_cast<int>(rigid->motion.type.get()) : -1,
						rigid ? static_cast<int>(rigid->collidable.broadPhaseHandle.collisionFilterInfo.GetCollisionLayer()) : -1, from.translation.quad.m128_f32[0] * inv,
						from.translation.quad.m128_f32[1] * inv, from.translation.quad.m128_f32[2] * inv, to.translation.quad.m128_f32[0] * inv, to.translation.quad.m128_f32[1] * inv,
						to.translation.quad.m128_f32[2] * inv, actor->GetPositionX(), actor->GetPositionY(), actor->GetPositionZ());
				} else if (standIn.copy) {
					PlaceMapped(standIn.copy.get(), body, alreadyThere);
				}
			}
		}
		std::erase_if(actorStandIns, [&](auto& a_entry) {
			auto& [id, standIn] = a_entry;
			if (present.contains(id)) {
				return false;
			}
			if (standIn.copy) {
				standIn.copy->RemoveFromCurrentWorld();
			}
			return true;
		});
		auto*      body = BoneBody(RE::PlayerCharacter::GetSingleton()->Get3D(false));
		const auto toRoom = a_toSource.Invert();
		if (body && playerStandIn.original.get() == body && playerStandIn.copy) {
			PlaceMapped(playerStandIn.copy.get(), body, toRoom);
		} else {
			if (playerStandIn.copy) {
				playerStandIn.copy->RemoveFromCurrentWorld();
			}
			playerStandIn = body ? MakeStandIn(body, roomWorld, toRoom) : StandIn{};
		}
	}

	// Animated, someone's bones' bodies are set from the bones: where they are drawn. Gone limp, it is
	// the other way round, and the engine takes the bodies' place for the person's own (ENGINE.md,
	// "Moving a cell's 3D"): in the space's coordinates, where its floor is. Left where they were
	// drawn, they fell without end, unseen.
	void RemoteCell::SettleLimp()
	{
		if (!merged) {
			return;
		}
		const auto toSpace = placed.toSource.Invert();
		for (const auto& handle : RE::ProcessLists::GetSingleton()->highActorHandles) {
			const auto actor = handle.get();
			auto*      root = actor ? actor->Get3D() : nullptr;
			if (!root || actor->IsPlayerRef()) {
				continue;
			}
			const auto here = [&] {
				for (const RE::NiAVObject* node = root; node; node = node->parent) {
					if (std::ranges::any_of(movedCells, [&](const RE::TESObjectCELL* a_cell) { return Cell3D(a_cell) == node; })) {
						return true;
					}
				}
				return false;
			}();
			if (!here) {
				animated.erase(actor->GetFormID());
				continue;
			}
			if (!actor->IsDead() && !actor->IsInRagdollState()) {
				animated[actor->GetFormID()] = actor->GetPosition();
				continue;
			}
			const auto known = animated.find(actor->GetFormID());
			if (known == animated.end()) {
				continue;
			}
			// Moved from the death on, not once the bones are let go of a frame later: in that frame the
			// engine takes the person's place from the bodies, and a street's dead, put into a cell that
			// isn't there, was unloaded. The weapon is let go of on its own, so each body is looked at:
			// still drawn where the space is shown, or in it already, told by where the person was.
			const auto last = known->second;
			const auto type = [](const RE::bhkRigidBody* a_body) { return a_body->GetRigidBody()->motion.type.get(); };
			const auto* bone = BoneBody(root);
			if (!bone || (type(bone) != RE::hkpMotion::MotionType::kKeyframed && type(bone) != RE::hkpMotion::MotionType::kFixed)) {
				animated.erase(known);
				logger::info("portal: {:08X} '{}' went limp in a merged space", actor->GetFormID(), actor->GetDisplayFullName());
			}
			const auto asDrawn = [&](const RE::NiPoint3& a_at) { return (toSpace * a_at).GetDistance(last) < a_at.GetDistance(last); };
			RE::BSVisit::TraverseScenegraphObjects(root, [&](RE::NiAVObject* a_object) {
				auto* collision = a_object->collisionObject ? netimmerse_cast<RE::bhkNiCollisionObject*>(a_object->collisionObject.get()) : nullptr;
				auto* body = collision && collision->body ? collision->body->AsBhkRigidBody() : nullptr;
				if (!body || !body->GetRigidBody()) {
					return RE::BSVisit::BSVisitControl::kContinue;
				}
				const auto pose = Havok::PoseOf(body);
				if (asDrawn(pose.translate)) {
					const auto& motion = body->GetRigidBody()->motion;
					const auto  velocity = toSpace.rotate * Havok::ToGame(motion.linearVelocity);
					const auto& s = motion.angularVelocity.quad.m128_f32;
					const auto  spin = toSpace.rotate * RE::NiPoint3{ s[0], s[1], s[2] };
					Havok::SetPose(body, toSpace * pose);
					body->SetLinearVelocity(Havok::ToHavok(velocity));
					body->SetAngularVelocity(RE::hkVector4(spin.x, spin.y, spin.z, 0.0f));
				}
				return RE::BSVisit::BSVisitControl::kContinue;
			});
		}
	}

	void RemoteCell::ClearStandIns()
	{
		for (auto& [id, standIn] : actorStandIns) {
			if (standIn.copy) {
				standIn.copy->RemoveFromCurrentWorld();
			}
		}
		actorStandIns.clear();
		if (playerStandIn.copy) {
			playerStandIn.copy->RemoveFromCurrentWorld();
		}
		playerStandIn = {};
	}

	void RemoteCell::MergeCollision(const RE::NiTransform& a_toSource, RE::bhkWorld* a_world, RE::FormID a_skip, const RE::NiPoint3& a_doorCenter, const RE::NiPoint3& a_inward)
	{
		SEAMLESS_ASSERT(a_world);
		UnmergeCollision();
		int         skipped = 0, inWorld = 0, behindDoor = 0;
		mergedWorld = a_world;
		const float scale = RE::bhkWorld::GetWorldScale();
		for (auto* cell : cells) {
			cell->ForEachReference([&](RE::TESObjectREFR* a_ref) {
				auto* object = a_ref ? a_ref->Get3D() : nullptr;
				if (!object || a_ref->As<RE::Actor>() || a_ref->GetFormID() == a_skip || a_ref->IsDisabled()) {
					return RE::BSContainer::ForEachResult::kContinue;
				}
				RE::BSVisit::TraverseScenegraphObjects(object, [&](RE::NiAVObject* a_object) {
					auto* collision = a_object->collisionObject ? netimmerse_cast<RE::bhkNiCollisionObject*>(a_object->collisionObject.get()) : nullptr;
					auto* body = collision && collision->body ? collision->body->AsBhkRigidBody() : nullptr;
					auto* rigid = body ? body->GetRigidBody() : nullptr;
					if (!rigid) {
						return RE::BSVisit::BSVisitControl::kContinue;
					}
					// Only what stays put. Loose things are stilled while merged (see Merge) and
					// would need a body of their own that moves back with them.
					const auto motion = rigid->motion.type.get();
					if (motion != RE::hkpMotion::MotionType::kFixed && motion != RE::hkpMotion::MotionType::kKeyframed) {
						++skipped;
						return RE::BSVisit::BSVisitControl::kContinue;
					}
					bool straddles = false;  // across the doorway, see SetDoorwayPiecesPresent
					// Behind the room's door, where the outdoors is when merged, rooms have a box with a
					// closed door painted in it (what the opened door would show). Copied, it stood
					// just outside the house's door: walking out of the room, the player stopped there.
					{
						RE::hkAabb box;
						body->GetAabbWorldspace(box);
						float              deepest = -FLT_MAX, shallowest = FLT_MAX, left = FLT_MAX, right = -FLT_MAX;
						const RE::NiPoint3 across{ a_inward.y, -a_inward.x, 0.0f };
						for (int corner = 0; corner < 8; ++corner) {
							const RE::NiPoint3 at{ ((corner & 1) ? box.max : box.min).quad.m128_f32[0] / scale, ((corner & 2) ? box.max : box.min).quad.m128_f32[1] / scale,
								((corner & 4) ? box.max : box.min).quad.m128_f32[2] / scale };
							deepest = std::max(deepest, (at - a_doorCenter).Dot(a_inward));
							shallowest = std::min(shallowest, (at - a_doorCenter).Dot(a_inward));
							left = std::min(left, (at - a_doorCenter).Dot(across));
							right = std::max(right, (at - a_doorCenter).Dot(across));
						}
						if (deepest < 1.0f) {
							++behindDoor;
							return RE::BSVisit::BSVisitControl::kContinue;
						}
						straddles = shallowest < -1.0f && left < 0.0f && right > 0.0f;
					}
					RE::NiPointer<RE::bhkRigidBody> copy(static_cast<RE::bhkRigidBody*>(body->Clone()));
					SEAMLESS_ASSERT(copy && copy->GetRigidBody());
					PlaceMapped(copy.get(), body, a_toSource);
					copy->MoveToWorld(a_world);
					inWorld += copy->GetWorld1() == a_world->GetWorld1() ? 1 : 0;
					if (straddles) {
						doorwayPieces.push_back(copy);
					}
					mergedBodies.push_back(std::move(copy));
					return RE::BSVisit::BSVisitControl::kContinue;
				});
				return RE::BSContainer::ForEachResult::kContinue;
			});
		}
		logger::info("portal: {} collision bodies of the merged room copied into the world, {} of them in it, {} across its doorway ({} loose ones and {} behind its door left out)", mergedBodies.size(), inWorld, doorwayPieces.size(), skipped, behindDoor);
	}

	void RemoteCell::SetDoorwayPiecesPresent(bool a_present)
	{
		if (a_present == doorwayPiecesPresent || !mergedWorld) {
			return;
		}
		doorwayPiecesPresent = a_present;
		for (auto& body : doorwayPieces) {
			if (a_present) {
				body->MoveToWorld(mergedWorld);
			} else {
				body->RemoveFromCurrentWorld();
			}
		}
	}

	void RemoteCell::UnmergeCollision()
	{
		ClearStandIns();
		for (auto& body : mergedBodies) {
			body->RemoveFromCurrentWorld();
		}
		mergedBodies.clear();
		doorwayPieces.clear();
		doorwayPiecesPresent = true;
		mergedWorld = nullptr;
	}

	json RemoteCell::Merge(const Placement& a_placement, RE::NiNode* a_parent)
	{
		placed = a_placement;
		hungIndoors = a_parent != nullptr;
		const auto& a_toSource = a_placement.toSource;
		auto* here = RE::PlayerCharacter::GetSingleton()->GetParentCell();
		auto* here3D = Cell3D(here);
		auto* worldParent = a_parent ? a_parent : here3D ? here3D->parent : nullptr;
		if (!worldParent || cells.empty()) {
			throw std::runtime_error("nothing to merge");
		}
		auto* root = scene.get();
		int   moved = 0;
		RestoreBounds();
		movedCells.clear();
		for (auto* cell : cells) {
			RE::NiPointer<RE::NiAVObject> cell3D(Cell3D(cell));
			if (cell3D && cell3D->parent == root) {
				movedCells.push_back(cell);
				// One walk for all of it: each walk of a city's cells is a millisecond of the crossing.
				EachObject(cell3D.get(), [&](RE::NiAVObject* a_object) {
					movedBounds.BeforeMoveOne(a_object);
					StillOne(cell3D.get(), a_object);
				});
				root->DetachChild(cell3D.get());
				worldParent->AttachChild(cell3D.get(), true);
				cell3D->local = a_toSource;
				UpdateMoved(cell3D.get());
				SettleMotion(cell3D.get());
				++moved;
			}
		}
		MoveBounds(a_toSource);
		// Hung into an interior (a_parent), the cells are culled as any subtree of its room, which walks
		// into the node holding what straddles their rooms' portals (the portals' BSPortalSharedNodes);
		// the main view leaves that node out of a cell it culls itself, and the merged rooms cull those
		// through their portals (MergedCull's RoomCullHook). Culled both ways, the shapes went into the
		// main view's batches twice, a batch's list of passes ran in a circle, and the game hung drawing
		// it (the Ratway merged into the Ragged Flagon, its door opened).
		if (a_parent) {
			for (auto* cell : cells) {
				auto* loaded = cell->GetRuntimeData().loadedData;
				auto* graph = loaded ? loaded->portalGraph.get() : nullptr;
				if (!graph) {
					continue;
				}
				for (const auto& room : graph->rooms) {
					for (auto* portal : room->portalList) {
						auto* shared = portal ? portal->portalSharedNode.get() : nullptr;
						auto* holder = shared ? shared->parent : nullptr;
						if (holder && !holder->GetAppCulled()) {
							holder->SetAppCulled(true);
							sharedHolders.emplace_back(holder);
						}
					}
				}
			}
		}
		// The room's lights stay in the portal's light scene: the patched Community Shaders lights the
		// merged shapes from there (SetupPortalStrictLights). Handed to the world's, they lit the
		// street around the door, through walls, took shadow slots from the town's own lights (its
		// shadows changed as doors were passed) and stayed behind after the room was let go.
		merged = true;
		justMerged = true;
		return { { "cells", moved }, { "parent", worldParent->name.c_str() } };
	}

	json RemoteCell::Describe() const
	{
		auto* cell = Cell();
		if (!cell) {
			return nullptr;
		}
		json actors = json::array();
		for (auto* actor : ActorsIn(cell)) {
			const auto pos = actor->GetPosition();
			actors.push_back({
				{ "name", actor->GetDisplayFullName() },
				{ "has3D", actor->Get3D() != nullptr },
				{ "pos", { pos.x, pos.y, pos.z } },
			});
		}
		return {
			{ "cell", Probe::DescribeCell(cell) },
			{ "neighbours", cells.size() - 1 },
			{ "healthy", Healthy() },
			{ "fullyLoaded", FullyLoaded() },
			{ "loadState", [cell] {
				 auto* loaded = cell->GetRuntimeData().loadedData;
				 return loaded ? json{ { "refsFullyLoaded", loaded->refsFullyLoaded }, { "queued", loaded->queuedRefCount }, { "criticalQueued", loaded->criticalQueuedRefCount }, { "distantQueued", loaded->queuedDistantRefCount } } : json(nullptr);
			 }() },
			{ "adoptedLights", adoptedLights },
			{ "fade", [this] {
				 // Diagnostics: BSFadeNodes by current fade (0 = invisible, 1 = fully shown).
				 // Nested: below another BSFadeNode (a model inside a model), which ShowFadedIn leaves alone.
				 std::uint32_t hidden = 0, partial = 0, shown = 0;
				 std::uint32_t nestedHidden = 0, nestedPartial = 0, nestedShown = 0;
				 std::function<void(RE::NiAVObject*, bool)> visit = [&](RE::NiAVObject* a_object, bool a_inFade) {
					 if (!a_object) {
						 return;
					 }
					 auto* fade = a_object->AsFadeNode();
					 if (fade) {
						 const float value = fade->GetRuntimeData().currentFade;
						 if (a_inFade) {
							 (value <= 0.0f ? nestedHidden : value >= 1.0f ? nestedShown : nestedPartial)++;
						 } else {
							 (value <= 0.0f ? hidden : value >= 1.0f ? shown : partial)++;
						 }
					 }
					 if (auto* node = a_object->AsNode()) {
						 for (auto& child : node->GetChildren()) {
							 visit(child.get(), a_inFade || fade);
						 }
					 }
				 };
				 for (auto* cell : cells) {
					 visit(Cell3D(cell), false);
				 }
				 return json{ { "hidden", hidden }, { "partial", partial }, { "shown", shown },
					 { "nested", { { "hidden", nestedHidden }, { "partial", nestedPartial }, { "shown", nestedShown } } } };
			 }() },
			{ "steppedFrames", steppedFrames.load() },
			{ "ragdollsDriven", drivenRagdolls.load() },
			{ "actors", actors },
		};
	}

	namespace
	{
		// The change into an exterior (ID 13317) re-uses the grid buffered from before only if
		// every one of its cells is merely loaded (ID 15951: state kLoaded); otherwise it loads the
		// grid anew and then sleeps until the loader's queue is empty (ID 75708, 50 ms at a time).
		// Cells handed over still attached failed that check, and the walk out took longer than
		// with them detached and attached again. They count as ready here; the attach loop that
		// follows skips them (it attaches unattached cells only).
		// The engine's attach (ID 18976) installs the cell's room graph in the world light scene
		// (ShadowSceneNode::SetPortalGraph), and a scene whose graph changes drops all its lights
		// (RemoveAllLights) for the engine to take in again, each with a cull of the scene for the
		// shapes it lights. AttachOne put the world's graph back (another drop) and every light back
		// with AddLight: walking into Understone Keep, its 153 lights went through that twice and
		// the next frame took ~40 ms; the same for the street's lights on walking out, and on each
		// door approached. Attaching a remote cell, the world's graph is left as it is.
		struct AttachGraphHook
		{
			static void Thunk(RE::ShadowSceneNode* a_scene, RE::BSPortalGraph* a_graph)
			{
				if (!attachingRemote) {
					func(a_scene, a_graph);
				}
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};

		// The cell attach and detach events of each reference (ID 19187 + 0x33A and ID 19188 + 0x86
		// send them, ID 19362), held back while Prewarm attaches a cell beyond the street and detaches
		// it again in the same call: every script (OnCellAttach, OnCellDetach) and mod's sink heard
		// each reference of 16 cells at uGrids 5 attached and detached, with the player indoors.
		// Neither is sent, so to them the cell stays as the engine left it.
		struct QuietAttachEventHook
		{
			using Send_t = void(RE::BSTEventSource<RE::TESCellAttachDetachEvent>*, const RE::TESCellAttachDetachEvent*);

			template <int kSite>
			static void Thunk(RE::BSTEventSource<RE::TESCellAttachDetachEvent>* a_source, const RE::TESCellAttachDetachEvent* a_event)
			{
				if (!prewarming) {
					sends[kSite](a_source, a_event);
				}
			}
			static inline std::array<Send_t*, 2> sends{};
		};

		// The cell attach and detach (IDs 18976, 19130) show or hide the worldspace's large references
		// standing in the cell (ID 18223 (the worldspace's large reference data, cell, attached)). One
		// whose 3D is still with the model loader is counted in or out of the cell's queued references
		// (IDs 19159, 19160) if it stands in the cell, looked up in TES's worldspace (+ 0x339: ID 13314,
		// then ID 20504): the player's, none indoors. A street attached or detached with the player
		// inside crashed there (a user's, Prewarm behind Embershard Mine's door: ID 13641 + 0x2B on a
		// null worldspace), and a street of another worldspace was looked up in the wrong one. Looked
		// up in the cell's own, as IDs 19159 and 19160 do themselves.
		struct LargeRefCellHook
		{
			// mov r11, rsp; push rdi; push r12, in every version.
			static constexpr std::array<std::uint8_t, 6> kEntry{ 0x4C, 0x8B, 0xDC, 0x57, 0x41, 0x54 };

			static void Thunk(void* a_largeRefs, RE::TESObjectCELL* a_cell, bool a_attached)
			{
				cell = a_cell;
				original(a_largeRefs, a_cell, a_attached);
				cell = nullptr;
			}

			static RE::TESWorldSpace* WorldSpace(RE::TES*) { return cell->GetRuntimeData().worldSpace; }

			static inline void (*original)(void*, RE::TESObjectCELL*, bool) = nullptr;
			static inline thread_local RE::TESObjectCELL* cell = nullptr;
		};

		// A cell read from the files files its large references under its worldspace's sky cell (ID
		// 18224, from IDs 19111, 13427, 20460); those not loaded yet go to a loader task
		// (QueuedPromoteLargeReferencesTask), whose finish (ID 18269, on a job thread) files them under
		// the sky cell of TES's worldspace instead (+ 0x44 reads it; r13, rbp on SE, holds the cell's).
		// The loading screen waits for such tasks; a walk in without one doesn't, and one queued outside
		// finished with the player indoors: none, a crash (a user's, 13 s after walking into Embershard
		// Mine: ID 18263 on a null cell). A street read with the player in another worldspace had its
		// references filed under that one's. Read from the cell's worldspace, as ID 18224 does.
		void InstallLargeRefTaskFix()
		{
			using Bytes = std::array<std::uint8_t, 7>;
			const REL::Relocation<std::uintptr_t> site{ REL::RelocationID(17865, 18269), REL::Relocate(0x2C, 0x36) };
			// mov rbp, [r15 + 0x120] (SE) or mov r13, [rsi + cell's worldspace]; mov rax, [rip + TES];
			// mov rcx, [rax + TES's worldspace].
			const auto cellWorld = Hooks::Offset<Bytes>({ 0x49, 0x8B, 0xAF, 0x20, 0x01, 0x00, 0x00 }, { 0x4C, 0x8B, 0xAE, 0x20, 0x01, 0x00, 0x00 },
				{ 0x4C, 0x8B, 0xAE, 0x28, 0x01, 0x00, 0x00 }, { 0x4C, 0x8B, 0xAE, 0x28, 0x01, 0x00, 0x00 });
			constexpr std::uint8_t kTes[] = { 0x48, 0x8B, 0x05 };
			const auto tesWorld = Hooks::Offset<Bytes>({ 0x48, 0x8B, 0x88, 0x40, 0x01, 0x00, 0x00 }, { 0x48, 0x8B, 0x88, 0x40, 0x01, 0x00, 0x00 },
				{ 0x48, 0x8B, 0x88, 0x48, 0x01, 0x00, 0x00 }, { 0x48, 0x8B, 0x88, 0x48, 0x01, 0x00, 0x00 });
			Hooks::RequireBytes(site.address(), cellWorld, "portal: worldspace of a large reference task's cell");
			Hooks::RequireBytes(site.address() + 7, kTes, "portal: TES in a large reference task");
			Hooks::RequireBytes(site.address() + 14, tesWorld, "portal: worldspace of a large reference task");
			// mov rcx, rbp (SE) or mov rcx, r13; nop dword [rax].
			const Bytes cellWorldIntoRcx = REL::Module::IsAE() ? Bytes{ 0x4C, 0x89, 0xE9, 0x0F, 0x1F, 0x40, 0x00 } : Bytes{ 0x48, 0x89, 0xE9, 0x0F, 0x1F, 0x40, 0x00 };
			REL::safe_write(site.address() + 14, cellWorldIntoRcx.data(), cellWorldIntoRcx.size());
		}

		// Counts the loaded doors elsewhere that lead into a cell, under one lock for all cells, and for
		// a cell's first takes the cell's own lock inside that. A cell's unload (ID 19056) takes them the
		// other way round: it holds its cell's lock while its doors are released and counted off. With
		// one of two cells linked by a door unloaded while the model loader read the other's doors, each
		// thread waited for the other for good (Riften's jail, its second cell read ahead behind a door
		// as the first was dropped). The game reads only behind a loading screen, after the unloading.
		// The cell's lock is taken first here too; its owner can take it again.
		struct DoorsIntoCellHook
		{
			// push rbp; push rsi; push rdi; push r12, in every version.
			static constexpr std::array<std::uint8_t, 6> kEntry{ 0x40, 0x55, 0x56, 0x57, 0x41, 0x54 };

			static void Thunk(RE::TESObjectCELL* a_cell, bool a_loaded)
			{
				RE::BSSpinLockGuard guard(a_cell->GetRuntimeData().spinLock);
				original(a_cell, a_loaded);
			}

			static inline void (*original)(RE::TESObjectCELL*, bool) = nullptr;
		};
	}

	// TES::SetCurrentCell (ID 13316) + 0x50E: going indoors, each attached cell of the grid is
	// detached (ID 19130 (cell, false)), and at + 0x58E the worldspace's sky cell ((cell, true): its
	// references' bodies taken out of the Havok world one by one, up to 26 ms in Whiterun; walking
	// out, ID 13317 + 0x480 attaches it again unless it is attached). See RemoteCell::keepGridOnEntry.
	struct GridDetachHook
	{
		static void Thunk(RE::TESObjectCELL* a_cell, bool a_unload)
		{
			if (RemoteCell::keepGridOnEntry) {
				// Off the engine's root at once: left there until the street is attached a few frames
				// on, it could be drawn where it stands, which may be where the room is.
				RE::NiPointer<RE::NiAVObject> cell3D(a_cell->GetRuntimeData().loadedData->cell3D);
				cell3D->parent->DetachChild(cell3D.get());
				RemoteCell::KeptRoot()->AttachChild(cell3D.get(), true);
				RemoteCell::keptGrid.push_back(a_cell);
				return;
			}
			func(a_cell, a_unload);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// TES::SetWorldSpace (ID 13315) + 0x22E -> ID 15939 -> ID 15955 + 0x3F: through a city gate, each
	// cell of the grid left is detached and its 3D let go (ID 19130 (cell, true)). Those round the
	// gate walked through stay attached for the view back (RemoteCell::keepGateSide).
	struct GateSideDetachHook
	{
		static void Thunk(RE::TESObjectCELL* a_cell, bool a_unload)
		{
			if (a_cell && OnGateSide(a_cell)) {
				RE::NiPointer<RE::NiAVObject> cell3D(a_cell->GetRuntimeData().loadedData->cell3D);
				cell3D->parent->DetachChild(cell3D.get());
				RemoteCell::KeptRoot()->AttachChild(cell3D.get(), true);
				RemoteCell::keptGrid.push_back(a_cell);
				return;
			}
			func(a_cell, a_unload);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// + 0x162 -> ID 18233 + 0x201: before that, the worldspace's large references standing in each
	// cell round the player (11 by 11) let go of their 3D and leave it (ID 18237 (worldspace + 0x250,
	// x, y)): the city's road and houses gone from the cells kept, the player walking back in fell
	// through the road. Not in the cells kept; those outside them later (RemoteCell::deferLargeRefs).
	struct GateSideLargeRefHook
	{
		static void Thunk(RE::BGSLargeRefData* a_largeRefs, std::int16_t a_x, std::int16_t a_y)
		{
			// TES::SetWorldSpace + 0x156
			auto* world = reinterpret_cast<RE::TESWorldSpace*>(reinterpret_cast<std::byte*>(a_largeRefs) - offsetof(RE::TESWorldSpace, largeRefData));
			if (OnGateSide(world, a_x, a_y)) {
				return;
			}
			if (RemoteCell::deferLargeRefs) {
				largeRefsLeft.push_back({ world, a_x, a_y });
				return;
			}
			func(a_largeRefs, a_x, a_y);
		}
		static inline REL::Relocation<decltype(Thunk)> func;

		struct Left
		{
			RE::TESWorldSpace* world;
			std::int16_t       x, y;

			void LetGo() const
			{
				func(&world->largeRefData, x, y);
				// The occlusion planes among them: the engine takes those off the graph of the sky cell they
				// are filed under, by now the entered worldspace's. Left on their own, the view stopped at a
				// deleted one when the player came back.
				using Entry = RE::BSPortalGraph::ListEntry<RE::BSOcclusionShape>;
				static REL::Relocation<void (*)(RE::BSPortalGraph*, RE::BSOcclusionShape*)> takeOff{ REL::RelocationID(74404, 76128) };
				auto* graph = world->portalGraph.get();
				for (auto* entry = *reinterpret_cast<Entry**>(&graph->occlusionShapes); entry;) {
					auto* plane = entry->value;
					entry = entry->next;  // freed with its plane taken off
					if (std::floor(plane->translation.x / 4096.0f) == x && std::floor(plane->translation.y / 4096.0f) == y) {
						takeOff(graph, plane);
					}
				}
			}
		};
		static inline std::vector<Left> largeRefsLeft;
	};

	// + 0x1D8 -> ID 19079 + 0x10F: next, whatever of the left worldspace is still in the sky cell the
	// two share goes back to that worldspace (ID 20542 (worldspace, reference)): into its own cell where
	// that is attached, as the cells kept are, else its 3D is let go. What is shown from everywhere
	// stays, so these are the large references, 670 near Riften, and all those just put off with them:
	// 15 ms of the frame of walking in.
	struct GateSideSkyCellHook
	{
		static void Thunk(RE::TESWorldSpace* a_world, RE::TESObjectREFR* a_ref)
		{
			const auto at = a_ref->GetPosition();
			if (!RemoteCell::deferLargeRefs || OnGateSide(a_world, static_cast<int>(std::floor(at.x / 4096.0f)), static_cast<int>(std::floor(at.y / 4096.0f)))) {
				func(a_world, a_ref);
			}
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// ID 13317 + 0x82: walking out, the interior is detached (ID 19130 (cell, true)). Kept attached
	// instead (RemoteCell::keepInteriorOnExit): off the engine's root, its lights out of the world
	// scene before that is emptied (+0x34C).
	struct InteriorDetachHook
	{
		static void Thunk(RE::TESObjectCELL* a_cell, bool a_unload)
		{
			if (!RemoteCell::keepInteriorOnExit) {
				func(a_cell, a_unload);
				return;
			}
			RE::NiPointer<RE::NiAVObject> cell3D(a_cell->GetRuntimeData().loadedData->cell3D);
			if (RemoteCell::moveLights) {
				RemoteCell::TakeRoomLights(RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0], cell3D.get());
			}
			cell3D->parent->DetachChild(cell3D.get());
			RemoteCell::KeptRoot()->AttachChild(cell3D.get(), true);
			RemoteCell::keptGrid.push_back(a_cell);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// ID 13317 + 0x1F3: then its actors are taken out of the high process (ID 19046). Not those of an
	// interior kept attached: they go on as they are behind the door.
	struct InteriorDemoteHook
	{
		static void Thunk(RE::TESObjectCELL* a_cell, bool a_arg2, bool a_arg3)
		{
			if (std::ranges::find(RemoteCell::keptGrid, a_cell) == RemoteCell::keptGrid.end()) {
				func(a_cell, a_arg2, a_arg3);
			}
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// TES::SetCurrentCell (ID 13316) + 0x66B: the cell walked into is attached under the engine's root
	// (ID 18976). For a room handed over attached (Release), only what that does beyond the attach:
	// the cell's 3D under the root, its Havok world active (18976 + 0xCE), its room graph in the
	// world scene (+0x140); then its lights. Off its scene, the room's shapes lost their pairs with
	// them, and hanging it in another makes none: the lights walk the scene again in its update
	// later in the teleport. Without, the Bannered Mare's hearth lit nothing once walked in.
	struct RoomAttachHook
	{
		static void Thunk(RE::TESObjectCELL* a_cell, RE::NiNode* a_parent)
		{
			if (a_cell != RemoteCell::handedRoom) {
				func(a_cell, a_parent);
				return;
			}
			RemoteCell::handedRoom = nullptr;
			RemoteCell::roomTaken = a_cell;
			Havok::Activate(a_cell->GetbhkWorld());
			auto* worldScene = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
			if (!(a_cell->GetFormFlags() & 0x2000)) {  // as the engine: not for a cell with this flag
				worldScene->SetPortalGraph(a_cell->GetRuntimeData().loadedData->portalGraph.get());
			}
			RE::NiPointer<RE::NiAVObject> cell3D(a_cell->GetRuntimeData().loadedData->cell3D);
			cell3D->parent->DetachChild(cell3D.get());
			a_parent->AttachChild(cell3D.get(), true);
			const auto held = RemoteCell::handedRoomLights.size();
			auto       toWalk = RemoteCell::handedRoomLights;
			const int  given = LightScene::Give(worldScene, RemoteCell::handedRoomLights, [](const RE::BSLight*) { return true; });
			LightScene::Dispose(RemoteCell::handedRoomLights);
			LightScene::Refresh(worldScene, toWalk, toWalk.size());
			for (auto& light : RemoteCell::handedRoomShadowLights) {
				worldScene->AddLight(light.get());
			}
			logger::info("portal: {} taken by the engine attached; {} of its {} light(s) moved into the world scene as they were, {} shadow light(s) queued", Probe::DescribeCell(a_cell),
				given, held, RemoteCell::handedRoomShadowLights.size());
			RemoteCell::handedRoomShadowLights.clear();
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// The engine's attach of the space walked into tells every sink about each reference (the cell
	// attach event, 3D loaded, then the cell fully loaded). Scripts had those when the space came up
	// behind its door, the player still on the other side: one that looks for the player then (an
	// inn's bathing or serving scripts) found nobody and was never asked again. Papyrus alone is told
	// again on arrival: sent to all, DynDOLOD's and other DLLs' sinks did their attach work a
	// second time, ~10 ms of the crossing. No detach before it: scripts that delete or disable
	// on detach would take things away in front of the player.
	std::size_t TellScriptsOfArrival(RE::TESObjectCELL* a_cell)
	{
		auto* vm = RE::SkyrimVM::GetSingleton();
		auto* sources = RE::ScriptEventSourceHolder::GetSingleton();
		auto* attachSink = static_cast<RE::BSTEventSink<RE::TESCellAttachDetachEvent>*>(vm);
		auto* loadedSink = static_cast<RE::BSTEventSink<RE::TESObjectLoadedEvent>*>(vm);
		// Listed first: the sinks run outside the cell's lock, as when the engine sends them.
		std::vector<RE::NiPointer<RE::TESObjectREFR>> refs;
		a_cell->ForEachReference([&](RE::TESObjectREFR* a_ref) {
			refs.emplace_back(a_ref);
			return RE::BSContainer::ForEachResult::kContinue;
		});
		for (const auto& ref : refs) {
			const RE::TESCellAttachDetachEvent attached{ ref, true };
			attachSink->ProcessEvent(&attached, sources->GetEventSource<RE::TESCellAttachDetachEvent>());
			if (ref->Get3D()) {
				const RE::TESObjectLoadedEvent loaded{ ref->GetFormID(), true };
				loadedSink->ProcessEvent(&loaded, sources->GetEventSource<RE::TESObjectLoadedEvent>());
			}
		}
		const auto told = refs.size();
		// The engine sends this one itself, once, when a current cell's references have all loaded
		// (ID 19146): not again for a room that has been the player's before.
		if (a_cell->GetRuntimeData().loadedData->refsFullyLoaded) {
			const RE::TESCellFullyLoadedEvent full{ a_cell };
			static_cast<RE::BSTEventSink<RE::TESCellFullyLoadedEvent>*>(vm)->ProcessEvent(&full, sources->GetEventSource<RE::TESCellFullyLoadedEvent>());
		}
		return told;
	}

	// A street walked back into is the whole grid kept attached, 26 cells and 6700 references at
	// Winterhold: 10 ms told at once, in the crossing's frame. A cell or two a frame instead;
	// scripts run frames later whenever they are told.
	void RemoteCell::TellScriptsOfStreet()
	{
		scriptsToTell.clear();
		for (auto* cell : handedOver) {
			scriptsToTell.push_back(cell->GetFormID());
		}
		handedOver.clear();  // in the engine's grid now, its own to unload (Holds)
		toldOfStreet = 0;
		TellScriptsPending();
	}

	void RemoteCell::TellScriptsPending()
	{
		constexpr double kBudgetMs = 0.5;
		const auto       before = std::chrono::steady_clock::now();
		while (!scriptsToTell.empty() && std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - before).count() < kBudgetMs) {
			// By ID: the cell may have been let go and unloaded in the frames since.
			auto* cell = RE::TESForm::LookupByID<RE::TESObjectCELL>(scriptsToTell.front());
			scriptsToTell.erase(scriptsToTell.begin());
			if (cell && cell->cellState.get() == CellState::kAttached) {
				toldOfStreet += TellScriptsOfArrival(cell);
			}
			if (scriptsToTell.empty()) {
				logger::info("portal: scripts told of the arrival in the cells handed over attached: {} reference(s)", toldOfStreet);
			}
		}
	}

	// + 0x6AA: and the attach finished (ID 19063: its references' 3D queued, state Attached).
	struct RoomFinishHook
	{
		static std::uint8_t Thunk(RE::TESObjectCELL* a_cell, bool a_arg2)
		{
			if (a_cell == std::exchange(RemoteCell::roomTaken, nullptr)) {
				logger::info("portal: scripts told of the arrival in {}: {} reference(s)", Probe::DescribeCell(a_cell), TellScriptsOfArrival(a_cell));
				return 1;
			}
			return func(a_cell, a_arg2);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// ID 13317 + 0x34C: walking out, the world scene's lights are removed (the interior's). Right
	// after, the street's come in (GiveStreetLights), before anything registers its lights anew.
	//
	// The interior's room graph was just taken out of the scene (+ 0x78), and the next cell the engine
	// attaches installs the worldspace's. With the cells handed over attached and the grid's edge left
	// for later (AttachDeferredGrid) it attaches none in the teleport. With the whole grid handed over
	// the graph stayed null and the first frame's actor cull read it (ID 106433 + 0x28, a crash); with
	// an edge cell left, its attach at the end of the frame installed it, and a change of graph drops
	// every light: the street's came in, went again, and the shaders that draw the shadow maps drew
	// none in the first frame. So before the street's lights.
	struct WorldLightsClearedHook
	{
		static void Thunk(RE::ShadowSceneNode* a_scene)
		{
			if (!RemoteCell::HandedOver().empty()) {
				RemoteCell::InstallHandedGraph();
			}
			func(a_scene);
			RemoteCell::GiveStreetLights();
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	namespace
	{
		struct ArrivalGridHook
		{
			static std::uint32_t Thunk(RE::TES* a_tes, const RE::NiPoint3* a_player, bool a_arg3)
			{
				if (!RemoteCell::arrivalCentre) {
					return func(a_tes, a_player, a_arg3);
				}
				constexpr float   kCell = 4096.0f;
				const RE::NiPoint3 middle{ (static_cast<float>(RemoteCell::arrivalCentre->x) + 0.5f) * kCell, (static_cast<float>(RemoteCell::arrivalCentre->y) + 0.5f) * kCell, a_player->z };
				return func(a_tes, &middle, a_arg3);
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};

		struct GridReadyHook
		{
			static bool Thunk(void* a_grid)
			{
				if (func(a_grid)) {
					return true;
				}
				if (RemoteCell::HandedOver().empty() || !a_grid) {
					return false;
				}
				const auto* raw = static_cast<const std::uint8_t*>(a_grid);
				const auto  size = *reinterpret_cast<const std::uint32_t*>(raw + 0x10);
				auto* const* gridCells = *reinterpret_cast<RE::TESObjectCELL* const* const*>(raw + 0x18);
				int          accepted = 0;
				for (std::uint32_t i = 0; gridCells && i < size * size; ++i) {
					auto* cell = gridCells[i];
					const auto state = cell ? cell->cellState.get() : CellState::kUnloaded;
					if (state == CellState::kUnattached) {
						continue;
					}
					if (state != CellState::kAttached || std::ranges::find(RemoteCell::HandedOver(), cell) == RemoteCell::HandedOver().end()) {
						auto* coordinates = cell ? cell->GetCoordinates() : nullptr;
						logger::info("portal: grid not ready: cell ({},{}) in state {}{}", coordinates ? coordinates->cellX : 0, coordinates ? coordinates->cellY : 0,
							static_cast<int>(state), cell ? "" : " (none)");
						return false;
					}
					++accepted;
				}
				logger::info("portal: grid ready with {} cell(s) handed over attached", accepted);
				return true;
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};

		// ID 13427 + 0x13A: the grid set up anew (walking out the first time after loading a game
		// indoors: no grid is buffered) attaches every cell not attached *in its slot*, and the slots
		// are empty: a street cell handed over attached was attached a second time, the attach event
		// sent for each of its references again (17 ms of the first walk out of Belethor's). The
		// engine has just put the cell into its slot and goes on with its land and water as for any
		// other.
		struct GridAttachHook
		{
			static void Thunk(void* a_grid, RE::NiNode* a_root, std::uint32_t a_x, std::uint32_t a_y)
			{
				const auto* raw = static_cast<const std::uint8_t*>(a_grid);
				const auto  size = *reinterpret_cast<const std::uint32_t*>(raw + 0x10);
				auto*       cell = (*reinterpret_cast<RE::TESObjectCELL* const* const*>(raw + 0x18))[a_x * size + a_y];
				const bool  handed = cell->cellState.get() == CellState::kAttached && std::ranges::find(RemoteCell::HandedOver(), cell) != RemoteCell::HandedOver().end();
				const bool  edge = a_x == 0 || a_y == 0 || a_x + 1 == size || a_y + 1 == size;
				// Only a cell built and waiting for its attach (kUnattached): each frame the grid's every
				// cell gets a job that reads its references (ID 15963 -> 18871 -> 18889 + 0x14A), and with
				// the engine's wait for its loads skipped (GridLoadWaitHook) a cell walked out too soon
				// after loading a game is still loading (kDataLoaded, none yet); the engine's attach
				// finishes that. One left so crashed the walk out of Winterhold's Frozen Hearth.
				if (!handed && edge && RemoteCell::deferGridEdge && RemoteCell::deferGrid && cell->cellState.get() == CellState::kUnattached) {
					const int centre = static_cast<int>(size) / 2;
					deferredGrid.push_back({ cell, a_root, std::abs(static_cast<int>(a_x) - centre) + std::abs(static_cast<int>(a_y) - centre) });
					return;
				}
				if (!skipAttached || !handed) {
					func(a_grid, a_root, a_x, a_y);
					return;
				}
				// Into the engine's buffer of loaded exterior cells, as ID 13430 does with a cell it
				// attached (+0x346) and ID 13427 with one attached in its slot (+0xCF): loading a save
				// unloads the cells in it, and one left out stayed attached through the load (a crash in
				// ID 19165, an actor's 3D hung into it with the worldspace's room graph gone).
				REL::Relocation<void (*)(RE::TES*, RE::TESObjectCELL*)> buffer{ REL::RelocationID(13280, 13434) };
				buffer(RE::TES::GetSingleton(), cell);
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};

		// ID 13427 + 0x1C0: right after a cell's attach (+0x13A) the grid makes the cell's auto water
		// (sea and lakes below its land), which hangs into the cell's 3D. For an edge cell left
		// unattached (GridAttachHook) that 3D isn't there: walking out of Winterhold's Frozen Hearth
		// after loading a game inside crashed in it (ID 19736 + 0x22D). Made at its attach instead.
		struct GridWaterHook
		{
			static void Thunk(RE::BGSAutoWater* a_water, RE::TESObjectCELL* a_cell, bool a_skipFlowMap)
			{
				if (auto* entry = Deferred(a_cell)) {
					entry->water = true;
					return;
				}
				func(a_water, a_cell, a_skipFlowMap);
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};
	}

	namespace
	{
		bool InGrid(const RE::TESObjectCELL* a_cell)
		{
			const auto* grid = RE::TES::GetSingleton()->gridCells;
			if (!grid) {
				return false;
			}
			const auto* raw = reinterpret_cast<const std::uint8_t*>(grid);
			const auto  size = *reinterpret_cast<const std::uint32_t*>(raw + 0x10);
			const auto* cells = *reinterpret_cast<RE::TESObjectCELL* const* const*>(raw + 0x18);
			return std::find(cells, cells + size * size, a_cell) != cells + size * size;
		}
	}

	void RemoteCell::AttachDeferredGrid(bool a_all)
	{
		if (deferredGrid.empty()) {
			return;
		}
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto* here = player->GetParentCell();
		if (!here || here->IsInteriorCell()) {
			return;
		}
		const Perf::Scope scope("attach deferred grid");
		std::ranges::stable_sort(deferredGrid, {}, &DeferredGridCell::ring);
		REL::Relocation<void (*)(RE::TESObjectCELL*, RE::NiNode*)>             attachCell{ REL::RelocationID(18518, 18976) };
		REL::Relocation<std::uint8_t (*)(RE::TESObjectCELL*, bool)>             finishAttach{ REL::RelocationID(18594, 19063) };
		REL::Relocation<void (*)(RE::TES*, RE::TESObjectCELL*)>                 buffer{ REL::RelocationID(13280, 13434) };
		REL::Relocation<RE::NiNode* (*)(RE::TESObjectCELL*)>                    cell3D{ REL::RelocationID(18520, 18978) };
		int attached = 0;
		while (!deferredGrid.empty() && (a_all || attached == 0)) {
			const auto next = deferredGrid.front();
			deferredGrid.erase(deferredGrid.begin());
			// Only while the grid still holds it (the player may have walked across a cell border
			// meanwhile) and nothing else has attached it.
			if (!InGrid(next.cell)) {
				DropDeferred(next);
				// Back where the engine unloads it from, in case it was kept (KeepHeld).
				buffer(RE::TES::GetSingleton(), next.cell);
				continue;
			}
			SEAMLESS_ASSERT(next.cell->GetRuntimeData().loadedData);
			const auto state = next.cell->cellState.get();
			if (state == CellState::kAttached || state == CellState::kAttaching) {
				// Attached by someone else since, past the engine's check of its auto water.
				if (next.water) {
					GridWaterHook::func(RE::BGSAutoWater::GetSingleton(), next.cell, false);
				}
				continue;
			}
			// As the grid's attach (ID 13427 + 0x13A, its auto water at +0x1C0) and then its pass over
			// the attached cells (ID 13430 + 0x2BB): finished, buffered, its 3D updated.
			attachCell(next.cell, next.root);
			if (next.water) {
				GridWaterHook::func(RE::BGSAutoWater::GetSingleton(), next.cell, false);
			}
			finishAttach(next.cell, true);
			buffer(RE::TES::GetSingleton(), next.cell);
			auto* node = cell3D(next.cell);
			if (*reinterpret_cast<const std::uint16_t*>(reinterpret_cast<const std::uint8_t*>(node) + 0x124) == 0) {
				RE::NiUpdateData update;
				node->Update(update);
			}
			++attached;
		}
		if (attached) {
			logger::info("portal: {} grid cell(s) attached after the walk out, {} left", attached, deferredGrid.size());
		}
	}

	void RemoteCell::ForgetDeferredGrid()
	{
		std::ranges::for_each(deferredGrid, DropDeferred);
		deferredGrid.clear();
	}

	namespace
	{
		// Detaching an interior (ours on release, or the engine's on a change of space) puts it at
		// the front of the engine's buffer of recent interiors (ID 13435, TES::interiorBuffer) and
		// unloads the one that falls off the end (ID 13721). That can be a cell we still hold
		// attached: its 3D was detached from objRoot by the index it has under our root (0), which
		// took objRoot's first child, the temporary node manager, and the game crashed the next
		// frame in its update (ID 13292); a merged room vanished from the street. A held cell is
		// left loaded and only drops out of the buffer; its own release puts it back in.
		// ID 13721 has some 25 callers, and hooked at the buffer's eviction alone the same crash
		// came from another (walking about Dawnstar with the White Hall kept behind its door): the
		// hook sits at its entry.
		//
		// The engine puts an interior in the buffer as the player enters it, so the one the player is
		// in is never the one falling off the end; ours puts in a room let go of while the player
		// stays. With a small buffer (uInterior Cell Buffer) that unloaded the interior the player
		// stood in, its Havok world with it, and the player's animation graph, still pointing at that
		// world, crashed the game on its next event (BShkbAnimationGraph + 0x238, ID 63591 + 0xED).
		// The player's interior is left loaded too then; the engine buffers it again when they leave.
		int keptHeld = 0;  // since TellKept

		bool KeepHeld(RE::TESObjectCELL* a_cell)
		{
			if (detachingRemote && a_cell == RE::PlayerCharacter::GetSingleton()->GetParentCell()) {
				logger::info("portal: {} kept loaded, not unloaded by the engine (the player is in it)", Probe::DescribeCell(a_cell));
				return true;
			}
			// A grid cell waiting for its attach (GridAttachHook): the engine buffers those behind the
			// attached ones, and on a second visit to a place the cells attached now pushed the last off
			// the end while the grid held it. Whatever read the grid next crashed (ID 13408, 18889, 25946).
			// Its attach buffers it again.
			if (Deferred(a_cell)) {
				logger::info("portal: {} kept loaded, not unloaded by the engine (waits for its attach)", Probe::DescribeCell(a_cell));
				return true;
			}
			if (!RemoteCell::Holds(a_cell)) {
				return false;
			}
			++keptHeld;
			return true;
		}

		void InstallUnloadHook()
		{
			// Its first 9 bytes, test rdx, rdx / je to its ret, are redone by the stub.
			REL::Relocation<std::uintptr_t> unload{ REL::RelocationID(13623, 13721) };
			const auto*                     code = reinterpret_cast<const std::uint8_t*>(unload.address());
			std::int32_t                    toEnd = 0;
			std::memcpy(&toEnd, code + 5, sizeof(toEnd));
			Hooks::Require(code[0] == 0x48 && code[1] == 0x85 && code[2] == 0xD2 && code[3] == 0x0F && code[4] == 0x84 && code[9 + toEnd] == 0xC3, unload.address(), "portal: unload of a buffered cell (ID 13721)");
			std::array<std::uint8_t, 59> stub{
				0x51, 0x52, 0x41, 0x50, 0x41, 0x51,  // push rcx, rdx, r8, r9
				0x48, 0x83, 0xEC, 0x28,              // sub rsp, 28h
				0x48, 0x89, 0xD1,                    // mov rcx, rdx (the cell)
				0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,  // mov rax, KeepHeld
				0xFF, 0xD0,                          // call rax
				0x48, 0x83, 0xC4, 0x28,              // add rsp, 28h
				0x41, 0x59, 0x41, 0x58, 0x5A, 0x59,  // pop r9, r8, rdx, rcx
				0x84, 0xC0,                          // test al, al
				0x75, 0x13,                          // jnz ret
				0x48, 0x85, 0xD2,                    // test rdx, rdx (the original's)
				0x74, 0x0E,                          // jz ret
				0xFF, 0x25, 0, 0, 0, 0,              // jmp [rip]
				0, 0, 0, 0, 0, 0, 0, 0,              //   ID 13721 + 9
				0xC3                                 // ret
			};
			const auto keep = reinterpret_cast<std::uintptr_t>(&KeepHeld);
			const auto resume = unload.address() + 9;
			std::memcpy(stub.data() + 15, &keep, sizeof(keep));
			std::memcpy(stub.data() + 50, &resume, sizeof(resume));
			auto& trampoline = SKSE::GetTrampoline();
			auto* copy = trampoline.allocate(stub.size());
			std::memcpy(copy, stub.data(), stub.size());
			trampoline.write_branch<5>(unload.address(), reinterpret_cast<std::uintptr_t>(copy));
		}
	}

	bool RemoteCell::Holds(const RE::TESObjectCELL* a_cell)
	{
		// Handed over, until the engine's grid has them: with more cells between the two than its buffer
		// has slots (25 round each side of a city gate, 36), setting the grid up pushed cells still to
		// come off the buffer's end. Freed there, the one the player had been sent to was read by the
		// distant land's update in the same teleport (ID 31802 + 0x12F, a crash walking into Riften).
		return a_cell && (std::ranges::find(held, a_cell) != held.end() || std::ranges::find(keptGrid, a_cell) != keptGrid.end() || a_cell == handedRoom ||
						  std::ranges::find(leaving, a_cell) != leaving.end() ||
						  std::ranges::find(handedOver, a_cell) != handedOver.end());
	}

	bool RemoteCell::LetGoLargeRefs()
	{
		// Not while the gate walked through shows where they are: the mountains fell back to their distant
		// shapes in full view.
		auto&      left = GateSideLargeRefHook::largeRefsLeft;
		const auto ofTheirs = [&](RE::TESObjectCELL* a_cell) { return a_cell->GetRuntimeData().worldSpace == left.back().world; };
		if (left.empty() || std::ranges::any_of(held, ofTheirs) || std::ranges::any_of(keptGrid, ofTheirs) || std::ranges::any_of(leaving, ofTheirs)) {
			return false;
		}
		const Perf::Scope scope("large references");
		constexpr std::chrono::microseconds kEachFrame{ 700 };
		for (const auto until = std::chrono::steady_clock::now() + kEachFrame; !left.empty() && std::chrono::steady_clock::now() < until;) {
			left.back().LetGo();
			left.pop_back();
		}
		return true;
	}

	void RemoteCell::TellKept()
	{
		if (keptHeld) {
			logger::info("portal: {} cell(s) held behind a door kept loaded, not unloaded by the engine", std::exchange(keptHeld, 0));
		}
	}

	void RemoteCell::SettleLargeRefs(const RE::TESWorldSpace* a_to)
	{
		for (const auto& cell : std::exchange(GateSideLargeRefHook::largeRefsLeft, {})) {
			if (cell.world != a_to) {
				cell.LetGo();
			}
		}
	}

	void RemoteCell::InstallGridHook()
	{
		InstallUnloadHook();
		REL::Relocation<std::uintptr_t> graphSite{ REL::RelocationID(18518, 18976), REL::Relocate(0x135, 0x140) };
		Hooks::RequireCall(graphSite.address(), REL::RelocationID(99741, 106385), "portal: room graph on attach");
		Hooks::RedirectCall(AttachGraphHook::func, graphSite.address(), AttachGraphHook::Thunk);
		Hooks::AtEntry(LargeRefCellHook::original, REL::RelocationID(17811, 18223), LargeRefCellHook::kEntry, LargeRefCellHook::Thunk, "portal: large references on a cell's attach");
		REL::Relocation<std::uintptr_t> largeRefWorld{ REL::RelocationID(17811, 18223), REL::Relocate(0x32A, 0x339) };
		Hooks::RequireCall(largeRefWorld.address(), REL::RelocationID(13169, 13314), "portal: worldspace of a cell's large references");
		SKSE::GetTrampoline().write_call<5>(largeRefWorld.address(), LargeRefCellHook::WorldSpace);
		InstallLargeRefTaskFix();
		Hooks::AtEntry(DoorsIntoCellHook::original, REL::RelocationID(18475, 18906), DoorsIntoCellHook::kEntry, DoorsIntoCellHook::Thunk, "portal: doors leading into a cell counted");
		REL::Relocation<std::uintptr_t> site{ REL::RelocationID(13172, 13317), REL::Relocate(0x104, 0xF4) };
		Hooks::RequireCall(site.address(), REL::RelocationID(15716, 15951), "portal: grid ready check");
		Hooks::RedirectCall(GridReadyHook::func, site.address(), GridReadyHook::Thunk);
		REL::Relocation<std::uintptr_t> arrivalGrid{ REL::RelocationID(13172, 13317), REL::Relocate(0x30D, 0x3BA) };
		Hooks::RequireCall(arrivalGrid.address(), REL::RelocationID(13148, 13288), "portal: the grid of an arrival outdoors");
		Hooks::RedirectCall(ArrivalGridHook::func, arrivalGrid.address(), ArrivalGridHook::Thunk);
		REL::Relocation<std::uintptr_t> gridAttach{ REL::RelocationID(13276, 13427), REL::Relocate(0x153, 0x13A) };
		Hooks::RequireCall(gridAttach.address(), REL::RelocationID(15727, 15962), "portal: attach of a grid set up anew");
		Hooks::RedirectCall(GridAttachHook::func, gridAttach.address(), GridAttachHook::Thunk);
		REL::Relocation<std::uintptr_t> gridWater{ REL::RelocationID(13276, 13427), REL::Relocate(0x1D6, 0x1C0) };
		Hooks::RequireCall(gridWater.address(), REL::RelocationID(31230, 32030), "portal: auto water of a grid set up anew");
		Hooks::RedirectCall(GridWaterHook::func, gridWater.address(), GridWaterHook::Thunk);
		// Only with the hand-over back: the grid kept attached must be accepted again on the way out.
		REL::Relocation<std::uintptr_t> interiorDetach{ REL::RelocationID(13172, 13317), REL::Relocate(0x8E, 0x82) };
		Hooks::RequireCall(interiorDetach.address(), REL::RelocationID(18655, 19130), "portal: interior detach on walking out");
		Hooks::RedirectCall(InteriorDetachHook::func, interiorDetach.address(), InteriorDetachHook::Thunk);
		REL::Relocation<std::uintptr_t> interiorDemote{ REL::RelocationID(13172, 13317), REL::Relocate(0x218, 0x1F3) };
		Hooks::RequireCall(interiorDemote.address(), REL::RelocationID(18577, 19046), "portal: interior's actors on walking out");
		Hooks::RedirectCall(InteriorDemoteHook::func, interiorDemote.address(), InteriorDemoteHook::Thunk);
		REL::Relocation<std::uintptr_t> roomAttach{ REL::RelocationID(13171, 13316), REL::Relocate(0x4E4, 0x66B) };
		REL::Relocation<std::uintptr_t> roomFinish{ REL::RelocationID(13171, 13316), REL::Relocate(0x523, 0x6AA) };
		Hooks::RequireCall(roomAttach.address(), REL::RelocationID(18518, 18976), "portal: room attach on walking in");
		Hooks::RequireCall(roomFinish.address(), REL::RelocationID(18594, 19063), "portal: room attach finish on walking in");
		Hooks::RedirectCall(RoomAttachHook::func, roomAttach.address(), RoomAttachHook::Thunk);
		Hooks::RedirectCall(RoomFinishHook::func, roomFinish.address(), RoomFinishHook::Thunk);
		REL::Relocation<std::uintptr_t> attachEvent{ REL::RelocationID(18701, 19187), REL::Relocate(0x3B7, 0x33A) };
		REL::Relocation<std::uintptr_t> detachEvent{ REL::RelocationID(18702, 19188), REL::Relocate(0x84, 0x86) };
		Hooks::RequireCall(attachEvent.address(), REL::RelocationID(18947, 19362), "portal: cell attach event of a reference");
		Hooks::RequireCall(detachEvent.address(), REL::RelocationID(18947, 19362), "portal: cell detach event of a reference");
		Hooks::RedirectCall(QuietAttachEventHook::sends[0], attachEvent.address(), QuietAttachEventHook::Thunk<0>);
		Hooks::RedirectCall(QuietAttachEventHook::sends[1], detachEvent.address(), QuietAttachEventHook::Thunk<1>);
		REL::Relocation<std::uintptr_t> clearedSite{ REL::RelocationID(13172, 13317), REL::Relocate(0x29F, 0x34C) };
		Hooks::RequireCall(clearedSite.address(), REL::RelocationID(99704, 106338), "portal: world lights cleared on walking out");
		Hooks::RedirectCall(WorldLightsClearedHook::func, clearedSite.address(), WorldLightsClearedHook::Thunk);
		REL::Relocation<std::uintptr_t> gateDetach{ REL::RelocationID(15720, 15955), 0x3F };
		REL::Relocation<std::uintptr_t> gateLargeRefs{ REL::RelocationID(17818, 18233), REL::Relocate(0x151, 0x201) };
		Hooks::RequireCall(gateDetach.address(), REL::RelocationID(18655, 19130), "portal: grid detach on a change of worldspace");
		Hooks::RequireCall(gateLargeRefs.address(), REL::RelocationID(17822, 18237), "portal: large references let go on a change of worldspace");
		Hooks::RedirectCall(GateSideDetachHook::func, gateDetach.address(), GateSideDetachHook::Thunk);
		Hooks::RedirectCall(GateSideLargeRefHook::func, gateLargeRefs.address(), GateSideLargeRefHook::Thunk);
		REL::Relocation<std::uintptr_t> gateSkyCell{ REL::RelocationID(18610, 19079), 0x10F };
		Hooks::RequireCall(gateSkyCell.address(), REL::RelocationID(20094, 20542), "portal: sky cell's references on a change of worldspace");
		Hooks::RedirectCall(GateSideSkyCellHook::func, gateSkyCell.address(), GateSideSkyCellHook::Thunk);
		for (const auto offset : REL::Relocate(std::array{ 0x38E, 0x40C }, std::array{ 0x50E, 0x58E })) {
			REL::Relocation<std::uintptr_t> detachSite{ REL::RelocationID(13171, 13316), offset };
			Hooks::RequireCall(detachSite.address(), REL::RelocationID(18655, 19130), "portal: grid detach on walking in");
			Hooks::RedirectCall(GridDetachHook::func, detachSite.address(), GridDetachHook::Thunk);
		}
	}
}
