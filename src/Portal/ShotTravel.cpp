#include "Portal/ShotTravel.h"

#include "Hooks.h"
#include "Portal/RemoteCell.h"
#include "Tune.h"

#include <mutex>
#include <shared_mutex>

namespace
{
	using namespace Portal;

	// Each world is closed off around its own door, up to 26 units in front of the door plane
	// (Whiterun Stables): neither is cast this close to it, as for a line of sight (Sight).
	constexpr float kPassage = 40.0f;
	// A shot is drawn on both sides of the doorway from where it will be in the doorway this frame:
	// a fast one covers the passage's length in a frame.
	constexpr float kLookAhead = 1.0f / 30.0f;
	// A shot that changed sides is listed with its new side's shapes at once, but the engine's own
	// placing of its 3D may lag that by a frame.
	constexpr int kUnmaskedFrames = 4;

	// 0: shots stop in the doorway, as without the passage (for comparing).
	const Tune::Number kTravel{ "shots.travel", 1.0f };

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

	// Only what flies straight on by itself: arrows, bolts, and spells' missiles. Not the ones that
	// are a cone, a beam or a stream from the hands, nor what is thrown to bounce (grenades).
	bool Travels(const RE::Projectile* a_shot)
	{
		return a_shot->Is(RE::FormType::ProjectileMissile) || a_shot->Is(RE::FormType::ProjectileArrow);
	}

	// A doorway this frame. Worked out in the player's space's coordinates, where both sides are
	// drawn.
	struct Opening
	{
		const RE::TESForm* here;
		const RE::TESForm* behind;
		RE::FormID         door;   // in the player's space
		RemoteCell*        space;  // main thread only: a space let go is taken out at once (SpaceLetGo)
		Doors::Mapping     mapping;
		RE::NiTransform    toBehind;
		RE::NiTransform    toHere;
	};
	// Shots are moved on the job threads (ID 44122, one job each), while the main thread waits.
	std::shared_mutex    openingsLock;
	std::vector<Opening> openings;
	std::atomic<bool>    anyOpening = false;

	// Through a doorway this frame, waiting for the main thread to put it on the other side.
	struct Crossing
	{
		RE::NiPointer<RE::Projectile> shot;
		RE::FormID                    door;
		bool                          toBehind;
	};
	std::mutex            crossingsLock;
	std::vector<Crossing> crossings;

	std::uint32_t carried = 0, dropped = 0;
	std::string   lastCarried = "none";

	RE::hkVector4 ToHavok(const RE::NiPoint3& a_point)
	{
		const float scale = RE::bhkWorld::GetWorldScale();
		return { a_point.x * scale, a_point.y * scale, a_point.z * scale, 0.0f };
	}

	void PlacePhantom(RE::Projectile* a_shot, const RE::NiPoint3& a_at)
	{
		static REL::Relocation<void (*)(RE::bhkSimpleShapePhantom*, const RE::hkVector4*)> place{ REL::RelocationID(76895, 78771) };
		const auto                                                                          at = ToHavok(a_at);
		place(a_shot->GetProjectileRuntimeData().unk0E0, &at);
	}

	using Move_t = void (*)(RE::Projectile*, const RE::NiPoint3*, const RE::NiPoint3*);
	Move_t moveOriginal = nullptr;

	// As the engine's move does when nothing is in the way: its direction and the distance flown,
	// the phantom and the reference where it got to.
	void MoveByHand(RE::Projectile* a_shot, const RE::NiPoint3& a_from, const RE::NiPoint3& a_to)
	{
		auto&               data = a_shot->GetProjectileRuntimeData();
		RE::BSSpinLockGuard guard(data.unk0E8);
		const auto          step = a_to - a_from;
		const float         length = step.Length();
		data.velocity = length > 1e-4f ? step / length : RE::NiPoint3{};
		data.distanceMoved += length;
		PlacePhantom(a_shot, a_to);
		a_shot->SetPosition(a_to);
	}

	// a_shot's step heads through a doorway: cast in its own world up to the passage, flown by hand
	// through it, and past it handed to the main thread for the other side. a_enter and a_leave:
	// where along the step it reaches the passage and leaves it (0 at a_from, 1 at a_to).
	void Pass(RE::Projectile* a_shot, const RE::NiPoint3& a_from, const RE::NiPoint3& a_to, float a_enter, float a_leave, RE::FormID a_door, bool a_toBehind)
	{
		const auto at = [&](float a_along) { return a_from + (a_to - a_from) * a_along; };
		auto       from = a_from;
		if (a_enter > 0.0f) {
			const auto stop = at(a_enter);
			auto&      impacts = a_shot->GetProjectileRuntimeData().impacts;
			const auto before = impacts.size();
			moveOriginal(a_shot, &a_from, &stop);
			// It met something on the way to the doorway: the rest is the engine's next frame.
			if (impacts.size() != before || a_shot->GetPosition().GetSquaredDistance(stop) > 1.0f) {
				return;
			}
			from = stop;
		}
		const bool through = a_leave <= 1.0f;
		MoveByHand(a_shot, from, through ? at(a_leave) : a_to);
		if (through) {
			std::scoped_lock lock(crossingsLock);
			crossings.push_back({ RE::NiPointer<RE::Projectile>(a_shot), a_door, a_toBehind });
		}
	}

