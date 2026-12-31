#include "Portal/StreetGrass.h"

#include "Hooks.h"
#include "Portal/RemoteCell.h"
#include "Portal/Travel.h"

namespace
{
	struct Shown
	{
		RE::NiPointer<RE::NiNode>       parent;  // the engine's, of the node all grass hangs in
		std::uint32_t                   slot;    // there
		RE::NiTransform                 local;
		std::vector<RE::TESObjectCELL*> cells;
		std::vector<RE::TESObjectCELL*> told;  // that all their references are loaded (Show)
	};
	std::optional<Shown> shown;

	struct Gate
	{
		std::vector<RE::TESObjectCELL*>    cells;
		std::vector<RE::TESObjectCELL*>    told;  // as above
		RE::NiTransform                    toSource;
		std::vector<const RE::NiAVObject*> shapes;  // written before a view, read by its jobs and draws
	};
	std::optional<Gate> gate;

	bool HasGrass(RE::TESObjectCELL* a_cell)
	{
		// The list stays, empty, on a cell whose grass was taken off.
		const auto* extra = a_cell->extraList.GetByType<RE::ExtraCellGrassData>();
		return extra && !extra->grassHandles.empty();
	}

	void Place(RE::NiNode* a_node, const RE::NiTransform& a_local)
	{
		a_node->local = a_local;
		Portal::UpdateMoved(a_node);
		Portal::SettleMotion(a_node);
	}

	// Whether the engine's job for a cell grows anything: off while the player is indoors.
	void Enable(bool a_on)
	{
		static REL::Relocation<void (*)(RE::BGSGrassManager*, bool)> enable{ REL::RelocationID(15210, 15378) };
		enable(RE::BGSGrassManager::GetSingleton(), a_on);
	}

	// Against the engine's jobs, which hang new kinds of grass into the node.
	[[nodiscard]] auto LockShapes()
	{
		struct Unlock
		{
			void operator()(RE::BSNonReentrantSpinLock* a_lock) const { a_lock->Unlock(); }
		};
		auto* lock = &RE::BGSGrassManager::GetSingleton()->grassShapeLock;
		lock->Lock();
		return std::unique_ptr<RE::BSNonReentrantSpinLock, Unlock>(lock);
	}

	bool PlayerIndoors()
	{
		const auto* cell = RE::PlayerCharacter::GetSingleton()->GetParentCell();
		return cell && cell->IsInteriorCell();
	}

	// a_told: those whose references weren't known to be loaded.
	void Grow(const std::vector<RE::TESObjectCELL*>& a_cells, std::vector<RE::TESObjectCELL*>& a_told)
	{
		for (auto* cell : a_cells) {
			// The engine notes a cell's references as loaded only for the cells the player is in. No
			// Grass In Objects waits for it, to keep grass out of what isn't there yet; a space is
			// merged only once it is all there.
			if (auto& loaded = cell->GetRuntimeData().loadedData->refsFullyLoaded; !loaded) {
				loaded = true;
				a_told.push_back(cell);
			}
		}
		for (auto* cell : a_cells) {
			if (!HasGrass(cell)) {
				// Queues the engine's own job (AddCellGrassTask), as a cell coming into range outdoors.
				static REL::Relocation<void (*)(RE::TESObjectCELL*)> grow{ REL::RelocationID(13137, 13277) };
				grow(cell);
			}
		}
	}

	// As it was: walked out, the engine tells everyone of the cells it finds loaded now.
	void Untell(const std::vector<RE::TESObjectCELL*>& a_told)
	{
		for (auto* cell : a_told) {
			cell->GetRuntimeData().loadedData->refsFullyLoaded = false;
		}
	}

	template <class F>
	void ForEachShape(RE::NiNode* a_node, const F& a_do)
	{
		for (auto& child : a_node->GetChildren()) {
			// No Grass In Objects hangs them in nodes of its own below the engine's.
			if (auto* below = child ? child->AsNode() : nullptr) {
				ForEachShape(below, a_do);
			} else if (child) {
				a_do(*child);
			}
		}
	}
}

namespace
{
	// TES::SetCurrentCell: going indoors, the grass comes off every cell of the grid. Cells kept attached
	// for the view back keep theirs: grown again it takes seconds, and the street seen from
	// inside stood bare that long. On AE cell by cell, on SE in one call for the grid.
	struct GrassOffHook
	{
		static void Cell(RE::BGSGrassManager* a_manager, RE::TESObjectCELL* a_cell)
		{
			if (!(Portal::RemoteCell::keepGridOnEntry && a_cell->IsAttached())) {
				reinterpret_cast<decltype(&Cell)>(func)(a_manager, a_cell);
			}
		}
		static void Grid(RE::TES* a_tes)
		{
			if (!Portal::RemoteCell::keepGridOnEntry) {
				reinterpret_cast<decltype(&Grid)>(func)(a_tes);
			}
		}
		static inline std::uintptr_t func;
	};

