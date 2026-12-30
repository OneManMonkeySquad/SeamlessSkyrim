#include "Portal/Sight.h"

#include "Hooks.h"
#include "Portal/DoorUse.h"
#include "Portal/Havok.h"
#include "Portal/NpcTravel.h"
#include "Portal/PortalManager.h"
#include "Portal/Ranged.h"
#include "Tune.h"

#include <mutex>
#include <shared_mutex>

namespace
{
	// As the engine tells spaces apart (ID 19784): an interior is its cell, the outdoors its
	// worldspace.
	const RE::TESForm* SpaceOf(const RE::TESObjectCELL* a_cell)
	{
		if (a_cell->IsInteriorCell()) {
			return a_cell;
		}
		const RE::TESForm* world = a_cell->GetRuntimeData().worldSpace;
		return world ? world : a_cell;
	}

	struct Opening
	{
		const RE::TESForm* here;    // the player's space
		const RE::TESForm* behind;  // the space merged behind the door
		RE::FormID         hereDoor;
		RE::FormID         behindDoor;
		// Held: a space let go is still listed until the next frame's Update, and detection runs on
		// job threads meanwhile.
		RE::NiPointer<RE::bhkWorld> hereWorld;
		RE::NiPointer<RE::bhkWorld> behindWorld;
		// As the engine has them for anyone in these cells (ID 18988); either may be none.
		const RE::BGSEncounterZone* hereZone;
		const RE::BGSEncounterZone* behindZone;
		RE::NiTransform             toBehind;
		RE::NiTransform             toHere;
		RE::NiTransform             fromDrawn;  // where the space behind is drawn to its own coordinates
		// In the player's space.
		RE::NiPoint3 center;
		RE::NiPoint3 inward;  // horizontal unit vector, into the space behind
		float        halfWidth;
		float        halfHeight;
		// Its door stands open: seen and shot through. Shut, it is still the way through for whoever
		// goes after someone on the other side.
		bool open;
	};

	// Every space merged behind a door, open or shut.
	struct Drawn
	{
		const RE::TESForm* space;
		RE::NiTransform    fromDrawn;
	};

	std::shared_mutex    lock;
	std::vector<Opening> openings;
	std::vector<Drawn>   drawnSpaces;

	// An observer and a target at an open doorway, for as long as this is held: on either side of
	// it, or both in the space merged behind it.
	struct Joined
	{
		std::shared_lock<std::shared_mutex> held;
		const Opening*                      opening;
		bool                                across;    // on either side
		bool                                fromHere;  // the observer is in the player's space

		// The other side's coordinates to where the observer sees them through the doorway.
		[[nodiscard]] const RE::NiTransform& ToObserver() const { return fromHere ? opening->toHere : opening->toBehind; }
	};

	std::optional<Joined> Find(const RE::TESForm* a_observer, const RE::TESForm* a_target)
	{
		std::shared_lock held(lock);
		for (const auto& opening : openings) {
			if (!opening.open) {
				continue;
			}
			if (opening.here == a_observer && opening.behind == a_target) {
				return Joined{ std::move(held), &opening, true, true };
			}
			if (opening.behind == a_observer && (opening.here == a_target || opening.behind == a_target)) {
				return Joined{ std::move(held), &opening, opening.here == a_target, false };
			}
		}
		return std::nullopt;
	}

	struct Way
	{
		const Opening* opening;
		bool           fromHere;
		float          toDoor;
	};

	// Of the doorways between two spaces (a fort's front door and its prison's), the one with the
	// shortest way through it. `lock` held, or on the main thread, which alone writes them.
	std::optional<Way> ShortestWay(const RE::TESForm* a_from, const RE::NiPoint3& a_at, const RE::TESForm* a_to, const RE::NiPoint3& a_target)
	{
		std::optional<Way> best;
		float              shortest = 0.0f;
		for (const auto& opening : openings) {
			const bool here = opening.here == a_from && opening.behind == a_to;
			if (!here && !(opening.behind == a_from && opening.here == a_to)) {
				continue;
			}
			const auto  inBehind = opening.toBehind * opening.center;
			const float toDoor = a_at.GetDistance(here ? opening.center : inBehind);
			const float way = toDoor + a_target.GetDistance(here ? inBehind : opening.center);
			if (!best || way < shortest) {
				best = Way{ &opening, here, toDoor };
				shortest = way;
			}
		}
		return best;
	}

	// The detection being worked out on this thread, when it is one at a doorway.
	thread_local const Joined* current = nullptr;

	// The fight whose update runs on this thread, when it is a pursuit through a doorway.
	thread_local const Portal::Sight::Pursuit::Chase* chase = nullptr;

	struct Result
	{
		RE::FormID                            observer;
		RE::FormID                            target;
		std::int32_t                          level;
		std::uint32_t                         seen;  // the part of the target in sight (ACTOR_LOS_LOCATION), 0: none
		std::chrono::steady_clock::time_point at;
		std::chrono::steady_clock::time_point seenAt;  // its torso last in sight, or first noted
	};
	std::atomic<std::uint64_t> worked{ 0 };  // detections worked out, at a doorway or not; tests tell a game with none (tdetect) by it
	std::mutex          resultsLock;
	std::vector<Result> results;  // across doorways, the last of each pair

	void Note(const RE::Actor* a_observer, const RE::Actor* a_target, std::int32_t a_level, std::uint32_t a_seen)
	{
		const auto       now = std::chrono::steady_clock::now();
		Result           result{ a_observer->GetFormID(), a_target->GetFormID(), a_level, a_seen, now, now };
		std::scoped_lock held(resultsLock);
		const auto       known = std::ranges::find_if(results, [&](const Result& a_known) { return a_known.observer == result.observer && a_known.target == result.target; });
		if (known != results.end()) {
			// A fight asks every frame: after a gap it is another one. A head or feet alone in sight are
			// no shot (they are aimed at the torso): archers stood in front of Fort Greymoor's door for
			// good, the player's head in sight down the corridor.
			if (a_seen != static_cast<std::uint32_t>(RE::ACTOR_LOS_LOCATION::kTorso) && now - known->at < std::chrono::seconds(1)) {
				result.seenAt = known->seenAt;
			}
			*known = result;
			return;
		}
		if (results.size() >= 256) {
			results.erase(std::ranges::min_element(results, {}, &Result::at));
		}
		results.push_back(result);
	}

	// Nothing stands between the two points in a_world but a_target (the ray ends inside its body).
	// On the layer and with the system group the engine's own line of sight uses: the observer's
	// group, so the ray leaves its head.
	// a_trace: for tests, what the ray met.
	bool Clear(RE::bhkWorld* a_world, const RE::NiPoint3& a_from, const RE::NiPoint3& a_to, std::uint32_t a_group, const RE::TESObjectREFR* a_target, json* a_trace = nullptr)
	{
		RE::bhkPickData pick;
		pick.rayInput.from = Portal::Havok::ToHavok(a_from);
		pick.rayInput.to = Portal::Havok::ToHavok(a_to);
		pick.rayInput.filterInfo.filter = a_group | static_cast<std::uint32_t>(RE::COL_LAYER::kLOS);
		const bool hit = a_world->PickObject(pick) && pick.rayOutput.HasHit();
		auto*      met = hit ? RE::TESHavokUtilities::FindCollidableRef(*pick.rayOutput.rootCollidable) : nullptr;
		if (a_trace) {
			a_trace->push_back({ { "from", { a_from.x, a_from.y, a_from.z } }, { "to", { a_to.x, a_to.y, a_to.z } }, { "length", a_from.GetDistance(a_to) }, { "hit", hit },
				{ "at", hit ? pick.rayOutput.hitFraction : 1.0f }, { "met", met ? std::format("{:08X}", met->GetFormID()) : "" } });
		}
		return !hit || (a_target && met == a_target);
	}

	std::uint32_t GroupOf(RE::Actor* a_actor)
	{
		RE::CFilter filter{ 0u };
		if (auto* controller = a_actor->GetCharController()) {
			controller->GetCollisionFilterInfo(filter);
		}
		return filter.filter & 0xFFFF0000;
	}

	// Each world is closed off around its own door: the wall or box behind a room's door, the
	// building's volume behind a street door, standing up to 26 units in front of the door plane
	// (Whiterun Stables). Neither side's ray is cast this close to the plane.
	constexpr float kPassage = 40.0f;

