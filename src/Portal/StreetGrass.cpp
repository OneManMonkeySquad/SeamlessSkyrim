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
}

namespace Portal::StreetGrass
{
	void Install()
	{
		REL::Relocation<std::uintptr_t> site{ REL::RelocationID(13171, 13316), REL::Relocate(0x269, 0x347) };
		Hooks::RequireCall(site.address(), REL::RelocationID(13191, 15375), "portal: grass taken off on walking in");
		GrassOffHook::func = REL::Module::IsAE() ? SKSE::GetTrampoline().write_call<5>(site.address(), GrassOffHook::Cell) :
		                                           SKSE::GetTrampoline().write_call<5>(site.address(), GrassOffHook::Grid);
		REL::Relocation<std::uintptr_t> off{ REL::RelocationID(39657, 40744), REL::Relocate(0x1B7, 0x1B4) };
		REL::Relocation<std::uintptr_t> grow{ REL::RelocationID(13190, 13335), 0xD0 };
		Hooks::RequireCall(off.address(), REL::RelocationID(13191, 13336), "portal: grass taken off on arriving outdoors");
		Hooks::RequireCall(grow.address(), REL::RelocationID(13137, 13277), "portal: grass grown on arriving outdoors");
		RegrowHook::off = SKSE::GetTrampoline().write_call<5>(off.address(), RegrowHook::Off);
		RegrowHook::grow = SKSE::GetTrampoline().write_call<5>(grow.address(), RegrowHook::Grow);
		// TES::Update, for a cell come into the grid's range: the street's too, when the grid was still
		// where the player was last outdoors.
		REL::Relocation<std::uintptr_t> inRange{ REL::RelocationID(13148, 13288), Hooks::Offset(0x90F, 0xB66, 0xB66, 0x9FA) };
		Hooks::RequireCall(inRange.address(), REL::RelocationID(13137, 13277), "portal: grass grown as a cell comes into range");
		SKSE::GetTrampoline().write_call<5>(inRange.address(), RegrowHook::Grow);
	}

	void Update()
	{
		auto*      manager = RE::BGSGrassManager::GetSingleton();
		auto*      node = manager->grassNode.get();
		// The engine fades a cell's grass in over some frames, each frame, for the player's cells only.
		// Left out for the street's, that began on the first frame outside: the grass seen from inside
		// was gone and faded in again.
		for (auto* cell : shown ? shown->cells : std::vector<RE::TESObjectCELL*>{}) {
			static REL::Relocation<void (*)(RE::TESObjectCELL*)> fadeIn{ REL::RelocationID(18694, 19180) };
			fadeIn(cell);
		}
		const auto shapes = LockShapes();
		// A new kind of grass is hung in by the engine's job without working out where that puts it: the
		// node never moves. In the interior it was drawn where the street is outdoors.
		for (auto& child : node->GetChildren()) {
			if (const auto world = child ? node->world * child->local : RE::NiTransform{}; shown && child && child->world != world) {
				child->world = child->previousWorld = world;
			}
		}
		// Indoors without a street the grass of cells still held stands where they are outdoors, which
		// can be in the middle of the interior.
		node->SetAppCulled(!shown && PlayerIndoors());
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
		for (auto* cell : a_cells) {
			// The engine notes a cell's references as loaded only for the cells the player is in. No
			// Grass In Objects waits for it, to keep grass out of what isn't there yet; a street is
			// merged only once it is all there.
			if (auto& loaded = cell->GetRuntimeData().loadedData->refsFullyLoaded; !loaded) {
				loaded = true;
				shown->told.push_back(cell);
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

	void Hide()
	{
		if (!shown) {
			return;
		}
		// As it was: walked out, the engine tells everyone of the cells it finds loaded now.
		for (auto* cell : shown->told) {
			cell->GetRuntimeData().loadedData->refsFullyLoaded = false;
		}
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
		for (auto* cell : shown ? shown->cells : std::vector<RE::TESObjectCELL*>{}) {
			const auto* extra = cell->extraList.GetByType<RE::ExtraCellGrassData>();
			list.push_back(std::format("{:08X} kinds {} growing {}", cell->GetFormID(), extra ? static_cast<int>(extra->grassHandles.size()) : -1, extra && extra->addGrassTask));
		}
		return list;
	}
}
