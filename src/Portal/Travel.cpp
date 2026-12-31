#include "Portal/Travel.h"
#include "Portal/RemoteCell.h"

#include "Bridge/AgentMode.h"
#include "Bridge/FrameHooks.h"
#include "Bridge/Perf.h"
#include "Bridge/Sampler.h"
#include "Hooks.h"
#include "Paths.h"
#include "Portal/CameraLimit.h"
#include "Portal/CullingProcess.h"
#include "Portal/ItemTravel.h"
#include "Portal/LightScene.h"
#include "Portal/NpcTravel.h"
#include "Portal/ParticleTravel.h"
#include "Probe.h"
#include "Render/Backend.h"

namespace
{
	using Clock = std::chrono::steady_clock;

	// ID 13363 (TES: show/hide the loading screen) returns without showing it while this is set.
	REL::Relocation<bool*> skipLoadScreen{ REL::RelocationID(514187, 400337) };
	// Set while the loading screen is up (written by ID 13363).
	REL::Relocation<bool*> loadScreenUp{ REL::RelocationID(514186, 400336) };

	struct Trace
	{
		bool                     running = false;
		Clock::time_point        start;
		Clock::time_point        lastFrame;
		RE::FormID               fromCell = 0;
		RE::FormID               door = 0;
		std::uint32_t            frames = 0;
		double                   worstFrameMs = 0.0;
		double                   arrivedMs = -1.0;
		std::vector<std::string> events;
	};
	Trace                                  trace;
	Portal::Travel::LastCrossingMetrics    lastMetrics{};
	json                                   lastResult;
	std::filesystem::path                  profileFile;       // diagnostics: the next transition is sampled (Sampler) into this file
	bool                                   profileAllThreads = false;  // ... the job threads too
	// Diagnostics, agent sessions only ([Portals] sProfileCrossingsTo): every crossing is sampled
	// for kProfileAllSeconds into a numbered file in this folder. The long frames come up to a few
	// seconds after the crossing, beyond the bridge command's one and a half.
	std::filesystem::path                  profileAllTo;
	constexpr double                       kProfileAllSeconds = 5.0;
	std::optional<Portal::Manager::Active> pending;
	// `pending` for the present thread, which mustn't take `lock`: the main thread holds it through
	// every teleport, also one with a loading screen, whose frames are presented from another thread
	// while the main thread waits for the loads; that wait never ended (a moveto out of a building).
	std::atomic<bool>                      pendingSet = false;
	bool                                   pendingLimitsCamera = true;
	float                                  pendingCameraFloor = 0.0f;
	bool                                   pendingExact = false;  // see Request
	std::optional<RE::NiPoint3>            exactArrival;          // see Begin
	RE::NiTransform                        crossedBy;             // the trip: from this space's coordinates to the other's
	std::optional<RE::NiPoint3>            mappedPlace;           // where the trip carries the player, exactly
	bool                                   settleMapped = false;  // ... and they are put there after the teleport (ProcessTeleportHook)
	constexpr float                        kCameraEaseSeconds = 0.3f;
	constexpr float                        kArrivalStep = 12.0f;
	constexpr float                        kPlayerRadius = 20.0f;
	std::optional<float>                   arrivalYaw;  // heading to set once the teleport has run
	// The doorway the player came out of: the camera is let out again as they walk away from it.
	struct Arrival
	{
		RE::NiPoint3      center;
		RE::NiPoint3      inward;
		Clock::time_point at;
		RE::FormID        door = 0;  // the doorway came out of, kept open until the player is through
		bool              limitCamera = true;  // the camera was pulled in and is let out again
		float             cameraFloor = 0.0f;  // ... but never closer than this
		float             clear = 0.0f;  // depth at which the player no longer touches the door
		float             halfWidth = 0.0f, halfHeight = 0.0f;  // of the doorway
		std::optional<float> firstDepth;  // where the player stood in the first frame after it
		std::optional<Clock::time_point> released;  // when the doorway behind got its own camera stop
	};
	std::optional<Arrival> arrival;
	bool                   leftExterior = false;  // the trip in progress began outdoors
	RE::TESObjectCELL*     tripTo = nullptr;      // where the trip in progress goes (the door pair's cell)
	// Through a city gate: the cell of the gate walked through, which the view back will show.
	RE::TESObjectCELL*     gateSide = nullptr;
	int                    gateSideRadius = 0;  // cells round it the view back is shown with
	Portal::GridPlace      gateSideCentre{};
	bool                   gateMerges = false;  // and it is merged, like a room (Manager::MergesGate)
	// After a trip through a city gate, the cells of the worldspace left are purged (Update) once
	// the loads the trip set off are done, and only then is the view back attached. Purged and
	// attached in the frame of arrival, with references of the new space still loading on worker
	// threads (the trip doesn't wait for them, WaitForLoadsHook), the engine crashed now and then
	// (ID 15328 in a loader task, ID 35567 under RemoteCell::AttachOne: the save's change-form
	// list both go through, half rebuilt).
	std::optional<std::chrono::steady_clock::time_point> purgeDeadline;
	constexpr std::chrono::milliseconds                   kPurgeWaitMax{ 4000 };
	// The view back through a gate whose side was kept (no purge): a few frames after the arrival,
	// not in its frame, which is long already.
	constexpr float kGateSideHoldoff = 0.1f;

	// Whether the task pool (*ID 411121) has loads queued or running: what ID 75708 waits for
	// (its pending count, vfunc 0x80; its queue's, vfunc 0x18 of the object at +0xE0; and the
	// optional check at +0xF0).
	bool LoadsPending()
	{
		static REL::Relocation<std::byte**> pool{ REL::RelocationID(524542, 411121) };
		auto* taskPool = *pool;
		if (!taskPool) {
			return false;
		}
		using Count_t = std::int32_t (*)(void*);
		const auto Vfunc = [](void* a_object, std::size_t a_offset) { return reinterpret_cast<Count_t>((*reinterpret_cast<std::uintptr_t**>(a_object))[a_offset / 8]); };
		if (Vfunc(taskPool, 0x80)(taskPool) != 0) {
			return true;
		}
		if (auto* queue = *reinterpret_cast<void**>(taskPool + 0xE0); queue && Vfunc(queue, 0x18)(queue) != 0) {
			return true;
		}
		auto* extra = *reinterpret_cast<std::int32_t (**)()>(taskPool + 0xF0);
		return extra && extra() != 0;
	}
	std::recursive_mutex                   lock;

	double Ms(Clock::duration a_duration)
	{
		return std::chrono::duration<double, std::milli>(a_duration).count();
	}

	std::string OpenMenus()
	{
		auto*       ui = RE::UI::GetSingleton();
		std::string open;
		for (const std::string_view name : { RE::LoadingMenu::MENU_NAME, RE::FaderMenu::MENU_NAME, std::string_view("LoadWaitSpinner") }) {
			if (ui && ui->IsMenuOpen(name)) {
				open += std::format("{} ", name);
			}
		}
		return open;
	}

	void Note(const std::string& a_what)
	{
		const auto at = Ms(Clock::now() - trace.start);
		trace.events.push_back(std::format("{:7.1f} ms: {}", at, a_what));
		logger::info("travel: {:7.1f} ms: {}", at, a_what);
	}

	// The door the player came out of stands open behind them, like the one they walked into,
	// until they have stepped out of its way (CameraLimit): no collision (they are standing in its
	// doorway, the camera just behind them), not drawn.
	Portal::Doors::OpenState arrivalDoor;

	void SetArrivalDoorOpen(bool a_open)
	{
		if (a_open && arrival) {
			Portal::Doors::Open(RE::TESForm::LookupByID<RE::TESObjectREFR>(arrival->door), arrivalDoor, true);
		} else if (!a_open) {
			Portal::Doors::Close(arrivalDoor);
		}
	}

	// How far a door's collision reaches past its centre (a_center) towards a_inward, at a_height: a
	// ray from that side back through the door, to the first body of a thing (not a person, not the land). Not only
	// the door's own: a gate's thick arch may be a static of its own, and placed short of it the
	// player was pushed out of it just the same.
	std::optional<float> CollisionReach(RE::TESObjectREFR* a_door, const RE::NiPoint3& a_center, const RE::NiPoint3& a_inward, float a_height)
	{
		auto* cell = a_door ? a_door->GetParentCell() : nullptr;
		auto* world = cell ? cell->GetbhkWorld() : nullptr;
		if (!world) {
			return std::nullopt;
		}
		constexpr float kSpan = 80.0f;
		const float     scale = RE::bhkWorld::GetWorldScale();
		RE::NiPoint3    from = a_center + a_inward * kSpan;
		RE::NiPoint3    to = a_center - a_inward * kSpan;
		from.z = to.z = a_height;
		for (int i = 0; i < 8; ++i) {
			RE::bhkPickData pick;
			pick.rayInput.from = RE::hkVector4(from.x * scale, from.y * scale, from.z * scale, 0.0f);
			pick.rayInput.to = RE::hkVector4(to.x * scale, to.y * scale, to.z * scale, 0.0f);
			pick.rayInput.filterInfo.SetCollisionLayer(RE::COL_LAYER::kCharController);
			if (!world->PickObject(pick) || !pick.rayOutput.HasHit()) {
				return std::nullopt;
			}
			const auto hit = from + (to - from) * pick.rayOutput.hitFraction;
			auto*      ref = RE::TESHavokUtilities::FindCollidableRef(*pick.rayOutput.rootCollidable);
			if (ref && !ref->As<RE::Actor>()) {
				return (hit.x - a_center.x) * a_inward.x + (hit.y - a_center.y) * a_inward.y;
			}
			from = hit - a_inward;  // someone in the doorway, or the land rising there
			if ((from - to).Dot(a_inward) <= 0.0f) {
				return std::nullopt;
			}
		}
		return std::nullopt;
	}

