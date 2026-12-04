#pragma once

// Door drive (docs/DOOR-DRIVE.md): lets a companion plugin push the seamless door at the player open and
// shut itself, from either side, instead of the timed swing a use starts. Plain C layout: the
// companion includes this file and finds the functions with GetProcAddress on SeamlessSkyrim.dll.
//
//   bool SeamlessPortal_DoorInfo(SeamlessDoorInfo* out)   the door of the portal the player is at
//   void SeamlessPortal_DriveDoor(door, linked, into, amount)
//   void SeamlessPortal_SetDoorDriver(bool on)           the player's use of a seamless door does nothing
//
// Main thread only (the companion calls them from its per-frame update).

#include <cstdint>

inline constexpr std::uint32_t kSeamlessDoorInfoVersion = 1;

struct SeamlessDoorLeaf
{
	float hinge[3];    // world, the leaf's hinge edge at its middle height, as it stands closed
	float freeEnd[3];  // world, its free edge at the same height, closed
	float halfHeight;
	float halfThickness;
};

struct SeamlessDoorInfo
{
	std::uint32_t version;     // set by the caller to kSeamlessDoorInfoVersion; another version gets false
	std::uint32_t sourceDoor;  // the pair's door in the player's space: the one drawn and swung
	std::uint32_t linkedDoor;  // its other end
	std::uint8_t  ready;       // the space behind is there: the door can open
	std::uint8_t  gate;        // a city gate (exterior to exterior): not for pushing
	std::uint8_t  locked;
	std::uint8_t  leafCount;   // entries used in leaves
	float         amount;      // how far open now, 0 shut .. 1 open (swingDegrees)
	float         swingDegrees;
	std::uint32_t opensInto;   // the door of the space it swings into now (sourceDoor: towards the player)
	float         center[3];   // middle of the closed panel, world
	float         inward[3];   // horizontal unit vector through the doorway, from the player's side
	float         halfWidth;
	float         halfHeight;
	float         halfDepth;
	SeamlessDoorLeaf leaves[4];
};

using SeamlessPortal_DoorInfo_t = bool (*)(SeamlessDoorInfo*);
// a_amount >= 0: the pair's door stands that far open (0 .. 1), swung into the space of a_into
// (a_door or a_linked); the pair is kept wanted open while above 0. a_amount < 0: let go, the
// door's own swing takes it from where it stands (shut by its animation unless used), still into
// a_into's space; the direction is forgotten once it has swung shut. a_into 0 forgets it at once.
using SeamlessPortal_DriveDoor_t = void (*)(std::uint32_t a_door, std::uint32_t a_linked, std::uint32_t a_into, float a_amount);
using SeamlessPortal_SetDoorDriver_t = void (*)(bool a_on);
