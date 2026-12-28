#include "Portal/DoorLanes.h"

#include "Hooks.h"

#include <shared_mutex>

namespace
{
	struct Lane
	{
		float        side;  // from the doorway's middle, in the player's space
		RE::NiPoint3 here;  // level with the marker in the player's space
		RE::NiPoint3 there;  // and with the one behind the door
	};

	struct Doorway
	{
		Portal::Manager::Active pair;
		RE::NiPoint3            here, there;  // the markers
		std::vector<Lane>       lanes;        // empty: only the middle
		bool                    shown = true;
	};
	std::shared_mutex    lock;
	std::vector<Doorway> doorways;  // under lock: paths are worked out on job threads

	constexpr float kLaneWidth = 10.0f;
	// From a body's middle to the door's frame, or to a leaf standing open along it.
	constexpr float kFromFrame = 45.0f;
	// The ground of one lane against the next one's.
	constexpr float kStep = 30.0f;

	// The triangles of the navmesh a marker stands on, near it.
	struct Ground
	{
		std::vector<std::array<RE::NiPoint3, 3>> triangles;

		[[nodiscard]] std::optional<float> HeightAt(float a_x, float a_y, float a_z) const
		{
			std::optional<float> height;
			for (const auto& [a, b, c] : triangles) {
				const float area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
				const float toB = ((a_x - a.x) * (c.y - a.y) - (c.x - a.x) * (a_y - a.y)) / area;
				const float toC = ((b.x - a.x) * (a_y - a.y) - (a_x - a.x) * (b.y - a.y)) / area;
				if (!(toB >= 0.0f && toC >= 0.0f && toB + toC <= 1.0f)) {
					continue;
				}
				const float z = a.z + toB * (b.z - a.z) + toC * (c.z - a.z);
				if (std::abs(z - a_z) < kStep && (!height || std::abs(z - a_z) < std::abs(*height - a_z))) {
					height = z;
				}
			}
			return height;
		}
	};

	// One navmesh only: the path's node at the door names the one the marker stands on.
	Ground GroundAround(RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_marker, float a_reach)
	{
		const auto* meshes = a_cell ? a_cell->GetRuntimeData().navMeshes : nullptr;
		if (!meshes) {
			return {};
		}
		for (const auto& mesh : meshes->navMeshes) {
			Ground ground;
			for (const auto& triangle : mesh->triangles) {
				if (triangle.triangleFlags.any(RE::BSNavmeshTriangle::TriangleFlag::kDeleted)) {
					continue;
				}
				const std::array points{ mesh->vertices[triangle.vertices[0]].location, mesh->vertices[triangle.vertices[1]].location, mesh->vertices[triangle.vertices[2]].location };
				const auto [west, east] = std::minmax({ points[0].x, points[1].x, points[2].x });
				const auto [south, north] = std::minmax({ points[0].y, points[1].y, points[2].y });
				if (west < a_marker.x + a_reach && east > a_marker.x - a_reach && south < a_marker.y + a_reach && north > a_marker.y - a_reach) {
					ground.triangles.push_back(points);
				}
			}
			if (ground.HeightAt(a_marker.x, a_marker.y, a_marker.z)) {
				return ground;
			}
		}
		return {};
	}

	// Where the engine puts whoever goes through a_door: on the other side.
	const RE::NiPoint3& MarkerBehind(RE::FormID a_door)
	{
		return RE::TESForm::LookupByID<RE::TESObjectREFR>(a_door)->extraList.GetByType<RE::ExtraTeleport>()->teleportData->position;
	}

