#pragma once

// The grass of what is outdoors behind a merged door. All of the game's hangs in one node of the
// engine's, drawn where the land it grows on stands outdoors, whatever becomes of the cell.
// - A street merged into the interior the player is in: the engine grows grass only outdoors, and takes
//   it off the street's cells as the player goes in (TES::SetCurrentCell + 0x347). The node is moved.
// - A city gate's other side: the node holds the player's side's grass too, so its shapes are.
namespace Portal::StreetGrass
{
	void Install();

	// Main thread, at the street's merge. a_cells: the street's; a_toSource: the street's
	// coordinates to the interior's; a_branch: where the street hangs in the interior.
	void Show(const std::vector<RE::TESObjectCELL*>& a_cells, const RE::NiTransform& a_toSource, RE::NiNode* a_branch);
	// Main thread, before each view with a city gate merged: the cells of its other side, and their
	// coordinates to the player's side's.
	void ShowGate(const std::vector<RE::TESObjectCELL*>& a_cells, const RE::NiTransform& a_toSource);
	// Main thread, before the cells are let go of or handed to the engine.
	void Hide();
	// Before each view, after the above.
	void BeforeView();

	// Grass, as opposed to the distant trees, which are drawn in the same kind of shape.
	[[nodiscard]] bool IsGrass(const RE::BSGeometry* a_shape);
	// Where the grass of a city gate's other side stands; null for any other shape.
	[[nodiscard]] const RE::NiTransform* MovedBy(const RE::BSGeometry* a_shape);
	// Grass of the space behind the doorway.
	[[nodiscard]] bool IsMerged(const RE::BSGeometry* a_shape);
	[[nodiscard]] bool GateShown();
	// As IsMerged, of a shape known to be grass, which may be gone already.
	[[nodiscard]] bool IsMergedGrass(const RE::BSGeometry* a_shape);
	// Whether the shape this thread's job was given last is a city's own (CityGrassHook).
	[[nodiscard]] bool MadeForCity();

	// Diagnostics: the cells and how far the engine's job for each has come.
	[[nodiscard]] nlohmann::json Describe();
}