	// a_eye in the observer's space, a_point in the target's: the line between them passes through
	// the opening, and is free in each side's own world up to the doorway.
	bool SeesThrough(const Joined& a_joined, const RE::NiPoint3& a_eye, const RE::NiPoint3& a_point, std::uint32_t a_group, const RE::TESObjectREFR* a_target, json* a_trace = nullptr)
	{
		const auto& opening = *a_joined.opening;
		const auto  eye = a_joined.fromHere ? a_eye : opening.toHere * a_eye;
		const auto  point = a_joined.fromHere ? opening.toHere * a_point : a_point;
		const auto& here = a_joined.fromHere ? eye : point;
		const auto& behind = a_joined.fromHere ? point : eye;
		const auto  depthOf = [&](const RE::NiPoint3& a_at) {
            const auto offset = a_at - opening.center;
            return offset.x * opening.inward.x + offset.y * opening.inward.y;
		};
		const float hereDepth = depthOf(here);
		const float behindDepth = depthOf(behind);
		// (Someone standing in the doorway itself, past its plane, is on neither side's wrong side.)
		const auto  at = [&](float a_depth) { return here + (behind - here) * std::clamp((a_depth - hereDepth) / std::max(behindDepth - hereDepth, 1.0f), 0.0f, 1.0f); };
		const auto  offset = at(0.0f) - opening.center;
		if (a_trace) {
			a_trace->push_back({ { "depthHere", hereDepth }, { "depthBehind", behindDepth }, { "side", offset.x * opening.inward.y - offset.y * opening.inward.x }, { "up", offset.z },
				{ "halfWidth", opening.halfWidth }, { "halfHeight", opening.halfHeight } });
		}
		if (std::abs(offset.x * opening.inward.y - offset.y * opening.inward.x) > opening.halfWidth || std::abs(offset.z) > opening.halfHeight) {
			return false;
		}
		const auto* hereTarget = a_joined.fromHere ? nullptr : a_target;
		const auto* behindTarget = a_joined.fromHere ? a_target : nullptr;
		if (hereDepth < -kPassage && !Clear(opening.hereWorld.get(), here, at(-kPassage), a_joined.fromHere ? a_group : 0, hereTarget, a_trace)) {
			return false;
		}
		return behindDepth <= kPassage || Clear(opening.behindWorld.get(), opening.toBehind * at(kPassage), opening.toBehind * behind, a_joined.fromHere ? 0 : a_group, behindTarget, a_trace);
	}

	using Portal::Sight::PartOf;

	// Actor::CalculateLOS (ID 37768) for an observer or a target in a space merged behind a door,
	// where the engine's is wrong: it casts in the world the player is in (TES::Pick), between
	// places as they are drawn. The same parts of the target in the same order: all three of the
	// player and of whom the observer fights, the head of anyone else.
	RE::ACTOR_LOS_LOCATION Sees(RE::Actor* a_observer, RE::Actor* a_target, const Joined& a_joined, json* a_trace = nullptr)
	{
		using Part = RE::ACTOR_LOS_LOCATION;
		if (!a_target->Get3D() || !a_target->GetActorRuntimeData().currentProcess) {
			return Part::kNone;
		}
		static constexpr std::array all{ Part::kTorso, Part::kHead, Part::kFeet };
		const auto&         opening = *a_joined.opening;
		const bool          whole = a_target->IsPlayerRef() || a_observer->GetActorRuntimeData().currentCombatTarget == a_target->GetHandle();
		const auto          parts = std::span(all).subspan(whole ? 0 : 1, whole ? 3 : 1);
		const auto          eye = PartOf(a_observer, Part::kEye, a_joined.fromHere ? nullptr : &opening.fromDrawn);
		const std::uint32_t group = GroupOf(a_observer);
		for (const auto part : parts) {
			const auto point = PartOf(a_target, part, a_joined.across && !a_joined.fromHere ? nullptr : &opening.fromDrawn);
			if (a_joined.across ? SeesThrough(a_joined, eye, point, group, a_target, a_trace) : Clear(opening.behindWorld.get(), eye, point, group, a_target, a_trace)) {
				return part;
			}
		}
		return Part::kNone;
	}

	// Where someone on the other side of the doorway is, for whoever goes after them: in the
	// doorway, where the line to them passes it, on the floor a step in front of the door plane.
	// The engine has nobody fight across two spaces (who follows the player through a load door is
	// moved after them by the door's own trip), and takes any place for one in the observer's own:
	// where the target is seen through the doorway is behind a wall there, and a fighter advancing
	// on it ends up at the wall nearest to it (Pinewatch: 230 units beside the door). The doorway is
	// on its navmesh, in the direction it sees its target in, and the way to it.
	//
	// Only what each fighter itself noticed (the detection's position) is put there. The place its
	// group keeps of the target (ID 44725) is shared by fighters on both sides once the first is
	// through: put into the doorway too, it sent that one back in after a target standing next to it.
	// a_observer in its own space's coordinates, a_target in the other's; the result in the observer's.
	const Tune::Number kStandIn{ "sight.standIn", 30.0f };

	RE::NiPoint3 InDoorway(const Joined& a_joined, const RE::NiPoint3& a_observer, const RE::NiPoint3& a_target)
	{
		// In the player's space's coordinates.
		const auto& opening = *a_joined.opening;
		const auto  from = a_joined.fromHere ? a_observer : opening.toHere * a_observer;
		const auto  to = a_joined.fromHere ? opening.toHere * a_target : a_target;
		const auto  depthOf = [&](const RE::NiPoint3& a_at) { return (a_at.x - opening.center.x) * opening.inward.x + (a_at.y - opening.center.y) * opening.inward.y; };
		const float fromDepth = depthOf(from);
		const float toDepth = depthOf(to);
		const auto  crossing = from + (to - from) * (std::abs(fromDepth - toDepth) > 1.0f ? std::clamp(fromDepth / (fromDepth - toDepth), 0.0f, 1.0f) : 0.5f);
		const float reach = std::max(opening.halfWidth - 20.0f, 0.0f);
		const float side = std::clamp((crossing.x - opening.center.x) * opening.inward.y - (crossing.y - opening.center.y) * opening.inward.x, -reach, reach);
		const float depth = a_joined.fromHere ? -kStandIn : kStandIn;
		const RE::NiPoint3 doorway{ opening.center.x + opening.inward.y * side + opening.inward.x * depth, opening.center.y - opening.inward.x * side + opening.inward.y * depth,
			opening.center.z - opening.halfHeight };
		return a_joined.fromHere ? doorway : opening.toBehind * doorway;
	}

	// From this far off the place in the doorway the fighter goes through. Not nearer: a fighter
	// circles its target's place at about a weapon's reach, and at 60 units most never got there.
	const Tune::Number kAtDoor{ "sight.atDoor", 120.0f };

	bool AtDoorway(const RE::NiPoint3& a_at, const RE::NiPoint3& a_doorway, float a_halfHeight)
	{
		const auto  away = a_at - a_doorway;
		const float atDoor = kAtDoor;
		return away.x * away.x + away.y * away.y < atDoor * atDoor && std::abs(away.z) < a_halfHeight;
	}

	// A load door (TESObjectDOOR::Activate, ID 17922) moves an NPC only once it has faded out in
	// front of it: its first use starts the fade, and the NPC's own action uses the door again when
	// it is through. A fight puts that action off, and nobody fades at these doors (NpcTravel). So:
	// faded already, and used once.
	//
	// Asked for by the detection (a job thread), done on the main thread before NpcTravel looks for
	// who changed sides, which then walks it through in the same frame.
	struct Use
	{
		RE::ActorHandle who;
		RE::FormID      door;
		bool            opens;  // shut, they open it first
	};
	std::mutex       useLock;
	std::vector<Use> uses;

	void UseDoor(RE::Actor* a_actor, RE::FormID a_door, bool a_opens)
	{
		std::scoped_lock held(useLock);
		// Asked for on every detection while it stands at the door.
		if (std::ranges::find(uses, a_actor->GetHandle(), &Use::who) == uses.end()) {
			uses.push_back({ a_actor->GetHandle(), a_door, a_opens });
		}
	}

	// Whether an actor's package has it follow the player (ID 40493; the first argument isn't read).
	bool FollowsPlayer(RE::Actor* a_actor)
	{
		static const REL::Relocation<bool (*)(void*, RE::Actor*)> followsPlayer{ REL::RelocationID(39418, 40493) };
		return followsPlayer(nullptr, a_actor);
	}

	// Who followed the player in the last frame, and in which of their packages.
	struct Companion
	{
		RE::ActorHandle       who;
		const RE::TESPackage* package;
	};
	std::vector<Companion> withPlayer;