	std::vector<Lane> Lanes(const Doorway& a_doorway, const Portal::Doors::Mapping& a_mapping, const std::vector<RE::TESObjectCELL*>& a_cells)
	{
		const float widest = a_mapping.halfWidth - kFromFrame;
		if (widest < kLaneWidth) {
			return {};
		}
		auto*       playerCell = RE::PlayerCharacter::GetSingleton()->GetParentCell();
		auto*       hereCell = playerCell->IsInteriorCell() ? playerCell : RE::TES::GetSingleton()->GetCell(a_doorway.here);
		const auto  thereCell = std::ranges::find_if(a_cells, [&](RE::TESObjectCELL* a_cell) {
			const auto* at = a_cell->IsInteriorCell() ? nullptr : a_cell->GetCoordinates();
			return !at || (at->cellX == static_cast<std::int32_t>(std::floor(a_doorway.there.x / 4096.0f)) && at->cellY == static_cast<std::int32_t>(std::floor(a_doorway.there.y / 4096.0f)));
		});
		const float scale = a_mapping.toLinked.scale;
		const float reach = 2.0f * a_mapping.halfWidth * std::max(scale, 1.0f);
		const auto  hereGround = GroundAround(hereCell, a_doorway.here, reach);
		const auto  thereGround = GroundAround(thereCell != a_cells.end() ? *thereCell : nullptr, a_doorway.there, reach);

		// Sideways as Doors::Locate counts it.
		const RE::NiPoint3 hereAcross{ a_mapping.inward.y, -a_mapping.inward.x, 0.0f };
		const auto         thereAcross = a_mapping.toLinked.rotate * hereAcross;
		const float        hereSide = Portal::Doors::Locate(a_mapping, a_doorway.here).side;
		const float        thereSide = Portal::Doors::Locate(a_mapping, a_mapping.toLinked.Invert() * a_doorway.there).side;

		// Outwards from the markers, as far as there is ground on both sides without a gap. As far
		// above the navmesh as the marker is: it runs up to a step below the ground or above it.
		const auto hereLevel = hereGround.HeightAt(a_doorway.here.x, a_doorway.here.y, a_doorway.here.z);
		const auto thereLevel = thereGround.HeightAt(a_doorway.there.x, a_doorway.there.y, a_doorway.there.z);
		std::vector<Lane> lanes;
		for (const float step : { kLaneWidth, -kLaneWidth }) {
			float hereZ = hereLevel.value_or(0.0f), thereZ = thereLevel.value_or(0.0f);
			for (float side = step > 0.0f ? 0.0f : step; std::abs(side) <= widest; side += step) {
				auto here = a_doorway.here + hereAcross * (side - hereSide);
				auto there = a_doorway.there + thereAcross * ((side - thereSide) * scale);
				const auto hereHeight = hereGround.HeightAt(here.x, here.y, hereZ);
				const auto thereHeight = thereGround.HeightAt(there.x, there.y, thereZ);
				if (!hereHeight || !thereHeight) {
					break;
				}
				hereZ = *hereHeight;
				thereZ = *thereHeight;
				here.z += hereZ - *hereLevel;
				there.z += thereZ - *thereLevel;
				lanes.push_back({ side, here, there });
			}
		}
		return lanes;
	}

	// The part of a path request that knows whom the doors open for (PathingLockData, filled in by
	// ID 30853, SE 30038) starts with their handle.
	RE::RefHandle WhoAsks(const RE::BSPathingRequest& a_request)
	{
		const auto* asks = reinterpret_cast<const std::uint8_t*>(a_request.actorAttributes.lockData.get());
		return asks ? *reinterpret_cast<const RE::RefHandle*>(asks + 0x10) : 0;
	}

	// A path is first worked out from door to door: for each door on it, a place in front of it and
	// one behind it (ID 91717), which are the door's markers. Only then the way in between is, on the
	// navmesh. Both places moved to the same lane in between, the engine finds the way there and on
	// from there itself.
	struct DoorNodesHook
	{
		static constexpr std::array<std::uint8_t, 6> kEntrySE{ 0x40, 0x55, 0x56, 0x57, 0x41, 0x56 };  // push rbp, rsi, rdi, r14
		static constexpr std::array<std::uint8_t, 6> kEntryAE{ 0x40, 0x55, 0x56, 0x57, 0x41, 0x54 };  // push rbp, rsi, rdi, r12

