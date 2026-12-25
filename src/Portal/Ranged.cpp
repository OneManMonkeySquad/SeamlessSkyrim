#include "Portal/Ranged.h"

#include "Hooks.h"
#include "Portal/Sight.h"
#include "Tune.h"

namespace
{
	using namespace Portal;

	// 0: the engine's own aim at a target across a doorway, and shots leaving from where their
	// shooter is drawn (for comparing).
	const Tune::Number kAcross{ "ranged.across", 1.0f };

	std::atomic<std::uint32_t> solved{ 0 }, clear{ 0 }, blocked{ 0 }, kept{ 0 }, arrows{ 0 }, spells{ 0 }, spellTargets{ 0 };

	// The fight whose combat AI runs on this thread (Actor::UpdateCombat, ID 38565, calls the
	// controller's update): its behaviour tree, its aim and its checks before a shot all run in it.
	struct Fight
	{
		RE::Actor*         attacker;
		RE::TESObjectREFR* target;
		Sight::Aim         aim;
	};
	thread_local const Fight* fight = nullptr;

	// Who can shoot has an aim of this kind for its bow or spell: those who fight hand to hand go on
	// as the engine has them, coming to the doorway and through it (Sight).
	bool Shoots(RE::CombatController* a_controller)
	{
		static const REL::Relocation<std::uintptr_t> vtable{ RE::VTABLE_CombatProjectileAimController[0] };
		const auto any = [&] { return std::ranges::any_of(a_controller->aimControllers, [](const RE::CombatAimController* a_aim) { return *reinterpret_cast<const std::uintptr_t*>(a_aim) == vtable.address(); }); };
		// AE changes the list under this lock (from 1.6.629).
		if (auto* ae = a_controller->GetAERuntimeData()) {
			RE::BSSpinLockGuard guard(ae->aimControllerLock);
			return any();
		}
		return any();
	}

	// A bow, a crossbow, or a spell aimed and fired: its missile flies on through the doorway, a beam
	// (a lightning bolt) is cast through it (ShotTravel).
	bool Flies(RE::TESForm* a_held)
	{
		if (auto* weapon = a_held ? a_held->As<RE::TESObjectWEAP>() : nullptr) {
			return weapon->IsBow() || weapon->IsCrossbow();
		}
		auto* spell = a_held ? a_held->As<RE::SpellItem>() : nullptr;
		if (!spell || spell->GetDelivery() != RE::MagicSystem::Delivery::kAimed || spell->GetCastingType() != RE::MagicSystem::CastingType::kFireAndForget) {
			return false;
		}
		return spell->GetAVEffect()->data.projectileBase != nullptr;
	}

	// In a pursuit there is nothing to shoot at: for the fighter's update its weapons reach as far as
	// a mace. The three ranges its combat inventory works out (ID 44899) are what its movement goes
	// by. Some way above the two bodies' extents it moves as an archer, by the target's position in
	// place (ID 49454); beyond 1024 it only ever picks "Fallback To Ranged", which moved nobody:
	// bandit archers stood where they were, their backs to the door (ID 47894); and within them it
	// has come near enough (ID 47891). Not the extents alone: "Advance" looks for a place that near
	// to the target, found none at the doorway and failed, and the archers went to surround the
	// doorway instead, up to 2400 units away from it for 20 s.
	class ArmsLength
	{
	public:
		explicit ArmsLength(RE::CombatController* a_controller) :
			ranges_(reinterpret_cast<Ranges*>(reinterpret_cast<std::byte*>(a_controller->inventory) + 0x19C)),
			kept_(*ranges_), set_{ ranges_->extents + kReach, ranges_->extents + kReach, ranges_->extents + kReach, ranges_->extents }
		{
			*ranges_ = set_;
		}
		~ArmsLength()
		{
			// Worked out anew during the update, they stay.
			if (*ranges_ == set_) {
				*ranges_ = kept_;
			}
		}
		ArmsLength(const ArmsLength&) = delete;
		ArmsLength& operator=(const ArmsLength&) = delete;

	private:
		struct Ranges
		{
			float farthest;
			float optimal;
			float longest;
			float extents;
			bool  operator==(const Ranges&) const = default;
		};
		static constexpr float kReach = 60.0f;  // a bandit's with a mace

		Ranges* ranges_;
		Ranges  kept_;
		Ranges  set_;
	};

