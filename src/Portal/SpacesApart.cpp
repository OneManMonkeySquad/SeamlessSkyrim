#include "Portal/SpacesApart.h"

#include <shared_mutex>

#include "Hooks.h"
#include "Portal/Havok.h"

namespace
{
	struct Side
	{
		RE::FormID   world = 0;
		RE::NiPoint3 door;  // a gate's, with the direction into this side; none: the whole space
		RE::NiPoint3 into;
		bool         operator==(const Side&) const = default;
	};

	struct Spaces
	{
		Side one;
		Side other;
		bool gate = false;
		bool operator==(const Spaces&) const = default;
	};

	// The filter is asked by the physics' threads, so what they may be reading is never changed or
	// freed: a few entries for each gate been to.
	std::vector<std::unique_ptr<const Spaces>> known;
	std::atomic<const Spaces*>                 spaces = nullptr;

	void Use(const Spaces& a_spaces)
	{
		auto at = std::ranges::find_if(known, [&](const auto& a_known) { return *a_known == a_spaces; });
		if (at == known.end()) {
			at = known.insert(known.end(), std::make_unique<const Spaces>(a_spaces));
		}
		spaces = at->get();
	}

	// The land is no reference's, and asked whose it is the engine names the land of the player's grid
	// at that place, whichever it is (FindCollidableObject). So the land bodies of the cells attached
	// on both sides, with their worldspace. One not listed (a cell attached this frame) is taken for
	// anybody's, as without us.
	struct Land
	{
		const RE::hkpCollidable* body;
		RE::FormID               world;
		bool                     operator==(const Land&) const = default;
	};
	std::vector<Land> lands;  // by body
	std::shared_mutex landsLock;

	RE::FormID WorldOf(const RE::TESObjectREFR* a_ref)
	{
		const auto* world = a_ref->GetWorldspace();
		return world ? world->GetFormID() : 0;
	}

	// 0: not known.
	RE::FormID WorldOf(const RE::hkpCollidable& a_body)
	{
		if (a_body.GetCollisionLayer() == RE::COL_LAYER::kCameraPick) {
			return WorldOf(RE::PlayerCharacter::GetSingleton());
		}
		if ((a_body.broadPhaseHandle.collisionFilterInfo.filter & RE::hkpCollidable::kBelongsTo) == RE::hkpCollidable::kTerrain) {
			std::shared_lock lock(landsLock);
			const auto       land = std::ranges::lower_bound(lands, &a_body, {}, &Land::body);
			return land != lands.end() && land->body == &a_body ? land->world : 0;
		}
		auto*       object = RE::TESHavokUtilities::FindCollidableObject(a_body);
		const auto* ref = object ? RE::TESObjectREFR::FindReferenceFor3D(object) : nullptr;
		return ref ? WorldOf(ref) : 0;
	}

	// Whether the lands attached are others than at the last look.
	bool LookForLands(const std::vector<RE::TESObjectCELL*>& a_behind)
	{
		std::vector<Land> now;
		const auto        add = [&](RE::TESObjectCELL* a_cell) {
			const auto* havok = a_cell && a_cell->IsExteriorCell() ? a_cell->extraList.GetByType<RE::ExtraHavok>() : nullptr;
			if (!havok || !havok->cellMopp) {
				return;
			}
			for (const auto& quad : havok->cellMopp->rigidBodies) {
				if (quad) {
					now.push_back({ &quad->GetRigidBody()->collidable, a_cell->GetRuntimeData().worldSpace->GetFormID() });
				}
			}
		};
		std::ranges::for_each(a_behind, add);
		auto* grid = RE::TES::GetSingleton()->gridCells;
		for (std::uint32_t x = 0; x < grid->length; ++x) {
			for (std::uint32_t y = 0; y < grid->length; ++y) {
				add(grid->GetCell(x, y));
			}
		}
		std::ranges::sort(now, {}, &Land::body);
		if (now == lands) {
			return false;
		}
		std::unique_lock lock(landsLock);
		lands = std::move(now);
		return true;
	}