		static bool Thunk(RE::BSPathBuilder* a_builder, void* a_from, void* a_to)
		{
			const bool found = original(a_builder, a_from, a_to);
			const auto who = WhoAsks(*a_builder->request);
			if (!found || !who) {
				return found;
			}
			auto& nodes = a_builder->solution->virtualPathingNodes;
			std::shared_lock held(lock);
			for (std::uint32_t i = 0; i + 1 < nodes.size(); ++i) {
				auto& before = nodes[i].location.location;
				auto& after = nodes[i + 1].location.location;
				for (const auto& doorway : doorways) {
					const bool in = before == doorway.here && after == doorway.there;
					const bool out = before == doorway.there && after == doorway.here;
					if ((in || out) && !doorway.lanes.empty()) {
						// The same for every path of theirs: they are worked out anew on the way.
						const auto& lane = doorway.lanes[(who * 2654435761u >> 16) % doorway.lanes.size()];
						before = in ? lane.here : lane.there;
						after = in ? lane.there : lane.here;
						break;
					}
				}
			}
			return found;
		}

		static void Install()
		{
			const auto entry = REL::Module::IsSE() ? std::span<const std::uint8_t>(kEntrySE) : std::span<const std::uint8_t>(kEntryAE);
			Hooks::AtEntry(original, REL::RelocationID(89241, 91717), entry, Thunk, "door lanes: a path's doors");
		}
		static inline bool (*original)(RE::BSPathBuilder*, void*, void*) = nullptr;
	};
}

namespace Portal::DoorLanes
{
	void Install()
	{
		DoorNodesHook::Install();
	}

	void Begin()
	{
		for (auto& doorway : doorways) {
			doorway.shown = false;
		}
	}

	void Add(const Manager::Active& a_pair, const Doors::Mapping& a_mapping, const std::vector<RE::TESObjectCELL*>& a_cells)
	{
		const auto known = std::ranges::find_if(doorways, [&](const Doorway& a_doorway) {
			return a_doorway.pair.sourceDoor == a_pair.sourceDoor && a_doorway.pair.linkedDoor == a_pair.linkedDoor && a_doorway.pair.generation == a_pair.generation;
		});
		if (known != doorways.end()) {
			known->shown = true;
			return;
		}
		Doorway doorway{ a_pair, MarkerBehind(a_pair.linkedDoor), MarkerBehind(a_pair.sourceDoor) };
		doorway.lanes = Lanes(doorway, a_mapping, a_cells);
		std::scoped_lock held(lock);
		doorways.push_back(std::move(doorway));
	}

	void End()
	{
		if (std::ranges::all_of(doorways, &Doorway::shown)) {
			return;
		}
		std::scoped_lock held(lock);
		std::erase_if(doorways, [](const Doorway& a_doorway) { return !a_doorway.shown; });
	}

	RE::NiPoint3 Exit(RE::FormID a_door, bool a_wentIn, const RE::NiPoint3& a_start, const RE::NiPoint3& a_marker)
	{
		const auto doorway = std::ranges::find(doorways, a_door, [](const Doorway& a_doorway) { return a_doorway.pair.sourceDoor; });
		if (doorway == doorways.end() || doorway->lanes.empty()) {
			return a_marker;
		}
		const auto place = [&](const Lane& a_lane) { return a_wentIn ? a_lane.there : a_lane.here; };
		// The lanes' places lie in one line, across the doorway: the nearest one is straight ahead.
		return place(*std::ranges::min_element(doorway->lanes, {}, [&](const Lane& a_lane) { return place(a_lane).GetDistance(a_start); }));
	}

	json Status()
	{
		json             list = json::array();
		std::shared_lock held(lock);
		for (const auto& doorway : doorways) {
			const auto [left, right] = doorway.lanes.empty() ? std::pair{ 0.0f, 0.0f } : std::pair{ std::ranges::min(doorway.lanes, {}, &Lane::side).side, std::ranges::max(doorway.lanes, {}, &Lane::side).side };
			list.push_back({ { "door", std::format("{:08X}", doorway.pair.sourceDoor) }, { "lanes", doorway.lanes.size() }, { "from", left }, { "to", right } });
		}
		return list;
	}
}
