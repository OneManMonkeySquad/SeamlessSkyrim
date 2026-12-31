#pragma once

// The in-game menu's text, from SeamlessSkyrim_Translations\<language>.json next to the DLL.
// Supports instant RU <-> EN switching without restarting the game.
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