	// The same, also while the engine has laid a package of its own over that one for a few seconds:
	// FollowsPlayer says no then. Whoever stood in the player's way in a doorway got one ("React to
	// Destroyed Object") and stayed behind the door for up to eight seconds.
	bool StaysWithPlayer(RE::Actor* a_actor)
	{
		if (FollowsPlayer(a_actor)) {
			return true;
		}
		const auto* process = a_actor->GetActorRuntimeData().currentProcess;
		const auto  before = std::ranges::find(withPlayer, a_actor->GetHandle(), &Companion::who);
		return before != withPlayer.end() && before->package == process->currentPackage.package && process->GetRunningPackage() != before->package;
	}

	// Someone with the player whose way leads through a doorway (PathHook).
	struct Headed
	{
		RE::ActorHandle  who;
		const RE::TESForm* from;
		RE::FormID       door;  // on their side
		RE::NiPoint3     doorway;
		float            halfHeight;
	};
	std::mutex          headedLock;
	std::vector<Headed> headed;

	std::optional<Headed> ThroughDoorway(RE::Actor* a_actor, const RE::TESForm* a_to, const RE::NiPoint3& a_goal)
	{
		const auto*      from = SpaceOf(a_actor->GetParentCell());
		const auto       at = a_actor->GetPosition();
		std::shared_lock held(lock);
		const auto       way = ShortestWay(from, at, a_to, a_goal);
		if (!way) {
			return std::nullopt;
		}
		const auto& opening = *way->opening;
		return Headed{ a_actor->GetHandle(), from, way->fromHere ? opening.hereDoor : opening.behindDoor, InDoorway(Joined{ {}, &opening, true, way->fromHere }, at, a_goal), opening.halfHeight };
	}

	void SendHeaded()
	{
		const auto send = [](RE::Actor* a_actor, const Headed& a_headed) {
			if (!a_actor->IsInCombat() && AtDoorway(a_actor->GetPosition(), a_headed.doorway, a_headed.halfHeight)) {
				UseDoor(a_actor, a_headed.door, true);
			}
		};
		// Whoever follows the player, without waiting for their package: it looks after them only
		// every two and a half seconds, and they came in five seconds late.
		auto* const            player = RE::PlayerCharacter::GetSingleton();
		const auto*            to = SpaceOf(player->GetParentCell());
		std::vector<Companion> now;
		for (auto& handle : RE::ProcessLists::GetSingleton()->highActorHandles) {
			const auto  actor = handle.get();
			const auto* cell = actor ? actor->GetParentCell() : nullptr;
			if (!cell || !StaysWithPlayer(actor.get())) {
				continue;
			}
			now.push_back({ handle, actor->GetActorRuntimeData().currentProcess->currentPackage.package });
			if (!openings.empty() && SpaceOf(cell) != to) {
				if (const auto through = ThroughDoorway(actor.get(), to, player->GetPosition())) {
					send(actor.get(), *through);
				}
			}
		}
		withPlayer = std::move(now);
		// And whoever is on an order of the player's.
		std::scoped_lock held(headedLock);
		std::erase_if(headed, [&](const Headed& a_headed) {
			const auto  actor = a_headed.who.get();
			const auto* cell = actor ? actor->GetParentCell() : nullptr;
			if (!cell || SpaceOf(cell) != a_headed.from) {
				return true;
			}
			send(actor.get(), a_headed);
			return false;
		});
	}

	// The player goes ahead: on the frame of their crossing NpcTravel doesn't know yet who is on
	// which side of the doors, and whoever went through then stood behind the door at once.
	constexpr std::chrono::milliseconds kPlayerAhead{ 500 };

	bool PlayerJustCrossed()
	{
		static const RE::TESForm*                    space = nullptr;
		static std::chrono::steady_clock::time_point since;
		const auto                                   now = std::chrono::steady_clock::now();
		if (const auto* in = SpaceOf(RE::PlayerCharacter::GetSingleton()->GetParentCell()); std::exchange(space, in) != in) {
			since = now;
		}
		return now - since < kPlayerAhead;
	}

	void UseAskedDoors()
	{
		std::vector<Use> now;
		{
			std::scoped_lock held(useLock);
			now.swap(uses);
		}
		if (PlayerJustCrossed()) {
			return;  // they ask again
		}
		for (const auto& [who, doorID, opens] : now) {
			auto  actor = who.get();
			auto* door = RE::TESForm::LookupByID<RE::TESObjectREFR>(doorID);
			// Asked for a frame ago: since then it may have died or been disabled (no process), and
			// the door's cell may be gone. By space, not cell: a load door outdoors is in the
			// worldspace's persistent cell, never in the one whoever stands at it is in.
			auto* process = actor && door ? actor->GetActorRuntimeData().currentProcess : nullptr;
			if (!process || !process->high || actor->IsDead() || !actor->GetParentCell() || !door->GetParentCell() ||
				SpaceOf(actor->GetParentCell()) != SpaceOf(door->GetParentCell()) || Portal::NpcTravel::Walking(actor.get())) {
				continue;
			}
			// The player gone on to the space's other door (an inn's kitchen door), the doorway is that one
			// and nothing swings this one open any more: waited for, whoever was on their way here ran
			// against it (the Bannered Mare). They use it shut, as any load door.
			const bool doorway = std::ranges::any_of(openings, [&](const Opening& a_opening) { return a_opening.hereDoor == doorID || a_opening.behindDoor == doorID; });
			// Asked for again until it stands open. One that doesn't open (locked behind the player)
			// doesn't keep a follower out in the game either.
			if (opens && doorway && !Portal::DoorUse::StandsOpen(doorID) && !door->IsLocked() && !door->IsActivationBlocked()) {
				Portal::DoorUse::NoteActorUse(doorID);
				continue;
			}
			logger::info("sight: {} goes through the door {:08X} after its target", actor->GetDisplayFullName(), doorID);
			if (opens) {
				// Sent on their way to the doorway still: kept, that path's end, on this side, was where
				// they stood on the other side a few seconds later, at coordinates outside its rooms.
				actor->StopMoving(1.0f);
			}
			if (doorway) {
				Portal::NpcTravel::Expect(actor.get());  // else walked through the other door
			}
			process->high->fadeState = RE::HighProcessData::FADE_STATE::kTeleportOut;
			door->GetBaseObject()->Activate(door, actor.get(), 0, nullptr, 1);
		}
	}