	// The engine's move of a shot by one step (ID 44199, SE 43008): its phantom cast from a_from to
	// a_to in its cell's world, then there, or stopped by what it met. Called for each shot on the
	// job threads, by missiles and arrows each frame and once at their launch.
	void MoveThunk(RE::Projectile* a_shot, const RE::NiPoint3* a_from, const RE::NiPoint3* a_to)
	{
		if (!anyOpening.load(std::memory_order_relaxed) || !Travels(a_shot) || kTravel == 0.0f) {
			moveOriginal(a_shot, a_from, a_to);
			return;
		}
		struct Through
		{
			float      enter;
			float      leave;
			RE::FormID door;
			bool       toBehind;
		};
		std::optional<Through> through;
		{
			std::shared_lock lock(openingsLock);
			const auto*      space = SpaceOf(a_shot->GetParentCell());
			for (const auto& opening : openings) {
				const bool here = space == opening.here;
				if (!here && space != opening.behind) {
					continue;
				}
				const auto  from = here ? *a_from : opening.toHere * *a_from;
				const auto  to = here ? *a_to : opening.toHere * *a_to;
				// Depth towards the side it heads for.
				const float way = here ? 1.0f : -1.0f;
				const float fromDepth = way * Doors::Locate(opening.mapping, from).depth;
				const float toDepth = way * Doors::Locate(opening.mapping, to).depth;
				if (toDepth <= fromDepth || toDepth <= -kPassage || fromDepth >= kPassage) {
					continue;
				}
				const auto along = [&](float a_depth) { return (a_depth - fromDepth) / (toDepth - fromDepth); };
				if (!Doors::InOpening(opening.mapping, Doors::Locate(opening.mapping, from + (to - from) * along(0.0f)))) {
					continue;
				}
				through = Through{ along(-kPassage), along(kPassage), opening.door, here };
				break;
			}
		}
		if (through) {
			Pass(a_shot, *a_from, *a_to, through->enter, through->leave, through->door, through->toBehind);
		} else {
			moveOriginal(a_shot, a_from, a_to);
		}
	}

	// Into the other side's cell and world, where it is drawn, flying on as it was.
	void Carry(RE::Projectile* a_shot, const Opening& a_opening, bool a_toBehind)
	{
		static REL::Relocation<void (*)(RE::TESObjectCELL*, RE::TESObjectREFR*, bool)>        addReference{ REL::RelocationID(19000, 19411) };
		static REL::Relocation<void (*)(RE::Projectile*, bool, bool, RE::NiAVObject*)> place3D{ REL::RelocationID(43020, 44211) };
		const auto& map = a_toBehind ? a_opening.toBehind : a_opening.toHere;
		auto&       data = a_shot->GetProjectileRuntimeData();
		const auto  was = a_shot->GetPosition();
		const auto  position = map * was;
		data.velocity = map.rotate * data.velocity;
		data.linearVelocity = map.rotate * data.linearVelocity;
		a_shot->data.angle.z += a_toBehind ? a_opening.mapping.yawDelta : -a_opening.mapping.yawDelta;
		a_shot->SetPosition(position);
		auto* cell = a_toBehind ? ItemTravel::CellAt(a_opening.space->Cells(), position) : ItemTravel::PlayerCellAt(position);
		auto* from = a_shot->GetParentCell();
		// Out of the old cell's lists, into the new one's, its 3D under the new cell's node. The
		// phantom stays in the world it is in (Projectile::InitHavok, ID 44114, makes one only when
		// there is none).
		addReference(cell, a_shot, false);
		auto* phantom = reinterpret_cast<RE::bhkSerializable*>(data.unk0E0);
		auto* world = cell->GetbhkWorld();
		if (phantom->GetWorld1() != world->GetWorld1()) {
			phantom->MoveToWorld(world);
		}
		PlacePhantom(a_shot, position);
		// Drawn there in this frame already: its 3D is placed by the engine before its next step,
		// under its old cell's node meanwhile.
		if (auto* root = a_shot->Get3D()) {
			place3D(a_shot, true, true, root);
			RE::NiUpdateData update;
			root->Update(update);
			Manager::ListShapes(root, a_toBehind ? a_opening.door : 0);
			ItemTravel::ShowUnmasked(root, kUnmaskedFrames);
		}
		++carried;
		lastCarried = std::format("{:08X} '{}' {} through the door {:08X}, cell {:08X} -> {:08X}", a_shot->GetFormID(), a_shot->GetBaseObject()->GetName(),
			a_toBehind ? "in" : "out", a_opening.door, from->GetFormID(), cell->GetFormID());
		logger::info("portal: shot {} at ({:.0f},{:.0f},{:.0f}), {:.0f} units a second", lastCarried, was.x, was.y, was.z, data.linearVelocity.Length());
	}

