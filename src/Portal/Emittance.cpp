#include "Portal/Emittance.h"

namespace Portal::Emittance
{
	namespace
	{
		// a_whole: as the engine colours a region's windows. Its lamps it dims by how far the change to
		// the current weather has come, dark at its start; that is kept, or they would jump at the door.
		RE::NiColor WeatherColor(RE::TESWeather* a_weather, bool a_whole)
		{
			auto*                     sky = RE::Sky::GetSingleton();
			RE::Sky::COLOR_BLEND      blend{};
			RE::TESWeather::ColorTime time1{};
			RE::TESWeather::ColorTime time2{};
			sky->FillColorBlend(blend, a_weather, 1.0f, time1, time2);
			sky->FillColorBlendColors(blend, a_weather, a_whole ? a_weather : nullptr, RE::TESWeather::ColorTypes::kEffectLighting, time1, time2);
			RE::NiColor color;
			sky->SetColor(color, &blend, 0.0f);
			return color;
		}

		std::optional<RE::NiColor> SourceColor(RE::TESForm* a_source, bool a_whole)
		{
			if (const auto* light = a_source->As<RE::TESObjectLIGH>()) {
				return RE::NiColor(light->data.color);
			}
			// A region's weather is picked, at random, when the engine first needs it.
			auto* region = a_source->As<RE::TESRegion>();
			return region && region->currentWeather ? std::optional(WeatherColor(region->currentWeather, a_whole)) : std::nullopt;
		}
	}

	void Update(RE::TESObjectCELL* a_cell)
	{
		auto* loaded = a_cell->GetRuntimeData().loadedData;
		if (!loaded) {
			return;
		}
		for (const auto& source : loaded->emittanceSourceRefMap) {
			if (auto* region = source.first->As<RE::TESRegion>()) {
				if (const auto color = SourceColor(region, true)) {
					region->emittanceColor = *color;
				}
			}
		}
		for (const auto& light : loaded->emittanceLightRefMap) {
			const auto  ref = light.first.get();
			const auto* source = ref ? ref->extraList.GetByType<RE::ExtraEmittanceSource>() : nullptr;
			const auto* lamp = ref ? ref->extraList.GetByType<RE::ExtraLight>() : nullptr;
			const auto* base = ref ? ref->GetBaseObject()->As<RE::TESObjectLIGH>() : nullptr;
			if (!source || !source->source || !lamp || !lamp->lightData->light || !base) {
				continue;
			}
			if (const auto color = SourceColor(source->source, false)) {
				lamp->lightData->light->GetLightRuntimeData().diffuse = *color * RE::NiColor(base->data.color);
			}
		}
	}
}
