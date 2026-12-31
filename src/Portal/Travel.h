#pragma once

#include "Portal/DoorPair.h"

// Walking through a load door without a loading screen.
//
// The engine's door transition runs in one frame (Main::Update -> ID 40438 -> 40744 ->
// TES::SetCurrentCell); the loading screen around it is opened by ID 13363, which skips it when
// the global ID 400337 is set (the engine sets it itself for short teleports inside one
// worldspace), and the fade before it comes from the door's HandleOpen, which Travel bypasses.
namespace Portal::Travel
{
	// Once, at kDataLoaded.
	void Install();

	// Main thread: the player stepped through the portal's doorway. Carried out at the end of this
	// frame, after it has been drawn.
	// a_limitCamera: the camera was pulled in for this crossing and is let out after arrival.
	// a_cameraFloor: the closest the let-out may hold the camera.
	// a_exact: the player is already standing in the other space as drawn (a merged room walked into
	// on its copied collision): they come out exactly where that is, not a step past the far door.
	void Request(const Manager::Active& a_portal, bool a_limitCamera, float a_cameraFloor = 0.0f, bool a_exact = false);

	// Right after loading a save: the player is taken through a_door (a load door, without opening it)
	// to a_position (in the space it leads to) facing a_yaw, with the game's usual loading screen.
	void ThroughDoorTo(RE::TESObjectREFR* a_door, const RE::NiPoint3& a_position, float a_yaw);

	// Main thread: the player is taken through a_door to its marker the engine's way, with its
	// loading screen (the space behind isn't there to walk into).
	void ThroughDoor(RE::TESObjectREFR* a_door);

	// Per frame (player update): records frame times while a transition is running.
	void Update();

	// Just came through a doorway: how far the camera may trail behind the player this frame.
	[[nodiscard]] std::optional<float> CameraLimit();

	// Before a load: nothing of the last crossing carries over into the loaded game.
	void ForgetTrip();

	// True once after a seamless crossing: the frame about to be drawn is the first in the new space.
	[[nodiscard]] bool ConsumeArrivalFrame();
	// The next frame drawn is the first in a new space (not consumed).
	[[nodiscard]] bool ArrivalFramePending();
	// The engine's teleport is carrying out a walk through a doorway right now, not a trip of its own.
	[[nodiscard]] bool Crossing();
	// A crossing is carried out right after the frame being drawn now is presented.
	[[nodiscard]] bool CrossingPending();

	// The door the player last came out of through a seamless crossing, in the space they are in;
	// 0 once they have walked away from it.
	[[nodiscard]] RE::FormID ArrivalDoor();

	struct LastCrossingMetrics
	{
		bool       valid = false;
		RE::FormID door = 0;
		double     arrivedMs = 0.0;
		double     worstFrameMs = 0.0;
	};
	[[nodiscard]] LastCrossingMetrics LastMetrics();

	[[nodiscard]] json Status();

	// Diagnostics: sample the main thread's stacks for 1.5 s from the next crossing on (Sampler).
	void ProfileNext(const std::filesystem::path& a_file, bool a_allThreads);

	// Diagnostics: which parts of the engine's transition are skipped or changed (skipLoadWait,
	// skipLoadScreenClose, skipExtraFrame, spreadLights).
	json SetOptions(const json& a_options);
}
