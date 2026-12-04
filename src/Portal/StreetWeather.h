#pragma once

// The street's weather while the player is indoors. The engine leaves the sky with the outdoors'
// weather indoors, but Heliosphan's weather sync (Helios) puts in its place a copy of it, its rain
// and snow taken out so that nothing falls in a room that shows the sky
// (Helios_SkyrimOvercastRainTU for SkyrimOvercastRainTU), and puts the outdoors' back on walking
// out. The street through a doorway has the outdoors' weather.
namespace Portal::StreetWeather
{
	// Once, at kDataLoaded.
	void Load();

	// The outdoor weather a_weather stands in for indoors; a_weather itself when it is none's copy.
	[[nodiscard]] RE::TESWeather* Outdoor(RE::TESWeather* a_weather);
}