	// The detection of one actor by another (ID 37774): from its distance, the angle it is seen at,
	// the line of sight, the light on it and the noise it makes. Its only caller works the queue of
	// detection requests off, on job threads.
	struct DetectionHook
	{
		static void Thunk(RE::Actor* a_observer, RE::Actor* a_target, std::int32_t* a_level, bool* a_arg4, bool* a_arg5, std::uint32_t* a_seen, RE::NiPoint3* a_position, float* a_arg8, float* a_arg9,
			float* a_arg10)
		{
			++worked;
			auto* observerCell = a_observer->GetParentCell();
			auto* targetCell = a_target->GetParentCell();
			// (The engine's own condition for working anything out, and writing the position.)
			const bool live = observerCell && targetCell && a_observer->GetActorRuntimeData().currentProcess && a_target->GetActorRuntimeData().currentProcess;
			const auto joined = live ? Find(SpaceOf(observerCell), SpaceOf(targetCell)) : std::nullopt;
			if (!joined) {
				func(a_observer, a_target, a_level, a_arg4, a_arg5, a_seen, a_position, a_arg8, a_arg9, a_arg10);
				return;
			}
			current = &*joined;
			func(a_observer, a_target, a_level, a_arg4, a_arg5, a_seen, a_position, a_arg8, a_arg9, a_arg10);
			current = nullptr;
			if (joined->across) {
				// Where the target was noticed: what the observer goes by when it advances on it.
				*a_position = InDoorway(*joined, a_observer->GetPosition(), *a_position);
				Note(a_observer, a_target, *a_level, *a_seen);
			}
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// Those who fight the player (or someone with them) across a doorway, as of the last frame.
	struct Fighter
	{
		RE::ActorHandle    who;
		RE::ActorHandle    target;
		const RE::TESForm* space;
		const RE::TESForm* targetSpace;
		RE::FormID         door;     // on the fighter's side
		RE::FormID         farDoor;  // on the target's
		float              seconds;  // to the door
	};
	std::vector<Fighter> fighters;

	// Their space let go (the player went on into the building, or to the next door), the engine
	// takes its people out of the high process, which ends their fight (ID 37622 -> 41340): whoever
	// hadn't reached the door yet went back to their post. They come through the door when they would
	// have reached it instead.
	struct Follower
	{
		Fighter                               fighter;
		std::chrono::steady_clock::time_point due;
		bool                                  through;
	};
	std::vector<Follower> followers;

	// The way to the door isn't a straight line.
	constexpr float kDetour = 1.3f;
	// Farther off than this they give up.
	constexpr float kLongestTrip = 10.0f;
	// Between two through the same door, who would stand in each other.
	constexpr std::chrono::milliseconds kApart{ 800 };

	void NoteFighters()
	{
		fighters.clear();
		if (openings.empty()) {
			return;
		}
		for (auto& handle : RE::ProcessLists::GetSingleton()->highActorHandles) {
			const auto actor = handle.get();
			if (!actor || actor->IsPlayerRef() || actor->IsDead() || !actor->IsInCombat() || !actor->GetParentCell()) {
				continue;
			}
			const auto target = actor->GetActorRuntimeData().currentCombatTarget.get();
			if (!target || !target->GetParentCell() || !(target->IsPlayerRef() || target->IsPlayerTeammate()) || actor->GetActorRuntimeData().combatController->state->isFleeing ||
				actor->GetRace()->data.flags.any(RE::RACE_DATA::Flag::kCantOpenDoors)) {
				continue;
			}
			const auto* from = SpaceOf(actor->GetParentCell());
			const auto* to = SpaceOf(target->GetParentCell());
			if (const auto way = from != to ? ShortestWay(from, actor->GetPosition(), to, target->GetPosition()) : std::nullopt) {
				const auto& opening = *way->opening;
				fighters.push_back({ actor->GetHandle(), target->GetHandle(), from, to, way->fromHere ? opening.hereDoor : opening.behindDoor, way->fromHere ? opening.behindDoor : opening.hereDoor,
					way->toDoor * kDetour / actor->GetRunSpeed() });
			}
		}
	}

	bool Between(const Opening& a_opening, const Fighter& a_fighter)
	{
		return (a_opening.here == a_fighter.space && a_opening.behind == a_fighter.targetSpace) || (a_opening.behind == a_fighter.space && a_opening.here == a_fighter.targetSpace);
	}

	void NoteFollowers()
	{
		const auto now = std::chrono::steady_clock::now();
		std::ranges::sort(fighters, {}, &Fighter::seconds);
		for (const auto& fighter : fighters) {
			if (fighter.seconds > kLongestTrip || std::ranges::any_of(openings, [&](const Opening& a_opening) { return Between(a_opening, fighter); }) ||
				std::ranges::any_of(followers, [&](const Follower& a_known) { return a_known.fighter.who == fighter.who; })) {
				continue;
			}
			auto due = now + std::chrono::milliseconds(static_cast<int>(fighter.seconds * 1000.0f));
			for (const auto& other : followers) {
				if (other.fighter.farDoor == fighter.farDoor) {
					due = std::max(due, other.due + kApart);
				}
			}
			followers.push_back({ fighter, due, false });
		}
	}

	// Put where the engine's own trip through the door ends.
	void PutThrough(RE::Actor* a_actor, const Fighter& a_fighter)
	{
		auto*       door = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_fighter.door);
		auto*       farDoor = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_fighter.farDoor);
		const auto* arrival = door->extraList.GetByType<RE::ExtraTeleport>()->teleportData;
		logger::info("sight: {} comes through the door {:08X} after its target, whose side was let go", a_actor->GetDisplayFullName(), a_fighter.farDoor);
		// What TESObjectREFR::MoveTo calls, here for a place of our own.
		static const REL::Relocation<void (*)(RE::TESObjectREFR*, const RE::ObjectRefHandle&, RE::TESObjectCELL*, RE::TESWorldSpace*, const RE::NiPoint3&, const RE::NiPoint3&)> moveTo{ REL::RelocationID(56227, 56626) };
		moveTo(a_actor, farDoor->GetHandle(), farDoor->GetParentCell(), farDoor->GetWorldspace(), arrival->position, arrival->rotation);
		Portal::Manager::DoorSound(a_fighter.farDoor, a_fighter.door, true);
	}

	void UpdateFollowers()
	{
		const auto now = std::chrono::steady_clock::now();
		std::erase_if(followers, [&](Follower& a_follower) {
			const auto& fighter = a_follower.fighter;
			const auto  who = fighter.who.get();
			const auto  target = fighter.target.get();
			// Meanwhile either may have died or been unloaded, and the target gone on elsewhere.
			if (!who || !target || who->IsDead() || target->IsDead() || who->IsDisabled() || !who->GetParentCell() || !target->GetParentCell() || SpaceOf(target->GetParentCell()) != fighter.targetSpace) {
				return true;
			}
			if (now < a_follower.due) {
				return false;
			}
			if (!a_follower.through) {
				a_follower.through = true;
				// Its space shown again, it walks (Pursuit).
				if (SpaceOf(who->GetParentCell()) == fighter.space && std::ranges::none_of(openings, [&](const Opening& a_opening) { return Between(a_opening, fighter); })) {
					PutThrough(who.get(), fighter);
				}
				return false;
			}
			const auto* process = who->GetActorRuntimeData().currentProcess;
			if (process && process->InHighProcess() && who->Get3D()) {
				if (!who->IsInCombat()) {
					who->StartCombat(target.get());
				}
				return true;
			}
			return now - a_follower.due > std::chrono::seconds(5);
		});
	}

	// How far apart two references are (ID 19824, squared): "infinite" for two in different spaces,
	// at which the engine looks no further. Through an open doorway it is the distance through it,
	// but only for those who fight: detection, a pursuit, and whoever is about to start a fight
	// (StartCombatHook). Its ninety other callers are mostly packages, to whom "infinite" means the
	// way leads through the door: a follower in front of an open door, told how near the player
	// inside was, stayed out there.
	std::optional<float> ApartThroughDoorway(RE::TESObjectREFR* a_from, RE::TESObjectREFR* a_to, bool a_disabledToo, bool a_anySpace, bool a_startsFight)
	{
		// As the engine: nowhere near a deleted reference, or a disabled one unless asked for.
		if (!a_to || a_anySpace || !a_from->Is(RE::FormType::ActorCharacter) || !a_to->Is(RE::FormType::ActorCharacter) || a_to->IsDeleted() || (!a_disabledToo && a_to->IsDisabled())) {
			return std::nullopt;
		}
		auto* fromCell = a_from->GetParentCell();
		auto* toCell = a_to->GetParentCell();
		if (!fromCell || !toCell || SpaceOf(fromCell) == SpaceOf(toCell)) {
			return std::nullopt;
		}
		// A pursuit's target, from the fighter's side: in the doorway, as WhereHook has it.
		if (chase && (a_to == chase->target || a_from == chase->target)) {
			const auto* other = a_to == chase->target ? a_from : a_to;
			if (SpaceOf(other->GetParentCell()) == chase->space) {
				return other->GetPosition().GetSquaredDistance(chase->point);
			}
		}
		const auto through = [&](const Joined& a_joined) { return a_from->GetPosition().GetSquaredDistance(a_joined.ToObserver() * a_to->GetPosition()); };
		if (current) {
			// This thread holds the doorways' lock for a detection: not looked up again.
			const auto* observer = current->fromHere ? current->opening->here : current->opening->behind;
			const auto* target = current->fromHere ? current->opening->behind : current->opening->here;
			const bool  itsPair = current->across && SpaceOf(fromCell) == observer && SpaceOf(toCell) == target;
			return itsPair ? std::optional(through(*current)) : std::nullopt;
		}
		if (a_startsFight) {
			if (const auto joined = Find(SpaceOf(fromCell), SpaceOf(toCell))) {
				return through(*joined);
			}
		}
		return std::nullopt;
	}

	// Hooked at its entry: its first instruction (mov [rsp+8], rbx) is all AtEntry moves.
	struct DistanceHook
	{
		static constexpr std::array<std::uint8_t, 5> kEntry{ 0x48, 0x89, 0x5C, 0x24, 0x08 };

		static float Thunk(RE::TESObjectREFR* a_from, RE::TESObjectREFR* a_to, bool a_disabledToo, bool a_anySpace)
		{
			const auto apart = ApartThroughDoorway(a_from, a_to, a_disabledToo, a_anySpace, false);
			return apart ? *apart : original(a_from, a_to, a_disabledToo, a_anySpace);
		}

		static void Install() { Hooks::AtEntry(original, REL::RelocationID(19397, 19824), kEntry, Thunk, "sight: the distance between two references"); }
		static inline float (*original)(RE::TESObjectREFR*, RE::TESObjectREFR*, bool, bool) = nullptr;
	};