	// What moves by itself goes through a gate without changing its space (a thing thrown).
	bool Fixed(const RE::hkpCollidable& a_body)
	{
		if (a_body.broadPhaseHandle.type != static_cast<std::int8_t>(RE::hkpWorldObject::BroadPhaseType::kEntity)) {
			return false;
		}
		const auto type = a_body.GetOwner<RE::hkpRigidBody>()->motion.type.get();
		return type == RE::hkpMotion::MotionType::kFixed || type == RE::hkpMotion::MotionType::kKeyframed;
	}

	// Its middle on the other side of the gate.
	bool Astray(const RE::hkpCollidable& a_fixed, const Side& a_side)
	{
		RE::hkAabb box;
		a_fixed.shape->GetAabbImpl(a_fixed.GetOwner<RE::hkpRigidBody>()->motion.motionState.transform, 0.0f, box);
		const auto middle = (Portal::Havok::ToGame(box.min) + Portal::Havok::ToGame(box.max)) * 0.5f;
		return (middle - a_side.door).Dot(a_side.into) < 0.0f;
	}

	// a_world: whose the one that meets a_body is; a_person: whether that is someone walking, who
	// belongs to the other space as soon as they are through the gate.
	bool InTheWay(const RE::hkpCollidable& a_body, RE::FormID a_world, bool a_person, const Spaces& a_spaces)
	{
		const auto  body = WorldOf(a_body);
		const auto* side = body == a_spaces.one.world ? &a_spaces.one : body == a_spaces.other.world ? &a_spaces.other : nullptr;
		if (!side || a_world != (side == &a_spaces.one ? a_spaces.other : a_spaces.one).world) {
			return false;
		}
		return !a_spaces.gate || (Fixed(a_body) && (a_person || Astray(a_body, *side)));
	}

	bool Person(const RE::hkpCollidable& a_body) { return a_body.GetCollisionLayer() == RE::COL_LAYER::kCharController; }