	// The player put outdoors (ID 40744): the grass comes off every cell round them (ID 13336) and
	// grows anew (ID 13335), so that none grows it twice. Walked out into the street seen from inside,
	// its grass was gone for a second. It is left on, and grown only where there is none.
	// Not on a trip of the engine's own: a cell changed by a plugin stays in memory while a save is
	// loaded, its list of grass with it (24 cells, 415 kinds, near Whiterun's gate), and the job that
	// fades grass in read one that was no longer whole 0.1 s after the load (ID 19180, a crash).
	struct RegrowHook
	{
		static void Off(RE::TES* a_tes)
		{
			// No Grass In Objects, extending the grass's range, puts its own grid in place of both.
			if (!Portal::Travel::Crossing() || *reinterpret_cast<const std::uint8_t*>(off.address()) == 0xE9) {
				off(a_tes);
			}
		}
		static void Grow(RE::TESObjectCELL* a_cell)
		{
			if (!HasGrass(a_cell)) {
				grow(a_cell);
			}
		}
		static inline REL::Relocation<decltype(Off)>  off;
		static inline REL::Relocation<decltype(Grow)> grow;
	};

	// The engine keeps one shape for each kind of grass and block of 12x12 cells, and a city has the
	// coordinates of the land around it: near a gate the grass of both sides was in the same shapes,
	// which can be moved and cut at the gate only whole. A city's grass goes into shapes of its own,
	// under IDs no form has (those from FF000000 on are for what is made while playing).
	struct CityGrassHook
	{
		// mov rax, rsp; mov [rax+18h], r8; and mov [rsp+20h], r9d; in every version.
		static constexpr std::array<std::uint8_t, 7> kCellEntry{ 0x48, 0x8B, 0xC4, 0x4C, 0x89, 0x40, 0x18 };
		static constexpr std::array<std::uint8_t, 5> kShapeEntry{ 0x44, 0x89, 0x4C, 0x24, 0x20 };
		static constexpr std::array<std::uint8_t, 5> kFileEntry{ 0x48, 0x89, 0x54, 0x24, 0x10 };  // mov [rsp+10h], rdx

		static RE::FormID CityKind(RE::FormID a_kind)
		{
			static std::mutex              lock;
			static std::vector<RE::FormID> kinds;
			std::scoped_lock               locked(lock);
			const auto                     found = std::ranges::find(kinds, a_kind);
			const auto                     index = static_cast<RE::FormID>(found - kinds.begin());
			if (found == kinds.end()) {
				kinds.push_back(a_kind);
			}
			return 0xFF000000 + index;
		}

		// Taken back at the end: a shape asked for later on the same thread would go by a cell that may
		// be gone.
		struct Adding
		{
			explicit Adding(RE::TESObjectCELL* a_cell) :
				before(std::exchange(adding, a_cell)) {}
			~Adding() { adding = before; }
			Adding(const Adding&) = delete;
			Adding& operator=(const Adding&) = delete;

			RE::TESObjectCELL* before;
		};

		// The job as it is queued: No Grass In Objects leaves Cell's function out of it for a cell that
		// has its grass from a file, and only adds what grows on its cliffs.
		static void Run(RE::AddCellGrassTask* a_task)
		{
			const Adding now(a_task->GetRuntimeData().cell);
			run(a_task);
		}

		static void Cell(RE::BGSGrassManager* a_manager, RE::TESObjectCELL* a_cell, volatile bool* a_cancel)
		{
			const Adding now(a_cell);
			cell(a_manager, a_cell, a_cancel);
		}

		// Called by Cell's function, and by No Grass In Objects directly, for cells beyond the grid.
		static bool FromFile(RE::BGSGrassManager* a_manager, RE::TESObjectCELL* a_cell)
		{
			const Adding now(a_cell);
			return fromFile(a_manager, a_cell);
		}

		static bool InCity()
		{
			if (adding) {
				return adding->GetRuntimeData().worldSpace->parentWorld != nullptr;
			}
			// No Grass In Objects adding its cliffs' grass on a thread of its own, without the job. It does
			// so for the cells round the player only, so theirs is the world. There may be none indoors,
			// where that grass is about to be taken off.
			const auto* world = RE::TES::GetSingleton()->GetRuntimeData2().worldSpace;
			return world && world->parentWorld;
		}