	void CarryAcross()
	{
		std::vector<Crossing> due;
		{
			std::scoped_lock lock(crossingsLock);
			due.swap(crossings);
		}
		for (const auto& crossing : due) {
			const auto opening = std::ranges::find(openings, crossing.door, &Opening::door);
			const bool gone = crossing.shot->IsDeleted() || crossing.shot->GetProjectileRuntimeData().flags.any(RE::Projectile::Flags::kDestroyed);
			if (opening == openings.end() || gone) {
				// Its doorway went meanwhile: it flies on in the world it is in.
				++dropped;
				continue;
			}
			Carry(crossing.shot.get(), *opening, crossing.toBehind);
		}
	}

	// Every shot flying in a space with an open doorway: masked as the side it is in (launched in
	// a merged room, or come through, it is there before the room's shapes are next listed), and
	// drawn on both sides while it is in the doorway, beyond the door plane in its own world.
	void Watch()
	{
		auto*               manager = RE::Projectile::Manager::GetSingleton();
		RE::BSSpinLockGuard guard(manager->projectileLock);
		for (const auto* list : { &manager->unlimited, &manager->limited }) {
			for (const auto& handle : *list) {
				const auto shot = handle.get();
				const bool live = shot && Travels(shot.get()) && !shot->GetProjectileRuntimeData().flags.any(RE::Projectile::Flags::kDestroyed);
				auto*      root = live ? shot->Get3D() : nullptr;
				if (!root) {
					continue;
				}
				const auto* space = SpaceOf(shot->GetParentCell());
				for (const auto& opening : openings) {
					const bool here = space == opening.here;
					if (!here && space != opening.behind) {
						continue;
					}
					Manager::ListShapes(root, here ? 0 : opening.door);
					const auto&        toHere = here ? RE::NiTransform{} : opening.toHere;
					const auto         position = toHere * shot->GetPosition();
					const auto         velocity = toHere.rotate * shot->GetProjectileRuntimeData().linearVelocity;
					const float        way = here ? 1.0f : -1.0f;
					const RE::NiPoint3 inward{ opening.mapping.inward.x, opening.mapping.inward.y, 0.0f };
					const float        depth = way * Doors::Locate(opening.mapping, position).depth;
					const float        speed = way * velocity.Dot(inward);
					if (speed > 0.0f && depth < kPassage && depth + speed * kLookAhead > -kPassage &&
						Doors::InOpening(opening.mapping, Doors::Locate(opening.mapping, position + velocity * (-depth / speed)))) {
						ItemTravel::ShowUnmasked(root, 1);
					}
					break;
				}
			}
		}
	}
}

namespace Portal::ShotTravel
{
	void Install()
	{
		// mov rax, rsp; push rbp; then push r14 on AE, push rdi and push r12 on SE.
		static constexpr std::array<std::uint8_t, 6> kAE{ 0x48, 0x8B, 0xC4, 0x55, 0x41, 0x56 };
		static constexpr std::array<std::uint8_t, 7> kSE{ 0x48, 0x8B, 0xC4, 0x55, 0x57, 0x41, 0x54 };
		const auto entry = REL::Module::IsAE() ? std::span<const std::uint8_t>(kAE) : std::span<const std::uint8_t>(kSE);
		moveOriginal = Hooks::AtEntry(REL::RelocationID(43008, 44199), entry, MoveThunk, "shots: a shot's move");
	}

	void Update(const std::vector<ItemTravel::Doorway>& a_doorways)
	{
		{
			std::unique_lock lock(openingsLock);
			openings.clear();
			for (const auto& doorway : a_doorways) {
				const auto mapping = doorway.open ? Doors::TryCompute(doorway.pair) : std::nullopt;
				if (mapping) {
					openings.push_back({ SpaceOf(RE::PlayerCharacter::GetSingleton()->GetParentCell()), SpaceOf(doorway.space->Cell()), doorway.pair.sourceDoor, doorway.space, *mapping,
						mapping->toLinked, mapping->toLinked.Invert() });
				}
			}
			anyOpening = !openings.empty();
		}
		CarryAcross();
		if (!openings.empty()) {
			Watch();
		}
	}

	void SpaceLetGo(RemoteCell& a_space)
	{
		std::unique_lock lock(openingsLock);
		std::erase_if(openings, [&](const Opening& a_opening) { return a_opening.space == &a_space; });
		anyOpening = !openings.empty();
	}

	json Status()
	{
		std::shared_lock lock(openingsLock);
		return { { "openings", openings.size() }, { "carried", carried }, { "dropped", dropped }, { "last", lastCarried } };
	}
}
