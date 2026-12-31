#include "Portal/WeatherSounds.h"

#include "Hooks.h"
#include "Portal/PortalManager.h"
#include "Portal/StreetWeather.h"

namespace Portal::WeatherSounds
{
	namespace
	{
		struct Loop
		{
			RE::FormID        sound;
			RE::BSSoundHandle handle;
			float             volume;
		};
		// A weather has a rain loop or a few; while the weather changes, both weathers'.
		std::vector<Loop> loops;
		float             heard = 0.0f;  // how much of the outdoors' rain reaches the player, as last worked out

		// Full in the doorway, gone this far into the room.
		constexpr float kNear = 64.0f;
		constexpr float kFar = 1200.0f;
		// Open caves carry rain and wind further down the entrance tunnel.
		constexpr float kCaveNear = 80.0f;
		constexpr float kCaveFar = 1650.0f;
		std::chrono::steady_clock::time_point lastUpdate{};
		// Walking out, the sky starts the outdoors' weather sounds fading in over a second (Sky::SetMode,
		// then its sound update: SkySound's fade-in play); the doorway's fade out as long, so the rain
		// carries on.
		constexpr std::uint16_t kHandOverMs = 1000;
		// As the sky builds its weather sounds (ID 26264).
		constexpr std::uint32_t kSoundFlags = 0x80A;

		// The sky's sound update (ID 26235) sets each weather sound's volume with this (ID 26217,
		// `(SkySound*, float)`): it builds the sound if it has none, fades it in when it starts and
		// sets the volume when it changed. An interior given the sky's dome for the street merged into
		// it (Manager::SkyDomeLent) has its sounds added with the dome: without them it would have
		// none, and the outdoor rain played all through it where its sound has no conditions.
		// Redirected at the update's two calls of it, its only callers, not at its start: a user's
		// game had another mod's detour there, and our check of its first bytes stopped the game.
		// A call already redirected by another mod is chained to (Hooks::RequireCall).
		template <int I>
		struct SkySoundVolumeHook
		{
			static void Thunk(void* a_skySound, float a_volume)
			{
				func(a_skySound, Manager::SkyDomeLent() ? 0.0f : a_volume);
			}

			static void Install(std::ptrdiff_t a_se, std::ptrdiff_t a_ae)
			{
				REL::Relocation<std::uintptr_t> site{ REL::RelocationID(25688, 26235), REL::Relocate(a_se, a_ae) };
				Hooks::RequireCall(site.address(), REL::RelocationID(25674, 26217), "weather sounds: sky sound volume");
				Hooks::RedirectCall(func, site.address(), Thunk);
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};

		// As the sky's sound update has it (ID 26235), with its constants: the weather changed to
		// brings its rain in over the part of the change after its precipitation's begin, the
		// weather changed from takes its rain away by its precipitation's end.
		float RainAmount(const RE::Sky* a_sky, const RE::TESWeather* a_weather)
		{
			constexpr float kPerStep = 0.0039176475f;  // a little under 1/255: a begin of 255 doesn't divide by 0
			const float     pct = a_sky->currentWeatherPct;
			if (a_weather == a_sky->currentWeather) {
				const float begin = a_weather->data.precipitationBeginFadeIn * kPerStep;
				return pct >= begin ? (pct - begin) / (1.0f - begin) : 0.0f;
			}
			const float end = a_weather->data.precipitationEndFadeOut * kPerStep + 0.001f;
			return pct < end ? 1.0f - pct / end : 0.0f;
		}

		// A weather's sound can be a compound one too, which has no conditions of its own.
		RE::BGSStandardSoundDef* Standard(RE::BGSSoundDescriptorForm* a_sound)
		{
			return skyrim_cast<RE::BGSStandardSoundDef*>(a_sound->soundDescriptor);
		}

		// The sound plays where the door outside stands: an outdoor rain is kept to IsInInterior == 0.
		bool HeardOutside(RE::BGSSoundDescriptorForm* a_sound, RE::TESObjectREFR* a_outside)
		{
			auto* standard = Standard(a_sound);
			return !standard || !standard->conditions || standard->conditions->IsTrue(a_outside, a_outside);
		}

		// The engine judges a sound's conditions on the player when it builds the sound (the standard
		// sound's DoResolve, from GetSoundHandle), and only then. Judged on the door outside already,
		// they are left out of the build: no other thread builds a weather's sounds, only the sky's
		// update on this one.
		bool Build(RE::BSSoundHandle& a_handle, RE::BGSSoundDescriptorForm* a_sound)
		{
			auto*      standard = Standard(a_sound);
			auto*      kept = standard ? std::exchange(standard->conditions, nullptr) : nullptr;
			const bool built = RE::BSAudioManager::GetSingleton()->GetSoundHandle(a_handle, a_sound, kSoundFlags);
			if (standard) {
				standard->conditions = kept;
			}
			return built;
		}

		float WindAmount(const RE::Sky* a_sky, const RE::TESWeather* a_weather)
		{
			if (!a_sky || !a_weather) {
				return 0.0f;
			}
			if (!a_sky->lastWeather || a_sky->lastWeather == a_sky->currentWeather) {
				return a_weather == a_sky->currentWeather ? 0.85f : 0.0f;
			}
			const float pct = std::clamp(a_sky->currentWeatherPct, 0.0f, 1.0f);
			return (a_weather == a_sky->currentWeather ? pct : (1.0f - pct)) * 0.85f;
		}

