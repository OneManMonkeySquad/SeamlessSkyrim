#include "Portal/SpacesApart.h"

#include <shared_mutex>

#include "Hooks.h"
#include "Portal/Havok.h"

namespace
{
	// The two worldspaces' form IDs in one value: the filter is asked by the physics' threads.
	std::atomic<std::uint64_t> spaces = 0;

	RE::FormID First(std::uint64_t a_spaces) { return static_cast<RE::FormID>(a_spaces); }
	RE::FormID Second(std::uint64_t a_spaces) { return static_cast<RE::FormID>(a_spaces >> 32); }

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

	bool Apart(RE::FormID a_one, RE::FormID a_other, std::uint64_t a_spaces)
	{
		return (a_one == First(a_spaces) && a_other == Second(a_spaces)) || (a_one == Second(a_spaces) && a_other == First(a_spaces));
	}

	// Havok hands its hkBool back through a pointer.
	struct PairHook
	{
		static bool* Thunk(const void* a_filter, bool* a_result, const RE::hkpCollidable& a_one, const RE::hkpCollidable& a_other)
		{
			func(a_filter, a_result, a_one, a_other);
			if (const auto now = spaces.load(std::memory_order_relaxed); now && *a_result && Apart(WorldOf(a_one), WorldOf(a_other), now)) {
				*a_result = false;
			}
			return a_result;
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// A ray doesn't say whose it is. One from or to somewhere near the player is taken for one of the
	// player's space: the crosshair's, what is underfoot, an enemy's look at the player.
	struct RayHook
	{
		static bool* Thunk(const void* a_filter, bool* a_result, const RE::hkpWorldRayCastInput& a_ray, const RE::hkpCollidable& a_body)
		{
			func(a_filter, a_result, a_ray, a_body);
			if (const auto now = spaces.load(std::memory_order_relaxed); now && *a_result) {
				constexpr float kNear = 300.0f;
				const auto*     player = RE::PlayerCharacter::GetSingleton();
				const auto      at = player->GetPosition();
				if ((Portal::Havok::ToGame(a_ray.from).GetDistance(at) < kNear || Portal::Havok::ToGame(a_ray.to).GetDistance(at) < kNear) &&
					Apart(WorldOf(player), WorldOf(a_body), now)) {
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

	struct Known
	{
		RE::FormID actor;
		RE::FormID world;
	};
	std::vector<Known> known;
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

	void Between(RE::TESObjectCELL* a_here, RE::TESObjectCELL* a_behind, bool a_apart)
	{
		const auto id = [](RE::TESObjectCELL* a_cell) { return static_cast<std::uint64_t>(a_cell->GetRuntimeData().worldSpace->GetFormID()); };
		spaces = a_apart && enabled ? id(a_here) | (id(a_behind) << 32) : 0;
		known.clear();
	}

	bool On() { return spaces != 0; }

	RE::FormID SpaceOf(const RE::hkpCollidable& a_body) { return WorldOf(a_body); }

	void Update(const std::vector<RE::TESObjectCELL*>& a_behind)
	{
		if (!On()) {
			return;
		}
		const bool         all = LookForLands(a_behind);
		std::vector<Known> now;
		const auto         look = [&](RE::Actor* a_actor) {
			const Known is{ a_actor->GetFormID(), WorldOf(a_actor) };
			const auto  before = std::ranges::find(known, is.actor, &Known::actor);
			if (all || before == known.end() || before->world != is.world) {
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
		known = std::move(now);
	}
}
