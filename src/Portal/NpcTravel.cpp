#include "Portal/NpcTravel.h"

#include "Portal/DoorLanes.h"
#include "Portal/DoorPair.h"
#include "Portal/DoorUse.h"
#include "Portal/RemoteCell.h"

#include "Bridge/FrameHooks.h"
#include "Hooks.h"

namespace
{
	// An NPC whose path reaches a door first plays the activate action aimed at it (stops, reaches
	// for the handle) and opens the door only when that animation says so; when no such idle starts,
	// the engine opens the door at once. Through a doorway standing open there is no handle to reach
	// for, so no idle starts; a shut one opens as the NPC reaches for it (DoorUse), as a door does.
	struct DoorIdleHook
	{
		static bool Thunk(RE::AIProcess* a_process, RE::Actor* a_actor, std::uint32_t a_action, RE::TESBoundObject* a_object, RE::TESObjectREFR* a_door)
		{
			if (a_door && Portal::DoorUse::StandsOpen(a_door->GetFormID())) {
				logger::info("portal: {} goes through the open door {:08X} without reaching for it", a_actor ? a_actor->GetDisplayFullName() : "?", a_door->GetFormID());
				return false;
			}
			if (a_door) {
				Portal::DoorUse::NoteActorUse(a_door->GetFormID());
			}
			return func(a_process, a_actor, a_action, a_object, a_door);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// One NPC going through a load door takes everyone along whose path leads through it and who is
	// within 250 units: behind a loading screen nobody sees them skip the way. Through an open
	// doorway each walks up to it, instead of two or three setting off across it at once.
	struct TakeAlongHook
	{
		static void Thunk(RE::ProcessLists* a_lists, RE::TESObjectREFR* a_door)
		{
			if (!Portal::DoorUse::StandsOpen(a_door->GetFormID())) {
				func(a_lists, a_door);
			}
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// The NPCs being walked through a doorway (UpdateWalks) and their pace. The animation graph's
	// Speed isn't a variable anyone sets: each graph update pulls it from the actor's movement
	// through a channel (ActorSpeedChannel), and the AI stands still meanwhile, so the NPC slid
	// through the doorway with its legs still, whatever was written into Speed.
	std::mutex                                pacedLock;
	std::vector<std::pair<RE::Actor*, float>> paced;  // under pacedLock
	// Asked before the lock is taken: every actor's graph comes by each frame, on all the job
	// threads at once, and mostly nobody is being walked.
	std::atomic<bool> anyPaced = false;

	struct SpeedChannelHook
	{
		static void Thunk(RE::BSAnimationGraphChannel* a_this, bool a_arg)
		{
			func(a_this, a_arg);
			if (!anyPaced.load(std::memory_order_relaxed)) {
				return;
			}
			auto*            actor = *reinterpret_cast<RE::Actor**>(reinterpret_cast<std::uintptr_t>(a_this) + 0x28);  // set by its constructor (ID 37984)
			std::scoped_lock lock(pacedLock);
			if (const auto it = std::ranges::find(paced, actor, &std::pair<RE::Actor*, float>::first); it != paced.end()) {
				a_this->value = std::bit_cast<std::uint32_t>(it->second);
			}
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// Someone in the air as they are moved to another space keeps the height they were falling from,
	// in the old space's coordinates (ENGINE.md, Fall damage): from a room at z 68 into Whiterun at
	// -3400, landing kills. The engine forgets it for the player at a door, not for an NPC, whom it
	// never moves with both sides loaded. A safeguard: every NPC seen going through a door had its
	// feet on the ground, where the height is taken anew before the next fall.
	struct MoveHavokHook
	{
		static void Thunk(RE::Character* a_actor, bool a_forceRec)
		{
			auto*       controller = a_actor->GetCharController();
			const auto* before = controller ? controller->GetHavokWorld() : nullptr;
			func(a_actor, a_forceRec);
			if (controller && controller->GetHavokWorld() != before) {
				controller->fallStartHeight = 0.0f;  // none, to the engine
				controller->flags.reset(RE::CHARACTER_FLAGS::kHitDamage);
			}
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	struct Seen
	{
		RE::FormID   space;  // the door (in the player's space) of the space behind it that it was in; 0: none
		RE::NiPoint3 position;
		float        heading;
		float        speed;  // the animation graph's Speed: its pace, walking or running
	};

	std::unordered_map<RE::FormID, Seen> lastFrame;
	// The door pairs lastFrame's spaces are told by. After the player's own crossing each pair is
	// the other way round and everyone has "changed sides": only the two spaces' coordinates lying
	// far apart kept them from being carried through the door.
	std::vector<std::uint64_t>           lastFrameDoors;
	std::uint32_t                        carried = 0;
	std::string                          lastCarried = "none";

	// Only NPCs that were at the door count: anything else that changes space (a script moving
	// someone, a follower catching up) is none of our business.
	constexpr float kDoorRange = 200.0f;
	// To the opening, not to its middle: a city gate's is as high above the ground as this range, and
	// nobody was ever walked through one, only put on the marker behind it.
	float DistanceToOpening(const Portal::Doors::Mapping& a_mapping, const RE::NiPoint3& a_source)
	{
		const auto at = Portal::Doors::Locate(a_mapping, a_source);
		return RE::NiPoint3{ at.depth, at.side - std::clamp(at.side, -a_mapping.halfWidth, a_mapping.halfWidth), at.up - std::clamp(at.up, 0.0f, 2.0f * a_mapping.halfHeight) }.Length();
	}
	// The engine puts whoever goes through a door on the marker behind it. Someone a script moved away
	// from in front of the door is wherever it wanted them: walked through all the same, they were
	// back at the door.
	constexpr float kAtMarker = 100.0f;
	// And those sent through a door this frame (Sight), from farther off: they appeared behind it.
	std::vector<RE::FormID> expected;

	// An NPC using a load door stops a good metre in front of it, reaches for the door, and is put
	// at the marker behind it: in an open doorway that is a pause and then a jump of a metre and
	// a half. After the engine's transition the NPC is put back where it stood (as seen through
	// the doorway) and walked the rest of the way by us, in a straight line through the doorway.
	struct Walk
	{
		RE::ActorHandle actor;
		RE::FormID      door;  // in the player's space
		RE::NiPoint3    from, to;
		float           heading;
		float           gravity;
		std::chrono::steady_clock::time_point began;
		bool            wentIn = false;
		float           crossAt = 0.0f;  // fraction of the way at which the door plane is passed
		bool            crossed = false;
		bool            driven = false;  // moved by us, because it didn't walk by itself
		float           speed;  // units per second, and the animation graph's Speed meanwhile
		bool            held = false;  // its movement is taken from its AI meanwhile (HoldMovement)
		const RE::TESForm* space = nullptr;  // the side it is walked on
	};
	std::vector<Walk> walks;

	// Each NPC carried through, for a few seconds after its walk: logged if it drops well below
	// where the walk ended (route checks look for "fell").
	struct Arrival
	{
		RE::ActorHandle                       actor;
		RE::FormID                            door;
		std::optional<float>                  z;  // where the walk ended
		float                                 lowest = 0.0f;
		std::chrono::steady_clock::time_point until;
	};
	std::vector<Arrival> arrivals;
	constexpr float      kFallen = 40.0f;

	bool Walking(RE::Actor* a_actor)
	{
		return std::ranges::any_of(walks, [&](const Walk& a_walk) { return a_walk.actor.get().get() == a_actor; });
	}

	// An interior is its cell, the outdoors its worldspace.
	const RE::TESForm* SpaceOf(const RE::TESObjectCELL* a_cell)
	{
		return a_cell->IsInteriorCell() ? static_cast<const RE::TESForm*>(a_cell) : a_cell->GetRuntimeData().worldSpace;
	}

	void WatchArrivals()
	{
		const auto now = std::chrono::steady_clock::now();
		std::erase_if(arrivals, [&](Arrival& a_arrival) {
			auto actor = a_arrival.actor.get();
			if (!actor || !actor->Get3D()) {
				return true;
			}
			if (Walking(actor.get())) {
				return false;
			}
			const float z = actor->GetPositionZ();
			if (!a_arrival.z) {
				a_arrival.z = a_arrival.lowest = z;
				a_arrival.until = now + std::chrono::seconds(3);
			}
			a_arrival.lowest = std::min(a_arrival.lowest, z);
			if (now < a_arrival.until) {
				return false;
			}
			if (*a_arrival.z - a_arrival.lowest > kFallen) {
				logger::info("portal: {} fell {:.0f} units after it was carried through the door {:08X}", actor->GetDisplayFullName(), *a_arrival.z - a_arrival.lowest, a_arrival.door);
			}
			return true;
		});
	}

	// The engine fades an NPC out in front of a load door (half a second, standing still), moves
	// it when it has gone, and fades it in again behind the door: with the doorway open, someone
	// dissolving on the porch and forming again inside. The fade-out is cut short (the move then
	// follows at once), the fade-in is cancelled, and around their passage these actors are drawn
	// fully opaque whatever the engine's fade says.
	std::unordered_map<RE::FormID, std::chrono::steady_clock::time_point> keptVisible;

	void KeepVisible(RE::Actor* a_actor)
	{
		keptVisible[a_actor->GetFormID()] = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
	}

	void UpdateVisible()
	{
		const auto now = std::chrono::steady_clock::now();
		std::erase_if(keptVisible, [&](const auto& a_entry) {
			auto* actor = RE::TESForm::LookupByID<RE::Actor>(a_entry.first);
			auto* object = actor ? actor->Get3D() : nullptr;
			if (now > a_entry.second) {
				return true;
			}
			if (!object) {
				return false;
			}
			auto* process = actor->GetActorRuntimeData().currentProcess;
			if (auto* high = process ? process->high : nullptr; high && (high->fadeState == RE::HighProcessData::FADE_STATE::kTeleportIn || high->fadeState == RE::HighProcessData::FADE_STATE::kIn)) {
				high->fadeState = RE::HighProcessData::FADE_STATE::kNormal;
				high->fadeAlpha = 1.0f;
			}
			actor->SetAlpha(1.0f);
			RE::BSVisit::TraverseScenegraphObjects(object, [](RE::NiAVObject* a_object) {
				if (auto* fade = a_object->AsFadeNode()) {
					fade->GetRuntimeData().currentFade = 1.0f;
				}
				return RE::BSVisit::BSVisitControl::kContinue;
			});
			return false;
		});
	}
	constexpr float   kWalkSpeed = 90.0f;

	// The AI of an NPC in a fight doesn't stand still for the walk as any other's does: it went on
	// moving the NPC along its own path, and for the walk's quarter second the NPC was drawn at
	// either place in turn (a bandit coming out after the player, flickering between the doorway
	// and the room). A fighter's movement is taken from its AI meanwhile, the way a script's
	// SetPlayerControls does (SetDontMove's flag, kMovementBlocked, doesn't stop it).
	void HoldMovement(RE::Actor* a_actor, bool a_held)
	{
		auto* controller = a_actor->GetActorRuntimeData().movementController.get();
		a_held ? controller->SetControlsDriven() : controller->SetAIDriven();
	}

	void EndWalk(Walk& a_walk, RE::Actor* a_actor)
	{
		if (a_actor) {
			if (a_walk.held) {
				HoldMovement(a_actor, false);
			}
			a_actor->NotifyAnimationGraph("moveStop");
			// After being held on the walk, the AI left the NPC standing on the marker for one to two
			// seconds (the next one through the door walked into it); with its package evaluated
			// now, it mostly walks on within about 0.1 s.
			a_actor->EvaluatePackage(true, false);
		}
		if (auto* controller = a_actor ? a_actor->GetCharController() : nullptr) {
			controller->gravity = a_walk.gravity;
		}
	}

	// Someone outdoors: where they last had ground under them, and whether they ever had.
	struct Footing
	{
		RE::NiPoint3 place;
		bool         found = false;
		bool         held = false;
	};
	std::unordered_map<RE::FormID, Footing> footings;
	std::uint32_t                           heldNow = 0, heldEver = 0;

	// Far more than a step or a stair, far less than a fall that hurts (300).
	constexpr float kFooting = 100.0f;
	// So deep a drop is one the engine's own ways lead down (140 units off a scaffold in Fort
	// Greymoor's yard, where whoever ran after the player was set back at its edge again and again).
	// Not the 260 down from a floor that isn't there yet (see KeepOnGround).
	constexpr float kLedge = 200.0f;

	bool HasGround(RE::Actor* a_actor, RE::bhkWorld* a_world, const RE::NiPoint3& a_at, float a_depth)
	{
		const float         scale = RE::bhkWorld::GetWorldScale();
		RE::BSReadLockGuard lock(a_world->worldLock);
		const auto         below = [&](float a_x, float a_y) {
			RE::bhkPickData pick;
			pick.rayInput.from = RE::hkVector4(a_x * scale, a_y * scale, (a_at.z + 50.0f) * scale, 0.0f);
			pick.rayInput.to = RE::hkVector4(a_x * scale, a_y * scale, (a_at.z - a_depth) * scale, 0.0f);
			// Their own group, or the ray ends on their own body.
			a_actor->GetCharController()->GetCollisionFilterInfo(pick.rayInput.filterInfo);
			pick.rayInput.filterInfo.SetCollisionLayer(RE::COL_LAYER::kCharController);
			return a_world->PickObject(pick) && pick.rayOutput.HasHit();
		};
		// As far out as a body is wide: between two boards of a stair there is nothing under their
		// middle, and a guard on the stairs outside Riften was set back at the same gap every frame.
		constexpr float kReach = 32.0f;
		return below(a_at.x, a_at.y) || below(a_at.x + kReach, a_at.y) || below(a_at.x - kReach, a_at.y) || below(a_at.x, a_at.y + kReach) || below(a_at.x, a_at.y - kReach);
	}

	void UpdateWalks()
	{
		std::erase_if(walks, [](Walk& a_walk) {
			auto        actor = a_walk.actor.get();
			const auto  path = a_walk.to - a_walk.from;
			const float distance = std::max(path.Length(), 1.0f);
			const float elapsed = std::chrono::duration<float>(std::chrono::steady_clock::now() - a_walk.began).count();
			float       done = 1.0f;
			// Killed, knocked down, paralysed: its body has fallen where it was, and the walk's end
			// would have put a corpse standing past the door, or dragged a ragdoll along by its root.
			// IsInRagdollState is the engine's own test (knock state, unconscious, dead).
			if (actor && (actor->IsDead() || actor->IsInRagdollState())) {
				Portal::Manager::RefreshMergedShapes(a_walk.door);
				if (auto* controller = actor->GetCharController()) {
					controller->gravity = a_walk.gravity;
				}
				if (a_walk.held) {
					HoldMovement(actor.get(), false);
				}
				logger::info("portal: {} left normal movement in the doorway of {:08X}; its walk through ended where it is", actor->GetDisplayFullName(), a_walk.door);
				return true;
			}
			// Through the door again before the walk was over (a fighter after someone who went back):
			// the walk's places are the other side's, and moved on along it the NPC ended up at this
			// side's coordinates there, cells away. Update sees the new crossing and walks that.
			if (auto* cell = actor ? actor->GetParentCell() : nullptr; cell && SpaceOf(cell) != a_walk.space) {
				if (auto* controller = actor->GetCharController()) {
					controller->gravity = a_walk.gravity;
				}
				if (a_walk.held) {
					HoldMovement(actor.get(), false);
				}
				return true;
			}
			if (actor && actor->Get3D()) {
				// Left to itself the NPC doesn't walk this stretch (measured: 0% of the way in half a
				// second; there is no navmesh short of a doorway, and coming out it stands inside
				// the building's collision), so it is moved, at walking pace.
				a_walk.driven = true;
				done = elapsed * a_walk.speed / distance;
			}
			if (done >= 1.0f) {
				Portal::Manager::RefreshMergedShapes(a_walk.door);
				if (actor && a_walk.driven) {
					actor->SetPosition(a_walk.to, true);
				}
				EndWalk(a_walk, actor.get());
				return true;
			}
			if (!a_walk.crossed && done >= a_walk.crossAt) {
				a_walk.crossed = true;
				Portal::Manager::RefreshMergedShapes(a_walk.door);
			}
			actor->SetPosition(a_walk.from + path * done, true);
			actor->SetHeading(a_walk.heading);
			// Short of the doorway there is no floor on the new side.
			if (auto* controller = actor->GetCharController()) {
				controller->gravity = 0.0f;
				controller->fallTime = 0.0f;
				RE::hkVector4 velocity;
				controller->GetLinearVelocityImpl(velocity);
				if (velocity.quad.m128_f32[2] < 0.0f) {
					velocity.quad.m128_f32[2] = 0.0f;
					controller->SetLinearVelocityImpl(velocity);
				}
			}
			return false;
		});
		WatchArrivals();
		std::scoped_lock lock(pacedLock);
		paced.clear();
		for (auto& walk : walks) {
			if (auto actor = walk.actor.get()) {
				paced.emplace_back(actor.get(), walk.speed);
			}
		}
		anyPaced = !paced.empty();
	}
}

namespace Portal::NpcTravel
{
	void Install()
	{
		REL::Relocation<std::uintptr_t> speedChannel{ RE::VTABLE_BSTAnimationGraphDataChannel_Actor_float_ActorSpeedChannel_[0] };
		Hooks::RedirectVfunc(SpeedChannelHook::func, speedChannel.address(), 0x1, SpeedChannelHook::Thunk);
		REL::Relocation<std::uintptr_t> character{ RE::VTABLE_Character[0] };
		Hooks::RedirectVfunc(MoveHavokHook::func, character.address(), 0x85, MoveHavokHook::Thunk);
		// MovementMessageActivateDoor's handler, its call that starts the activate idle at the door.
		REL::Relocation<std::uintptr_t> site{ REL::RelocationID(36854, 37878), REL::Relocate(0x1A3, 0x1AA) };
		Hooks::RequireCall(site.address(), REL::RelocationID(38289, 39255), "npc travel: door idle");
		Hooks::RedirectCall(DoorIdleHook::func, site.address(), DoorIdleHook::Thunk);
		// TESObjectDOOR::HandleOpen, its call for the others on their way through the door.
		REL::Relocation<std::uintptr_t> others{ REL::RelocationID(17525, 17926), 0x122 };
		Hooks::RequireCall(others.address(), REL::RelocationID(40398, 41412), "npc travel: the others at a door");
		Hooks::RedirectCall(TakeAlongHook::func, others.address(), TakeAlongHook::Thunk);
	}

	bool Walking(RE::Actor* a_actor) { return ::Walking(a_actor); }

	void Expect(RE::Actor* a_actor) { expected.push_back(a_actor->GetFormID()); }

	// The street seen from indoors is nine cells, and its physics run with most of its people on
	// ground (RemoteCell::GroundUnderStreet): the rest stood on something recorded in a cell beyond
	// (Whiterun's upper district, 0002E1D7) and fell, to their death from 300 units up. Walked out,
	// the wait for the grid to load is skipped, and people came in before their floor.
	// Someone who had ground outdoors is left alone from then on, to jump or be thrown off a cliff.
	// From indoors the floor ends where the nine cells do: looked at for as long as they are shown.
	void KeepOnGround(const std::vector<RE::TESObjectCELL*>& a_shown)
	{
		std::unordered_map<RE::FormID, Footing> now;
		heldNow = 0;
		for (auto& handle : RE::ProcessLists::GetSingleton()->highActorHandles) {
			auto  actor = handle.get();
			auto* cell = actor ? actor->GetParentCell() : nullptr;
			if (!cell || cell->IsInteriorCell() || actor->IsPlayerRef() || !actor->Get3D() || !actor->GetCharController() || !cell->GetbhkWorld() ||
				actor->IsDead() || actor->IsInRagdollState() || actor->IsOnMount() || actor->IsInWater() || actor->GetRace()->data.flags.any(RE::RACE_DATA::Flag::kFlies) ||
				actor->AsActorState()->GetSitSleepState() != RE::SIT_SLEEP_STATE::kNormal || ::Walking(actor.get())) {
				continue;
			}
			const auto id = actor->GetFormID();
			const auto known = footings.find(id);
			auto&      footing = now[id];
			footing = known != footings.end() ? known->second : Footing{ actor->GetPosition() };
			const bool shown = std::ranges::find(a_shown, cell) != a_shown.end();
			if (footing.found && !footing.held && !shown) {
				continue;
			}
			const auto at = footing.held ? footing.place : actor->GetPosition();
			if (HasGround(actor.get(), cell->GetbhkWorld(), at, footing.found ? kLedge : kFooting)) {
				footing = { at, true, false };
				continue;
			}
			if (!footing.held) {
				footing.held = true;
				++heldEver;
				logger::info("portal: no ground under {:08X} '{}' at ({:.0f},{:.0f},{:.0f}) yet; kept there", id, actor->GetDisplayFullName(), footing.place.x, footing.place.y, footing.place.z);
			}
			++heldNow;
			actor->SetPosition(footing.place, true);
		}
		footings = std::move(now);
	}

	void Reset()
	{
		DoorLanes::Begin();
		DoorLanes::End();
		UpdateWalks();
		UpdateVisible();
		lastFrame.clear();
		expected.clear();
	}

	// Cells whose references the engine fades in, shown at once until then (ShowAtOnce): the one
	// the player just walked into, the street just loaded behind a door. By ID: a trip to another
	// worldspace meanwhile (fast travel) frees the exterior ones.
	std::vector<std::pair<RE::FormID, std::chrono::steady_clock::time_point>> shownCells;

	void Forget()
	{
		shownCells.clear();
		walks.clear();
		footings.clear();
		arrivals.clear();
		lastFrame.clear();
		lastFrameDoors.clear();
		std::scoped_lock lock(pacedLock);
		paced.clear();
		anyPaced = false;
	}

	void Update(const std::vector<Doorway>& a_doorways)
	{
		struct Side
		{
			const Doorway* doorway;
			Doors::Mapping mapping;
		};
		std::vector<Side>          sides;
		std::vector<std::uint64_t> doors;
		for (const auto& doorway : a_doorways) {
			if (const auto found = Doors::TryCompute(doorway.pair)) {
				sides.push_back({ &doorway, *found });
				doors.push_back(doorway.pair.sourceDoor | (static_cast<std::uint64_t>(doorway.pair.linkedDoor) << 32));
			}
		}
		DoorLanes::Begin();
		for (const auto& [doorway, mapping] : sides) {
			DoorLanes::Add(doorway->pair, mapping, doorway->cells);
		}
		DoorLanes::End();
		std::ranges::sort(doors);
		if (std::exchange(lastFrameDoors, doors) != doors) {
			lastFrame.clear();
		}
		UpdateWalks();

		std::unordered_map<RE::FormID, Seen> now;
		auto*                                 lists = RE::ProcessLists::GetSingleton();
		for (auto& handle : lists->highActorHandles) {
			auto actor = handle.get();
			auto* cell = actor ? actor->GetParentCell() : nullptr;
			if (!cell || actor->IsPlayerRef() || actor->IsDead()) {
				continue;
			}
			const auto in = std::ranges::find_if(sides, [&](const Side& a_side) { return std::ranges::find(a_side.doorway->cells, cell) != a_side.doorway->cells.end(); });
			Seen       seen{ in != sides.end() ? in->doorway->pair.sourceDoor : 0, actor->GetPosition(), actor->GetAngleZ(), 0.0f };
			actor->GetGraphVariableFloat("Speed", seen.speed);

			// It changed sides since the last frame, through one door: between the player's space and
			// the space behind it. Where it was, mapped to the side it is on now.
			const auto before = lastFrame.find(actor->GetFormID());
			const bool changed = before != lastFrame.end() && before->second.space != seen.space && (!before->second.space || !seen.space);
			const auto through = changed ? std::ranges::find(sides, seen.space ? seen.space : before->second.space, [](const Side& a_side) { return a_side.doorway->pair.sourceDoor; }) : sides.end();
			if (through != sides.end()) {
				const auto& old = before->second;
				const auto& mapping = through->mapping;
				const auto  toSource = mapping.toLinked.Invert();
				const bool  wentIn = !old.space;  // from the player's space into the one behind the door
				const bool  atDoor = DistanceToOpening(mapping, wentIn ? old.position : toSource * old.position) < kDoorRange || std::ranges::find(expected, actor->GetFormID()) != expected.end();
				const auto& pair = through->doorway->pair;
				const float offMarker = actor->GetPosition().GetDistance(DoorLanes::MarkerBehind(wentIn ? pair.sourceDoor : pair.linkedDoor));
				if (atDoor && offMarker < kAtMarker) {
					// DoorIdleHook keeps the usual reach for the door from starting; one started some
					// other way (not every NPC came in through that handler: Jon Battle-Born, following
					// Carlotta in, didn't) would play on through the walk below. Not with a weapon out:
					// a fighter carried through after it never struck again, its next blow waiting on the
					// graph for good.
					if (!actor->AsActorState()->IsWeaponDrawn()) {
						actor->NotifyAnimationGraph("IdleForceDefaultState");
					}
					// The engine's own transition has already put the actor at the door's marker on the
					// new side; it is moved back to where it stood in front of the door (mapped through
					// the pair) and walked from there to that marker, so it doesn't jump in the picture.
					// The walk ends level with the marker because that is where the AI's path through the
					// door goes on from, on the lane it came in on (DoorLanes): ended a step past the
					// door plane instead, short of the marker, the
					// NPC stood there for one and a half seconds before its AI walked it on.
					auto       start = wentIn ? mapping.toLinked * old.position : toSource * old.position;
					const auto marker = DoorLanes::Exit(through->doorway->pair.sourceDoor, wentIn, start, actor->GetPosition());
					const auto  depthOf = [&](const RE::NiPoint3& a_source) {  // > 0: remote side
                        const auto offset = a_source - mapping.sourceCenter;
                        return offset.x * mapping.inward.x + offset.y * mapping.inward.y;
					};
					const float startDepth = depthOf(wentIn ? old.position : toSource * old.position);
					const float markerDepth = depthOf(wentIn ? toSource * marker : marker);
					if (std::abs(start.z - marker.z) < 100.0f) {
						start.z = marker.z;
					}
					seen.position = marker;
					seen.heading = std::atan2(marker.x - start.x, marker.y - start.y);
					if (start.GetDistance(marker) > 10.0f && std::ranges::none_of(walks, [&](const Walk& a_walk) { return a_walk.actor.get().get() == actor.get(); })) {
						auto* controller = actor->GetCharController();
						// At its own pace: someone running in runs on, someone who stopped at the door walks.
						const float speed = old.speed > 30.0f ? old.speed : kWalkSpeed;
						walks.push_back({ actor->GetHandle(), through->doorway->pair.sourceDoor, start, marker, seen.heading, controller ? controller->gravity : 1.0f, std::chrono::steady_clock::now(), wentIn,
							std::clamp(startDepth / (startDepth - markerDepth), 0.0f, 1.0f), false, false, speed, actor->IsInCombat(), SpaceOf(cell) });
						if (walks.back().held) {
							HoldMovement(actor.get(), true);
						}
						actor->SetPosition(start, true);
						actor->NotifyAnimationGraph("moveStart");
						seen.position = start;
					} else {
						seen.heading = old.heading + (wentIn ? mapping.yawDelta : -mapping.yawDelta);
						actor->SetPosition(seen.position, true);
					}
					actor->SetHeading(seen.heading);
					if (wentIn) {
						RemoteCell::RaiseToHigh(actor.get());  // the engine demotes NPCs entering a cell that isn't the player's
					}
					// The engine places a moved actor's 3D at its next update; until then the 3D, already
					// under the new space's node, kept the old space's coordinates: drawn thousands of
					// units off for a frame (seen as a head alone at the door), and coming out, hidden by
					// the engine's actor cull for one more frame over its stale bounds.
					actor->Update3DPosition(true);
					if (auto* root = actor->Get3D()) {
						RE::NiUpdateData update;
						root->Update(update);
					}
					KeepVisible(actor.get());
					// (Back again within the seconds of the last: that one's height is the other side's.)
					std::erase_if(arrivals, [&](const Arrival& a_arrival) { return a_arrival.actor == actor->GetHandle(); });
					arrivals.push_back({ actor->GetHandle(), through->doorway->pair.sourceDoor });
					FrameHooks::CaptureEventFrames(L"npc", 60);  // run_route(capture=true): every frame of the walk
					Manager::RefreshMergedShapes(through->doorway->pair.sourceDoor);
					++carried;
					lastCarried = std::format("{} {} at ({:.0f},{:.0f},{:.0f})", actor->GetDisplayFullName(), wentIn ? "in" : "out", seen.position.x, seen.position.y, seen.position.z);
					logger::info("portal: carried {} through the door {:08X}", lastCarried, through->doorway->pair.sourceDoor);
				}
			}
			now.emplace(actor->GetFormID(), seen);
		}
		lastFrame = std::move(now);
		expected.clear();
		UpdateVisible();
	}

	// No NPC fades at a door, the portal's or any other: with no loading screen anywhere, an NPC
	// dissolving at a door and forming again behind it looked like a ghost. The fade-out is cut short
	// (the engine then moves them at once), they stay opaque meanwhile, and the fade-in is skipped.
	void NoFades()
	{
		const auto now = std::chrono::steady_clock::now();
		std::erase_if(shownCells, [&](const auto& a_shown) { return now >= a_shown.second || !RE::TESForm::LookupByID<RE::TESObjectCELL>(a_shown.first); });
		// The people of a space the player has just walked into were on screen all along: the engine,
		// raising them to high process as it takes the space over, faded them in again (in
		// Warmaiden's, the smith behind the counter see-through for most of a second). Outdoors the
		// cells around the player's are taken over too.
		const auto inShownSpace = [&](const RE::TESObjectCELL* a_cell) {
			return a_cell && std::ranges::any_of(shownCells, [&](const auto& a_shown) {
				const auto* shown = RE::TESForm::LookupByID<RE::TESObjectCELL>(a_shown.first);
				return shown == a_cell || (!shown->IsInteriorCell() && !a_cell->IsInteriorCell() && shown->GetRuntimeData().worldSpace == a_cell->GetRuntimeData().worldSpace);
			});
		};
		for (auto& handle : RE::ProcessLists::GetSingleton()->highActorHandles) {
			auto  actor = handle.get();
			auto* process = actor ? actor->GetActorRuntimeData().currentProcess : nullptr;
			auto* high = process ? process->high : nullptr;
			if (!high || actor->IsPlayerRef()) {
				continue;
			}
			using Fade = RE::HighProcessData::FADE_STATE;
			if (high->fadeState == Fade::kTeleportOut) {
				high->fadeAlpha = std::min(high->fadeAlpha, 0.01f);
				KeepVisible(actor.get());
			} else if (high->fadeState == Fade::kTeleportIn ||
					   (high->fadeState == Fade::kIn && (keptVisible.contains(actor->GetFormID()) || inShownSpace(actor->GetParentCell())))) {
				// The plain fade-in only as the end of a door's (seen fading out, or carried through):
				// it is also how a script or a summoning lets someone appear, anywhere.
				KeepVisible(actor.get());
			}
		}
		for (const auto& [id, until] : shownCells) {
			auto* cell = RE::TESForm::LookupByID<RE::TESObjectCELL>(id);
			auto* loaded = cell->GetRuntimeData().loadedData;
			if (auto* cell3D = loaded ? loaded->cell3D.get() : nullptr) {
				ShowFadedIn(cell3D);
			}
		}
	}

	void ShowAtOnce(RE::TESObjectCELL* a_cell, float a_seconds)
	{
		if (!a_cell) {
			return;
		}
		const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<int>(a_seconds * 1000.0f));
		const auto it = std::ranges::find(shownCells, a_cell->GetFormID(), &decltype(shownCells)::value_type::first);
		if (it == shownCells.end()) {
			shownCells.emplace_back(a_cell->GetFormID(), until);
		} else {
			it->second = std::max(it->second, until);
		}
	}

	void BeforeRender()
	{
		NoFades();
		UpdateVisible();
	}

	void MergedOverrides(RE::FormID a_door, std::vector<RE::NiAVObject*>& a_withWorld, std::vector<RE::NiAVObject*>& a_withRoom)
	{
		for (auto& walk : walks) {
			auto  actor = walk.actor.get();
			auto* object = actor ? actor->Get3D() : nullptr;
			if (object && walk.door == a_door && !walk.crossed) {
				(walk.wentIn ? a_withWorld : a_withRoom).push_back(object);
			}
		}
	}

	json Status()
	{
		return { { "tracked", lastFrame.size() }, { "carried", carried }, { "last", lastCarried }, { "withoutGround", heldNow }, { "keptOnGround", heldEver }, { "lanes", DoorLanes::Status() } };
	}
}