		float Heard(const std::optional<Manager::OutdoorsDoorway>& a_doorway)
		{
			if (!a_doorway) {
				return 0.0f;
			}
			const bool  cave = Manager::SmoothCaveAudio() && a_doorway->isCave;
			const float nearDist = cave ? kCaveNear : kNear;
			const float farDist = cave ? kCaveFar : kFar;
			const float distance = RE::PlayerCharacter::GetSingleton()->GetPosition().GetDistance(a_doorway->center);
			const float closeness = 1.0f - std::clamp((distance - nearDist) / (farDist - nearDist), 0.0f, 1.0f);
			// Squared: loud at the opening, falling quickly away from it and lingering faintly further in.
			return a_doorway->open * closeness * closeness;
		}
	}

	void Install()
	{
		// The same offsets in all AE builds (read off 1.6.353, 1.6.1170 and 1.7.104).
		SkySoundVolumeHook<0>::Install(0x415, 0x406);
		SkySoundVolumeHook<1>::Install(0x557, 0x53E);
	}

	void Update()
	{
		const auto now = std::chrono::steady_clock::now();
		float      dt = 0.0f;
		if (lastUpdate.time_since_epoch().count() != 0) {
			dt = std::clamp(std::chrono::duration<float>(now - lastUpdate).count(), 0.0f, 0.1f);
		}
		lastUpdate = now;

		auto*      sky = RE::Sky::GetSingleton();
		const auto doorway = Manager::DoorwayToOutdoors();
		heard = Heard(doorway);
		// A house's door lets the rain in only, as before there were caves.
		const bool atCave = Manager::SmoothCaveAudio() && doorway && doorway->isCave;
		struct Wanted
		{
			RE::BGSSoundDescriptorForm* sound;
			float                       volume;
		};
		std::vector<Wanted> wanted;
		if (heard > 0.0f) {
			for (auto* weather : { sky->currentWeather, sky->lastWeather != sky->currentWeather ? sky->lastWeather : nullptr }) {
				if (!weather) {
					continue;
				}
				const float rainAmt = RainAmount(sky, weather);
				const float windAmt = atCave ? WindAmount(sky, weather) : 0.0f;
				// The street's rain, also where a mod has put a weather of its own in the sky indoors.
				for (const auto* entry : StreetWeather::Outdoor(weather)->sounds) {
					auto* sound = RE::TESForm::LookupByID<RE::BGSSoundDescriptorForm>(entry->soundFormID);
					if (!sound || !HeardOutside(sound, doorway->outside)) {
						continue;
					}
					float amount = 0.0f;
					if (entry->type == RE::TESWeather::SoundType::kPrecip) {
						amount = rainAmt;
					} else if (atCave && entry->type == RE::TESWeather::SoundType::kWind) {
						amount = windAmt;
					} else {
						continue;
					}
					// The same loop in both weathers plays once, as loud as the louder (the sky's way).
					auto it = std::ranges::find(wanted, sound, &Wanted::sound);
					if (it == wanted.end()) {
						it = wanted.insert(wanted.end(), { sound, 0.0f });
					}
					it->volume = std::max(it->volume, amount * heard);
				}
			}
		}
		std::erase_if(loops, [&](Loop& a_loop) {
			const auto it = std::ranges::find(wanted, a_loop.sound, [](const Wanted& a_wanted) { return a_wanted.sound->GetFormID(); });
			if (it != wanted.end() && it->volume > 0.0f && a_loop.handle.IsValid()) {
				return false;
			}
			a_loop.handle.FadeOutAndRelease(kHandOverMs);
			return true;
		});
		for (const auto& [sound, volume] : wanted) {
			if (volume <= 0.0f) {
				continue;
			}
			auto it = std::ranges::find(loops, sound->GetFormID(), &Loop::sound);
			if (it == loops.end()) {
				RE::BSSoundHandle handle;
				if (!Build(handle, sound)) {
					continue;
				}
				it = loops.insert(loops.end(), Loop{ sound->GetFormID(), handle, -1.0f });
			}
			if (atCave && it->volume >= 0.0f && dt > 0.0f) {
				const float alpha = 1.0f - std::exp(-dt * 5.0f);
				float       smoothed = it->volume + (volume - it->volume) * alpha;
				if (std::abs(smoothed - volume) < 0.005f) {
					smoothed = volume;
				}
				if (std::abs(smoothed - it->volume) > 0.002f) {
					it->handle.SetVolume(smoothed);
					it->volume = smoothed;
				}
			} else if (it->volume != volume) {
				it->handle.SetVolume(volume);
				it->volume = volume;
			}
			if (!it->handle.IsPlaying()) {
				it->handle.Play();
			}
		}
	}

	json Describe()
	{
		json playing = json::array();
		for (const auto& loop : loops) {
			playing.push_back(std::format("{:08X} volume {:.2f} playing {}", loop.sound, loop.volume, loop.handle.IsPlaying()));
		}
		return { { "heard", heard }, { "skyDomeLent", Manager::SkyDomeLent() }, { "loops", playing } };
	}
}