		static RE::BSMultiStreamInstanceTriShape* Shape(RE::BGSGrassManager* a_manager, RE::GrassParam* a_kind, std::uint32_t a_blockX, std::uint32_t a_blockY, void* a_id, void* a_model)
		{
			// Asked here, not where the job begins: it may have been called off and its cell be gone. By now
			// the engine has seen that it wasn't and holds the cell's lock, for which a detach waits.
			// The files of grass made ahead are written with the engine's IDs.
			city = InCity() && !a_manager->generateGrassDataFiles;
			if (!city) {
				return shape(a_manager, a_kind, a_blockX, a_blockY, a_id, a_model);
			}
			const auto kind = std::exchange(a_kind->grassFormID, CityKind(a_kind->grassFormID));
			auto*      found = shape(a_manager, a_kind, a_blockX, a_blockY, a_id, a_model);
			a_kind->grassFormID = kind;
			return found;
		}

		static inline decltype(&Run)      run = nullptr;
		static inline decltype(&Cell)     cell = nullptr;
		static inline decltype(&FromFile) fromFile = nullptr;
		static inline decltype(&Shape)    shape = nullptr;
		static inline thread_local RE::TESObjectCELL* adding = nullptr;  // the cell whose grass this thread adds, where known
		static inline thread_local bool               city = false;
	};
}

namespace Portal::StreetGrass
{
	void Install()
	{
		REL::Relocation<std::uintptr_t> site{ REL::RelocationID(13171, 13316), REL::Relocate(0x269, 0x347) };
		Hooks::RequireCall(site.address(), REL::RelocationID(13191, 15375), "portal: grass taken off on walking in");
		if (REL::Module::IsAE()) {
			Hooks::RedirectCall(GrassOffHook::func, site.address(), GrassOffHook::Cell);
		} else {
			Hooks::RedirectCall(GrassOffHook::func, site.address(), GrassOffHook::Grid);
		}
		REL::Relocation<std::uintptr_t> off{ REL::RelocationID(39657, 40744), REL::Relocate(0x1B7, 0x1B4) };
		REL::Relocation<std::uintptr_t> grow{ REL::RelocationID(13190, 13335), 0xD0 };
		Hooks::RequireCall(off.address(), REL::RelocationID(13191, 13336), "portal: grass taken off on arriving outdoors");
		Hooks::RequireCall(grow.address(), REL::RelocationID(13137, 13277), "portal: grass grown on arriving outdoors");
		Hooks::RedirectCall(RegrowHook::off, off.address(), RegrowHook::Off);
		Hooks::RedirectCall(RegrowHook::grow, grow.address(), RegrowHook::Grow);
		// TES::Update, for a cell come into the grid's range: the street's too, when the grid was still
		// where the player was last outdoors.
		REL::Relocation<std::uintptr_t> inRange{ REL::RelocationID(13148, 13288), Hooks::Offset(0x90F, 0xB66, 0xB66, 0x9FA) };
		Hooks::RequireCall(inRange.address(), REL::RelocationID(13137, 13277), "portal: grass grown as a cell comes into range");
		SKSE::GetTrampoline().write_call<5>(inRange.address(), RegrowHook::Grow);
		REL::Relocation<std::uintptr_t> job{ RE::AddCellGrassTask::VTABLE[0] };
		Hooks::RequireVfunc(job.address(), 1, REL::RelocationID(13138, 13278), "portal: the job that adds a cell's grass");
		Hooks::RedirectVfunc(CityGrassHook::run, job.address(), 1, CityGrassHook::Run);
		Hooks::AtEntry(CityGrassHook::cell, REL::RelocationID(15204, 15372), CityGrassHook::kCellEntry, CityGrassHook::Cell, "portal: a cell's grass added");
		Hooks::AtEntry(CityGrassHook::fromFile, REL::RelocationID(15206, 15374), CityGrassHook::kFileEntry, CityGrassHook::FromFile, "portal: a cell's grass read from its file");
		Hooks::AtEntry(CityGrassHook::shape, REL::RelocationID(15214, 15383), CityGrassHook::kShapeEntry, CityGrassHook::Shape, "portal: the shape for a kind of grass");
	}

