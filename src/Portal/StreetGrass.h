#pragma once

// The grass of the street merged into the interior the player is in. The engine grows it only
// outdoors, and takes it off the street's cells as the player goes in (TES::SetCurrentCell + 0x347).
namespace Portal::StreetGrass
{
	void Install();

	// Main thread, at the street's merge. a_cells: the street's; a_toSource: the street's
	// coordinates to the interior's; a_branch: where the street hangs in the interior.
	void Show(const std::vector<RE::TESObjectCELL*>& a_cells, const RE::NiTransform& a_toSource, RE::NiNode* a_branch);
	// Main thread, before the street's cells are let go of or handed to the engine.
	void Hide();
	// Each frame.
	void Update();
	// Diagnostics: the street's cells and how far the engine's job for each has come.
	[[nodiscard]] nlohmann::json Describe();
}
