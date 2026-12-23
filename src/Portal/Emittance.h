#pragma once

// Lamps and windows that take their colour from the weather (external emittance: Lux's hearths and
// skylights, the towns' windows). The engine colours them only in the space the player is in (ID
// 18895): behind a doorway a lamp shone in its bare colour, up to several times brighter, and went
// dim in the frame the player walked in.
namespace Portal::Emittance
{
	// Main thread, before the view is drawn: those of a cell shown behind a door, as the engine
	// would colour them with the player there.
	void Update(RE::TESObjectCELL* a_cell);
}