	void BeforeView()
	{
		auto* node = RE::BGSGrassManager::GetSingleton()->grassNode.get();
		if (gate) {
			gate->shapes.clear();
		}
		for (auto* cell : gate ? gate->cells : shown ? shown->cells : std::vector<RE::TESObjectCELL*>{}) {
			const auto* extra = cell->extraList.GetByType<RE::ExtraCellGrassData>();
			// Still being filled by the engine's job, which doesn't lock it.
			if (!extra || extra->addGrassTask) {
				continue;
			}
			// The engine fades a cell's grass in over some frames, each frame, for the player's cells only.
			// Left out for the street's, that began on the first frame outside: the grass seen from inside
			// was gone and faded in again.
			static REL::Relocation<void (*)(RE::TESObjectCELL*)> fadeIn{ REL::RelocationID(18694, 19180) };
			fadeIn(cell);
			for (const auto* kind : gate ? std::span(extra->grassHandles.begin(), extra->grassHandles.end()) : std::span<RE::CellGrassData* const>{}) {
				if (!std::ranges::contains(gate->shapes, kind->triShape.get())) {
					gate->shapes.push_back(kind->triShape.get());
				}
			}
		}
		const auto shapes = LockShapes();
		// A new kind of grass is hung in by the engine's job without working out where that puts it: the
		// node never moves. In the interior it was drawn where the street is outdoors. Of a gate's other
		// side only this is moved, not where the shape stands in the node: the engine makes the boxes of
		// the groups it adds later from that.
		ForEachShape(node, [](RE::NiAVObject& a_shape) {
			const auto* aside = MovedBy(a_shape.AsGeometry());
			if (const auto world = (aside ? *aside : a_shape.parent->world) * a_shape.local; a_shape.world != world) {
				a_shape.world = a_shape.previousWorld = world;
			}
		});
		// Indoors without a street the grass of cells still held stands where they are outdoors, which
		// can be in the middle of the interior.
		node->SetAppCulled(!shown && PlayerIndoors());
	}

	bool IsGrass(const RE::BSGeometry* a_shape)
	{
		const auto* node = RE::BGSGrassManager::GetSingleton()->grassNode.get();
		const auto* above = a_shape->parent;
		return above && (above == node || above->parent == node);
	}

	const RE::NiTransform* MovedBy(const RE::BSGeometry* a_shape)
	{
		return gate && std::ranges::contains(gate->shapes, a_shape) ? &gate->toSource : nullptr;
	}

	bool IsMerged(const RE::BSGeometry* a_shape)
	{
		return gate ? MovedBy(a_shape) != nullptr : shown && IsGrass(a_shape);
	}

	bool IsMergedGrass(const RE::BSGeometry* a_shape)
	{
		return gate ? MovedBy(a_shape) != nullptr : shown.has_value();
	}

	bool MadeForCity()
	{
		return CityGrassHook::city;
	}

	bool GateShown()
	{
		return gate.has_value();
	}

	void ShowGate(const std::vector<RE::TESObjectCELL*>& a_cells, const RE::NiTransform& a_toSource)
	{
		if (!gate) {
			gate.emplace();
		}
		std::vector<RE::TESObjectCELL*> added;
		std::ranges::copy_if(a_cells, std::back_inserter(added), [](RE::TESObjectCELL* a_cell) { return !std::ranges::contains(gate->cells, a_cell); });
		Grow(added, gate->told);
		gate->cells = a_cells;
		gate->toSource = a_toSource;
	}

	void Show(const std::vector<RE::TESObjectCELL*>& a_cells, const RE::NiTransform& a_toSource, RE::NiNode* a_branch)
	{
		auto* node = RE::BGSGrassManager::GetSingleton()->grassNode.get();
		shown = Shown{ RE::NiPointer<RE::NiNode>(node->parent), node->parentIndex, node->local, a_cells, {} };
		node->SetAppCulled(false);
		Enable(true);
		// The node is moved rather than the grass: its shapes are made on the engine's job threads, at
		// the land's own place, whenever they are ready.
		{
			const auto shapes = LockShapes();
			// Another holds its place meanwhile: the engine goes by the place of what hangs there.
			RE::NiPointer<RE::NiNode> keep(node);
			shown->parent->SetAt(shown->slot, RE::NiNode::Create(0));
			a_branch->AttachChild(node, true);
			Place(node, a_branch->world.Invert() * a_toSource * node->local);
		}
		Grow(a_cells, shown->told);
	}

	void Hide()
	{
		if (gate) {
			Untell(gate->told);
			gate.reset();
		}
		if (!shown) {
			return;
		}
		Untell(shown->told);
		if (PlayerIndoors()) {
			Enable(false);
		}
		const auto                shapes = LockShapes();
		RE::NiPointer<RE::NiNode> node(RE::BGSGrassManager::GetSingleton()->grassNode);
		node->parent->DetachChild(node.get());
		shown->parent->SetAt(shown->slot, node.get());
		Place(node.get(), shown->local);
		shown.reset();
	}

	nlohmann::json Describe()
	{
		nlohmann::json list = nlohmann::json::array();
		for (auto* cell : gate ? gate->cells : shown ? shown->cells : std::vector<RE::TESObjectCELL*>{}) {
			const auto* extra = cell->extraList.GetByType<RE::ExtraCellGrassData>();
			list.push_back(std::format("{:08X} kinds {} growing {}", cell->GetFormID(), extra ? static_cast<int>(extra->grassHandles.size()) : -1, extra && extra->addGrassTask));
		}
		return list;
	}
}
