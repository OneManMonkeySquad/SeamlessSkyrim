#include "Portal/WeatherSounds.h"

#include "Hooks.h"
#include "Portal/PortalManager.h"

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
		// Redirected at its start (push rsi; sub rsp, 0x30: 6 bytes, position independent), as
		// PrecipitationUpdateHook; only the sky's update calls it.
		struct SkySoundVolumeHook
		{
			static void Thunk(void* a_skySound, float a_volume)
			{
				original(a_skySound, Manager::SkyDomeLent() ? 0.0f : a_volume);
			}

			static void Install()
			{
				REL::Relocation<std::uintptr_t> target{ REL::RelocationID(25674, 26217) };
				constexpr std::size_t           kMoved = 6;
				static constexpr std::uint8_t   expected[kMoved] = { 0x40, 0x56, 0x48, 0x83, 0xEC, 0x30 };
				Hooks::Require(std::memcmp(reinterpret_cast<const void*>(target.address()), expected, kMoved) == 0, "weather sounds: sky sound volume");
				auto& trampoline = SKSE::GetTrampoline();
				auto* stub = static_cast<std::uint8_t*>(trampoline.allocate(kMoved + 14));
				std::memcpy(stub, expected, kMoved);
				const std::uint8_t jump[6] = { 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 };  // jmp [rip+0]
				std::memcpy(stub + kMoved, jump, sizeof(jump));
				const std::uintptr_t resume = target.address() + kMoved;
				std::memcpy(stub + kMoved + sizeof(jump), &resume, sizeof(resume));
				original = reinterpret_cast<decltype(original)>(stub);
				trampoline.write_branch<5>(target.address(), Thunk);
			}
			static inline void (*original)(void*, float) = nullptr;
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

		float Heard(const std::optional<Manager::OutdoorsDoorway>& a_doorway)
		{
			if (!a_doorway) {
				return 0.0f;
			}
			const float distance = RE::PlayerCharacter::GetSingleton()->GetPosition().GetDistance(a_doorway->center);
			const float closeness = 1.0f - std::clamp((distance - kNear) / (kFar - kNear), 0.0f, 1.0f);
			// Squared: loud at the opening, falling quickly away from it and lingering faintly further in.
			return a_doorway->open * closeness * closeness;
		}
	}

	void Install()
	{
		SkySoundVolumeHook::Install();
	}

	void Update()
	{
		auto*      sky = RE::Sky::GetSingleton();
		const auto doorway = Manager::DoorwayToOutdoors();
		heard = Heard(doorway);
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
				const float amount = RainAmount(sky, weather);
				for (const auto* entry : weather->sounds) {
					auto* sound = RE::TESForm::LookupByID<RE::BGSSoundDescriptorForm>(entry->soundFormID);
					if (entry->type != RE::TESWeather::SoundType::kPrecip || !sound || !HeardOutside(sound, doorway->outside)) {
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
			if (it->volume != volume) {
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
