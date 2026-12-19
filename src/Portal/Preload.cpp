#include "Portal/Preload.h"

#include "Portal/LightScene.h"
#include "Portal/RemoteCell.h"
#include "Probe.h"

namespace Portal::Preload
{
	namespace
	{
		using CellState = RE::TESObjectCELL::CellState;

		// The engine's cell loader: its tasks by the cell's form ID, each from the request until it
		// is finished on the main thread or cancelled (ENGINE.md, Preloading).
		struct CellLoader
		{
			mutable RE::BSReadWriteLock       lock;   // 00
			RE::BSTHashMap<RE::FormID, void*> tasks;  // 08
		};

		CellLoader* Loader()
		{
			static REL::Relocation<CellLoader**> loader{ REL::RelocationID(514741, 400899) };
			return *loader;
		}

		// The engine's buffer of recent interiors, newest first, empty slots at the end.
		std::uint32_t BufferSize()
		{
			static const auto* size = RE::GetINISetting("uInterior Cell Buffer:General");
			return size->data.u;
		}

		std::span<RE::TESObjectCELL*> Buffer()
		{
			return { RE::TES::GetSingleton()->interiorBuffer, BufferSize() };
		}

		bool Pending(const RE::TESObjectCELL* a_cell)
		{
			const auto*               loader = Loader();
			const RE::BSReadLockGuard guard(loader->lock);
			return loader->tasks.contains(a_cell->GetFormID());
		}

		int Queued(const RE::TESObjectCELL* a_cell)
		{
			const auto* loaded = a_cell->GetRuntimeData().loadedData;
			return loaded ? static_cast<int>(loaded->queuedRefCount) + static_cast<int>(loaded->criticalQueuedRefCount) : 0;
		}

		bool enabled = true;
		// The room asked for last, until its references' 3D is there too: one at a time, so that the
		// likeliest room has the loader's threads to itself.
		RE::FormID loading = 0;
		float      loadingSeconds = 0.0f;
		int        lastQueued = 0;
		float      stuckSeconds = 0.0f;
		// Between two rooms. Nothing is known to ask for the same room over and over, but if
		// something did (another mod emptying the buffer), it would read from disk without end.
		constexpr float kPauseSeconds = 0.5f;
		float           pause = 0.0f;
		int             dropped = 0;  // lights taken out of the engine's scenes so far (BeforeView)
	}

	void Install(bool a_enabled)
	{
		enabled = a_enabled;
		logger::info("portal: rooms behind nearby doors are {} (the engine keeps {} recent interiors)", enabled ? "read into memory beforehand" : "read when their door is reached",
			BufferSize());
	}

	bool Reading(const RE::TESObjectCELL* a_cell)
	{
		return a_cell->GetFormID() == loading || Pending(a_cell);
	}