	// Two calls in Actor::UpdateCombat, to the controller's update with its aim (ID 33217) and to
	// the one without (ID 33218). The behaviour tree runs in them.
	template <int>
	struct UpdateHook
	{
		static void Thunk(RE::CombatController* a_controller)
		{
			const auto attacker = a_controller->attackerHandle.get();
			const auto target = a_controller->targetHandle.get();
			if (attacker) {
				Sight::KeepArea(a_controller, attacker.get());
			}
			// Nothing to shoot at for an archer whose fight lost its target and searches, or who hasn't
			// had it in sight for a while: beside the doorway on the other side.
			const bool shoots = attacker && a_controller->combatGroup->searchState == 0 && Portal::Ranged::Shoots(attacker.get()) && !(target && Sight::OutOfSight(attacker.get(), target.get()));
			const auto aim = target && shoots && kAcross != 0.0f && Shoots(a_controller) ? Sight::AimOf(attacker.get(), target.get()) : std::nullopt;
			if (!aim) {
				// Without a shot through the doorway, those who fight across one come through it.
				std::optional<Sight::Pursuit> pursuit;
				if (attacker && target) {
					pursuit.emplace(attacker.get(), target.get(), shoots);
				}
				std::optional<ArmsLength> armsLength;
				if (target && Sight::Chased(target.get())) {
					armsLength.emplace(a_controller);
				}
				func(a_controller);
				return;
			}
			const Fight now{ attacker.get(), target.get(), *aim };
			fight = &now;
			func(a_controller);
			fight = nullptr;
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// The point of a reference a shot is aimed at (ID 47282): an actor's head, torso or feet
	// (Actor::CalculateLOSLocation, its nodes as drawn), the middle of anything else.
	struct AimPointHook
	{
		static constexpr std::array<std::uint8_t, 5> kEntry{ 0x48, 0x89, 0x74, 0x24, 0x10 };  // mov [rsp+10h], rsi

		static RE::NiPoint3* Thunk(RE::NiPoint3* a_out, RE::TESObjectREFR* a_ref, RE::ACTOR_LOS_LOCATION a_part)
		{
			if (!fight || a_ref != fight->target) {
				return original(a_out, a_ref, a_part);
			}
			auto* actor = a_ref->As<RE::Actor>();
			// As the engine: the torso unless asked for another part.
			const auto part = a_part != RE::ACTOR_LOS_LOCATION::kNone ? a_part : RE::ACTOR_LOS_LOCATION::kTorso;
			*a_out = fight->aim.toAttacker * (actor ? Sight::PartOf(actor, part, &fight->aim.targetFromDrawn) : *original(a_out, a_ref, a_part));
			return a_out;
		}
		static inline RE::NiPoint3* (*original)(RE::NiPoint3*, RE::TESObjectREFR*, RE::ACTOR_LOS_LOCATION) = nullptr;
	};

	// Where a reference will be in a_time seconds (ID 47309), going on as it moves now. Asked by the
	// aim (its lead), by the range kept (the distances between the two) and by twenty others.
	struct PredictHook
	{
		static constexpr std::array<std::uint8_t, 5> kEntry{ 0x48, 0x89, 0x5C, 0x24, 0x10 };  // mov [rsp+10h], rbx

		static void Thunk(RE::TESObjectREFR* a_ref, float a_time, RE::NiPoint3* a_out)
		{
			original(a_ref, a_time, a_out);
			if (fight && a_ref == fight->target) {
				*a_out = fight->aim.toAttacker * *a_out;
			} else if (const auto chased = Sight::Chased(a_ref)) {
				*a_out = *chased;
			}
		}
		static inline void (*original)(RE::TESObjectREFR*, float, RE::NiPoint3*) = nullptr;
	};

	// The aim solution (ID 44396) keeps the aim point's offset from the target (aimOffset) and adds
	// it to each place it predicts the target at, but takes it from the target's position as the
	// target's own space has it (read in place): that position mapped too, it is off by the
	// difference, added back to each prediction (LeadHook) and to the offset kept (SolveHook).
	RE::NiPoint3 Unmapped(const RE::TESObjectREFR* a_target)
	{
		const auto raw = a_target->GetPosition();
		return raw - fight->aim.toAttacker * raw;
	}

	struct LeadHook
	{
		static void Thunk(RE::TESObjectREFR* a_ref, float a_time, RE::NiPoint3* a_out)
		{
			func(a_ref, a_time, a_out);
			if (fight && a_ref == fight->target) {
				*a_out += Unmapped(a_ref);
			}
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	struct SolveHook
	{
		static void Thunk(RE::CombatProjectileAimController* a_aim, RE::TESObjectREFR* a_target)
		{
			func(a_aim, a_target);
			if (fight && a_target == fight->target) {
				a_aim->aimOffset += Unmapped(a_target);
				++solved;
			}
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// Where the shot leaves from, off the attacker's position (ID 44398, its only caller ID 44397):
	// its bow's or hand's node less its position, the part ahead of it kept within its bound radius
	// and the height moved along its pitch by what was cut. The node is where the attacker is
	// drawn: for one in a space merged behind a door, worked out again with the node where it is.
	struct LaunchOffsetHook
	{
		static RE::NiPoint3 Offset(RE::Actor* a_attacker, const RE::NiPoint3& a_node)
		{
			using Float_t = float (*)(RE::Actor*);
			static const REL::Relocation<Float_t> heading{ REL::RelocationID(36905, 37929) };
			static const REL::Relocation<Float_t> pitch{ REL::RelocationID(36906, 37930) };
			static const REL::Relocation<Float_t> radius{ REL::RelocationID(36447, 37443) };
			const auto         d = a_node - a_attacker->GetPosition();
			const float        side = heading(a_attacker) + std::numbers::pi_v<float> / 2.0f;
			const RE::NiPoint2 across{ std::sin(side), std::cos(side) };
			const float        aside = across.x * d.x + across.y * d.y;
			const RE::NiPoint2 ahead{ d.x - across.x * aside, d.y - across.y * aside };
			const float        length = std::sqrt(ahead.x * ahead.x + ahead.y * ahead.y);
			const float        reach = radius(a_attacker);
			if (length < reach) {
				return d;
			}
			return { ahead.x / length * reach + across.x * aside, ahead.y / length * reach + across.y * aside, d.z + (length - reach) * std::tan(pitch(a_attacker)) };
		}

		static bool Thunk(RE::CombatProjectileAimController* a_aim, RE::NiPoint3* a_offset)
		{
			const bool found = func(a_aim, a_offset);
			if (found && fight && fight->aim.attackerDrawn) {
				*a_offset = Offset(fight->attacker, fight->aim.attackerFromDrawn * a_aim->weaponNode->world.translate);
				// What the engine keeps for the rest of this moment.
				a_aim->trackedAimPosition = *a_offset;
			}
			return found;
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// Nothing but the target stands in the way of the shot (ID 44389): a cast along its path in the
	// attacker's world, which across a doorway meets the wall the doorway is drawn in. Asked before
	// drawing (CanFireAtTarget, ID 44388) and before letting go (IsFacingTarget, ID 44386). Across a
	// doorway: the straight line, in both sides' worlds, through the opening.
	template <int>
	struct ClearHook
	{
		static bool Thunk(RE::CombatProjectileAimController* a_aim, RE::Actor* a_attacker, RE::TESObjectREFR* a_target, const RE::NiPoint3* a_from, const RE::NiPoint3* a_to, const RE::NiPoint3* a_ideal)
		{
			if (!fight || !fight->aim.across || a_target != fight->target) {
				return func(a_aim, a_attacker, a_target, a_from, a_to, a_ideal);
			}
			const bool open = Sight::ClearAcross(a_attacker, *a_from, *a_to, a_target);
			++(open ? clear : blocked);
			return open;
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// The start of "Maintain Optimal Range" (ID 49464): its destination, on the line from the
	// target to the attacker at the nearest range it keeps (the farthest, when farther off), is
	// worked out from the target's position in place, before its first use: whether the attacker
	// may go there (ID 33262). Across a doorway the attacker walked to a wall of its room, towards
	// where the target's coordinates lie in its own space.
	struct RangeHook
	{
		static bool Thunk(RE::CombatController* a_controller, RE::NiPoint3* a_destination, float a_speed, float a_radius)
		{
			if (fight && fight->aim.across) {
				const auto   target = fight->aim.toAttacker * fight->target->GetPosition();
				const auto   away = fight->attacker->GetPosition() - target;
				const float  distance = away.Length();
				const auto*  inventory = reinterpret_cast<const std::uint8_t*>(a_controller->inventory);
				const float  nearest = *reinterpret_cast<const float*>(inventory + 0x1A0);
				const float  farthest = *reinterpret_cast<const float*>(inventory + 0x1A4);
				const auto   way = distance > 0.01f ? away / distance : RE::NiPoint3{};
				*a_destination = target + way * (distance > farthest ? farthest : nearest);
				++kept;
			}
			return func(a_controller, a_destination, a_speed, a_radius);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// Its update gives up on the walk every 0.1 s when the way to the destination turns too far from
	// the target (ID 47339, taking the target's position in place).
	struct RangeWalkHook
	{
		static bool Thunk(const RE::NiPoint3* a_from, const RE::NiPoint3* a_destination, const RE::NiPoint3* a_target, float a_angle)
		{
			if (fight && fight->aim.across && a_target == &fight->target->data.location) {
				const auto target = fight->aim.toAttacker * *a_target;
				return func(a_from, a_destination, &target, a_angle);
			}
			return func(a_from, a_destination, a_target, a_angle);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// The start of "Use Cover" (the node that makes its context, ID 49881): places to hide are
	// worked out from the target's position in place. Across a doorway that was somewhere in the
	// fighter's own space: it ran off, away from the door. There it takes no cover, as one whose
	// combat style has none.
	struct CoverHook
	{
		static void Thunk(const RE::CombatBehaviorTreeNode* a_node, RE::CombatBehaviorThread* a_thread)
		{
			func(a_node, a_thread);
			if (fight && fight->aim.across && a_thread->state == RE::CombatBehaviorThread::State::kDescending) {
				// Back out as the engine's own refusal does: failed, on to the parent.
				a_thread->currentNode = a_node;
				a_thread->SetFailed(true);
				a_thread->Ascend();
			}
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// The direction of a launch given by angles: X down, Z clockwise from north.
	RE::NiPoint3 Direction(float a_x, float a_z)
	{
		return { std::sin(a_z) * std::cos(a_x), std::cos(a_z) * std::cos(a_x), -std::sin(a_x) };
	}

	// TESObjectWEAP::Fire (ID 18102) launches an arrow from the weapon's fire node, and asks the
	// shooter (vfunc 0xA0) for the angles of the node's rotation. Both are where the shooter is
	// drawn. A shooter in a fight turns them towards its aim afterwards, from this origin.
	struct ArrowHook
	{
		static bool Thunk(RE::TESObjectREFR* a_shooter, RE::NiAVObject* a_node, float* a_angleX, float* a_angleZ, RE::NiPoint3* a_origin)
		{
			const bool result = a_shooter->Unk_A0(a_node, *a_angleX, *a_angleZ, *a_origin);
			const auto fromDrawn = kAcross != 0.0f ? Sight::FromDrawn(a_shooter) : std::nullopt;
			if (fromDrawn) {
				*a_origin = *fromDrawn * *a_origin;
				auto way = fromDrawn->rotate * Direction(*a_angleX, *a_angleZ);
				way.Unitize();
				*a_angleX = -std::asin(std::clamp(way.z, -1.0f, 1.0f));
				*a_angleZ = std::atan2(way.x, way.y);
				++arrows;
			}
			return result;
		}
	};

	// A spell that doesn't fly (touch, at a target or a place, held as flames are) finds its targets
	// from its caster's magic node (ID 34447, from MagicCaster::FindTargets): where it is drawn.
	struct SpellHook
	{
		static void Thunk(RE::MagicCaster* a_caster, RE::NiPoint3* a_origin, RE::TESObjectREFR* a_ref)
		{
			func(a_caster, a_origin, a_ref);
			auto*      actor = a_caster->GetCasterAsActor();
			const auto fromDrawn = actor && kAcross != 0.0f && a_caster->GetMagicNode() ? Sight::FromDrawn(actor) : std::nullopt;
			if (fromDrawn) {
				*a_origin = *fromDrawn * *a_origin;
				++spellTargets;
			}
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// The caster whose spell's projectile is launched on this thread (ID 34450), for OriginHook. Two
	// calls: in MagicCaster::UpdateImpl and in MagicCaster::FindTargets.
	thread_local RE::MagicCaster* casting = nullptr;

	template <int>
	struct CastHook
	{
		static RE::BGSProjectile* Thunk(RE::MagicCaster* a_caster)
		{
			casting = a_caster;
			auto* launched = func(a_caster);
			casting = nullptr;
			return launched;
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// The launch leaves from the caster's magic node, where the caster is drawn (or, without one,
	// from its position and half its height, where it is), handed to the caster to adjust (Actor
	// vfunc 0x117, the player's own). The aim at the fight's target is worked out from there
	// afterwards: for a caster in a space merged behind a door, from the node where the caster is.
	struct OriginHook
	{
		static void Thunk(RE::Actor* a_caster, RE::NiPoint3* a_origin)
		{
			a_caster->Unk_117(*a_origin);
			const auto fromDrawn = kAcross != 0.0f && casting->GetMagicNode() ? Sight::FromDrawn(a_caster) : std::nullopt;
			if (fromDrawn) {
				*a_origin = *fromDrawn * *a_origin;
				++spells;
			}
		}
	};

	// A spell's projectile goes on to follow its caster's magic node, as drawn, unless launched to
	// keep to its origin (LaunchData::useOrigin): a missile is put at the node in its first update
	// (ID 44222), a beam in every one (BeamProjectile::UpdateImpl, ID 43749).
	struct LaunchHook
	{
		static RE::ProjectileHandle* Thunk(RE::ProjectileHandle* a_out, RE::Projectile::LaunchData* a_data)
		{
			if (kAcross != 0.0f && Sight::FromDrawn(a_data->shooter)) {
				a_data->useOrigin = true;
			}
			return func(a_out, a_data);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	json Vec(const RE::NiPoint3& a_point) { return { a_point.x, a_point.y, a_point.z }; }
}

namespace Portal::Ranged
{
	void Install()
	{
		auto&      trampoline = SKSE::GetTrampoline();
		const auto site = [](REL::RelocationID a_function, std::ptrdiff_t a_offset, REL::RelocationID a_callee, std::string_view a_what) {
			const REL::Relocation<std::uintptr_t> at{ a_function, a_offset };
			Hooks::RequireCall(at.address(), a_callee, a_what);
			return at.address();
		};
		const auto updateCombat = REL::RelocationID(37612, 38565);
		Hooks::RedirectCall(UpdateHook<0>::func, site(updateCombat, REL::Relocate(0x1CD, 0x1D2), REL::RelocationID(32470, 33217), "ranged: a fight's update"), UpdateHook<0>::Thunk);
		Hooks::RedirectCall(UpdateHook<1>::func, site(updateCombat, REL::Relocate(0x1D4, 0x1D9), REL::RelocationID(32471, 33218), "ranged: a fight's update without aim"), UpdateHook<1>::Thunk);

		Hooks::AtEntry(AimPointHook::original, REL::RelocationID(46021, 47282), AimPointHook::kEntry, AimPointHook::Thunk, "ranged: the point aimed at");
		Hooks::AtEntry(PredictHook::original, REL::RelocationID(46045, 47309), PredictHook::kEntry, PredictHook::Thunk, "ranged: a predicted position");
		const auto predict = REL::RelocationID(46045, 47309);
		const auto solve = REL::RelocationID(43174, 44396);
		Hooks::RedirectCall(LeadHook::func, site(solve, REL::Relocate(0x3CF, 0x381), predict, "ranged: the aim's lead"), LeadHook::Thunk);
		Hooks::RedirectCall(SolveHook::func, site(REL::RelocationID(43162, 44384), REL::Relocate(0x103, 0x97), solve, "ranged: the aim solution"), SolveHook::Thunk);
		Hooks::RedirectCall(LaunchOffsetHook::func, site(REL::RelocationID(43175, 44397), Hooks::Offset(0x3B, 0x2C, 0x2C, 0x3B), REL::RelocationID(43176, 44398), "ranged: the aim's launch point"), LaunchOffsetHook::Thunk);
		const auto clearToFire = REL::RelocationID(43167, 44389);
		Hooks::RedirectCall(ClearHook<0>::func, site(REL::RelocationID(43164, 44386), REL::Relocate(0x236, 0x1A9), clearToFire, "ranged: clear to let go"), ClearHook<0>::Thunk);
		Hooks::RedirectCall(ClearHook<1>::func, site(REL::RelocationID(43166, 44388), Hooks::Offset(0x274, 0x1E6, 0x1E6, 0x1F5), clearToFire, "ranged: clear to draw"), ClearHook<1>::Thunk);
		Hooks::RedirectCall(RangeHook::func, site(REL::RelocationID(48472, 49464), REL::Relocate(0x26E, 0x20D), REL::RelocationID(32513, 33262), "ranged: the range kept"), RangeHook::Thunk);
		Hooks::RedirectCall(RangeWalkHook::func, site(REL::RelocationID(48473, 49465), REL::Relocate(0x1A5, 0x181), REL::RelocationID(46075, 47339), "ranged: the walk to the range kept"), RangeWalkHook::Thunk);

		REL::Relocation<std::uintptr_t> cover{ RE::VTABLE_CombatBehaviorTreeCreateContextNode_CombatBehaviorContextCover_[0] };
		Hooks::RedirectVfunc(CoverHook::func, cover.address(), 0x2, CoverHook::Thunk);

		// call qword ptr [rax+0x500], made a call to ArrowHook and a nop.
		{
			static constexpr std::array<std::uint8_t, 6> kCall{ 0xFF, 0x90, 0x00, 0x05, 0x00, 0x00 };
			const REL::Relocation<std::uintptr_t> at{ REL::RelocationID(17693, 18102), REL::Relocate(0x2FE, 0x2CD) };
			Hooks::Require(std::memcmp(reinterpret_cast<const void*>(at.address()), kCall.data(), kCall.size()) == 0, "ranged: an arrow's launch");
			(void)trampoline.write_call<5>(at.address(), ArrowHook::Thunk);
			REL::safe_write(at.address() + 5, std::uint8_t{ 0x90 });
		}
		Hooks::RedirectCall(SpellHook::func, site(REL::RelocationID(33632, 34410), Hooks::Offset(0x158, 0x160, 0x160, 0x16E), REL::RelocationID(33667, 34447), "ranged: where a spell finds its targets"), SpellHook::Thunk);

		const auto launch = REL::RelocationID(33670, 34450);
		Hooks::RedirectCall(CastHook<0>::func, site(REL::RelocationID(33622, 34400), REL::Relocate(0x85, 0x85), launch, "ranged: a spell's launch in its caster's update"), CastHook<0>::Thunk);
		Hooks::RedirectCall(CastHook<1>::func, site(REL::RelocationID(33632, 34410), Hooks::Offset(0x115, 0x11D, 0x11D, 0x11E), launch, "ranged: a spell's launch on finding its targets"), CastHook<1>::Thunk);
		// call qword ptr [rax+0x8B8], made a call to OriginHook and a nop.
		{
			static constexpr std::array<std::uint8_t, 6> kCall{ 0xFF, 0x90, 0xB8, 0x08, 0x00, 0x00 };
			const REL::Relocation<std::uintptr_t> at{ launch, Hooks::Offset(0x221, 0x221, 0x221, 0x23B) };
			Hooks::Require(std::memcmp(reinterpret_cast<const void*>(at.address()), kCall.data(), kCall.size()) == 0, "ranged: where a spell leaves from");
			(void)trampoline.write_call<5>(at.address(), OriginHook::Thunk);
			REL::safe_write(at.address() + 5, std::uint8_t{ 0x90 });
		}
		Hooks::RedirectCall(LaunchHook::func, site(REL::RelocationID(33672, 34452), Hooks::Offset(0x377, 0x354, 0x354, 0x354), REL::RelocationID(42928, 44108), "ranged: a spell's projectile launched"), LaunchHook::Thunk);
	}

	bool Shoots(RE::Actor* a_actor)
	{
		// What it holds rather than its aim: the aim is made at the first shot, and an archer at
		// the doorway had been walked through by then. With a blade in hand it goes through as
		// those who fight hand to hand do.
		return Flies(a_actor->GetEquippedObject(false)) || Flies(a_actor->GetEquippedObject(true));
	}

	std::optional<RE::BGSWorldLocation> PlaceOf(const RE::TESObjectREFR* a_ref)
	{
		if (!fight || !fight->aim.across || a_ref != fight->target) {
			return std::nullopt;
		}
		return RE::BGSWorldLocation{ fight->aim.toAttacker * a_ref->GetPosition(), const_cast<RE::TESForm*>(fight->aim.space) };
	}

	json Status()
	{
		return { { "solved", solved.load() }, { "clear", clear.load() }, { "blocked", blocked.load() }, { "kept", kept.load() }, { "arrows", arrows.load() }, { "spells", spells.load() }, { "spellTargets", spellTargets.load() } };
	}

	json Explain(RE::Actor* a_attacker)
	{
		auto* controller = a_attacker->GetActorRuntimeData().combatController;
		if (!controller) {
			return { { "inCombat", false } };
		}
		const auto target = controller->targetHandle.get();
		const auto aim = target ? Sight::AimOf(a_attacker, target.get()) : std::nullopt;
		const auto held = [&](bool a_left) {
			auto* form = a_attacker->GetEquippedObject(a_left);
			return form ? std::string(form->GetName()) : std::string();
		};
		json out{ { "target", target ? std::format("{:08X}", target->GetFormID()) : "none" }, { "shoots", ::Shoots(controller) }, { "holdsShooter", Shoots(a_attacker) },
			{ "holds", { held(false), held(true) } }, { "mapped", aim.has_value() },
			{ "attack", static_cast<int>(a_attacker->AsActorState()->GetAttackState()) }, { "weapon", static_cast<int>(a_attacker->AsActorState()->GetWeaponState()) } };
		// What the release's own condition reads (GetWeaponAnimType), not what `holds` shows: without
		// it an arrow drawn is never let go.
		auto* current = a_attacker->GetActorRuntimeData().currentProcess->GetCurrentWeapon(false);
		out["current"] = current ? current->object->GetName() : "";
		out["ammo"] = a_attacker->GetCurrentAmmo() ? a_attacker->GetCurrentAmmo()->GetName() : "";
		if (aim && target) {
			const auto seen = aim->toAttacker * target->GetPosition();
			out["across"] = aim->across;
			out["targetSeenAt"] = Vec(seen);
			out["distance"] = a_attacker->GetPosition().GetDistance(seen);
		}
		if (controller->inventory) {
			const auto* inventory = reinterpret_cast<const std::uint8_t*>(controller->inventory);
			const auto* ranges = reinterpret_cast<const float*>(inventory + 0x19C);  // as in ArmsLength
			out["ranges"] = { ranges[0], ranges[1], ranges[2], ranges[3] };
		}
		static const REL::Relocation<std::uintptr_t> vtable{ RE::VTABLE_CombatProjectileAimController[0] };
		json                                         aims = json::array();
		for (auto* each : controller->aimControllers) {
			if (*reinterpret_cast<const std::uintptr_t*>(each) != vtable.address()) {
				continue;
			}
			auto* projectile = static_cast<RE::CombatProjectileAimController*>(each);
			json  entry{ { "P", Vec(projectile->P) }, { "ideal", Vec(projectile->idealAimPosition) }, { "offset", Vec(projectile->aimOffset) }, { "base", Vec(projectile->basePosition) },
				 { "flags", projectile->flags.underlying() }, { "speed", projectile->projectileSpeed }, { "current", controller->GetRuntimeData().currentAimController == each } };
			if (aim && aim->across && target) {
				entry["clear"] = Sight::ClearAcross(a_attacker, projectile->basePosition, projectile->P, target.get());
			} else if (target) {
				const auto to = projectile->P + projectile->unk8C;
				entry["clear"] = ClearHook<0>::func(projectile, a_attacker, target.get(), &projectile->basePosition, &to, &projectile->idealAimPosition);
			}
			// What else an arrow drawn waits for before it is let go ("Ranged Attack", ID 33145): the
			// target detected (`combat`), within the weapon's reach (ID 44385), and in front.
			const auto way = projectile->P - projectile->unk5C;
			entry["off"] = std::remainder(std::atan2(way.x, way.y) - projectile->heading, 2.0f * std::numbers::pi_v<float>) * 180.0f / std::numbers::pi_v<float>;
			static const REL::Relocation<bool (*)(RE::CombatProjectileAimController*)> inReach{ REL::RelocationID(43163, 44385) };
			entry["inReach"] = inReach(projectile);
			aims.push_back(std::move(entry));
		}
		out["aims"] = aims;
		out["status"] = Status();
		return out;
	}
}
