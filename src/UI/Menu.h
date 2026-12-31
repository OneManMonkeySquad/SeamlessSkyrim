#pragma once

// In-game settings, in SKSE Menu Framework's Mod Control Panel (when that mod is installed).
namespace UI::Menu
{
	// Once, at kDataLoaded.
	void Register();

	// Bridge (agent sessions only): every page at once, side by side in windows of their own, the
	// folded parts open. The framework's own menu takes no input from the bridge, so its pages can't
	// be selected there. False without the framework. a_language: the pages in it until the game is
	// quit, the player's choice in the ini untouched; empty: as they are.
	bool ShowPreview(bool a_show, const std::string& a_language);
}