	// The floor's height under a_place in a_cell, from a step above it to a_below under it.
	std::optional<float> FloorUnder(RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_place, float a_below)
	{
		constexpr float kStep = 30.0f;
		const float     scale = RE::bhkWorld::GetWorldScale();
		RE::bhkPickData pick;
		pick.rayInput.from = RE::hkVector4(a_place.x * scale, a_place.y * scale, (a_place.z + kStep) * scale, 0.0f);
		pick.rayInput.to = RE::hkVector4(a_place.x * scale, a_place.y * scale, (a_place.z - a_below) * scale, 0.0f);
		pick.rayInput.filterInfo.SetCollisionLayer(RE::COL_LAYER::kCharController);
		if (!a_cell->GetbhkWorld()->PickObject(pick) || !pick.rayOutput.HasHit()) {
			return std::nullopt;
		}
		return a_place.z + kStep - (kStep + a_below) * pick.rayOutput.hitFraction;
	}

	// Queues the engine's own door teleport, without its fade and loading screen, and points it at
	// the place the player is walking to on the other side instead of the door's marker.
	void Begin(const Portal::Manager::Active& a_portal, bool a_limitCamera)
	{
		// The grid this space hands over or takes back is whole when the crossing looks at it.
		Portal::RemoteCell::AttachDeferredGrid(true);
		Portal::RemoteCell::ForgetScriptsToTell();  // of a street the player is leaving again
		auto*                  player = RE::PlayerCharacter::GetSingleton();
		auto*                  door = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_portal.sourceDoor);
		auto*                  base = door && door->GetBaseObject() ? door->GetBaseObject()->As<RE::TESObjectDOOR>() : nullptr;
		Portal::Doors::Mapping mapping;
		try {
			mapping = Portal::Doors::Compute(a_portal);
		} catch (const std::exception& e) {
			logger::warn("travel: door pair unusable: {}", e.what());
			return;
		}
		if (!base) {
			return;
		}
		trace = {};
		trace.running = true;
		trace.start = trace.lastFrame = Clock::now();
		trace.door = door->GetFormID();
		Perf::AddCount("crossing", 1.0);
		FrameHooks::CaptureEventFrames(L"crossing", 16);
		if (!profileFile.empty()) {
			Sampler::Start(profileFile, 1.5, profileAllThreads);
			profileFile.clear();
		} else if (!profileAllTo.empty() && !Sampler::Running()) {
			static int crossings = 0;
			const auto file = profileAllTo / std::format("crossing_{:02}.txt", ++crossings);
			Sampler::Start(file, kProfileAllSeconds);
			Note(std::format("sampling the main thread into {}", Paths::Utf8(file)));
		}
		trace.fromCell = player->GetParentCell() ? player->GetParentCell()->GetFormID() : 0;
		Note(std::format("crossing door {:08X} from {} (menus: {})", trace.door, Probe::DescribeCell(player->GetParentCell()), OpenMenus()));

		// The cell goes back to the engine first: the teleport attaches it as the current cell.
		// Into, out of or within a building: the rooms kept behind the other doors of the space left
		// stay. Through a city gate they go, as before: the land behind the gate is a load of its own.
		// While the space walked into is still behind its door.
		Portal::ItemTravel::BeforeCrossing(a_portal, mapping);
		auto* leaving = player->GetParentCell();
		const bool keepRooms = leaving && a_portal.cell && (leaving->IsInteriorCell() || a_portal.cell->IsInteriorCell());
		Portal::Manager::ReleaseAll("player walked through the doorway", 3.0f, a_portal.cell != nullptr, keepRooms);
		Portal::RemoteCell::DetachLeaving(true);
		Portal::Manager::TellOfCrossing(door);

		*skipLoadScreen = true;
		// What activating a load door does for the player (TESObjectDOOR::HandleOpen, ID 17926):
		// start a fade to black whose callback then calls ID 17924, which queues the teleport
		// (PlayerCharacter::queuedTargetLoc, ID 40442). Doors flagged "automatic" skip the fade and
		// call ID 17924 directly; an open doorway has no reason to wait either.
		REL::Relocation<void (*)(RE::TESObjectDOOR*, RE::RefHandle*)> teleportThroughDoor{ REL::RelocationID(17523, 17924) };
		RE::RefHandle                                                handle = door->GetHandle().native_handle();
		auto&                                                        queued = player->GetPlayerRuntimeData().queuedTargetLoc;
		teleportThroughDoor(base, &handle);
		// Everything below overwrites the queued teleport and treats the next frame as the arrival.
		SEAMLESS_ASSERT(queued.isValid);

		// The queued teleport puts the player on the door's marker. Seamless: they come out where
		// they walked in, mapped through the door pair, facing the same way relative to the door.
		auto&      queuedPos = queued.location;
		auto&      queuedAngle = queued.angle;
		const auto marker = queuedPos;