	void Update(const std::vector<RE::FormID>& a_wanted, bool a_hold, float a_delta)
	{
		// The engine's own preloading unloads every buffered room that isn't behind one of the doors
		// nearest to the player, each frame: ours beside it would be read and unloaded in turns.
		static const auto* engineOwn = RE::GetINISetting("bPreloadLinkedInteriors:General");
		if (!enabled || engineOwn->data.b) {
			return;
		}
		const auto buffer = Buffer();
		auto*      here = RE::PlayerCharacter::GetSingleton()->GetParentCell();
		auto*      own = here->IsInteriorCell() ? here : nullptr;
		// A finished load pushes the buffer's last room out, which the engine unloads. One slot stays
		// free of ours for a room let go of (walked back to, it is still there), and indoors the
		// player's own room has another: unloaded under them, the game crashed (RemoteCell's KeepHeld).
		const auto room = static_cast<std::ptrdiff_t>(buffer.size()) - 1 - (own ? 1 : 0);
		std::vector<RE::TESObjectCELL*> wanted;
		for (const auto id : a_wanted) {
			if (std::cmp_greater_equal(wanted.size(), room)) {
				break;
			}
			// A room attached behind its door is in memory already.
			if (auto* cell = RE::TESForm::LookupByID<RE::TESObjectCELL>(id); cell != own && !RemoteCell::Holds(cell)) {
				wanted.push_back(cell);
			}
		}
		// The last room is the least worth keeping: the player's own first, then the rooms wanted,
		// the others as they were, and last those held attached behind a door, which the engine
		// can't unload (KeepHeld) and which only drop out of the buffer.
		const auto worth = [&](RE::TESObjectCELL* a_cell) {
			if (!a_cell) {
				return 3000;
			}
			if (a_cell == own) {
				return 0;
			}
			if (const auto at = std::ranges::find(wanted, a_cell); at != wanted.end()) {
				return 1 + static_cast<int>(at - wanted.begin());
			}
			return RemoteCell::Holds(a_cell) ? 2000 : 1000;
		};
		if (!std::ranges::is_sorted(buffer, {}, worth)) {
			std::ranges::stable_sort(buffer, {}, worth);
		}
		pause -= a_delta;
		if (loading) {
			loadingSeconds += a_delta;
			auto* cell = RE::TESForm::LookupByID<RE::TESObjectCELL>(loading);
			if (Pending(cell)) {
				return;
			}
			// A change of space cancels the loads not begun (ENGINE.md): asked for again when wanted.
			const bool there = std::ranges::contains(buffer, cell);
			if (there) {
				// A reference whose 3D never comes (RemoteCell's stuckSeconds) doesn't hold up the rest.
				const int queued = Queued(cell);
				stuckSeconds = queued == lastQueued ? stuckSeconds + a_delta : 0.0f;
				lastQueued = queued;
				if (queued > 0 && stuckSeconds < 5.0f) {
					return;
				}
			}
			logger::info("portal: {} {} ({:.1f} s)", Probe::DescribeCell(cell), there ? "read into memory behind its door" : "not read into memory: the load was cancelled", loadingSeconds);
			loading = 0;
			pause = kPauseSeconds;
		}
		if (a_hold || pause > 0.0f) {
			return;
		}
		const auto next = std::ranges::find_if(wanted, [&](RE::TESObjectCELL* a_cell) {
			const auto state = a_cell->cellState.get();
			return !std::ranges::contains(buffer, a_cell) && (state == CellState::kUnloaded || state == CellState::kDataLoaded);
		});
		if (next == wanted.end()) {
			return;
		}
		// ID 18540 (loader, cell, true), as the engine's own preloading asks for a door's interior
		// (ID 13378).
		static REL::Relocation<void (*)(CellLoader*, RE::TESObjectCELL*, bool)> queue{ REL::RelocationID(18149, 18540) };
		queue(Loader(), *next, true);
		loading = (*next)->GetFormID();
		loadingSeconds = 0.0f;
		lastQueued = 0;
		stuckSeconds = 0.0f;
		logger::info("portal: reading {} into memory behind its door", Probe::DescribeCell(*next));
	}

	void BeforeView()
	{
		if (!enabled) {
			return;
		}
		// Every room in the buffer that isn't attached: a room walked out of has none left, a room
		// attached behind a door has its own light scene (LightScene::Adopt).
		for (auto* cell : Buffer()) {
			auto* loaded = cell && cell->cellState.get() != CellState::kAttached && !RemoteCell::Holds(cell) ? cell->GetRuntimeData().loadedData : nullptr;
			if (loaded && loaded->cell3D) {
				dropped += LightScene::Drop(loaded->cell3D.get());
			}
		}
	}

	json Describe()
	{
		json rooms = json::array();
		for (auto* cell : Buffer()) {
			if (cell) {
				rooms.push_back({ { "cell", Probe::DescribeCell(cell) }, { "state", static_cast<int>(cell->cellState.get()) }, { "queued", Queued(cell) }, { "held", RemoteCell::Holds(cell) } });
			}
		}
		return { { "enabled", enabled }, { "loading", loading ? std::format("{:08X}", loading) : "" }, { "buffer", rooms }, { "lightsDropped", dropped } };
	}
}