	// Actor::StartCombat (ID 38561) asks it whether the other is within its reach at all.
	struct StartCombatHook
	{
		static float Thunk(RE::TESObjectREFR* a_from, RE::TESObjectREFR* a_to, bool a_disabledToo, bool a_anySpace)
		{
			const auto apart = ApartThroughDoorway(a_from, a_to, a_disabledToo, a_anySpace, true);
			return apart ? *apart : func(a_from, a_to, a_disabledToo, a_anySpace);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// Where the fight updated on this thread has its target across a doorway: in the doorway, in a
	// pursuit, else where it is seen through it.
	std::optional<RE::BGSWorldLocation> PlaceAcross(const RE::TESObjectREFR* a_ref)
	{
		if (chase && a_ref == chase->target) {
			return RE::BGSWorldLocation{ chase->point, const_cast<RE::TESForm*>(chase->space) };
		}
		return Portal::Ranged::PlaceOf(a_ref);
	}

	// Where a reference is (ID 19784): its position and its space. A fight asks it of its target for
	// every way it works out: how far off it is (ID 47322, "infinite" between two spaces), the place
	// near it to strike from, whether a path reaches it (Check Unreachable Target: a path into the
	// other space ended at its door, 128 units short, and the fighter that came through stood beside
	// its target without striking). In a pursuit the target is in the doorway on the fighter's side.
	struct WhereHook
	{
		static constexpr std::array<std::uint8_t, 5> kEntry{ 0x48, 0x89, 0x5C, 0x24, 0x08 };  // mov [rsp+8], rbx

		static RE::BGSWorldLocation* Thunk(RE::TESObjectREFR* a_ref, RE::BGSWorldLocation* a_out)
		{
			// To an archer "infinitely" far off, it ran for cover at the target's coordinates in its
			// own space, away from the door.
			if (const auto place = PlaceAcross(a_ref)) {
				*a_out = *place;
				return a_out;
			}
			return original(a_ref, a_out);
		}

		static void Install() { Hooks::AtEntry(original, REL::RelocationID(19357, 19784), kEntry, Thunk, "sight: where a reference is"); }
		static inline RE::BGSWorldLocation* (*original)(RE::TESObjectREFR*, RE::BGSWorldLocation*) = nullptr;
	};

	// The space a fighter's way to its target ends in (ID 19814). The goal of a path (IDs 50010 and
	// 50015) takes the place from where the target is predicted to be (Ranged's PredictHook: in the
	// doorway, or where it is seen through it) and the space from the target itself. The two didn't
	// go together, and the way led into the target's space through whichever load door was nearest:
	// archers in Fort Greymoor's yard ran off, their backs to its front door, to the trapdoor of its
	// prison. (The target's own place with its own space: "Check Unreachable Target", and nobody
	// moved.)
	template <int>
	struct GoalSpaceHook
	{
		static RE::TESForm* Thunk(RE::TESObjectREFR* a_ref)
		{
			const auto place = PlaceAcross(a_ref);
			return place ? place->space : func(a_ref);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// Where the fighter doesn't know at the moment where its target is (CombatState + 7), the goal's
	// update (ID 50015) takes the place its group last knew instead (ID 44733, no other caller), in the
	// coordinates of the space the target was in then. Together with the fighter's own space from
	// GoalSpaceHook there was no way there: whoever had lost sight of the player as they left stood
	// where they were for ten seconds, and only those near the door came after them (Fort Greymoor's
	// prison).
	struct LastKnownHook
	{
		static bool Thunk(RE::CombatGroup* a_group, RE::Actor* a_target, RE::BGSWorldLocation* a_out)
		{
			if (const auto place = PlaceAcross(a_target)) {
				*a_out = *place;
				return true;
			}
			return func(a_group, a_target, a_out);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// Whoever advances on a target picks a place around it (ID 47011's search) and takes it, noted
	// under the target's ID: the others keep clear of it. Around a doorway there is room for one. The
	// second in a pursuit found no place, circled away from the door instead ("Circle Distant"), and
	// came through many seconds later or not at all. Nobody stays in the doorway: each looks for a
	// place of its own there, noted under its own ID.
	struct PlaceSearchHook
	{
		static constexpr std::array<std::uint8_t, 5> kEntry{ 0x48, 0x89, 0x4C, 0x24, 0x08 };  // mov [rsp+8], rcx

		static RE::CombatTargetLocationSearch* Thunk(RE::CombatTargetLocationSearch* a_search, RE::Actor* a_fighter, RE::Actor* a_target, float a_radius)
		{
			auto* search = original(a_search, a_fighter, a_target, a_radius);
			if (chase && a_target == chase->target) {
				search->target_formid = a_fighter->GetFormID();
			}
			return search;
		}

		static void Install() { Hooks::AtEntry(original, REL::RelocationID(45702, 47011), kEntry, Thunk, "sight: a place around a target"); }
		static inline RE::CombatTargetLocationSearch* (*original)(RE::CombatTargetLocationSearch*, RE::Actor*, RE::Actor*, float) = nullptr;
	};

	// The path (ID 37820) the packages of whoever is with the player ask for: a follower's to the
	// player, or to where the player sent them (OrderHook). Into another space the engine's leads
	// through a load door of its own choice (from Belethor's open front door round to his back door),
	// and a follower's ends as far short of the player as they keep from them, the door in between or
	// not: they stayed out for as long as the player stood near the door inside. In the game neither
	// shows, the player's trip takes followers along. So: to the doorway, and there through it
	// (SendHeaded).
	struct PathHook
	{
		static constexpr std::array<std::uint8_t, 11> kEntrySE{ 0x4C, 0x8B, 0xDC, 0x57, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00 };  // mov r11, rsp; push rdi; sub rsp, 80h
		static constexpr std::array<std::uint8_t, 5>  kEntryAE{ 0x4C, 0x8B, 0xDC, 0x41, 0x56 };                                      // mov r11, rsp; push r14

		static void Thunk(RE::Actor* a_actor, void* a_request, const RE::NiPoint3* a_goal, RE::TESObjectCELL* a_cell, RE::TESWorldSpace* a_world, float a_radius, void* a_arg7)
		{
			if (!a_actor->IsPlayerTeammate() && !FollowsPlayer(a_actor)) {
				original(a_actor, a_request, a_goal, a_cell, a_world, a_radius, a_arg7);
				return;
			}
			auto* cell = a_actor->GetParentCell();
			// (Whom they follow may be in a cell that isn't loaded: none.)
			const auto through = cell && a_cell && SpaceOf(cell) != SpaceOf(a_cell) ? ThroughDoorway(a_actor, SpaceOf(a_cell), *a_goal) : std::nullopt;
			{
				std::scoped_lock held(headedLock);
				std::erase_if(headed, [&](const Headed& a_headed) { return a_headed.who == a_actor->GetHandle(); });
				if (through) {
					headed.push_back(*through);
				}
			}
			if (through) {
				original(a_actor, a_request, &through->doorway, cell, a_actor->GetWorldspace(), kAtDoor / 2.0f, a_arg7);
			} else {
				original(a_actor, a_request, a_goal, a_cell, a_world, a_radius, a_arg7);
			}
		}

		static void Install()
		{
			const auto entry = REL::Module::IsSE() ? std::span<const std::uint8_t>(kEntrySE) : std::span<const std::uint8_t>(kEntryAE);
			Hooks::AtEntry(original, REL::RelocationID(36804, 37820), entry, Thunk, "sight: a package's path");
		}
		static inline void (*original)(RE::Actor*, void*, const RE::NiPoint3*, RE::TESObjectCELL*, RE::TESWorldSpace*, float, void*) = nullptr;
	};

	// Where the player sends a follower ("I need you to do something", then a place, ID 40636): what
	// the camera's ray meets, cast (ID 18997) in the world the player is in. Through an open doorway
	// that was the shut wall behind it: the follower walked up to it, stood there for good, and no
	// longer came along either. Cast on in the space behind, the engine puts the order's marker there.
	struct OrderHook
	{
		static RE::NiAVObject* Thunk(RE::TESObjectCELL* a_cell, RE::bhkPickData& a_pick)
		{
			auto*       met = func(a_cell, a_pick);
			const auto  from = Portal::Havok::ToGame(a_pick.rayInput.from);
			const auto  ray = Portal::Havok::ToGame(a_pick.ray);
			const float hit = a_pick.rayOutput.HasHit() ? a_pick.rayOutput.hitFraction : 1.0f;
			for (const auto& opening : openings) {
				const auto  offset = from - opening.center;
				const float depth = offset.x * opening.inward.x + offset.y * opening.inward.y;
				const float speed = ray.x * opening.inward.x + ray.y * opening.inward.y;
				if (!opening.open || depth > 0.0f || speed <= 0.0f || hit * speed < -depth - kPassage) {
					continue;
				}
				const auto at = offset + ray * (-depth / speed);
				if (std::abs(at.x * opening.inward.y - at.y * opening.inward.x) > opening.halfWidth || std::abs(at.z) > opening.halfHeight) {
					continue;
				}
				RE::bhkPickData pick;
				pick.rayInput.from = Portal::Havok::ToHavok(opening.toBehind * (from + ray * ((kPassage - depth) / speed)));
				pick.rayInput.to = Portal::Havok::ToHavok(opening.toBehind * (from + ray));
				pick.rayInput.filterInfo = a_pick.rayInput.filterInfo;
				if (!opening.behindWorld->PickObject(pick) || !pick.rayOutput.HasHit()) {
					continue;
				}
				a_pick.rayInput.from = pick.rayInput.from;
				a_pick.rayInput.to = pick.rayInput.to;
				a_pick.rayOutput.hitFraction = pick.rayOutput.hitFraction;
				// The engine takes the space from the reference met. The ground is none: the door's.
				const auto& collidable = *pick.rayOutput.rootCollidable;
				return RE::TESHavokUtilities::FindCollidableRef(collidable) ? RE::TESHavokUtilities::FindCollidableObject(collidable) :
				                                                               RE::TESForm::LookupByID<RE::TESObjectREFR>(opening.behindDoor)->Get3D();
			}
			return met;
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// The area a fight keeps to (CombatAreaRadius and those derived from it): beyond it a fighter
	// does nothing but go back ("Return To Combat Area").
	struct CombatArea
	{
		std::uintptr_t       vtable;
		std::byte            unk08[0x28];
		RE::BGSWorldLocation place;  // 30
		float                radius;  // 48
	};
	static_assert(offsetof(CombatArea, place) == 0x30 && offsetof(CombatArea, radius) == 0x48);

	CombatArea* AreaOf(RE::CombatController* a_controller) { return reinterpret_cast<CombatArea*>(a_controller->GetRuntimeData().currentArea); }

	bool IsStandard(const CombatArea* a_area)
	{
		static const REL::Relocation<std::uintptr_t> standard{ RE::VTABLE_CombatAreaStandard[0] };
		return a_area->vtable == standard.address();
	}

	// Where a fighter that lost its target searches next (ID 44768): of the places its group
	// searches, one in the fighter's reach, none for places in the other space. Then it wandered
	// about its own side, away from the door. In a pursuit it is the doorway, when the area searched
	// is on the other side of it or takes it in.
	struct SearchHook
	{
		static constexpr std::array<std::uint8_t, 6> kEntry{ 0x4C, 0x8B, 0xDC, 0x57, 0x41, 0x56 };  // mov r11, rsp; push rdi; push r14

		static RE::CombatSearchLocation* Thunk(RE::CombatGroup* a_group, RE::Actor* a_fighter, std::uint32_t a_priority, float a_after)
		{
			const auto& area = a_group->searchTargetLoc;
			if (!chase || (area.space == chase->space && area.pos.GetDistance(chase->point) > a_group->searchRadius)) {
				return original(a_group, a_fighter, a_priority, a_after);
			}
			// Read by the caller before it asks again on this thread.
			thread_local RE::CombatSearchLocation doorway;
			doorway.loc.pos = chase->point;
			doorway.loc.space = const_cast<RE::TESForm*>(chase->space);
			doorway.timestamp.timeStamp = RE::AITimer::QTimer();
			// Seconds it stays worth a look: any at all, and the fighter runs there.
			doorway.unk20 = 10.0f;
			return &doorway;
		}

		static void Install() { Hooks::AtEntry(original, REL::RelocationID(43542, 44768), kEntry, Thunk, "sight: where a fight searches"); }
		static inline RE::CombatSearchLocation* (*original)(RE::CombatGroup*, RE::Actor*, std::uint32_t, float) = nullptr;
	};

	// Whether a place to search counts as searched (ID 49519): near enough and in the fighter's view.
	// Then it stopped in front of the open door and looked at it: the doorway is there to be reached.
	struct SearchedHook
	{
		static constexpr std::array<std::uint8_t, 5> kEntry{ 0x48, 0x89, 0x5C, 0x24, 0x08 };  // mov [rsp+8], rbx

		static bool Thunk(void* a_search, RE::Actor* a_fighter) { return !chase && original(a_search, a_fighter); }

		static void Install() { Hooks::AtEntry(original, REL::RelocationID(48535, 49519), kEntry, Thunk, "sight: whether a place is searched"); }
		static inline bool (*original)(void*, RE::Actor*) = nullptr;
	};

	// How far off the observer's heading a place is (ID 37773), here the target's.
	struct AngleHook
	{
		static float Thunk(RE::Actor* a_observer, const RE::NiPoint3* a_place)
		{
			if (!current || !current->across) {
				return func(a_observer, a_place);
			}
			const auto seenAt = current->ToObserver() * *a_place;
			return func(a_observer, &seenAt);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// The line of sight (ID 37768). Detection asks for the whole circle here: the angle goes into
	// its formula by itself (AngleHook).
	struct SightHook
	{
		static RE::ACTOR_LOS_LOCATION Thunk(RE::Actor* a_observer, RE::Actor* a_target, float a_viewCone)
		{
			return current ? Sees(a_observer, a_target, *current) : func(a_observer, a_target, a_viewCone);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// Before working a request off, its caller (ID 42742) drops it when the observer is far from
	// the player or from the target: the distance between two places (ID 18517, squared), "infinite"
	// between two spaces. Behind a doorway nobody detected anyone, each other included.
	struct Place
	{
		RE::NiPoint3       position;
		std::uint32_t      pad;
		const RE::TESForm* space;
	};
	struct FarHook
	{
		static float Thunk(const Place* a_observer, const Place* a_other)
		{
			if (a_observer->space != a_other->space) {
				if (const auto joined = Find(a_observer->space, a_other->space)) {
					return a_observer->position.GetSquaredDistance(joined->ToObserver() * a_other->position);
				}
			}
			return func(a_observer, a_other);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};
}

namespace Portal::Sight
{
	// Whether someone of one encounter zone may fight someone in another (ID 47331): only when the
	// first zone has no combat boundary. That keeps a dungeon's enemies off a player standing in
	// front of its open door, in their sight, and ends a fight the moment it starts. A doorway
	// between the two zones is a gap in the boundary, also once its door has swung shut behind the
	// player: a fight it ended then would end the pursuit through it.
	struct BoundaryHook
	{
		static bool Thunk(const RE::BGSEncounterZone* a_from, const RE::BGSEncounterZone* a_to)
		{
			if (func(a_from, a_to)) {
				return true;
			}
			std::shared_lock held(lock);
			return std::ranges::any_of(openings, [&](const Opening& a_opening) {
				return (a_opening.hereZone == a_from && a_opening.behindZone == a_to) || (a_opening.hereZone == a_to && a_opening.behindZone == a_from);
			});
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	void Install()
	{
		auto&      trampoline = SKSE::GetTrampoline();
		const auto requests = REL::RelocationID(41659, 42742);
		const auto detection = REL::RelocationID(36758, 37774);
		const auto site = [](REL::RelocationID a_function, std::ptrdiff_t a_se, std::ptrdiff_t a_ae, REL::RelocationID a_callee, std::string_view a_what) {
			const REL::Relocation<std::uintptr_t> at{ a_function, REL::Relocate(a_se, a_ae) };
			Hooks::RequireCall(at.address(), a_callee, a_what);
			return at.address();
		};
		Hooks::RedirectCall(DetectionHook::func, site(requests, 0x526, 0x67B, detection, "sight: detection"), DetectionHook::Thunk);
		// One hook for both calls: they lead to the same function.
		const auto distance = REL::RelocationID(18132, 18517);
		Hooks::RedirectCall(FarHook::func, site(requests, 0x3B4, 0x4FD, distance, "sight: an observer far from the player"), FarHook::Thunk);
		trampoline.write_call<5>(site(requests, 0x3D7, 0x520, distance, "sight: an observer far from its target"), FarHook::Thunk);
		DistanceHook::Install();
		Hooks::RedirectCall(StartCombatHook::func, site(REL::RelocationID(37608, 38561), 0x11A, 0x11C, REL::RelocationID(19397, 19824), "sight: whom a fight can start with"), StartCombatHook::Thunk);
		WhereHook::Install();
		PlaceSearchHook::Install();
		PathHook::Install();
		Hooks::RedirectCall(OrderHook::func, site(REL::RelocationID(39550, 40636), 0x295, Hooks::Offset(0, 0x28B, 0x28B, 0x29A), REL::RelocationID(18538, 18997), "sight: where a follower is sent"), OrderHook::Thunk);
		SearchHook::Install();
		SearchedHook::Install();
		const auto space = REL::RelocationID(19387, 19814);
		Hooks::RedirectCall(GoalSpaceHook<0>::func, site(REL::RelocationID(49062, 50010), 0x71, Hooks::Offset(0, 0x71, 0x71, 0x82), space, "sight: a path's goal"), GoalSpaceHook<0>::Thunk);
		Hooks::RedirectCall(GoalSpaceHook<1>::func, site(REL::RelocationID(49067, 50015), 0x10B, Hooks::Offset(0, 0x10B, 0x10B, 0x112), space, "sight: a path's goal ahead"), GoalSpaceHook<1>::Thunk);
		Hooks::RedirectCall(LastKnownHook::func, site(REL::RelocationID(49067, 50015), 0xCB, Hooks::Offset(0, 0xCB, 0xCB, 0xD2), REL::RelocationID(43509, 44733), "sight: a path's goal last known"), LastKnownHook::Thunk);
		Hooks::RedirectCall(AngleHook::func, site(detection, 0x217, Hooks::Offset(0, 0x217, 0x217, 0x220), REL::RelocationID(36757, 37773), "sight: a target's angle"), AngleHook::Thunk);
		const auto boundary = REL::RelocationID(46067, 47331);
		const auto fight = [&](REL::RelocationID a_function, std::ptrdiff_t a_se, std::ptrdiff_t a_ae) {
			Hooks::RedirectCall(BoundaryHook::func, site(a_function, a_se, a_ae, boundary, "sight: a combat boundary"), BoundaryHook::Thunk);
		};
		fight(REL::RelocationID(32471, 33218), 0x149, 0x121);
		fight(REL::RelocationID(45922, 47195), 0x616, 0x557);
		fight(REL::RelocationID(45923, 47196), 0x3C, 0x3C);
		fight(REL::RelocationID(47411, 48547), 0x320, 0x35B);
		if (REL::Module::IsSE()) {
			// Its copy of ID 47196, inlined.
			fight(REL::RelocationID(45922, 47195), 0x2F6, 0);
		}
		Hooks::RedirectCall(SightHook::func, site(detection, 0x29C, Hooks::Offset(0, 0x297, 0x297, 0x2A0), REL::RelocationID(36752, 37768), "sight: line of sight"), SightHook::Thunk);
	}

	void Update(const std::vector<Doorway>& a_doorways)
	{
		std::vector<Opening> now;
		std::vector<Drawn>   drawn;
		for (const auto& doorway : a_doorways) {
			drawn.push_back({ SpaceOf(doorway.behind), doorway.drawn.Invert() });
			if (!doorway.mapping) {
				continue;
			}
			const auto& mapping = *doorway.mapping;
			now.push_back({ SpaceOf(doorway.here), SpaceOf(doorway.behind), doorway.hereDoor, doorway.behindDoor, RE::NiPointer<RE::bhkWorld>(doorway.here->GetbhkWorld()), RE::NiPointer<RE::bhkWorld>(doorway.behind->GetbhkWorld()),
				doorway.here->GetRuntimeData().loadedData->encounterZone, doorway.behind->GetRuntimeData().loadedData->encounterZone, mapping.toLinked,
				mapping.toLinked.Invert(), drawn.back().fromDrawn, mapping.sourceCenter, mapping.inward, mapping.halfWidth, mapping.halfHeight, doorway.open });
		}
		{
			std::unique_lock held(lock);
			openings.swap(now);
			drawnSpaces.swap(drawn);
		}
		NoteFollowers();
		NoteFighters();
		UpdateFollowers();
	}

	void Forget()
	{
		fighters.clear();
		followers.clear();
		withPlayer.clear();
		{
			std::scoped_lock held(headedLock);
			headed.clear();
		}
		Update({});
	}

	void UseDoors()
	{
		SendHeaded();
		UseAskedDoors();
	}

	Pursuit::Pursuit(RE::Actor* a_attacker, RE::TESObjectREFR* a_target, bool a_shootsThrough)
	{
		auto* attackerCell = a_attacker->GetParentCell();
		auto* targetCell = a_target->GetParentCell();
		// (Moved between cells, or being put into the world: no place to go after.)
		if (!attackerCell || !targetCell || SpaceOf(attackerCell) == SpaceOf(targetCell)) {
			return;
		}
		const auto* from = SpaceOf(attackerCell);
		const auto* to = SpaceOf(targetCell);
		const auto  attacker = a_attacker->GetPosition();
		const auto  target = a_target->GetPosition();
		std::shared_lock held(lock);
		const auto way = ShortestWay(from, attacker, to, target);
		// Through an open doorway an archer or a mage with an aimed spell shoots, keeping its distance
		// (Ranged): walked through, it stood in front of its target with a bow in hand.
		if (!way || (way->opening->open && a_shootsThrough)) {
			return;
		}
		const auto*  best = way->opening;
		const Joined joined{ {}, best, true, way->fromHere };
		chase_ = { a_target, InDoorway(joined, attacker, target), from };
		::chase = &chase_;
		held_ = true;
		// Having come to the doorway after whom it fights, it goes through: on the far side the two
		// share a space, and the engine's fight is whole.
		if (AtDoorway(attacker, chase_.point, best->halfHeight)) {
			UseDoor(a_attacker, way->fromHere ? best->hereDoor : best->behindDoor, false);
		}
	}

	void KeepArea(RE::CombatController* a_controller, const RE::Actor* a_attacker)
	{
		auto*       area = AreaOf(a_controller);
		const auto* cell = a_attacker->GetParentCell();
		// (Around a post, a guard's, it stays there.)
		if (area && cell && IsStandard(area) && area->place.space != SpaceOf(cell)) {
			area->place.pos = a_attacker->GetPosition();
			area->place.space = const_cast<RE::TESForm*>(SpaceOf(cell));
		}
	}

	Pursuit::~Pursuit()
	{
		if (held_) {
			::chase = nullptr;
		}
	}

	std::optional<RE::NiPoint3> Chased(const RE::TESObjectREFR* a_ref)
	{
		return ::chase && ::chase->target == a_ref ? std::optional(::chase->point) : std::nullopt;
	}

	RE::NiPoint3 PartOf(RE::Actor* a_actor, RE::ACTOR_LOS_LOCATION a_part, const RE::NiTransform* a_fromDrawn)
	{
		using Part = RE::ACTOR_LOS_LOCATION;
		auto* middleHigh = a_actor->GetActorRuntimeData().currentProcess->middleHigh;
		auto* node = !middleHigh || a_part == Part::kFeet ? nullptr : a_part == Part::kTorso ? middleHigh->torsoNode : middleHigh->headNode;
		if (!node) {
			return a_actor->CalculateLOSLocation(a_part);  // from its position
		}
		return a_fromDrawn ? *a_fromDrawn * node->world.translate : node->world.translate;
	}

	std::optional<RE::NiTransform> FromDrawn(const RE::TESObjectREFR* a_ref)
	{
		const auto* cell = a_ref->GetParentCell();
		if (!cell) {
			return std::nullopt;
		}
		const auto*      space = SpaceOf(cell);
		std::shared_lock held(lock);
		const auto       found = std::ranges::find(drawnSpaces, space, &Drawn::space);
		return found != drawnSpaces.end() ? std::optional(found->fromDrawn) : std::nullopt;
	}

	std::optional<Aim> AimOf(const RE::Actor* a_attacker, const RE::TESObjectREFR* a_target)
	{
		const auto* attackerCell = a_attacker->GetParentCell();
		const auto* targetCell = a_target->GetParentCell();
		if (!attackerCell || !targetCell) {
			return std::nullopt;
		}
		const auto*      attackerSpace = SpaceOf(attackerCell);
		const auto*      targetSpace = SpaceOf(targetCell);
		std::shared_lock held(lock);
		if (attackerSpace == targetSpace) {
			const auto drawn = std::ranges::find(drawnSpaces, attackerSpace, &Drawn::space);
			if (drawn == drawnSpaces.end()) {
				return std::nullopt;
			}
			return Aim{ {}, drawn->fromDrawn, drawn->fromDrawn, true, false, attackerSpace };
		}
		for (const auto& opening : openings) {
			if (!opening.open) {
				continue;
			}
			if (opening.here == attackerSpace && opening.behind == targetSpace) {
				return Aim{ opening.toHere, {}, opening.fromDrawn, false, true, attackerSpace };
			}
			if (opening.behind == attackerSpace && opening.here == targetSpace) {
				return Aim{ opening.toBehind, opening.fromDrawn, {}, true, true, attackerSpace };
			}
		}
		return std::nullopt;
	}

	// Long enough for an archer to step aside for a shot: without one it stood in the corridor.
	constexpr std::chrono::seconds kNoShot{ 4 };

	bool OutOfSight(const RE::Actor* a_attacker, const RE::TESObjectREFR* a_target)
	{
		const auto       now = std::chrono::steady_clock::now();
		std::scoped_lock held(resultsLock);
		const auto       known = std::ranges::find_if(results, [&](const Result& a_known) { return a_known.observer == a_attacker->GetFormID() && a_known.target == a_target->GetFormID(); });
		return known != results.end() && now - known->at < std::chrono::seconds(1) && now - known->seenAt > kNoShot;
	}

	bool ClearAcross(RE::Actor* a_attacker, const RE::NiPoint3& a_from, const RE::NiPoint3& a_to, const RE::TESObjectREFR* a_target)
	{
		const auto joined = Find(SpaceOf(a_attacker->GetParentCell()), SpaceOf(a_target->GetParentCell()));
		assert(joined && joined->across);
		const auto& toTarget = joined->fromHere ? joined->opening->toBehind : joined->opening->toHere;
		return SeesThrough(*joined, a_from, toTarget * a_to, GroupOf(a_attacker), a_target);
	}

	json Explain(RE::Actor* a_observer, RE::Actor* a_target)
	{
		json       trace = json::array();
		const auto joined = Find(SpaceOf(a_observer->GetParentCell()), SpaceOf(a_target->GetParentCell()));
		const auto fights = a_observer->GetActorRuntimeData().currentCombatTarget.get();
		json       out{ { "joined", joined.has_value() }, { "level", a_observer->RequestDetectionLevel(a_target) }, { "inCombat", a_observer->IsInCombat() },
			{ "fights", fights ? fights->GetDisplayFullName() : "" }, { "noShot", OutOfSight(a_observer, a_target) } };
		if (auto* controller = a_observer->GetActorRuntimeData().combatController) {
			// What the fight's AI is doing: the nodes of its behaviour tree each of its threads is in.
			json threads = json::array();
			for (auto* thread : controller->behaviorController->activeThreads) {
				std::string path;
				for (const auto& frame : thread->stackFrame) {
					path += std::string(frame.first->name.c_str()) + "/";
				}
				threads.push_back(path + (thread->currentNode ? thread->currentNode->name.c_str() : ""));
			}
			// How its way to the target is doing: "Advance" and "Surround" keep the same data, their path
			// first (CombatPath::STATE: 2 on it, 5 none found) and the place around the target.
			json advance;
			for (auto* thread : controller->behaviorController->activeThreads) {
				const std::string_view node = thread->currentNode ? thread->currentNode->name.c_str() : "";
				if (node != "Advance" && node != "Surround") {
					continue;
				}
				const auto& data = thread->GetCurrentStackObject<RE::CombatBehaviorAdvance>();
				advance = { { "node", node } };
				if (data.path) {
					advance["path"] = { data.path->state, data.path->last_state };
				}
				if (node == "Advance" && data.searchResult) {
					const auto& around = data.searchResult->search->P;
					advance["around"] = { around.x, around.y, around.z };
					advance["reach"] = data.searchResult->search->r;
					if (const auto* place = data.searchResult->ans) {
						advance["place"] = { place->V.x, place->V.y, place->V.z };
					}
				}
			}
			json targets = json::array();
			for (const auto& target : controller->combatGroup->targets) {
				const auto& known = target.lastKnownLoc;
				targets.push_back({ { "target", std::format("{:08X}", target.targetHandle.get() ? target.targetHandle.get()->GetFormID() : 0) }, { "level", target.detectLevel },
					{ "flags", target.flags.underlying() }, { "sinceDetected", RE::AITimer::QTimer() - target.unk8C.timeStamp }, { "stealthPoints", target.stealthPoints }, { "knownAt", { known.pos.x, known.pos.y, known.pos.z } }, { "knownIn", std::format("{:08X}", known.space ? known.space->GetFormID() : 0) } });
			}
			const auto& state = *controller->state;
			out["combat"] = { { "fleeing", state.isFleeing }, { "detected", state.isDetected }, { "targetLost", state.targetLost },
				// Of the group's flags (ID 46949): its place known (0 holds a drawn arrow back), and no
				// line of sight to it.
				{ "known", state.unk07 != 0 }, { "outOfSight", state.unk0A != 0 }, { "unreachable", state.unreachableLocations.size() },
				{ "threads", threads }, { "advance", advance }, { "targets", targets } };
			if (const auto* area = AreaOf(controller)) {
				const auto& at = area->place;
				out["combat"]["area"] = { { "standard", IsStandard(area) }, { "radius", area->radius }, { "at", { at.pos.x, at.pos.y, at.pos.z } }, { "in", std::format("{:08X}", at.space ? at.space->GetFormID() : 0) },
					{ "away", at.pos.GetDistance(a_observer->GetPosition()) } };
			}
			json  doors = json::array();
			auto& group = *controller->combatGroup;
			for (const auto& door : group.searchDoors) {
				doors.push_back({ std::format("{:08X}", door.doorHandle.get() ? door.doorHandle.get()->GetFormID() : 0), std::format("{:08X}", door.linkedDoorHandle.get() ? door.linkedDoorHandle.get()->GetFormID() : 0),
					door.unk08, door.unk09, door.unk0A });
			}
			out["combat"]["search"] = { { "state", group.searchState }, { "radius", group.searchRadius }, { "at", { group.searchTargetLoc.pos.x, group.searchTargetLoc.pos.y, group.searchTargetLoc.pos.z } },
				{ "in", std::format("{:08X}", group.searchTargetLoc.space ? group.searchTargetLoc.space->GetFormID() : 0) }, { "doors", doors }, { "locations", group.searchLocations.size() } };
		}
		if (const auto* from = SpaceOf(a_observer->GetParentCell()); from != SpaceOf(a_target->GetParentCell())) {
			if (const auto way = ShortestWay(from, a_observer->GetPosition(), SpaceOf(a_target->GetParentCell()), a_target->GetPosition())) {
				const auto at = InDoorway(Joined{ {}, way->opening, true, way->fromHere }, a_observer->GetPosition(), a_target->GetPosition());
				out["pursuedIn"] = { at.x, at.y, at.z };
			}
		}
		if (joined) {
			out["across"] = joined->across;
			out["seen"] = static_cast<int>(Sees(a_observer, a_target, *joined, &trace));
			out["steps"] = trace;
		}
		return out;
	}

	json Status()
	{
		json doorways = json::array();
		{
			std::shared_lock held(lock);
			for (const auto& opening : openings) {
				doorways.push_back({ { "here", std::format("{:08X}", opening.here->GetFormID()) }, { "behind", std::format("{:08X}", opening.behind->GetFormID()) },
					{ "center", { opening.center.x, opening.center.y, opening.center.z } } });
			}
		}
		json coming = json::array();
		for (const auto& follower : followers) {
			const auto who = follower.fighter.who.get();
			coming.push_back({ { "who", std::format("{:08X}", who ? who->GetFormID() : 0) }, { "door", std::format("{:08X}", follower.fighter.farDoor) }, { "through", follower.through },
				{ "in", std::chrono::duration<float>(follower.due - std::chrono::steady_clock::now()).count() } });
		}
		json             last = json::array();
		const auto       now = std::chrono::steady_clock::now();
		std::scoped_lock held(resultsLock);
		for (const auto& result : results) {
			auto* observer = RE::TESForm::LookupByID<RE::Actor>(result.observer);
			auto* target = RE::TESForm::LookupByID<RE::Actor>(result.target);
			last.push_back({ { "observer", observer ? observer->GetDisplayFullName() : "?" }, { "observerId", std::format("{:08X}", result.observer) },
				{ "target", target ? target->GetDisplayFullName() : "?" }, { "level", result.level }, { "seen", result.seen },
				{ "secondsAgo", std::chrono::duration<float>(now - result.at).count() } });
		}
		return { { "doorways", doorways }, { "followers", coming }, { "detections", last }, { "worked", worked.load() }, { "detectionOn", RE::ProcessLists::GetSingleton()->runDetection } };
	}
}
