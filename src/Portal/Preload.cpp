#include "Portal/Preload.h"

#include "Hooks.h"
#include "Portal/LightScene.h"
#include "Portal/RemoteCell.h"
#include "Probe.h"
#include "Tune.h"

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

		// RE::BSSpinLock (ID 13663) has no try: the same two words. Waits up to a_seconds for a holder
		// to let go; a holder that is itself the owner counts as taken, as the engine's lock does.
		bool TryLock(RE::BSSpinLock& a_lock, double a_seconds)
		{
			struct Words
			{
				volatile long owningThread;
				volatile long lockCount;
			};
			static_assert(sizeof(Words) == sizeof(RE::BSSpinLock));
			auto&      words = reinterpret_cast<Words&>(a_lock);
			const auto me = static_cast<long>(::GetCurrentThreadId());
			_mm_lfence();
			if (words.owningThread == me) {
				_InterlockedIncrement(&words.lockCount);
				return true;
			}
			const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(a_seconds);
			while (_InterlockedCompareExchange(&words.lockCount, 1, 0) != 0) {
				if (std::chrono::steady_clock::now() >= until) {
					return false;
				}
				_mm_pause();
			}
			_mm_lfence();
			words.owningThread = me;
			_mm_sfence();
			return true;
		}

		// A fight that has lost its targets starts a search on a job thread, its group's write lock
		// held (ID 44703 -> 44762), and looks for doors among the references around the place searched
		// (ID 44765 -> 30660 -> 19072), under the lock of their cell: the room, or outdoors the
		// worldspace's persistent cell. The cell loader's thread reads a room with the room's lock held
		// and loads its people's 3D there and then (ID 523534 -> 13057); their effects' conditions ask
		// about fights (IsCombatTarget, ID 38571 -> 44706) and wait for the group's lock. The save in
		// front of Pinewatch keeps a fight of someone inside; with the room read behind the door
		// right after loading, the loader and that fight's search each waited for the other and the
		// game froze. The main thread's attach of a room holds its lock too (ID 18976). The engine
		// reads rooms only behind its loading screen, when no fight runs. Here a search that can't
		// have a cell's lock at once goes without that cell's doors.
		//
		// Long enough for whoever looks through the cell's references in passing; a room's read or
		// attach takes tens of milliseconds and more. `tune fights.searchWaitMs 1e9` waits as before.
		const Tune::Number kSearchWaitMs{ "fights.searchWaitMs", 2.0f };

		struct SearchDoorsHook
		{
			static bool Thunk(void* a_finder, RE::TESForm* a_space, RE::NiPoint3* a_at, float a_radius, void* a_found)
			{
				// As ID 30660 takes the cell: a worldspace's persistent one, any other form as a cell.
				auto* cell = a_space && a_space->GetFormType() == RE::FormType::WorldSpace ? static_cast<RE::TESWorldSpace*>(a_space)->persistentCell :
				                                                                              static_cast<RE::TESObjectCELL*>(a_space);
				if (!cell) {
					return func(a_finder, a_space, a_at, a_radius, a_found);
				}
				auto& lock = cell->GetRuntimeData().spinLock;
				if (!TryLock(lock, kSearchWaitMs / 1000.0)) {
					++searchesWithoutDoors;
					// Not Probe::DescribeCell: it walks the references the holder is changing.
					logger::info("portal: a fight's search left out the doors of {:08X} '{}': another thread holds it (a room read or attached)", cell->GetFormID(), cell->GetFormEditorID());
					return false;
				}
				const bool found = func(a_finder, a_space, a_at, a_radius, a_found);
				lock.Unlock();
				return found;
			}
			static inline REL::Relocation<decltype(Thunk)> func;
			static inline std::atomic<int>                 searchesWithoutDoors = 0;
		};

		// The cell loader's thread holds a room's lock until it has asked for the 3D of everything in
		// the room, 100 to 150 ms for Dragonsreach's hall: each request is filed into the order of
		// those waiting by going through them from the front. Two jobs of the frame waited for that,
		// the main thread for them (ID 35409), and the game stood still for ~150 ms each time the hall
		// was read. Here they leave until a later frame what they can't have at once.
		//
		// The first hangs 3D under its cell's nodes (ID 36592 -> 19416 -> 19414), from a queue other
		// jobs and the loader fill, and takes the cell's lock for each. What belongs to a room another
		// thread holds is put aside and hung in the first frame the room is free; nothing of a room
		// not attached yet is drawn, so nobody sees it late.
		struct HangHook
		{
			// As the engine's own queue keeps it (QUEUED_ATTACH): hung only if it still is where it was
			// when it was queued.
			struct Aside
			{
				RE::NiPointer<RE::NiAVObject> object;
				RE::NiPointer<RE::NiNode>     from;
				RE::NiPointer<RE::NiNode>     to;
			};

			static void Hang(RE::TESObjectCELL* a_cell, RE::TESObjectREFR* a_ref, RE::NiNode* a_to)
			{
				// Attached, a cell isn't the loader's any more, and a thing hung late in it would be seen.
				if (a_cell->IsAttached()) {
					func(a_cell, a_ref, a_to);
					return;
				}
				auto& lock = a_cell->GetRuntimeData().spinLock;
				if (!TryLock(lock, 0.0)) {
					auto* object = a_ref->Get3D();
					// Gone since it was queued, as the original looks for too.
					if (!object) {
						return;
					}
					std::erase_if(aside, [&](const Aside& a_aside) { return a_aside.object.get() == object; });
					aside.push_back({ RE::NiPointer(object), RE::NiPointer(object->parent), RE::NiPointer(a_to) });
					++putAside;
					return;
				}
				func(a_cell, a_ref, a_to);
				lock.Unlock();
			}

			static void HangQueued()
			{
				// The queue first: a newer place for the same thing counts, and the one put aside then no
				// longer finds it where it was.
				const auto before = std::exchange(aside, {});
				hangQueued();
				for (const auto& [object, from, to] : before) {
					const RE::NiPointer ref{ RE::TESObjectREFR::FindReferenceFor3D(object.get()) };
					if (ref && ref->GetParentCell() && object->parent == from.get() && !std::ranges::contains(aside, object, &Aside::object)) {
						Hang(ref->GetParentCell(), ref.get(), to.get());
					}
				}
			}

			static inline REL::Relocation<decltype(Hang)>       func;
			static inline REL::Relocation<decltype(HangQueued)> hangQueued;
			// Only that one job goes through them, once a frame.
			static inline std::vector<Aside> aside;
			static inline std::atomic<int>   putAside = 0;
		};

		// The second finishes what the loader's threads have read (ID 36565 -> 75705), things of the same
		// room among it while the rest of the room is still being asked for: hung under the room's nodes
		// they need its lock (ID 13023 -> 13355 -> 19413), and taken off the list of requests (13067), or
		// more requests passed on (13116 -> 13064), the one the loader takes again for each of its own.
		struct FinishHook
		{
			static bool Thunk(void* a_io)
			{
				if (auto* cell = beingRead.load()) {
					auto& lock = cell->GetRuntimeData().spinLock;
					if (!TryLock(lock, 0.0)) {
						++framesLeftOut;
						return false;
					}
					// Only looked at. Kept through the job, which unloads cells and takes other locks for
					// that, it could be the other half of a hang (DoorsIntoCellHook); and with one room
					// read after the other there is next to nothing to finish when the loader comes to it.
					lock.Unlock();
				}
				return func(a_io);
			}
			static inline REL::Relocation<decltype(Thunk)>    func;
			static inline std::atomic<RE::TESObjectCELL*>     beingRead = nullptr;
			static inline std::atomic<int>                    framesLeftOut = 0;
		};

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

		// The buffer made longer. The engine makes it once, in TES's constructor (ID 13279), and reads
		// its size from the setting wherever it goes through it.
		void GrowBuffer(std::uint32_t a_size)
		{
			static auto* size = RE::GetINISetting("uInterior Cell Buffer:General");
			const auto   old = Buffer();
			if (old.size() >= a_size) {
				return;
			}
			auto** grown = RE::calloc<RE::TESObjectCELL*>(a_size);
			std::ranges::copy(old, grown);
			auto*& buffer = RE::TES::GetSingleton()->interiorBuffer;
			RE::free(std::exchange(buffer, grown));
			size->data.u = a_size;
		}
	}

	void Install(bool a_enabled, int a_rooms)
	{
		enabled = a_enabled;
		if (enabled) {
			// One slot more for a room let go of and one for the player's own (Update).
			GrowBuffer(static_cast<std::uint32_t>(std::max(a_rooms, 2)) + 2);
		}
		logger::info("portal: rooms behind nearby doors are {} (the engine keeps {} recent interiors)", enabled ? "read into memory beforehand" : "read when their door is reached",
			BufferSize());
	}

	void InstallHooks()
	{
		const REL::Relocation<std::uintptr_t> search{ REL::RelocationID(43539, 44765), 0x5A };
		const REL::Relocation<std::uintptr_t> hangQueued{ REL::RelocationID(35586, 36592), REL::Relocate(0x4B, 0x7B) };
		const REL::Relocation<std::uintptr_t> hang{ REL::RelocationID(19005, 19416), REL::Relocate(0x15D, 0x17D) };
		const REL::Relocation<std::uintptr_t> finish{ REL::RelocationID(35566, 36565), 0x79 };
		Hooks::RequireCall(search.address(), REL::RelocationID(29844, 30660), "portal: a fight's search for doors");
		Hooks::RequireCall(hangQueued.address(), REL::RelocationID(19005, 19416), "portal: the queue of 3D to hang");
		Hooks::RequireCall(hang.address(), REL::RelocationID(19003, 19414), "portal: hanging queued 3D");
		Hooks::RequireCall(finish.address(), REL::RelocationID(73969, 75705), "portal: finishing what was read");
		Hooks::RedirectCall(SearchDoorsHook::func, search.address(), SearchDoorsHook::Thunk);
		Hooks::RedirectCall(HangHook::func, hang.address(), HangHook::Hang);
		Hooks::RedirectCall(HangHook::hangQueued, hangQueued.address(), HangHook::HangQueued);
		Hooks::RedirectCall(FinishHook::func, finish.address(), FinishHook::Thunk);
	}

	bool Reading(const RE::TESObjectCELL* a_cell)
	{
		return a_cell->GetFormID() == loading || Pending(a_cell);
	}

	bool InMemory(const RE::TESObjectCELL* a_cell)
	{
		return !Pending(a_cell) && (std::ranges::contains(Buffer(), a_cell) || RemoteCell::Holds(a_cell));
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
			FinishHook::beingRead = nullptr;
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
		// Described first: that goes through the cell's references, the loader's from then on.
		logger::info("portal: reading {} into memory behind its door", Probe::DescribeCell(*next));
		FinishHook::beingRead = *next;
		queue(Loader(), *next, true);
		loading = (*next)->GetFormID();
		loadingSeconds = 0.0f;
		lastQueued = 0;
		stuckSeconds = 0.0f;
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
		return { { "enabled", enabled }, { "loading", loading ? std::format("{:08X}", loading) : "" }, { "buffer", rooms }, { "lightsDropped", dropped },
			{ "searchesWithoutDoors", SearchDoorsHook::searchesWithoutDoors.load() },
			{ "hungLater", HangHook::putAside.load() }, { "finishLeftOut", FinishHook::framesLeftOut.load() } };
	}
}
