#include "Portal/SpaceSounds.h"

#include "Portal/PortalManager.h"

namespace Portal::SpaceSounds
{
	namespace
	{
		struct Placed
		{
			RE::ObjectRefHandle ref;
			RE::TESObjectCELL*  cell;  // compared only, never read: it may be gone
			RE::NiPoint3        at;    // where the sound was last put
			float               volume = -1.0f;
			float               unmerged = 0.0f;  // seconds its space has been neither merged nor the player's
		};
		std::vector<Placed> placed;

		std::vector<RE::TESObjectCELL*> scanned;
		float                           scanTimer = 0.0f;
		// References load their 3D, and start their sounds, after their cell is merged.
		constexpr float kScanSeconds = 1.0f;
		// A space is let go of and merged again within a few frames at a crossing; its sounds stay
		// as they are that long, then fall silent (a room kept loaded behind a door).
		constexpr float kSilentAfter = 0.5f;

		// What comes through a doorway spreads from it: by the sound's own reach alone, made for the open
		// air, a river was as loud at the far end of the house as at its door.
		constexpr float kFullWithin = 100.0f;
		constexpr float kSilentBeyond = 1000.0f;
		// Open caves carry outdoor ambient sound deeper inside with a gentler falloff.
		constexpr float kCaveFullWithin = 140.0f;
		constexpr float kCaveSilentBeyond = 1550.0f;

		float Loudness(const Manager::MergedSpace& a_space)
		{
			const bool  cave = Manager::SmoothCaveAudio() && a_space.isCave;
			const float nearDist = cave ? kCaveFullWithin : kFullWithin;
			const float farDist = cave ? kCaveSilentBeyond : kSilentBeyond;
			const float fade = std::clamp((farDist - a_space.away) / (farDist - nearDist), 0.0f, 1.0f);
			return a_space.open * fade * fade;
		}

		RE::BSSoundHandle* SoundOf(RE::TESObjectREFR* a_ref)
		{
			auto* extra = a_ref->extraList.GetByType<RE::ExtraSound>();
			return extra && extra->handle.IsValid() ? &extra->handle : nullptr;
		}

		// As drawn: a merged cell's 3D is moved as a whole (Doors::ToShown).
		RE::NiPoint3 Shown(const RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_position)
		{
			auto* loaded = a_cell->GetRuntimeData().loadedData;
			return loaded && loaded->cell3D ? loaded->cell3D->world * a_position : a_position;
		}

		void Scan(const std::vector<RE::TESObjectCELL*>& a_cells)
		{
			for (auto* cell : a_cells) {
				cell->ForEachReference([&](RE::TESObjectREFR* a_ref) {
					if (SoundOf(a_ref) && !std::ranges::contains(placed, a_ref->GetHandle(), &Placed::ref)) {
						// Not yet placed: the first Update after does.
						placed.push_back({ a_ref->GetHandle(), cell, a_ref->GetPosition() });
					}
					return RE::BSContainer::ForEachResult::kContinue;
				});
			}
		}
	}

	void Update(float a_delta)
	{
		const auto                      spaces = Manager::MergedSpaces();
		std::vector<RE::TESObjectCELL*> cells;
		for (const auto& space : spaces) {
			cells.insert(cells.end(), space.cells.begin(), space.cells.end());
		}
		if ((scanTimer -= a_delta) <= 0.0f || cells != scanned) {
			scanTimer = kScanSeconds;
			scanned = cells;
			Scan(cells);
		}
		auto* here = RE::PlayerCharacter::GetSingleton()->GetParentCell();
		std::erase_if(placed, [&](Placed& a_placed) {
			const auto ref = a_placed.ref.get();
			auto*      sound = ref ? SoundOf(ref.get()) : nullptr;
			if (!sound) {
				return true;
			}
			const auto space = std::ranges::find_if(spaces, [&](const Manager::MergedSpace& a_space) { return std::ranges::contains(a_space.cells, a_placed.cell); });
			if (space == spaces.end()) {
				auto*      cell = ref->GetParentCell();
				const bool own = cell && here && (cell == here || (!cell->IsInteriorCell() && !here->IsInteriorCell() && cell->GetRuntimeData().worldSpace == here->GetRuntimeData().worldSpace));
				if (own) {
					sound->SetPosition(ref->GetPosition());
					if (Manager::SmoothCaveAudio() && a_placed.volume >= 0.0f && a_placed.volume < 0.98f && a_delta > 0.0f) {
						a_placed.volume = std::min(1.0f, a_placed.volume + std::clamp(a_delta, 0.0f, 0.1f) * 2.8f);
						sound->SetVolume(a_placed.volume);
						if (a_placed.volume < 0.995f) {
							return false;
						}
					}
					sound->SetVolume(1.0f);
					return true;
				}
				if ((a_placed.unmerged += a_delta) > kSilentAfter && a_placed.volume != 0.0f) {
					sound->SetVolume(0.0f);
					a_placed.volume = 0.0f;
				}
				return false;
			}
			a_placed.unmerged = 0.0f;
			const auto at = Shown(a_placed.cell, ref->GetPosition());
			if (at != a_placed.at) {
				sound->SetPosition(at);
				a_placed.at = at;
			}
			const float target = Loudness(*space);
			if (Manager::SmoothCaveAudio() && a_placed.volume >= 0.0f && a_delta > 0.0f) {
				const float alpha = 1.0f - std::exp(-std::clamp(a_delta, 0.0f, 0.1f) * 6.0f);
				float       nextVol = a_placed.volume + (target - a_placed.volume) * alpha;
				if (std::abs(nextVol - target) < 0.005f) {
					nextVol = target;
				}
				if (std::abs(nextVol - a_placed.volume) > 0.002f) {
					sound->SetVolume(nextVol);
					a_placed.volume = nextVol;
				}
			} else if (target != a_placed.volume) {
				sound->SetVolume(target);
				a_placed.volume = target;
			}
			return false;
		});
	}

	json Describe()
	{
		json sounds = json::array();
		for (const auto& entry : placed) {
			const auto ref = entry.ref.get();
			auto*      sound = ref ? SoundOf(ref.get()) : nullptr;
			sounds.push_back({ { "ref", ref ? std::format("{:08X}", ref->GetFormID()) : "" }, { "base", ref && ref->GetBaseObject() ? std::format("{:08X}", ref->GetBaseObject()->GetFormID()) : "" },
				{ "at", { entry.at.x, entry.at.y, entry.at.z } }, { "volume", entry.volume }, { "unmerged", entry.unmerged }, { "playing", sound && sound->IsPlaying() } });
		}
		return { { "placed", sounds }, { "cells", scanned.size() } };
	}
}
