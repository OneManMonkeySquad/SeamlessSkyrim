#pragma once

// Archers and mages shoot at whom they fight across an open doorway, and keep their distance from
// them: a bandit in a room at the player on the porch.
//
// The engine's ranged combat (the aim, the check that nothing is in the way, the range kept) works
// in one space: a target behind a doorway is taken at its own space's coordinates, and nothing in
// the attacker's world lies between them but a wall. While an attacker's combat AI runs, its target
// is placed where it is seen through the doorway (Sight), and the line of fire is cast in both
// sides' worlds. Who stands in a space merged behind a door is drawn elsewhere than where it is, and
// shoots from where its bow and hands are drawn: its shots start from where they are.
namespace Portal::Ranged
{
	// At kDataLoaded, after Sight::Install.
	void Install();

	// Whether a_actor holds a bow, a crossbow or an aimed spell, whose missile flies or whose beam
	// is cast through the doorway. Sight walks the others through the doorway to their target;
	// these shoot through it.
	[[nodiscard]] bool Shoots(RE::Actor* a_actor);

	// While a fight across an open doorway is worked out on this thread, where its target is to the
	// attacker, in the attacker's space; none for anyone else.
	[[nodiscard]] std::optional<RE::BGSWorldLocation> PlaceOf(const RE::TESObjectREFR* a_ref);

	// Tests: what was worked out across doorways so far.
	json Status();
	// Tests, main thread: a_attacker's aim at whom it fights, as its AI has it now.
	json Explain(RE::Actor* a_attacker);
}
