#pragma once

// The in-game menu's text, from SeamlessSkyrim_Translations\<language>.json next to the DLL. The
// language is [UI] sLanguage of SeamlessSkyrim.ini, or the game's where that is empty (sLanguage in
// Skyrim.ini, lower case: german.json); english.json holds every key and fills in what the language's
// file lacks.
namespace UI::Translation
{
	// Once, before the menu is first drawn. False without english.json: no menu then.
	bool Load();

	// Reloads translations live for the requested language ("russian", "english", etc.)
	// and saves [UI] sLanguage in SeamlessSkyrim.ini.
	bool SetLanguage(std::string_view a_language);

	[[nodiscard]] std::string_view CurrentLanguage();
	[[nodiscard]] std::uint32_t    Generation();

	const char* Text(std::string_view a_key);

	// The text with "##key" appended: ImGui tells widgets apart by their label, and two keys can
	// translate to the same words ("Reset").
	const char* Label(std::string_view a_key);

	template <class... Args>
	std::string Format(std::string_view a_key, const Args&... a_args)
	{
		return std::vformat(Text(a_key), std::make_format_args(a_args...));
	}
}