		RE::NiPoint3 inwardInside = mapping.toLinked.rotate * mapping.inward;
		inwardInside.z = 0.0f;
		inwardInside.Unitize();
		// The engine's teleport is sent a little further in than the exact mapping, clear of the far
		// door's plane; it settles the player somewhere near that (ENGINE.md). They are put where
		// the mapping has them afterwards (settleMapped).
		crossedBy = mapping.toLinked;
		mappedPlace = mapping.toLinked * player->GetPosition();
		queuedPos = *mappedPlace + (pendingExact ? RE::NiPoint3{} : inwardInside * kArrivalStep);
		if (!pendingExact) {
			// Carried through before reaching the door (in first person as soon as the camera reaches
			// the doorway's picture, PortalManager's Approach), the mapped position is still short
			// of the far door: inside the far building's wall. A little past its plane instead.
			constexpr float kPastFarDoor = 2.0f;
			const auto      farCenter = mapping.toLinked * mapping.sourceCenter;
			float           wanted = kPastFarDoor;
			// A city gate is thick, its collision reaching well past the plane: come out there, the
			// engine pushed the player out of it to whichever side was nearer, and put on the gate's
			// far side (in front of Whiterun's gate, walking out of the city) the next step carried
			// them through again. Past its collision instead, by about the player's radius.
			auto* here = player->GetParentCell();
			if (here && !here->IsInteriorCell() && a_portal.cell && !a_portal.cell->IsInteriorCell()) {
				if (const auto reach = CollisionReach(RE::TESForm::LookupByID<RE::TESObjectREFR>(a_portal.linkedDoor), farCenter, inwardInside, queuedPos.z + 60.0f)) {
					wanted = std::max(wanted, *reach + kPlayerRadius);
				}
			}
			const float past = (queuedPos.x - farCenter.x) * inwardInside.x + (queuedPos.y - farCenter.y) * inwardInside.y;
			if (past < wanted) {
				queuedPos += inwardInside * (wanted - past);
			}
		}
		// Height: walking into a merged doorway, the player is on the exterior's ground behind the
		// door (inside the building's shell), which needn't be level with the room's floor; arriving
		// 160 units up put them on Alvor's upper floor. Near the door the floor is the marker's.
		exactArrival.reset();
		if (!pendingExact) {
			queuedPos.z = std::clamp(queuedPos.z, marker.z - 16.0f, marker.z + 48.0f);
		} else if (a_portal.cell && !a_portal.cell->IsInteriorCell()) {
			// Walking out of a room into its merged copy: the place is inside the house's shell,
			// solid until the room is merged and the passage opened after the teleport. Sent there,
			// the engine looked for a free place for 1.2 s and put the player on the ground under
			// the house. They go to the door's marker, and are moved once the room is there.
			exactArrival = queuedPos + RE::NiPoint3{ 0.0f, 0.0f, 4.0f };
			queuedPos = marker;
		}
		auto* from = RE::PlayerCharacter::GetSingleton()->GetParentCell();
		leftExterior = from && !from->IsInteriorCell();
		tripTo = a_portal.cell;
		gateSide = leftExterior && tripTo && !tripTo->IsInteriorCell() && door->GetParentCell() && !door->GetParentCell()->IsInteriorCell() ?
		               door->GetParentCell() :
		               nullptr;
		gateSideRadius = Portal::Manager::GateRadius(a_portal);
		gateMerges = gateSide && Portal::Manager::MergesGate(a_portal);
		if (gateMerges) {
			gateSideCentre = *Portal::Manager::GateCentre(a_portal);
		} else if (gateSide) {
			const auto at = door->GetPosition();
			gateSideCentre = { static_cast<std::int32_t>(std::floor(at.x / 4096.0f)), static_cast<std::int32_t>(std::floor(at.y / 4096.0f)) };
		}
		Portal::RemoteCell::SettleLargeRefs(tripTo ? tripTo->GetRuntimeData().worldSpace : nullptr);
		arrival = Arrival{ mapping.toLinked * mapping.sourceCenter, inwardInside, Clock::now(), a_portal.linkedDoor, a_limitCamera, pendingCameraFloor,
			mapping.halfDepth + kPlayerRadius, mapping.halfWidth, mapping.halfHeight };
		// Not through a city gate drawn by the portal pass: its picture stands in front of the gate, and the
		// place carried to is on its far side.
		settleMapped = !pendingExact && (!gateSide || gateMerges);
		queuedAngle = { player->GetAngleX(), 0.0f, player->GetAngleZ() + mapping.yawDelta };
		arrivalYaw = queuedAngle.z;
		Note(std::format("teleport queued: ({:.0f},{:.0f},{:.0f}) yaw {:.1f} instead of marker ({:.0f},{:.0f},{:.0f})", queuedPos.x,
			queuedPos.y, queuedPos.z, RE::rad_to_deg(queuedAngle.z), marker.x, marker.y, marker.z));
	}

	bool seamlessTeleport = false;  // true while ID 40438 carries out a teleport we queued

	// ID 40438 + 0x927: after a door teleport it asks BGSSaveLoadManager (ID 35769) for the
	// "autosave on travel". Saving stalls the next frames, which in a doorway you just walk
	// through is a stutter; trips with a loading screen still save.
	struct TravelAutosaveHook
	{
		static void Thunk(void* a_manager, std::uint32_t a_flags)
		{
			if (seamlessTeleport) {
				Note("autosave for this trip skipped");
				return;
			}
			func(a_manager, a_flags);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// Diagnostics: each part of the stutter can be put back to compare (travel_options).
	bool skipLoadWait = true;
	bool keepStreet = true;  // see RemoteCell::keepGridOnEntry
	bool keepGate = true;    // see RemoteCell::keepGateSide
	bool moveLights = true;  // see RemoteCell::TakeStreetLights
	bool skipLoadScreenClose = true;

	// ID 40438 + 0x8B2: after a door teleport, waits until the task pool (*ID 411121, ID 75708)
	// has finished every queued load, i.e. the new space is complete before the loading screen
	// goes away. Going outside that was ~470 ms of a ~610 ms stall. Seamless, the remaining
	// references stream in over the next frames like they do while walking around outdoors.
	struct WaitForLoadsHook
	{
		static std::uint64_t Thunk(void* a_taskPool, std::uint32_t a_level)
		{
			if (seamlessTeleport && skipLoadWait) {
				Note("waiting for queued loads skipped");
				return 0;
			}
			return func(a_taskPool, a_level);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	void WaitForLoads()
	{
		static REL::Relocation<void**> taskPool{ REL::RelocationID(524542, 411121) };
		WaitForLoadsHook::func(*taskPool, 5);  // 5 as at every call of it
	}

	// The change into an exterior (ID 13317) sets the worldspace up anew when the game's grid isn't
	// set up yet (the first trip outdoors after loading a save made indoors), and then waits for
	// the task pool twice (+0x4A0, +0x4D5), until the whole grid around the player has loaded: the
	// first walk out took 1.2 to 1.4 s, a frozen frame. The cells around the door are attached
	// already (handed over from the doorway's view, RemoteCell::Release); the rest streams in over
	// the next frames, as in the trips after it.
	struct GridLoadWaitHook
	{
		static std::uint64_t Thunk(void* a_taskPool, std::uint32_t a_level)
		{
			if (seamlessTeleport && skipLoadWait && !Portal::RemoteCell::HandedOver().empty()) {
				Note("waiting for the outdoor grid to load skipped");
				return 0;
			}
			return func(a_taskPool, a_level);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// The change into an interior (TES::SetCurrentCell) waits for the task pool as well (+0x6CB,
	// +0x700). It used to find nothing queued: detaching the street's cells cancelled their loads.
	// With the street kept attached (RemoteCell::keepGridOnEntry) what is still streaming in out
	// there goes on, and the wait for it was 66 ms of walking into Belethor's. The room walked into
	// has been on screen behind its door: nothing of it is waited for.
	struct InteriorLoadWaitHook
	{
		static std::uint64_t Thunk(void* a_taskPool, std::uint32_t a_level)
		{
			if (seamlessTeleport && skipLoadWait && Portal::RemoteCell::keepGridOnEntry) {
				Note("waiting for the street's loads skipped");
				return 0;
			}
			return func(a_taskPool, a_level);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// Both changes of space end by waiting until every queued pathing request is done (ID 13317 +
	// 0x781, TES::SetCurrentCell + 0x7E5: ID 30451 on ID 400442, which sleeps until the pathing
	// thread has caught up, ID 91402). Usually nothing; with a market's people asking for paths,
	// 45 to 180 ms of walking out of Belethor's, four trips in eight. The requests are finished a
	// moment later as in any other frame; nothing a seamless trip changes makes them wrong (no
	// cell, and so no navmesh, is attached or detached by it).
	struct PathingWaitHook
	{
		static void Thunk(void* a_pathing)
		{
			if (seamlessTeleport && skipLoadWait) {
				Note("waiting for the pathing requests skipped");
				return;
			}
			func(a_pathing);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// The teleport moves the world's animated references and particles on by a frame, twice (ID 40744 +
	// 0x72C, ID 40438 + 0x916: ID 13291, on the task pool, waited for), behind its loading screen. The
	// frame it is in does the same once more: seamless, everything that moves jumped three frames ahead.
	struct AnimateCellsHook
	{
		static void Teleport(RE::TES* a_tes, float a_delta)
		{
			if (!seamlessTeleport) {
				teleport(a_tes, a_delta);
			}
		}
		static void AfterTeleport(RE::TES* a_tes, float a_delta)
		{
			if (!seamlessTeleport) {
				afterTeleport(a_tes, a_delta);
			}
		}
		static inline REL::Relocation<decltype(Teleport)> teleport, afterTeleport;
	};

	// After the change of space the teleport tells of it (PositionPlayerEvent, kPost), and the engine
	// deletes everything queued for deletion at once: through a city gate the large references of the
	// worldspace left, 9 to 17 ms on top of the change's own ~70. A frame later instead, at the same
	// point of the frame (nothing else runs), so the two don't make one long frame. No longer than
	// that: the view back through the gate reads those references from the files again, under the same
	// form IDs, so it isn't attached before they are gone (EndOfFrameHook).
	bool deferDeletions = true;
	bool deletionsHeld = false;

	struct DeletionsHook
	{
		static RE::BSEventNotifyControl Thunk(RE::GarbageCollector* a_collector, const RE::PositionPlayerEvent* a_event, RE::BSTEventSource<RE::PositionPlayerEvent>* a_source)
		{
			// (Not where the view back is there in the frame of arrival. The whole of the grid round the
			// gate stays, and there is little to delete.)
			if (seamlessTeleport && deferDeletions && Portal::RemoteCell::keepGateSide && !gateMerges && a_event->type.get() == RE::PositionPlayerEvent::EVENT_TYPE::kPost) {
				deletionsHeld = true;
				return RE::BSEventNotifyControl::kContinue;
			}
			return func(a_collector, a_event, a_source);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	void RunHeldDeletions()
	{
		const Perf::Scope scope("held deletions");
		deletionsHeld = false;
		RE::PositionPlayerEvent event;
		event.type = RE::PositionPlayerEvent::EVENT_TYPE::kPost;
		DeletionsHook::func(RE::GarbageCollector::GetSingleton(), &event, nullptr);
	}

	// ID 40438 + 0x952: closes the loading screen (ID 13363 with "show" false), which ends with
	// two Sleep(30) calls, 60 ms of every trip. With the loading screen never shown (ID 400337
	// makes the "show" call return straight away) there is nothing to close.
	struct CloseLoadScreenHook
	{
		static bool Thunk(bool a_show, void* a_arg2, bool a_arg3, bool a_arg4)
		{
			if (seamlessTeleport && skipLoadScreenClose && !a_show && !*loadScreenUp) {
				Note("closing the loading screen skipped");
				return false;
			}
			if (*loadScreenUp) {
				Portal::Manager::LoadNearestInLoadScreen(WaitForLoads);
			}
			return func(a_show, a_arg2, a_arg3, a_arg4);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// ID 35780 + 0xBF: the same at the end of loading a save, which doesn't go through ID 40438.
	struct CloseLoadScreenAfterLoadHook
	{
		static bool Thunk(bool a_show, void* a_arg2, bool a_arg3, bool a_arg4)
		{
			Portal::Manager::LoadNearestInLoadScreen(WaitForLoads);
			return func(a_show, a_arg2, a_arg3, a_arg4);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// TES::SetCurrentCell (ID 13316) + 0x273: when no loading screen is up it draws one more frame
	// (Main::Draw, ID 36555) of the space being left, in the middle of the transition: ~15 ms and
	// a frame nobody should see (the next one is already drawn from the other side).
	bool skipExtraFrame = true;

	// The lights of the space walked into are queued on arrival, and the world scene's light update
	// takes each in with a cull of the scene for the shapes it lights (~0.27 ms a light): Understone
	// Keep's ~150 were ~40 ms of the teleport's frame. For a few frames after a seamless trip the
	// update takes the nearest ones first, a few per frame, and the rest wait in the queue.
	// Our light scenes too: the space walked out of is attached again in the frame of arrival, and
	// taking in its lights (Riften's jail ~175, Understone Keep's ~150) was 20-35 ms of it. Only
	// after a trip, when that space is behind the player: a room shown at its door while the player
	// looks at it takes its lights in at once, or they came on one after another in the doorway.
	constexpr int     kLightsPerUpdate = 32;
	constexpr int     kSpreadFrames = 30;
	int               spreadFrames = 0;
	bool              spreadLights = true;
	std::atomic<int>  lightsHeld = 0;  // diagnostics: held back in the last update

	template <class F>
	void UpdateLightsSpread(RE::ShadowSceneNode* a_scene, void* a_arg, F&& a_update)
	{
		const bool world = a_scene == RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
		if (!spreadLights || spreadFrames <= 0 || (!world && !Portal::LightScene::IsOurs(a_scene))) {
			a_update(a_scene, a_arg);
			return;
		}
		auto&                                   data = a_scene->GetRuntimeData();
		std::vector<RE::NiPointer<RE::BSLight>> held;
		std::unordered_set<const RE::BSLight*>  removing;
		{
			RE::BSSpinLockGuard locker(data.lightQueueLock);
			auto&               queue = data.lightQueueAdd;
			// The game's own shaders light a shape by the lights that have walked over it: spread, a
			// street's lamps would come on one after another.
			if (world && !::Render::Backend::GameShaders()) {
				Portal::RemoteCell::SpreadRefresh(data.unk190);
			}
			// A light queued whose NiLight the scene has active already is only walked for again
			// (ID 106335 + 0x10D), and the engine queues one for each light that changed scene with its
			// space (RemoteCell's hand-overs): ~4 ms of a crossing. The hand-overs queue what has to
			// walk themselves (LightScene::Refresh), each light once.
			{
				RE::BSTArray<RE::NiPointer<RE::BSLight>> fresh;
				for (auto& light : queue) {
					const auto same = [&](const auto& a_active) { return a_active && light && a_active->light == light->light; };
					if (const auto active = std::ranges::find_if(data.activeLights, same); active != data.activeLights.end()) {
						(*active)->dynamic = light->dynamic;  // what the update takes from the second one
					} else if (std::ranges::none_of(data.activeShadowLights, same)) {
						fresh.push_back(light);
					}
				}
				queue = std::move(fresh);
			}
			if (queue.size() > kLightsPerUpdate) {
				const auto at = RE::PlayerCharacter::GetSingleton()->GetPosition();
				// The arrival queues each light twice; the update takes in the first and, for the
				// second, walks the scene for the first's shapes again.
				std::vector<RE::NiPointer<RE::BSLight>> all;
				std::unordered_set<const RE::NiLight*>  queued;
				for (auto& light : queue) {
					if (!light || !light->light || queued.insert(light->light.get()).second) {
						all.push_back(light);
					}
				}
				const auto distance = [&](const RE::NiPointer<RE::BSLight>& a_light) {
					return a_light && a_light->light ? a_light->light->world.translate.GetSquaredDistance(at) : 0.0f;
				};
				std::ranges::stable_sort(all, {}, distance);
				queue.clear();
				for (std::size_t i = 0; i < all.size(); ++i) {
					if (i < kLightsPerUpdate) {
						queue.push_back(all[i]);
					} else {
						held.push_back(all[i]);
					}
				}
			}
			for (auto& light : data.lightQueueRemove) {
				removing.insert(light.get());
			}
		}
		lightsHeld = static_cast<int>(held.size());
		a_update(a_scene, a_arg);
		if (!held.empty()) {
			RE::BSSpinLockGuard locker(data.lightQueueLock);
			for (auto& light : held) {
				// Removed meanwhile (the space left again): not taken in later.
				if (!removing.contains(light.get())) {
					data.lightQueueAdd.push_back(light);
				}
			}
		}
	}

	// In the teleport (ID 40744): the arrival's lights.
	struct TeleportLightsHook
	{
		static void Thunk(RE::ShadowSceneNode* a_scene, void* a_arg)
		{
			if (seamlessTeleport) {
				spreadFrames = kSpreadFrames;
			}
			UpdateLightsSpread(a_scene, a_arg, [](RE::ShadowSceneNode* a_s, void* a_a) { func(a_s, a_a); });
			if (lightsHeld > 0) {
				Note(std::format("{} light(s) left queued for the next frames", lightsHeld.load()));
			}
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// Every frame (ID 106337, for each registered light scene).
	struct FrameLightsHook
	{
		static void Thunk(RE::ShadowSceneNode* a_scene, void* a_arg)
		{
			const bool        world = a_scene == RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
			const Perf::Scope scope(world ? "lights: world" : "lights: other");
			if (world) {
				Portal::RemoteCell::RefreshStreetLights();
			}
			UpdateLightsSpread(a_scene, a_arg, [](RE::ShadowSceneNode* a_s, void* a_a) { func(a_s, a_a); });
			if (world && spreadFrames > 0) {
				--spreadFrames;
			}
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	struct ExtraFrameHook
	{
		static void Thunk(void* a_main)
		{
			if (seamlessTeleport && skipExtraFrame) {
				Note("extra frame inside SetCurrentCell skipped");
				return;
			}
			func(a_main);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// Hair and cloth simulated by SMP (hdtSMP64 / FSMP) keep their last positions for a few frames
	// after a teleport, drawn stretched from the old place to the new one. SMP resets its
	// simulation when the loading screen closes, which a seamless trip never shows; it is told
	// the same way, with the menu events alone.
	//
	// Only SMP's own listeners hear them: sent to all, other mods did their loading-screen work on
	// every trip (FasterTextures, seen in the exit's teleport frame).
	void ResetClothPhysics()
	{
		static const auto smp = []() -> std::pair<std::uintptr_t, std::uintptr_t> {
			auto* module = ::GetModuleHandleW(L"hdtsmp64.dll");
			if (!module) {
				return {};
			}
			const auto  base = reinterpret_cast<std::uintptr_t>(module);
			const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
			const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
			return { base, base + nt->OptionalHeader.SizeOfImage };
		}();
		auto* ui = RE::UI::GetSingleton();
		auto* source = ui ? ui->GetEventSource<RE::MenuOpenCloseEvent>() : nullptr;
		if (!source || !smp.first) {
			return;
		}
		const RE::MenuOpenCloseEvent opened{ RE::LoadingMenu::MENU_NAME, true };
		const RE::MenuOpenCloseEvent closed{ RE::LoadingMenu::MENU_NAME, false };
		RE::BSSpinLockGuard          locker(source->lock);
		for (auto* sink : source->sinks) {
			const auto vtable = sink ? *reinterpret_cast<const std::uintptr_t*>(sink) : 0;
			if (vtable >= smp.first && vtable < smp.second) {
				sink->ProcessEvent(&opened, source);
				sink->ProcessEvent(&closed, source);
			}
		}
	}

	// Main::Update (ID 36564) processes the player's queued teleport as its first step
	// (+0x6E: ID 40438).
	std::atomic<bool> arrivalFrame = false;  // the next frame drawn is the first in the new space

	// The trip queued for ID 40438 takes the player out of their space. One within the same interior
	// (TES::SetCurrentCell returns at once for it) or a short one within the same worldspace leaves
	// what is held behind doors alone, as walking there would. Farther than ID 40438 goes without a
	// loading screen, it takes the worldspace down like any other trip: a city still merged behind its
	// gate was drawn with no worldspace, and the game crashed. ID 40438 takes a queued worldspace over
	// a queued interior, and the place of a fast-travel marker from the marker itself.
	bool LeavesSpace(RE::PlayerCharacter* a_player)
	{
		const auto& queued = a_player->GetPlayerRuntimeData().queuedTargetLoc;
		auto*       here = a_player->GetParentCell();
		// coc from the main menu: the player is in no space yet, so nothing can be held behind a door.
		if (!here) {
			return false;
		}
		if (RE::TESObjectREFR::LookupByHandle(queued.fastTravelMarker)) {
			return true;
		}
		if (queued.world) {
			constexpr float kWithoutLoadingScreen = 4096.0f;
			const auto      way = queued.location - a_player->GetPosition();
			return here->IsInteriorCell() || here->GetRuntimeData().worldSpace != queued.world || std::hypot(way.x, way.y) > kWithoutLoadingScreen;
		}
		return queued.interior && queued.interior != here;
	}

	// A trip the engine makes on its own (a script's or the console's move, coc, fast travel, jail, a
	// door taken with its loading screen) lets go of everything held behind doors before it starts,
	// as our own crossing does (Begin). Let go only on arrival, the engine had already made a held cell
	// the player's and the release detached it under it (the frame never ended, ENGINE.md), and a
	// street merged into the room left had the engine's objects root still moved for the change.
	void ReleaseBeforeEngineTrip(RE::PlayerCharacter* a_player)
	{
		if (arrivalYaw || !a_player->GetPlayerRuntimeData().queuedTargetLoc.isValid || !LeavesSpace(a_player)) {
			return;
		}
		Portal::Manager::ReleaseAll("the engine is taking the player to another space", 3.0f);
		Portal::RemoteCell::DropKeptGrid();
		Portal::RemoteCell::DetachLeaving(true);
		Portal::RemoteCell::SettleLargeRefs(nullptr);
	}

	// coc and the like (PlayerCharacter::CenterOnCell_Impl, ID 40437) queue the trip and carry it out
	// at once, not through Main::Update.
	struct CenterOnCellTeleportHook
	{
		static void Thunk(RE::PlayerCharacter* a_player)
		{
			{
				std::scoped_lock guard(lock);
				ReleaseBeforeEngineTrip(a_player);
			}
			func(a_player);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	struct ProcessTeleportHook
	{
		static void Thunk(RE::PlayerCharacter* a_player)
		{
			std::scoped_lock guard(lock);
			ReleaseBeforeEngineTrip(a_player);
			const auto before = Clock::now();
			seamlessTeleport = arrivalYaw.has_value();
			// The teleport resets the third-person camera to the player's head, from where it eases
			// back out over the next frames (unseen behind a loading screen). Its distance and
			// offsets are carried over instead.
			struct CameraPose
			{
				RE::NiPoint3 expected, actual;
				float        target, current, pitch;
				float        yawTarget, yawCurrent;
			};
			std::optional<CameraPose> cameraPose;
			auto*                     camera = RE::PlayerCamera::GetSingleton();
			// On a horse or a dragon too: their camera states are third-person states.
			auto*                     thirdPerson = Portal::CameraLimit::InThirdPerson() ? static_cast<RE::ThirdPersonState*>(camera->currentState.get()) : nullptr;
			if (seamlessTeleport && thirdPerson) {
				cameraPose = CameraPose{ thirdPerson->posOffsetExpected, thirdPerson->posOffsetActual, thirdPerson->targetZoomOffset, thirdPerson->currentZoomOffset,
					thirdPerson->pitchZoomOffset, thirdPerson->targetYaw, thirdPerson->currentYaw };
			}
			const auto  cameraOffset = camera->cameraRoot->world.translate - a_player->GetPosition();
			const float yawBefore = a_player->GetAngleZ();
			// The first-person camera trails the head on a spring (FirstPersonState::Update, ID 50724), at a
			// run by some 25 units. The engine lets go of it where the player is suddenly far from where
			// they were: the view leapt forward in the frame of arrival and swung back. It goes along.
			struct Trail
			{
				RE::NiPoint3 offset, velocity;
			};
			std::optional<Trail> trail;
			if (seamlessTeleport && camera->IsInFirstPerson()) {
				const auto* firstPerson = static_cast<RE::FirstPersonState*>(camera->currentState.get());
				trail = Trail{ firstPerson->lastPosition - a_player->GetPosition(), firstPerson->lastFrameSpringVelocity };
			}
			bool        gateKept = false;
			{
				const Perf::Scope scope(seamlessTeleport ? "teleport" : "teleport step");
				auto* from = a_player->GetParentCell();
				// Into a building only: set for a trip through a city gate as well, the city's lights were
				// handed to the other worldspace's scene.
				Portal::RemoteCell::keepGridOnEntry = seamlessTeleport && keepStreet && Portal::RemoteCell::handOverStreet && from && !from->IsInteriorCell() &&
				                                      tripTo && tripTo->IsInteriorCell();
				Portal::RemoteCell::keepGateSide = seamlessTeleport && keepGate && Portal::RemoteCell::handOverStreet ? gateSide : nullptr;
				Portal::RemoteCell::keepGateRadius = gateSideRadius;
				Portal::RemoteCell::keepGateCentre = gateSideCentre;
				Portal::RemoteCell::arrivalCentre = Portal::RemoteCell::keepGateSide && gateMerges ? std::optional(gateSideCentre) : std::nullopt;
				// Filed under the worldspace's sky cell. One the entered worldspace doesn't share is unloaded
				// in the trip, and they have to be out of it by then.
				Portal::RemoteCell::deferLargeRefs = Portal::RemoteCell::keepGateSide && gateMerges &&
				                                     gateSide->GetRuntimeData().worldSpace->GetSkyCell() == tripTo->GetRuntimeData().worldSpace->GetSkyCell();
				if (Portal::RemoteCell::keepGridOnEntry && moveLights) {
					Portal::RemoteCell::TakeStreetLights();
				} else if (Portal::RemoteCell::keepGateSide) {
					Portal::RemoteCell::TakeGateSideLights();
				}
				if (seamlessTeleport && gateSide && !Portal::RemoteCell::HandedOver().empty()) {
					Portal::RemoteCell::InstallHandedGraph();
				}
				Portal::RemoteCell::GiveEnteredLights();
				Portal::RemoteCell::keepInteriorOnExit = seamlessTeleport && Portal::RemoteCell::keepInterior && from && from->IsInteriorCell();
				Portal::RemoteCell::deferGridEdge = seamlessTeleport && from && from->IsInteriorCell();
				func(a_player);
				Portal::RemoteCell::deferGridEdge = false;
				gateKept = Portal::RemoteCell::keepGateSide && Portal::RemoteCell::GridKept();
				Portal::RemoteCell::keepGridOnEntry = false;
				Portal::RemoteCell::keepGateSide = nullptr;
				Portal::RemoteCell::arrivalCentre.reset();
				Portal::RemoteCell::deferLargeRefs = false;
				if (seamlessTeleport && deletionsHeld && !gateKept) {
					RunHeldDeletions();  // that side is purged from memory instead, which deletes too
				}
				Portal::RemoteCell::keepInteriorOnExit = false;
				Portal::RemoteCell::ReturnHandedRoom();
				// The gate's side kept takes its lights along to the view back (RemoteCell::AttachOne).
				if (seamlessTeleport && !gateKept && a_player->GetParentCell() && !a_player->GetParentCell()->IsInteriorCell()) {
					Portal::RemoteCell::GiveStreetLights();
				}
				if (seamlessTeleport && a_player->GetParentCell() && !a_player->GetParentCell()->IsInteriorCell() && !Portal::RemoteCell::HandedOver().empty()) {
					Portal::RemoteCell::TellScriptsOfStreet();
				}
			}
			if (std::exchange(seamlessTeleport, false)) {
				if (gateMerges && gateKept) {
					::Render::Backend::GateCrossed();
				} else {
					::Render::Backend::SpaceChanged();
				}
				// The engine only resets the flag after its own short teleports. Ours is done now;
				// left set until the trace ended (3 s), a save loaded or a fast travel in that time
				// went without a loading screen.
				*skipLoadScreen = false;
			}
			if (cameraPose && arrivalYaw && !(arrival && arrival->limitCamera)) {
				// The offset turns with the player (heading: forward = (sin, cos)).
				const float turn = *arrivalYaw - yawBefore;
				const float c = std::cos(turn), sn = std::sin(turn);
				Portal::CameraLimit::Carry({ cameraOffset.x * c + cameraOffset.y * sn, -cameraOffset.x * sn + cameraOffset.y * c, cameraOffset.z }, 0.6f);
			}
			if (cameraPose && camera->currentState.get() == thirdPerson) {
				thirdPerson->posOffsetExpected = cameraPose->expected;
				thirdPerson->posOffsetActual = cameraPose->actual;
				thirdPerson->targetZoomOffset = cameraPose->target;
				thirdPerson->currentZoomOffset = cameraPose->current;
				thirdPerson->pitchZoomOffset = cameraPose->pitch;
			}
			if (arrivalYaw) {
				Note(std::format("teleport step took {:.1f} ms", Ms(Clock::now() - before)));
				// ID 40744 doesn't keep the angles we queued (it faces the player along the marker);
				// set them now, then let the camera catch up before this frame is drawn instead of
				// showing one frame from where it was left.
				a_player->SetAngle({ a_player->GetAngleX(), 0.0f, *arrivalYaw });
				// The third-person camera eases its own heading towards the player's (currentYaw
				// follows targetYaw). Turned with the player by the trip, the camera started up to
				// 20 degrees behind and swung round over the first frames in the new space: the
				// view jerked right after walking through. Its headings turn with the player too.
				if (cameraPose && camera->currentState.get() == thirdPerson) {
					const float turn = *arrivalYaw - yawBefore;
					thirdPerson->targetYaw = cameraPose->yawTarget + turn;
					thirdPerson->currentYaw = cameraPose->yawCurrent + turn;
				}
				Note(std::format("heading set to {:.1f}, now {:.1f}", RE::rad_to_deg(*arrivalYaw), RE::rad_to_deg(a_player->GetAngleZ())));
				const Perf::Scope arrivalScope("arrival");
				arrivalYaw.reset();
				// Before the space just left is attached below, which forgets them.
				Portal::RemoteCell::HangHandedPersistent();
				// The space just left is attached (and merged, with the doorway passable) before the
				// camera is placed: otherwise the camera, behind the player in that doorway, collides
				// with the building's shell and starts at the player's head for two frames.
				Portal::Manager::EndHoldoff();
				// The camera's limits are the doorway's in the space left. Not every arrival below sets
				// them anew before the camera is placed: a city's two gates stand at nearly the same
				// place, and the first-person camera was held in front of the outer one, from where
				// nothing of the city was drawn for a frame.
				Portal::CameraLimit::ClearPlane();
				Portal::CameraLimit::ClearFirstPersonStop();
				Portal::CameraLimit::ClearMergedRoom();
				const float yaw = a_player->GetAngleZ();
				const RE::NiPoint3 playerFwd{ std::sin(yaw), std::cos(yaw), 0.0f };
				const bool facingForward = arrival && (playerFwd.x * arrival->inward.x + playerFwd.y * arrival->inward.y) > 0.15f;
				const bool splitOutdoors = Portal::Manager::SplitCrossingLoad() && !exactArrival && facingForward && camera && camera->IsInFirstPerson();
				if (auto* cell = a_player->GetParentCell(); cell && !cell->IsInteriorCell()) {
					if (gateMerges && gateKept) {
						Portal::Manager::Update(0.0f);
					} else if (leftExterior && gateKept) {
						// The nine cells round the gate walked through stayed attached as they were
						// (RemoteCell::keepGateSide): the view back takes them in a few frames.
						Note("the cells round the gate left kept attached for the view back");
						Portal::Manager::EndHoldoff(kGateSideHoldoff);
					} else if (leftExterior) {
						// Through a city gate, from one worldspace into another: the engine takes the
						// cells of the worldspace just left half apart (their land's 3D and most
						// buildings are gone, the small things stay), and attached again like that
						// the view back through the gate was a town of floating barrels. Purged from
						// the cell buffer (the console's "pcb"), they load again in full: once the trip's
						// loads are done (Update), and the view back isn't attached before. The player
						// was held in the gate for ~4 s walking back.
						purgeDeadline = Clock::now() + kPurgeWaitMax;
						Portal::Manager::EndHoldoff(std::chrono::duration<float>(kPurgeWaitMax).count() + 1.0f);
					} else if (splitOutdoors) {
						// Split view-back re-attach out of the crossing frame when facing away from the door.
						Note("deferring view-back attach a few frames for smooth crossing");
					} else {
						Portal::Manager::Update(0.0f);
						if (exactArrival) {
							a_player->SetPosition(*exactArrival, true);
							// The camera (below) is placed from the player's head; left where the
							// marker put it until the frame's scene update, the frame of walking out
							// into a room was drawn from the door outside: a frame of bright street.
							a_player->Update3DPosition(true);
							for (const bool firstPerson : { false, true }) {
								if (auto* root = a_player->Get3D(firstPerson)) {
									RE::NiUpdateData update;
									root->Update(update);
								}
							}
							Note(std::format("moved into the merged room at ({:.0f},{:.0f},{:.0f})", exactArrival->x, exactArrival->y, exactArrival->z));
							exactArrival.reset();
							Portal::Manager::Update(0.0f);  // in the room now: its house's passage opened
						}
					}
				} else if (cell && !leftExterior && Portal::Manager::MergeInteriors()) {
					// From one interior into another, the room just left is merged back in now (a few
					// ms: it is still loaded): looking back, the doorway is open on it in the first
					// frame, and the image space is blended across the doorway from that frame on
					// (without the room there, the first frame took this room's alone).
					Portal::Manager::Update(0.0f);
				}
				// The teleport lifts the player onto the far door's threshold and pushes them out of
				// its collision, or sets them down 12 units further in (kArrivalStep): the body jumped
				// in the frame of arrival, seen in third person (out of the Hall of the Elements ~18
				// units forward, 7 aside, 10 up). They are put where they walked to. In the doorway that
				// is short of the far door, behind its plane: the door and what closes the doorway
				// behind it are out of the way first, and their height is held there
				// (Manager::ArrivedThrough). Further in (a merged room is walked into before the trip)
				// they stand on the floor under that place, or where the teleport set them down: it
				// leaves them 10 above a floor they were sent onto exactly, to drop in the next frames.
				if (std::exchange(settleMapped, false)) {
					SetArrivalDoorOpen(true);
					auto        place = *mappedPlace;
					const float depth = (place.x - arrival->center.x) * arrival->inward.x + (place.y - arrival->center.y) * arrival->inward.y;
					if (depth >= arrival->clear) {
						place.z = FloorUnder(a_player->GetParentCell(), place, 64.0f).value_or(a_player->GetPositionZ());
					}
					a_player->SetPosition(place, true);
					Portal::Manager::ArrivedThrough(arrival->door, arrival->center, -arrival->inward, arrival->halfWidth, arrival->halfHeight);
					Note(std::format("put where walked to: ({:.0f},{:.0f},{:.0f}), {:.1f} past the door", place.x, place.y, place.z, depth));
				}
				// The player's 3D at the place of arrival before the camera is placed from its head: left
				// where the teleport put it until the frame's scene update, the first frame in the new
				// space was drawn from behind the player's head, their hair in the picture.
				a_player->Update3DPosition(true);
				for (const bool firstPerson : { false, true }) {
					if (auto* root = a_player->Get3D(firstPerson)) {
						RE::NiUpdateData update;
						root->Update(update);
					}
				}
				// The sky (the sun's and the ambient light's colours) is updated at the start of a
				// frame, before the crossing: the first frame in the new space was lit with the old
				// one's. Into a room from the street, the room was lit by the outdoor sun for a frame.
				{
					static REL::Relocation<void (*)(RE::Sky*, float)> updateSky{ REL::RelocationID(25682, 26229) };
					if (auto* sky = RE::Sky::GetSingleton()) {
						if (leftExterior && !a_player->GetParentCell()->IsInteriorCell()) {
							// The teleport has the exposure start afresh in this update. The view is the one
							// from before the crossing, and it has been adapting to that: coming out of a dark
							// gateway, everything outside was darker from one frame to the next.
							constexpr auto kStartExposureAfresh = static_cast<RE::Sky::Flags>(1 << 8);
							sky->flags.reset(kStartExposureAfresh);
						}
						updateSky(sky, 0.0f);
						auto* scene = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
						auto* sun = scene && scene->GetRuntimeData().sunLight ? scene->GetRuntimeData().sunLight->light.get() : nullptr;
						if (sun) {
							const auto& diffuse = sun->GetLightRuntimeData().diffuse;
							Note(std::format("sky updated: sun ({:.2f},{:.2f},{:.2f})", diffuse.red, diffuse.green, diffuse.blue));
						}
					}
				}
				// Where the player comes out elsewhere than the trip carries them to (in height onto
				// the floor of a merged room; through a city gate wherever the teleport settles them,
				// ID 40744 + 0xD8, + 0x4F0), the camera starts where the carried place puts it and
				// catches up. Through a city gate only in height: the place carried to is inside the
				// far gate, the camera would look at its planks.
				if (mappedPlace) {
					auto jump = *mappedPlace - a_player->GetPosition();
					mappedPlace.reset();
					auto* here = a_player->GetParentCell();
					if (leftExterior && here && !here->IsInteriorCell()) {
						jump.x = jump.y = 0.0f;
					}
					Portal::CameraLimit::Ease(jump, kCameraEaseSeconds);
					Note(std::format("camera eased in from ({:.0f},{:.0f},{:.0f})", jump.x, jump.y, jump.z));
				}
				const auto cameraStart = Clock::now();
				const auto carryTrail = [&] {
					if (trail && camera->IsInFirstPerson()) {
						auto*       firstPerson = static_cast<RE::FirstPersonState*>(camera->currentState.get());
						const float turn = a_player->GetAngleZ() - yawBefore;
						const auto  turned = [c = std::cos(turn), sn = std::sin(turn)](const RE::NiPoint3& a_v) { return RE::NiPoint3{ a_v.x * c + a_v.y * sn, -a_v.x * sn + a_v.y * c, a_v.z }; };
						firstPerson->lastPosition = a_player->GetPosition() + turned(trail->offset);
						firstPerson->lastFrameSpringVelocity = turned(trail->velocity);
					}
				};
				carryTrail();
				RE::PlayerCamera::GetSingleton()->Update();
				carryTrail();  // for the next frame's update: this one took a step of the spring without one of the player's
				// The image space follows the camera; set before the camera had moved (by the
				// Manager::Update above, from the door outside), a room walked out into was drawn for
				// one frame with the outdoors' and flashed white.
				Portal::Manager::UpdateImageSpace();
				Note(std::format("image space blended: {}", Portal::Manager::ToneBlendOn()));
				// Taking the space over, the engine fades its references in (behind a loading screen,
				// unseen): the room or street the player had been looking into faded out and in again.
				Portal::NpcTravel::ShowAtOnce(a_player->GetParentCell(), 2.0f);
				// A walk the bridge is steering would turn the player back towards its old goal.
				FrameHooks::StopWalk("travelled through a door");
				SetArrivalDoorOpen(true);
				// Indoors the view back out isn't needed in the frame of arrival (the camera faces
				// into the room), and attaching the street costs ~15 ms on top of the engine's own
				// ~35 ms for the change of space: a few frames later the two don't add up to one
				// long frame. Unless the street is merged into the room: the street's houses stand
				// around the room then and shade it, and the frames before were lit without them.
				// (Through a city gate the view back waits for the purge, Update.)
				if (deletionsHeld) {
					Portal::Manager::EndHoldoff(3.0f);  // until they are done (EndOfFrameHook)
				} else if (!purgeDeadline) {
					auto* cell = a_player->GetParentCell();
					if (Portal::Manager::SplitCrossingLoad() && facingForward) {
						// Spread view-back re-attach a few frames after crossing so the threshold stays smooth.
						const float delay = (cell && cell->IsInteriorCell()) ? 0.08f : 0.06f;
						Portal::Manager::EndHoldoff(delay);
					} else {
						Portal::Manager::EndHoldoff(cell && cell->IsInteriorCell() && !Portal::Manager::MergeEnabled() ? 0.15f : 0.0f);
					}
				}
				ResetClothPhysics();
				Portal::ParticleTravel::Crossed(crossedBy);
				Portal::ItemTravel::AfterCrossing();
				arrivalFrame = true;
				Note(std::format("camera updated ({:.1f} ms)", Ms(Clock::now() - cameraStart)));
			}
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};
	// Main::Update (ID 36564), the call returning to +0xAC4 (SE: the call at +0x5E8): the wait for
	// the frame's jobs (ID 35409), after the frame has been drawn. A crossing is carried out here, at the very end of the frame it was detected in,
	// rather than at the start of the next one: everything the engine updates once per frame for
	// the space the player is in (sky and ambient, image space, cloth physics, the camera) then
	// runs for the new space before its first frame is drawn. Done at the start of a frame, that
	// first frame was drawn with the old space's lighting.
	// The doorway come out of means nothing in a world the game has since replaced (a save loaded,
	// fast travel, a door taken with its loading screen): measured against it there, the camera was
	// held at the player's head, their body hidden, wherever they stood on the far side of its plane.
	void ForgetArrival()
	{
		std::scoped_lock guard(lock);
		Portal::RemoteCell::ForgetDeferredGrid();
		Portal::RemoteCell::ForgetScriptsToTell();
		deletionsHeld = false;  // a trip with a loading screen, or a load, deletes them itself
		SetArrivalDoorOpen(false);
		arrival.reset();
		pending.reset();
		pendingSet = false;
		exactArrival.reset();
		mappedPlace.reset();
		settleMapped = false;
	}

	// Every trip of the game's own shows its loading screen; a seamless one never does (skipLoadScreen).
	struct LoadingScreenSink : RE::BSTEventSink<RE::MenuOpenCloseEvent>
	{
		RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
		{
			if (a_event->opening && a_event->menuName == RE::LoadingMenu::MENU_NAME) {
				ForgetArrival();
			}
			return RE::BSEventNotifyControl::kContinue;
		}
	};

	struct EndOfFrameHook
	{
		static void Thunk()
		{
			func();
			if (deletionsHeld) {
				RunHeldDeletions();
				Portal::Manager::EndHoldoff();
			}
			if (Portal::RemoteCell::LetGoLargeRefs()) {
				RunHeldDeletions();
			}
			Portal::RemoteCell::TellKept();
			Portal::RemoteCell::StepAtEndOfFrame();
			std::unique_lock guard(lock);
			if (pending) {
				const auto portal = *pending;
				pending.reset();
				pendingSet = false;
				{
					const Perf::Scope scope("crossing begin");
					Begin(portal, pendingLimitsCamera);
				}
				guard.unlock();
				ProcessTeleportHook::Thunk(RE::PlayerCharacter::GetSingleton());
			}
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

}

namespace Portal::Travel
{
	void Install()
	{
		{
			// Unlisted: the way back to the engine detaching (and, through a gate, purging) what is
			// left behind, should keeping it attached turn out to go wrong in someone's game.
			const auto ini = Paths::PluginDirectory() / "SeamlessSkyrim.ini";
			keepStreet = ::GetPrivateProfileIntW(L"Portals", L"bKeepStreetOnEntry", 1, ini.c_str()) != 0;
			keepGate = ::GetPrivateProfileIntW(L"Portals", L"bKeepGateSide", 1, ini.c_str()) != 0;
		}
		if (AgentMode::Enabled()) {
			wchar_t folder[MAX_PATH]{};
			const auto ini = Paths::PluginDirectory() / "SeamlessSkyrim.ini";
			if (::GetPrivateProfileStringW(L"Portals", L"sProfileCrossingsTo", L"", folder, MAX_PATH, ini.c_str()) > 0) {
				profileAllTo = folder;
				std::error_code error;
				std::filesystem::create_directories(profileAllTo, error);
			}
		}
		// The engine's teleport (ID 40438) reads its queue at +0x650 and the valid flag at +0x692 (SE:
		// +0x640, +0x682, and so does AE before 1.6.629; AE before 1.7.99: +0x648, +0x68A);
		// CommonLib's layout must agree, or Begin writes elsewhere.
		auto* player = RE::PlayerCharacter::GetSingleton();
		SEAMLESS_ASSERT(reinterpret_cast<std::uintptr_t>(&player->GetPlayerRuntimeData().queuedTargetLoc.isValid) - reinterpret_cast<std::uintptr_t>(player) == Hooks::Offset<std::uintptr_t>(0x682, 0x682, 0x68A, 0x692));
		REL::Relocation<std::uintptr_t> site{ REL::RelocationID(35565, 36564), REL::Relocate(0x53, 0x6E) };
		Hooks::RequireCall(site.address(), REL::RelocationID(39366, 40438), "travel: teleport");
		Hooks::RedirectCall(ProcessTeleportHook::func, site.address(), ProcessTeleportHook::Thunk);
		REL::Relocation<std::uintptr_t> centerOnCell{ REL::RelocationID(39365, 40437), Hooks::Offset(0x26A, 0x26A, 0x26A, 0x270) };
		Hooks::RequireCall(centerOnCell.address(), REL::RelocationID(39366, 40438), "travel: teleport of coc");
		Hooks::RedirectCall(CenterOnCellTeleportHook::func, centerOnCell.address(), CenterOnCellTeleportHook::Thunk);
		static LoadingScreenSink loadingScreen;
		RE::UI::GetSingleton()->AddEventSink<RE::MenuOpenCloseEvent>(&loadingScreen);
		REL::Relocation<std::uintptr_t> autosave{ REL::RelocationID(39366, 40438), REL::Relocate(0x897, 0x927) };
		Hooks::RequireCall(autosave.address(), REL::RelocationID(34859, 35769), "travel: autosave");
		Hooks::RedirectCall(TravelAutosaveHook::func, autosave.address(), TravelAutosaveHook::Thunk);
		const REL::RelocationID         kWaitForLoads(73972, 75708);
		REL::Relocation<std::uintptr_t> waitForLoads{ REL::RelocationID(39366, 40438), REL::Relocate(0x822, 0x8B2) };
		REL::Relocation<std::uintptr_t> closeLoadScreen{ REL::RelocationID(39366, 40438), REL::Relocate(0x8C3, 0x952) };
		const auto                      requireCall = [](std::uintptr_t a_site, REL::RelocationID a_id) { Hooks::RequireCall(a_site, a_id, std::format("travel: call to ID {}", a_id.id())); };
		requireCall(waitForLoads.address(), kWaitForLoads);
		Hooks::RedirectCall(WaitForLoadsHook::func, waitForLoads.address(), WaitForLoadsHook::Thunk);
		{
			const REL::RelocationID         kWaitForPathing(29619, 30451);
			REL::Relocation<std::uintptr_t> inSite{ REL::RelocationID(13171, 13316), REL::Relocate(0x64F, 0x7E5) };
			requireCall(inSite.address(), kWaitForPathing);
			Hooks::RedirectCall(PathingWaitHook::func, inSite.address(), PathingWaitHook::Thunk);
			// On SE the walk out ends with a jump to it, not a call.
			REL::Relocation<std::uintptr_t> outSite{ REL::RelocationID(13172, 13317), REL::Relocate(0x5FF, 0x781) };
			if (REL::Module::IsAE()) {
				requireCall(outSite.address(), kWaitForPathing);
				Hooks::RedirectCall(PathingWaitHook::func, outSite.address(), PathingWaitHook::Thunk);
			} else {
				const auto* code = reinterpret_cast<const std::uint8_t*>(outSite.address());
				Hooks::Require(code[0] == 0xE9 && outSite.address() + 5 + *reinterpret_cast<const std::int32_t*>(code + 1) == kWaitForPathing.address(), outSite.address(),
					std::format("travel: jump to ID {}", kWaitForPathing.id()));
				PathingWaitHook::func = SKSE::GetTrampoline().write_branch<5>(outSite.address(), PathingWaitHook::Thunk);
			}
		}
		for (const auto offset : REL::Relocate(std::array{ 0x544, 0x579 }, std::array{ 0x6CB, 0x700 })) {
			REL::Relocation<std::uintptr_t> interiorWait{ REL::RelocationID(13171, 13316), offset };
			requireCall(interiorWait.address(), kWaitForLoads);
			Hooks::RedirectCall(InteriorLoadWaitHook::func, interiorWait.address(), InteriorLoadWaitHook::Thunk);
		}
		for (const auto offset : REL::Relocate(std::array{ 0x402, 0x437 }, std::array{ 0x4A0, 0x4D5 })) {
			REL::Relocation<std::uintptr_t> gridWait{ REL::RelocationID(13172, 13317), offset };
			requireCall(gridWait.address(), kWaitForLoads);
			Hooks::RedirectCall(GridLoadWaitHook::func, gridWait.address(), GridLoadWaitHook::Thunk);
		}
		const REL::RelocationID         kAnimateCells(13151, 13291);
		REL::Relocation<std::uintptr_t> animateInTeleport{ REL::RelocationID(39657, 40744), 0x72C };
		REL::Relocation<std::uintptr_t> animateAfterTeleport{ REL::RelocationID(39366, 40438), REL::Relocate(0x886, 0x916) };
		requireCall(animateInTeleport.address(), kAnimateCells);
		requireCall(animateAfterTeleport.address(), kAnimateCells);
		Hooks::RedirectCall(AnimateCellsHook::teleport, animateInTeleport.address(), AnimateCellsHook::Teleport);
		Hooks::RedirectCall(AnimateCellsHook::afterTeleport, animateAfterTeleport.address(), AnimateCellsHook::AfterTeleport);
		REL::Relocation<std::uintptr_t> collector{ RE::GarbageCollector::VTABLE[0] };
		Hooks::RedirectVfunc(DeletionsHook::func, collector.address(), 0x1, DeletionsHook::Thunk);
		requireCall(closeLoadScreen.address(), REL::RelocationID(13214, 13363));
		Hooks::RedirectCall(CloseLoadScreenHook::func, closeLoadScreen.address(), CloseLoadScreenHook::Thunk);
		REL::Relocation<std::uintptr_t> closeAfterLoad{ REL::RelocationID(34870, 35780), REL::Relocate(0xB5, 0xBF) };
		requireCall(closeAfterLoad.address(), REL::RelocationID(13214, 13363));
		Hooks::RedirectCall(CloseLoadScreenAfterLoadHook::func, closeAfterLoad.address(), CloseLoadScreenAfterLoadHook::Thunk);
		REL::Relocation<std::uintptr_t> endOfFrame{ REL::RelocationID(35565, 36564), Hooks::Offset(0x5E8, 0xAA8, 0xAAD, 0xABF) };
		requireCall(endOfFrame.address(), REL::RelocationID(34554, 35409));
		Hooks::RedirectCall(EndOfFrameHook::func, endOfFrame.address(), EndOfFrameHook::Thunk);
		const REL::RelocationID         kUpdateLights(99701, 106335);
		REL::Relocation<std::uintptr_t> teleportLights{ REL::RelocationID(39657, 40744), REL::Relocate(0x3DC, 0x3D2) };
		REL::Relocation<std::uintptr_t> frameLights{ REL::RelocationID(99703, 106337), REL::Relocate(0x2B, 0x2B) };
		requireCall(teleportLights.address(), kUpdateLights);
		requireCall(frameLights.address(), kUpdateLights);
		Hooks::RedirectCall(TeleportLightsHook::func, teleportLights.address(), TeleportLightsHook::Thunk);
		Hooks::RedirectCall(FrameLightsHook::func, frameLights.address(), FrameLightsHook::Thunk);
		REL::Relocation<std::uintptr_t> extraFrame{ REL::RelocationID(13171, 13316), REL::Relocate(0x24C, 0x273) };
		requireCall(extraFrame.address(), REL::RelocationID(35556, 36555));
		Hooks::RedirectCall(ExtraFrameHook::func, extraFrame.address(), ExtraFrameHook::Thunk);
	}

	bool Crossing()
	{
		return seamlessTeleport;
	}

	bool ArrivalFramePending()
	{
		return arrivalFrame.load();
	}

	bool CrossingPending()
	{
		return pendingSet.load();
	}

	bool ConsumeArrivalFrame()
	{
		return arrivalFrame.exchange(false);
	}

	RE::FormID ArrivalDoor()
	{
		std::scoped_lock guard(lock);
		return arrival ? arrival->door : 0;
	}

	json SetOptions(const json& a_options)
	{
		skipLoadWait = a_options.value("skipLoadWait", skipLoadWait);
		skipLoadScreenClose = a_options.value("skipLoadScreenClose", skipLoadScreenClose);
		skipExtraFrame = a_options.value("skipExtraFrame", skipExtraFrame);
		spreadLights = a_options.value("spreadLights", spreadLights);
		deferDeletions = a_options.value("deferDeletions", deferDeletions);
		keepStreet = a_options.value("keepStreet", keepStreet);
		keepGate = a_options.value("keepGate", keepGate);
		Portal::RemoteCell::keepInterior = a_options.value("keepInterior", Portal::RemoteCell::keepInterior);
		Portal::moveBodies = a_options.value("moveBodies", Portal::moveBodies);
		Portal::skipAttached = a_options.value("skipAttached", Portal::skipAttached);
		moveLights = a_options.value("moveLights", moveLights);
		Portal::CullingProcess::SetFast(a_options.value("fastCulling", Portal::CullingProcess::Fast()));
		Portal::RemoteCell::deferGrid = a_options.value("deferGrid", Portal::RemoteCell::deferGrid);
		Portal::RemoteCell::spreadDetach = a_options.value("spreadDetach", Portal::RemoteCell::spreadDetach);
		Portal::RemoteCell::moveLights = moveLights;
		return { { "skipLoadWait", skipLoadWait }, { "skipLoadScreenClose", skipLoadScreenClose }, { "skipExtraFrame", skipExtraFrame },
			{ "spreadLights", spreadLights }, { "deferDeletions", deferDeletions }, { "keepStreet", keepStreet }, { "keepGate", keepGate }, { "moveLights", moveLights }, { "keepInterior", Portal::RemoteCell::keepInterior }, { "moveBodies", Portal::moveBodies },
			{ "skipAttached", Portal::skipAttached }, { "fastCulling", Portal::CullingProcess::Fast() }, { "deferGrid", Portal::RemoteCell::deferGrid }, { "spreadDetach", Portal::RemoteCell::spreadDetach } };
	}

	void ThroughDoorTo(RE::TESObjectREFR* a_door, const RE::NiPoint3& a_position, float a_yaw)
	{
		auto* base = a_door && a_door->GetBaseObject() ? a_door->GetBaseObject()->As<RE::TESObjectDOOR>() : nullptr;
		SEAMLESS_ASSERT(base);
		REL::Relocation<void (*)(RE::TESObjectDOOR*, RE::RefHandle*)> teleportThroughDoor{ REL::RelocationID(17523, 17924) };
		RE::RefHandle handle = a_door->GetHandle().native_handle();
		auto&         queued = RE::PlayerCharacter::GetSingleton()->GetPlayerRuntimeData().queuedTargetLoc;
		teleportThroughDoor(base, &handle);
		SEAMLESS_ASSERT(queued.isValid);
		queued.location = a_position;
		queued.angle = { 0.0f, 0.0f, a_yaw };
		logger::info("travel: after loading, through door {:08X} to ({:.0f},{:.0f},{:.0f})", a_door->GetFormID(), a_position.x, a_position.y, a_position.z);
	}

	void ThroughDoor(RE::TESObjectREFR* a_door)
	{
		auto* base = a_door->GetBaseObject()->As<RE::TESObjectDOOR>();
		SEAMLESS_ASSERT(base);
		REL::Relocation<void (*)(RE::TESObjectDOOR*, RE::RefHandle*)> teleportThroughDoor{ REL::RelocationID(17523, 17924) };
		RE::RefHandle handle = a_door->GetHandle().native_handle();
		teleportThroughDoor(base, &handle);
		SEAMLESS_ASSERT(RE::PlayerCharacter::GetSingleton()->GetPlayerRuntimeData().queuedTargetLoc.isValid);
	}

	void Request(const Manager::Active& a_portal, bool a_limitCamera, float a_cameraFloor, bool a_exact)
	{
		std::scoped_lock guard(lock);
		pending = a_portal;
		pendingSet = true;
		pendingLimitsCamera = a_limitCamera;
		pendingCameraFloor = a_cameraFloor;
		pendingExact = a_exact;
	}

	void Update()
	{
		Sampler::SetMainThread();
		std::scoped_lock guard(lock);
		Portal::RemoteCell::AttachDeferredGrid(false);
		Portal::RemoteCell::DetachLeaving(false);
		Portal::RemoteCell::TellScriptsPending();
		if (purgeDeadline && (!LoadsPending() || Clock::now() >= *purgeDeadline)) {
			const bool timedOut = Clock::now() >= *purgeDeadline;
			purgeDeadline.reset();
			RE::TES::GetSingleton()->PurgeBufferedCells();
			Portal::Manager::EndHoldoff();
			Note(std::format("cells of the worldspace left purged{}", timedOut ? " (loads still pending)" : ""));
		}
		if (!trace.running) {
			return;
		}
		const auto now = Clock::now();
		const auto frameMs = Ms(now - trace.lastFrame);
		trace.lastFrame = now;
		++trace.frames;
		trace.worstFrameMs = std::max(trace.worstFrameMs, frameMs);
		if (lastMetrics.valid && lastMetrics.door == trace.door) {
			lastMetrics.worstFrameMs = std::max(lastMetrics.worstFrameMs, trace.worstFrameMs);
		}
		auto*      player = RE::PlayerCharacter::GetSingleton();
		auto*      cell = player->GetParentCell();
		const auto menus = OpenMenus();
		if (frameMs > 40.0 || *loadScreenUp || !menus.empty()) {
			Note(std::format("frame {} took {:.1f} ms, load screen flag {}, menus: {}", trace.frames, frameMs, *loadScreenUp, menus));
		}
		if (trace.arrivedMs < 0.0 && cell && cell->GetFormID() != trace.fromCell) {
			trace.arrivedMs = Ms(now - trace.start);
			lastMetrics = { true, trace.door, trace.arrivedMs, trace.worstFrameMs };
			const auto pos = player->GetPosition();
			Note(std::format("arrived in {} at ({:.0f},{:.0f},{:.0f}) yaw {:.1f}", Probe::DescribeCell(cell), pos.x, pos.y, pos.z, RE::rad_to_deg(player->GetAngleZ())));
		}
		if (Ms(now - trace.start) > 3000.0) {
			trace.running = false;
			if (trace.arrivedMs >= 0.0) {
				lastMetrics = { true, trace.door, trace.arrivedMs, trace.worstFrameMs };
			}
			lastResult = {
				{ "door", std::format("{:08X}", trace.door) },
				{ "arrivedMs", trace.arrivedMs },
				{ "frames", trace.frames },
				{ "worstFrameMs", trace.worstFrameMs },
				{ "events", trace.events },
			};
			Note(std::format("trace done: arrived after {:.1f} ms, worst frame {:.1f} ms", trace.arrivedMs, trace.worstFrameMs));
		}
	}

	std::optional<float> CameraLimit()
	{
		std::scoped_lock guard(lock);
		if (!arrival) {
			return std::nullopt;
		}
		auto*       player = RE::PlayerCharacter::GetSingleton();
		const auto  offset = player->GetPosition() - arrival->center;
		const float depth = offset.x * arrival->inward.x + offset.y * arrival->inward.y;  // > 0: inside
		if (depth > 400.0f || Clock::now() - arrival->at > std::chrono::seconds(20)) {
			SetArrivalDoorOpen(false);
			arrival.reset();
			return std::nullopt;
		}
		// Out of the door's way, or turning back to it, the player gets its collision back, and the
		// door is drawn again. Walkable until the portal back through it was ready (up to seconds
		// outdoors, where the view back waits for the purge), the player could turn round and walk
		// back through: past a city gate into the street worldspace's low-detail copy of the city,
		// left there with no crossing back. Hidden as long, a door walked out of stood open with no
		// leaves in it. Turning back while still touching it, the player is pushed out of it on the
		// side they stand on, the one they came out on.
		if (arrivalDoor.door) {
			if (!arrival->firstDepth) {
				arrival->firstDepth = depth;  // the hold begins with the teleport, not with the request
			}
			constexpr float kTurnedBack = 4.0f;
			if (depth >= arrival->clear || depth < *arrival->firstDepth - kTurnedBack) {
				SetArrivalDoorOpen(false);
			}
		}
		// Once the portal back out through it is ready (drawn or merged), the door is held swung
		// open by the portal: hidden on top of that, the room's doorway had no door at all from
		// inside for as long as the player stayed near it.
		if (arrivalDoor.door) {
			if (const auto ready = Portal::Manager::ReadyPortal(); ready && ready->sourceDoor == arrival->door) {
				SetArrivalDoorOpen(false);
			}
		}
		if (!arrival->limitCamera) {
			return std::nullopt;
		}
		// Let out again as the player walks away from the doorway (see PortalManager's pull-in).
		// Only until the doorway behind is shown again: from then on the portal's own camera stop
		// (CameraLimit::SetPlane) keeps the camera on this side of it, or, merged, the camera
		// collides with the space behind (CameraLimit::SetMergedRoom). Held by depth alone, the
		// camera stayed at the player's head in a small room for as long as they stood near the
		// door (up to 20 s, then jumped out); it is let out at a steady pace instead.
		const float held = std::max(arrival->cameraFloor, depth - kArrivalStep);
		if (!arrival->released && Portal::Manager::ReadyPortal()) {
			arrival->released = Clock::now();
		}
		if (!arrival->released) {
			return held;
		}
		constexpr float kLetOutPerSecond = 500.0f;
		const float     let = held + kLetOutPerSecond * std::chrono::duration<float>(Clock::now() - *arrival->released).count();
		if (let > 1000.0f) {
			arrival->limitCamera = false;
			return std::nullopt;
		}
		return let;
	}

	void ForgetTrip()
	{
		std::scoped_lock guard(lock);
		ForgetArrival();
		// The cells it was to purge are gone with the game they were loaded in; left to run, it
		// ended the holdoff that keeps the loaded game's first frames free of attaches.
		purgeDeadline.reset();
	}

	void ProfileNext(const std::filesystem::path& a_file, bool a_allThreads)
	{
		std::scoped_lock guard(lock);
		profileFile = a_file;
		profileAllThreads = a_allThreads;
	}

	LastCrossingMetrics LastMetrics()
	{
		std::scoped_lock guard(lock);
		return lastMetrics;
	}

	json Status()
	{
		std::scoped_lock guard(lock);
		return { { "running", trace.running }, { "pending", pending.has_value() }, { "last", lastResult } };
	}
}