	// Havok hands its hkBool back through a pointer.
	struct PairHook
	{
		static bool* Thunk(const void* a_filter, bool* a_result, const RE::hkpCollidable& a_one, const RE::hkpCollidable& a_other)
		{
			func(a_filter, a_result, a_one, a_other);
			if (const auto* now = spaces.load(std::memory_order_acquire); now && *a_result && (InTheWay(a_one, WorldOf(a_other), Person(a_other), *now) || InTheWay(a_other, WorldOf(a_one), Person(a_one), *now))) {
				*a_result = false;
			}
			return a_result;
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	std::optional<Spaces> gate;  // the one in view, its doors' places left open

	thread_local RE::FormID raysOf = 0;  // RaysOf

	// A ray doesn't say whose it is. One from or to somewhere near the player is taken for one of the
	// player's space: the crosshair's, what is underfoot, an enemy's look at the player.
	struct RayHook
	{
		static bool* Thunk(const void* a_filter, bool* a_result, const RE::hkpWorldRayCastInput& a_ray, const RE::hkpCollidable& a_body)
		{
			func(a_filter, a_result, a_ray, a_body);
			if (raysOf) {
				*a_result = *a_result && WorldOf(a_body) == raysOf;
				return a_result;
			}
			if (const auto* now = spaces.load(std::memory_order_acquire); now && *a_result) {
				constexpr float kNear = 300.0f;
				const auto*     player = RE::PlayerCharacter::GetSingleton();
				const auto      at = player->GetPosition();
				if ((Portal::Havok::ToGame(a_ray.from).GetDistance(at) < kNear || Portal::Havok::ToGame(a_ray.to).GetDistance(at) < kNear) &&
					InTheWay(a_body, WorldOf(player), false, *now)) {
					*a_result = false;
				}
			}
			return a_result;
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	void AskAnew(RE::Actor* a_actor)
	{
		auto* controller = a_actor->GetCharController();
		if (!controller) {
			return;  // asked about when it gets one
		}
		static REL::Relocation<void (*)(RE::hkpWorld*, RE::hkpEntity*, int, int)> updateEntity{ REL::RelocationID(60509, 61321) };
		static REL::Relocation<void (*)(RE::hkpWorld*, RE::hkpPhantom*, int)>     updatePhantom{ REL::RelocationID(60511, 61323) };
		auto*                world = a_actor->GetParentCell()->GetbhkWorld();
		RE::BSWriteLockGuard lock(world->worldLock);
		if (auto* proxy = skyrim_cast<RE::bhkCharProxyController*>(controller)) {
			if (auto* phantom = proxy->GetCharacterProxy()->shapePhantom; phantom->world) {
				updatePhantom(phantom->world, phantom, 1);
			}
		} else if (auto* body = skyrim_cast<RE::bhkCharRigidBodyController*>(controller)) {
			auto* rigid = static_cast<RE::hkpCharacterRigidBody*>(body->charRigidBody.referencedObject.get())->character;
			if (rigid->world) {
				updateEntity(rigid->world, rigid, 0, 1);
			}
		}
	}

	struct Asked
	{
		RE::FormID actor;
		RE::FormID world;
	};
	std::vector<Asked> asked;
}

namespace Portal::SpacesApart
{
	void Install()
	{
		const REL::Relocation<std::uintptr_t> pair{ RE::VTABLE_bhkCollisionFilter[1] };
		Hooks::RequireVfunc(pair.address(), 1, REL::RelocationID(76676, 78548), "portal: whether two bodies collide");
		Hooks::RedirectVfunc(PairHook::func, pair.address(), 1, PairHook::Thunk);
		const REL::Relocation<std::uintptr_t> ray{ RE::VTABLE_bhkCollisionFilter[4] };
		Hooks::RequireVfunc(ray.address(), 1, REL::RelocationID(76679, 78551), "portal: whether a ray meets a body");
		Hooks::RedirectVfunc(RayHook::func, ray.address(), 1, RayHook::Thunk);
	}

	void Between(RE::TESObjectCELL* a_here, RE::TESObjectCELL* a_behind, Door a_door)
	{
		asked.clear();
		gate = {};
		if (a_door == Door::kRoom || !enabled) {
			spaces = nullptr;
			return;
		}
		const Spaces now{ { a_here->GetRuntimeData().worldSpace->GetFormID() }, { a_behind->GetRuntimeData().worldSpace->GetFormID() }, a_door == Door::kGate };
		if (now.gate) {
			// Where the gate stands is known once its far door is loaded (Update). Until then the one
			// just walked through stays: it is the same, looked back at.
			gate = now;
			if (const auto* last = spaces.load(); last && !(last->gate && last->one.world == now.other.world && last->other.world == now.one.world)) {
				spaces = nullptr;
			}
		} else {
			Use(now);
		}
	}

	RaysOf::RaysOf(RE::FormID a_world, const std::vector<RE::TESObjectCELL*>& a_behind)
	{
		LookForLands(a_behind);
		raysOf = a_world;
	}

	RaysOf::~RaysOf() { raysOf = 0; }

	RE::FormID SpaceOf(const RE::hkpCollidable& a_body) { return WorldOf(a_body); }

	void Update(const std::vector<RE::TESObjectCELL*>& a_behind, const std::optional<Doors::Mapping>& a_gate)
	{
		const auto* before = spaces.load();
		if (gate && a_gate) {
			const auto into = a_gate->toLinked.rotate * a_gate->inward;
			Use({ { gate->one.world, a_gate->sourceCenter, -a_gate->inward }, { gate->other.world, a_gate->toLinked * a_gate->sourceCenter, into }, true });
		}
		if (!spaces) {
			return;
		}
		const bool         all = LookForLands(a_behind) || spaces != before;
		std::vector<Asked> now;
		const auto         look = [&](RE::Actor* a_actor) {
			const Asked is{ a_actor->GetFormID(), WorldOf(a_actor) };
			const auto  last = std::ranges::find(asked, is.actor, &Asked::actor);
			if (all || last == asked.end() || last->world != is.world) {
				AskAnew(a_actor);
			}
			now.push_back(is);
		};
		look(RE::PlayerCharacter::GetSingleton());
		for (auto& handle : RE::ProcessLists::GetSingleton()->highActorHandles) {
			if (auto actor = handle.get(); actor && actor->GetParentCell() && actor->GetParentCell()->IsExteriorCell()) {
				look(actor.get());
			}
		}
		asked = std::move(now);
	}
}
