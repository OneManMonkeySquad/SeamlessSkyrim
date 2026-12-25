#pragma once

#include "Portal/DoorPair.h"

// People see through an open doorway whose other side is merged: an enemy in a room notices the
// player on the porch, a guard in the street the fight inside.
//
// To the engine the two sides are spaces that have nothing to do with each other: detection gives
// up on a target in another space before it looks (its distance is "infinite"), and a line of
// sight is one ray in the world the player is in. Here a target behind an open doorway is placed
// where it is seen through the doorway, and the line of sight is cast in both sides' own Havok
// worlds, through the opening.
namespace Portal::Sight
{
	// At kDataLoaded, with the portal hooks.
	void Install();

	struct Doorway
	{
		RE::TESObjectCELL*            here;     // a cell of the player's space
		RE::TESObjectCELL*            behind;   // a cell of the space merged behind the door
		RE::FormID                    hereDoor;
		RE::FormID                    behindDoor;
		std::optional<Doors::Mapping> mapping;  // from the player's space
		RE::NiTransform               drawn;    // the space behind: its own coordinates to where it is drawn
		bool                          open;     // its door stands open
	};
	// Main thread, every frame: the merged doorways, open or shut.
	void Update(const std::vector<Doorway>& a_doorways);
	// Main thread, the world let go or the doorways switched off: nobody is on their way through a
	// door any more.
	void Forget();
	// Main thread, before NpcTravel::Update: the fighters at a doorway go through after their target.
	void UseDoors();

	// A fighter after someone in the space on the other side of a doorway, its door open or shut. To
	// the engine they are in two spaces that have nothing to do with each other: the way between them
	// is "infinite", it finds no place near the target to strike from, and the target is unreachable,
	// so the fighter stood where it was (400 units inside Pinewatch, three runs of four). For as long
	// as this is held, around the fighter's update on this thread, its fight has the target in the
	// doorway on the fighter's side: it comes to the doorway, and there it is put through the door.
	// Also once it lost its target and searches: the doorway is where it searches first, and through
	// the door it searches around where the target was.
	class Pursuit
	{
	public:
		// a_shootsThrough: an archer or a mage with an aimed spell, who has its target in sight; at an
		// open doorway it shoots through instead (Ranged).
		Pursuit(RE::Actor* a_attacker, RE::TESObjectREFR* a_target, bool a_shootsThrough);
		~Pursuit();
		Pursuit(const Pursuit&) = delete;
		Pursuit& operator=(const Pursuit&) = delete;

		struct Chase
		{
			const RE::TESObjectREFR* target;
			RE::NiPoint3             point;  // in the doorway, on the fighter's side, in its space's coordinates
			const RE::TESForm*       space;  // the fighter's
		};

	private:
		Chase chase_{};
		bool  held_ = false;
	};
	// Before a fight's update, on its thread. A fight keeps to an area around where its fighter last
	// fought, and moves it along only as the target turns to the fighter close by; whether the fighter
	// is in it goes by coordinates alone (ID 33257). In the game a trip through a load door takes them
	// out of the high process, after which the area starts anew where they are. Through a doorway of
	// ours they stay in it: the area left behind in the other space, they turned their back on the
	// player to go back to it.
	void KeepArea(RE::CombatController* a_controller, const RE::Actor* a_attacker);
	// In a pursuit on this thread, where its target is to the fighter.
	[[nodiscard]] std::optional<RE::NiPoint3> Chased(const RE::TESObjectREFR* a_ref);

	// A space merged behind a door is drawn somewhere else than where it is, and with it the 3D of
	// its people: every node of theirs (head, hands, bow) is where they are drawn. Where a_ref is
	// drawn to where it is, for one in such a space. Any thread.
	[[nodiscard]] std::optional<RE::NiTransform> FromDrawn(const RE::TESObjectREFR* a_ref);
	// a_part of a_actor in its own space's coordinates: its head and torso nodes as drawn, mapped by
	// a_fromDrawn (none: where they are drawn), else worked out from its position.
	[[nodiscard]] RE::NiPoint3 PartOf(RE::Actor* a_actor, RE::ACTOR_LOS_LOCATION a_part, const RE::NiTransform* a_fromDrawn);

	// A fighter and whom it aims at, where the engine's aim can't work them out by itself: on either
	// side of an open doorway, or both in a space merged behind a door.
	struct Aim
	{
		RE::NiTransform    toAttacker;         // the target's coordinates to where the attacker sees it
		RE::NiTransform    attackerFromDrawn;  // identity unless its space is merged behind a door
		RE::NiTransform    targetFromDrawn;
		bool               attackerDrawn;
		bool               across;
		const RE::TESForm* space;  // the attacker's
	};
	// Across a doorway, for some seconds now a_attacker hasn't had a_target in sight. Any thread.
	[[nodiscard]] bool OutOfSight(const RE::Actor* a_attacker, const RE::TESObjectREFR* a_target);
	[[nodiscard]] std::optional<Aim> AimOf(const RE::Actor* a_attacker, const RE::TESObjectREFR* a_target);
	// a_attacker across an open doorway from a_target: nothing but a_target stands on the line from
	// a_from to a_to (both in the attacker's coordinates, a_to where it sees the target), in either
	// side's own world.
	[[nodiscard]] bool ClearAcross(RE::Actor* a_attacker, const RE::NiPoint3& a_from, const RE::NiPoint3& a_to, const RE::TESObjectREFR* a_target);

	// Tests: the doorways, and the last detections worked out across one.
	json Status();
	// Tests, main thread: a_observer's line of sight to a_target worked out now, with what each
	// step found: where the line passes the doorway, and what each side's ray met.
	json Explain(RE::Actor* a_observer, RE::Actor* a_target);
}
