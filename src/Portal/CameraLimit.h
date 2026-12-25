#pragma once

// Keeps the third-person camera from being on the other side of a portal doorway than the
// player. The camera trails ~170 units behind; walking through a door it would still be outside
// when the player is already inside, and after the teleport it would sit behind the inner door
// (in the wall, so camera collision snapped it to the player's head for a frame or two). Near a
// doorway the camera is pulled in towards the player instead, like camera collision with the
// door frame would, so both pass the doorway together.
namespace Portal::CameraLimit
{
	// Once, at kDataLoaded.
	void Install();

	// Main thread, per frame before the camera update: the largest horizontal distance the
	// camera may have from the player this frame (nothing = no limit).
	void Set(std::optional<float> a_maxDistance);

	// After a seamless crossing: keep the camera at this offset from the player for a moment
	// (fading into the engine's own placement), instead of the engine's restart at the head.
	void Carry(const RE::NiPoint3& a_offsetFromPlayer, float a_seconds);

	// After a seamless crossing, first or third person: the camera is drawn a_offset away from where
	// its state places it, the offset shrinking to nothing over a_seconds.
	void Ease(const RE::NiPoint3& a_offset, float a_seconds);

	// A portal's doorway (centre, horizontal unit normal away from the player's space): the camera
	// is kept in front of it. ClearPlane when there is none (or the space behind is merged).
	void SetPlane(const RE::NiPoint3& a_center, const RE::NiPoint3& a_inward, float a_halfWidth);
	void ClearPlane();
	// The first-person camera's stop at the same doorway: a_maxDepth along a_inward from a_center,
	// short of the doorway's picture by the camera's near distance.
	void SetFirstPersonStop(const RE::NiPoint3& a_center, const RE::NiPoint3& a_inward, float a_halfWidth, float a_maxDepth);
	void ClearFirstPersonStop();

	// A room (or the street) merged behind a doorway (centre, horizontal unit normal into it, half
	// width and height), its cells a_cells, a_toRoom mapping our space into theirs, a_world their
	// Havok world, a_door their side of the door: the third-person camera looking in through the
	// doorway collides with the room, not with what stands behind the doorway in our space.
	void SetMergedRoom(const RE::NiPoint3& a_center, const RE::NiPoint3& a_inward, float a_halfWidth, float a_halfHeight, const std::vector<RE::TESObjectCELL*>& a_cells,
		const RE::NiTransform& a_toRoom, RE::bhkWorld* a_world, RE::FormID a_door);
	void ClearMergedRoom();

	// The camera's state is a RE::ThirdPersonState: on foot, on a horse or on a dragon.
	[[nodiscard]] bool InThirdPerson();

	// The camera is at the player's head: the player's body is not drawn this frame.
	[[nodiscard]] bool HidePlayer();
}
