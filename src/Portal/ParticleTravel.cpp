#include "Portal/ParticleTravel.h"

#include "Hooks.h"

// A crossing takes the player, and all they see, from one space's coordinates to the other's. What
// stands in a cell hangs under the cell's node and goes along. Flames, smoke and sparks don't: the
// engine keeps their particles in world coordinates. Left behind, every fire and torch on both sides
// of the doorway went out at the crossing and took some 20 frames to burn up again.
//
// Each particle system moves its own particles, when it is first updated after the crossing or gets
// a new one. The engine has no list of them, and searching the cells of both sides takes
// milliseconds in the one frame that has the teleport in it.
namespace
{
	// A particle older than this many crossings has long burned out.
	constexpr std::uint32_t kRemembered = 4;
	// The last crossings, by number. Written between two frames' jobs, read by the jobs that update
	// the particle systems.
	std::array<RE::NiTransform, kRemembered> crossings;
	// Counted from a number not found by chance in the memory of a system never updated (TakenThrough).
	std::atomic<std::uint32_t> latest = 0x5EA30000;

	// The last crossing a system's particles have been taken through. Kept with the particles: the
	// engine neither reads nor sets the last four bytes of their data.
	std::uint32_t& TakenThrough(RE::NiPSysData* a_data)
	{
		return a_data->GetPSysRuntimeData().padA4;
	}

	// The same for what the system itself knows of places, in its own last four bytes.
	std::uint32_t& TakenThrough(RE::NiParticleSystem* a_system)
	{
		return a_system->GetParticleSystemRuntimeData().pad194;
	}

	// Particles are kept in world coordinates divided by their system's scale (a brazier placed
	// enlarged). Kept with them, in four more bytes the engine leaves alone: AddParticle is given only
	// the data.
	float& SystemScale(RE::NiPSysData* a_data)
	{
		return reinterpret_cast<float&>(a_data->GetParticlesRuntimeData().pad8C);
	}

	template <class Owner>
	void TakeThroughMissed(Owner* a_owner, void (*a_carry)(Owner*, const RE::NiTransform&))
	{
		auto&               taken = TakenThrough(a_owner);
		const std::uint32_t last = latest;
		if (last - taken <= kRemembered) {
			while (taken != last) {
				++taken;
				a_carry(a_owner, crossings[taken % kRemembered]);
			}
		}
	}

	template <bool Strips>
	void CarryParticles(RE::NiPSysData* a_data, const RE::NiTransform& a_by)
	{
		const float scale = SystemScale(a_data);
		const auto  move = [&](RE::NiPoint3& a_point) { a_point = a_by * (a_point * scale) / scale; };
		const auto  turn = [&](RE::NiPoint3& a_vector) { a_vector = a_by.rotate * a_vector; };
		const auto& particles = a_data->GetParticlesRuntimeData();
		const auto& moving = a_data->GetPSysRuntimeData();
		// Those born since the last update wait behind the others for the next one (ID 74938).
		const int count = moving.addedParticleCount ? std::max(particles.numVertices, moving.addedParticlesBase) + moving.addedParticleCount : particles.numVertices;
		for (int i = 0; i < count; ++i) {
			move(particles.positions[i]);
			turn(moving.particleInfo[i].velocity);
		}
		if constexpr (Strips) {
			// A trail: each particle's strip runs through where it has been.
			const auto* strips = reinterpret_cast<const RE::BSStripPSysData*>(a_data)->stripData;
			for (int i = 0; i < count; ++i) {
				for (auto& point : std::span(strips[i].ptRingBuffer, strips[i].ptCapacity)) {
					move(point.ptCenter);
					std::ranges::for_each(point.verts, move);
					std::ranges::for_each(point.lastverts, move);
					turn(point.directionVector);
					std::ranges::for_each(point.tangentSideVectors, turn);
				}
			}
		}
	}

	// Particles that inherit their emitter's speed: it is reckoned from where the emitter was in the
	// last update.
	void CarryEmitters(RE::NiParticleSystem* a_system, const RE::NiTransform& a_by)
	{
		static REL::Relocation<std::uintptr_t> inheritVelocity{ RE::VTABLE_BSPSysInheritVelocityModifier[0] };
		for (const auto& modifier : a_system->GetParticleSystemRuntimeData().modifierList) {
			if (*reinterpret_cast<const std::uintptr_t*>(modifier.get()) == inheritVelocity.address()) {
				auto& emitterWas = *reinterpret_cast<RE::NiPoint3*>(reinterpret_cast<std::byte*>(modifier.get()) + 0x38);
				emitterWas = a_by * emitterWas;
			}
		}
	}

	template <class System>
	struct ParticleHooks
	{
		static constexpr bool kStrips = std::is_same_v<System, RE::BSStripParticleSystem>;

		// NiParticleSystem::Do_UpdateSystem, on the job threads.
		static void Update(RE::NiParticleSystem* a_system, float a_time)
		{
			auto* data = static_cast<RE::NiPSysData*>(a_system->GetParticlesRuntimeData().particleData.get());
			if (a_system->GetParticleSystemRuntimeData().isWorldspace) {
				SystemScale(data) = a_system->world.scale;
				TakeThroughMissed(data, CarryParticles<kStrips>);
				TakeThroughMissed(a_system, CarryEmitters);
				TakenThrough(data) = TakenThrough(a_system) = latest;
			} else {
				// AddParticle can't tell whose data it is given: these go along with their node.
				TakenThrough(data) = 0;
			}
			update(a_system, a_time);
		}
		static inline REL::Relocation<decltype(Update)> update;

		// NiPSysData::AddParticle. A torch's flames are born in another job than their system's
		// update, now and then before it. In the first frame after a crossing such a flame is where it
		// belongs already, among others still to be carried.
		static std::uint16_t Add(RE::NiPSysData* a_data)
		{
			TakeThroughMissed(a_data, CarryParticles<kStrips>);
			return add(a_data);
		}
		static inline REL::Relocation<decltype(Add)> add;

		static void Install(REL::VariantID a_dataTable)
		{
			REL::Relocation<std::uintptr_t> system{ System::VTABLE[0] }, data{ a_dataTable };
			Hooks::RequireVfunc(system.address(), 0x39, REL::RelocationID(72798, 74498), "portal: a particle system's update");
			Hooks::RequireVfunc(data.address(), 0x29, REL::RelocationID(73047, 74743), "portal: a particle's birth");
			Hooks::RedirectVfunc(update, system.address(), 0x39, Update);
			Hooks::RedirectVfunc(add, data.address(), 0x29, Add);
		}
	};
}

namespace Portal::ParticleTravel
{
	void Install()
	{
		ParticleHooks<RE::NiParticleSystem>::Install(RE::VTABLE_NiPSysData[0]);
		ParticleHooks<RE::NiMeshParticleSystem>::Install(RE::VTABLE_NiMeshPSysData[0]);
		ParticleHooks<RE::BSStripParticleSystem>::Install(RE::VTABLE_BSStripPSysData[0]);
	}

	void Crossed(const RE::NiTransform& a_toLinked)
	{
		crossings[(latest + 1) % kRemembered] = a_toLinked;
		++latest;
	}
}
