#include "Portal/CameraLimit.h"

#include "Hooks.h"
#include "Portal/Pristine.h"

namespace
{
	// Below this horizontal distance the camera is inside or right at the player's head, so the
	// player's body is hidden (like first person) instead of being drawn from the inside.
	constexpr float kHidePlayerBelow = 45.0f;

	std::optional<float> limit;
	bool                 playerHidden = false;
	// Shapes hidden here, to be shown again. Culling the root (as RenderPlayerViewHook does) hid
	// the body but left the head and hair drawn, so every shape is hidden on its own.
	std::vector<RE::NiPointer<RE::BSGeometry>> hiddenShapes;

	void SetHidden(bool a_hide)
	{
		playerHidden = a_hide;
		if (!a_hide) {
			for (auto& shape : hiddenShapes) {
				Portal::Pristine::Show(shape.get());
			}
			hiddenShapes.clear();
			return;
		}
		auto* body = RE::PlayerCharacter::GetSingleton()->Get3D(false);
		if (!body || !hiddenShapes.empty()) {
			return;
		}
		RE::BSVisit::TraverseScenegraphGeometries(body, [](RE::BSGeometry* a_shape) {
			// Through Pristine, as every shape hidden for longer than a view: a model loaded meanwhile
			// may be a copy of it.
			if (!a_shape->GetAppCulled()) {
				Portal::Pristine::Hide(a_shape);
				hiddenShapes.emplace_back(a_shape);
			}
			return RE::BSVisit::BSVisitControl::kContinue;
		});
	}

	// ThirdPersonState::Update (ID 50896, vfunc 3 on SE/AE) computes `translation` and then
	// writes it to the camera root itself. Limiting afterwards keeps the engine's smoothing and
	// collision; only the horizontal distance is shortened (the height stays), and the camera
	// root is moved along.
	RE::NiPoint3                          carryOffset;
	float                                 carrySeconds = 0.0f;
	std::chrono::steady_clock::time_point carryStart;

	RE::NiPoint3                          easeOffset;
	float                                 easeSeconds = 0.0f;
	std::chrono::steady_clock::time_point easeStart;

	// After the camera state has placed the camera root.
	void ApplyEase()
	{
		if (easeSeconds <= 0.0f) {
			return;
		}
		const float t = std::chrono::duration<float>(std::chrono::steady_clock::now() - easeStart).count() / easeSeconds;
		if (t >= 1.0f) {
			easeSeconds = 0.0f;
			return;
		}
		const float weight = 1.0f - t * t * (3.0f - 2.0f * t);
		auto*       root = RE::PlayerCamera::GetSingleton()->cameraRoot.get();
		root->local.translate += easeOffset * weight;
		RE::NiUpdateData update;
		root->Update(update);
		// Not the body: drawn eased with the camera (its 3D root moved), its physics hair flew up
		// over the next frames.
	}

	struct DoorPlane
	{
		RE::NiPoint3 center;
		RE::NiPoint3 inward;  // unit, horizontal: away from the player's space
		float        halfWidth;
	};
	std::optional<DoorPlane> plane;

	// How far the camera may get towards the doorway's plane.
	constexpr float kPlaneMargin = 8.0f;

	struct MergedRoom
	{
		RE::NiPoint3                    center;
		RE::NiPoint3                    inward;
		float                           halfWidth = 0.0f;
		float                           halfHeight = 0.0f;
		std::vector<RE::TESObjectCELL*> cells;
		RE::NiTransform                 toRoom;
		RE::NiTransform                 toSource;
		RE::bhkWorld*                   world = nullptr;
		RE::FormID                      door = 0;
	};
	std::optional<MergedRoom> mergedRoom;

	void Limit(RE::ThirdPersonState* a_state);

	// Horse and dragon cameras are third-person states with vtables of their own; hooked on
	// ThirdPersonState's alone, mounted the camera went through the doorway's plane unstopped.
	template <int Which>
	struct UpdateHook
	{
		static void Thunk(RE::ThirdPersonState* a_state, RE::BSTSmartPointer<RE::TESCameraState>& a_nextState)
		{
			func(a_state, a_nextState);
			Limit(a_state);
			ApplyEase();
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// The first-person camera at a doorway (SetFirstPersonStop). It follows the head, a little ahead
	// of the body and moving with each step; at the doorway it could get past the doorway's picture
	// (or within its own near distance of it) while the player stood in front: the picture vanished
	// for those frames and the room's own view behind it showed.
	struct FirstPersonStop
	{
		RE::NiPoint3 center;
		RE::NiPoint3 inward;
		float        halfWidth;
		float        maxDepth;
	};
	std::optional<FirstPersonStop> firstPersonStop;

	RE::NiPoint3 GamePoint(const RE::hkVector4& a_havok)
	{
		return RE::NiPoint3{ a_havok.quad.m128_f32[0], a_havok.quad.m128_f32[1], a_havok.quad.m128_f32[2] } / RE::bhkWorld::GetWorldScale();
	}

	RE::hkVector4 HavokPoint(const RE::NiPoint3& a_point, float a_w)
	{
		const float scale = RE::bhkWorld::GetWorldScale();
		return RE::hkVector4(a_point.x * scale, a_point.y * scale, a_point.z * scale, a_w);
	}

	float DepthOf(const MergedRoom& a_room, const RE::NiPoint3& a_point)
	{
		return (a_point - a_room.center).Dot(a_room.inward);
	}

	// Behind a merged room's doorway stands the collision of what the room is drawn in place of:
	// the house around it, whose volume is solid, the street's ground under its floor; behind an
	// interior's door, with the street merged in, the box that closes the interior off. None of it
	// is seen there, but the camera's cast met it and the camera stopped in the doorway (Belethor's,
	// 53 units in, the swung door's leaves filling the screen). Those hits are dropped when the cast
	// goes through the doorway: when it passes the door plane in its opening, as the renderer tells
	// whether the camera is in the room (Manager's cameraInside), or starts behind the plane. The
	// room's own collision copied into the world (bWalkIntoRooms, RemoteCell::MergeCollision) stays.
	bool SeeThroughDoorway(const RE::hkpCollidable& a_cast, const RE::hkpLinearCastInput& a_input, RE::hkpAllCdPointCollector& a_hits)
	{
		const auto& room = *mergedRoom;
		// The cast's sphere is a phantom placed at the cast's start (ID 78771 just before the cast).
		const auto  from = GamePoint(static_cast<const RE::hkTransform*>(a_cast.motion)->translation);
		const auto  to = GamePoint(a_input.to);
		const float fromDepth = DepthOf(room, from);
		const float toDepth = DepthOf(room, to);
		if (fromDepth < 0.0f) {
			if (toDepth <= 0.0f) {
				return false;
			}
			const auto  entry = from + (to - from) * (fromDepth / (fromDepth - toDepth));
			const auto  offset = entry - room.center;
			const float side = std::abs(offset.x * room.inward.y - offset.y * room.inward.x);
			if (side > room.halfWidth || std::abs(offset.z) > room.halfHeight) {
				return false;
			}
		}
		auto&      hits = a_hits.hits;
		const auto kept = std::remove_if(hits.begin(), hits.end(), [&](const RE::hkpRootCdPoint& a_hit) {
			if (DepthOf(room, GamePoint(a_hit.contact.position)) <= 0.0f) {
				return false;
			}
			auto* ref = RE::TESHavokUtilities::FindCollidableRef(*a_hit.rootCollidableB);
			return !ref || !std::ranges::contains(room.cells, ref->GetParentCell());
		});
		hits._size = static_cast<std::int32_t>(kept - hits.begin());
		return true;
	}

	void CastInMergedSpace(const RE::hkpCollidable& a_cast, const RE::hkpLinearCastInput& a_input, RE::hkpAllCdPointCollector& a_hits, RE::hkpCdPointCollector* a_startHits);

	// PlayerCamera::CheckCameraCollision's cast (ID 33007, called from ID 50832 alone) of the camera's
	// sphere from the player's head to where the camera is going: hkpWorld::linearCast (ID 61402),
	// whose hits it then walks nearest first.
	struct CameraCastHook
	{
		static void Thunk(RE::hkpWorld* a_world, const RE::hkpCollidable* a_cast, const RE::hkpLinearCastInput* a_input, RE::hkpAllCdPointCollector* a_hits, RE::hkpCdPointCollector* a_startHits)
		{
			func(a_world, a_cast, a_input, a_hits, a_startHits);
			if (mergedRoom && SeeThroughDoorway(*a_cast, *a_input, *a_hits)) {
				CastInMergedSpace(*a_cast, *a_input, *a_hits, a_startHits);
			}
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// Through the doorway the camera meets what stands in the merged space, which is in that
	// space's own Havok world: the same cast once more in that world, with its hits mapped into ours
	// and added to the engine's. The camera then stops there as at anything else, by its sphere.
	// Only hits beyond the doorway: in front of it that world has what closes its own door off
	// (the box behind a room's door, the house's volume behind a street door). Nor its door, which
	// stands open: right after a crossing it isn't yet, the camera's place came out at the player's
	// head, and the engine began to fade the body out there. Fading, it is lit without the sun's
	// shadows: walking out of Riften, the player's back lit up under the arch for a frame.
	void CastInMergedSpace(const RE::hkpCollidable& a_cast, const RE::hkpLinearCastInput& a_input, RE::hkpAllCdPointCollector& a_hits, RE::hkpCdPointCollector* a_startHits)
	{
		const auto& room = *mergedRoom;
		// The phantom is put where the cast starts in that world, and back, as ID 33007 places it.
		auto&       start = const_cast<RE::hkTransform*>(static_cast<const RE::hkTransform*>(a_cast.motion))->translation;
		const auto  ownStart = start;
		start = HavokPoint(room.toRoom * GamePoint(ownStart), ownStart.quad.m128_f32[3]);
		auto input = a_input;
		input.to = HavokPoint(room.toRoom * GamePoint(a_input.to), a_input.to.quad.m128_f32[3]);
		auto&      hits = a_hits.hits;
		const auto ours = hits.size();
		{
			RE::BSReadLockGuard lock(room.world->worldLock);
			CameraCastHook::func(room.world->GetWorld1(), &a_cast, &input, &a_hits, a_startHits);
		}
		start = ownStart;
		for (auto& hit : std::span(hits.begin() + ours, hits.end())) {
			auto& position = hit.contact.position;
			position = HavokPoint(room.toSource * GamePoint(position), position.quad.m128_f32[3]);
			auto&      normal = hit.contact.separatingNormal;
			const auto turned = room.toSource.rotate * RE::NiPoint3{ normal.quad.m128_f32[0], normal.quad.m128_f32[1], normal.quad.m128_f32[2] };
			normal = RE::hkVector4(turned.x, turned.y, turned.z, normal.quad.m128_f32[3]);
		}
		const auto kept = std::remove_if(hits.begin() + ours, hits.end(), [&](const RE::hkpRootCdPoint& a_hit) {
			if (DepthOf(room, GamePoint(a_hit.contact.position)) <= 0.0f) {
				return true;
			}
			auto* ref = RE::TESHavokUtilities::FindCollidableRef(*a_hit.rootCollidableB);
			return ref && ref->GetFormID() == room.door;
		});
		hits._size = static_cast<std::int32_t>(kept - hits.begin());
	}

	struct FirstPersonHook
	{
		static void Thunk(RE::FirstPersonState* a_state, RE::BSTSmartPointer<RE::TESCameraState>& a_nextState)
		{
			func(a_state, a_nextState);
			ApplyEase();
			auto* root = RE::PlayerCamera::GetSingleton()->cameraRoot.get();
			if (!firstPersonStop || !root) {
				return;
			}
			const auto& stop = *firstPersonStop;
			const auto  offset = root->world.translate - stop.center;
			const float depth = offset.x * stop.inward.x + offset.y * stop.inward.y;
			const float side = std::abs(offset.x * stop.inward.y - offset.y * stop.inward.x);
			if (depth > stop.maxDepth && depth < stop.maxDepth + 100.0f && side < stop.halfWidth + 60.0f) {
				root->local.translate -= stop.inward * (depth - stop.maxDepth);
				RE::NiUpdateData update;
				root->Update(update);
			}
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

}

bool Portal::CameraLimit::InThirdPerson()
{
	// No state yet at the main menu, where the teleport hook already runs.
	const auto* state = RE::PlayerCamera::GetSingleton()->currentState.get();
	return state && (state->id == RE::CameraState::kThirdPerson || state->id == RE::CameraState::kMount || state->id == RE::CameraState::kDragon);
}

namespace
{
	using Portal::CameraLimit::InThirdPerson;

	void Limit(RE::ThirdPersonState* a_state)
	{
		if (carrySeconds > 0.0f) {
			// Right after a seamless crossing the engine restarts the camera at the player's head
			// (its collision test still sees the doorway as closed, and a teleport resets its
			// smoothing) and eases it back out. The camera keeps the place it had relative to
			// the player instead, and is handed back to the engine's own over the last part.
			const auto  now = std::chrono::steady_clock::now();
			const float left = carrySeconds - std::chrono::duration<float>(now - carryStart).count();
			if (left <= 0.0f) {
				carrySeconds = 0.0f;
			} else {
				const float weight = std::clamp(left / (carrySeconds * 0.6f), 0.0f, 1.0f);
				const auto  desired = RE::PlayerCharacter::GetSingleton()->GetPosition() + carryOffset;
				auto&       camera = a_state->translation;
				camera = camera + (desired - camera) * weight;
				if (auto* root = RE::PlayerCamera::GetSingleton()->cameraRoot.get()) {
					root->local.translate = camera;
					RE::NiUpdateData update;
					root->Update(update);
				}
			}
		}
		if (plane) {
			// A portal's doorway is only a picture of the other space: a camera that passes
			// through it stands in nothing. It stops in front of the plane like at a wall,
			// sliding towards the player.
			auto&       camera = a_state->translation;
			const auto  pos = RE::PlayerCharacter::GetSingleton()->GetPosition();
			const auto  DepthOf = [&](const RE::NiPoint3& a_point) { return (a_point.x - plane->center.x) * plane->inward.x + (a_point.y - plane->center.y) * plane->inward.y; };
			const float cameraDepth = DepthOf(camera);
			const float side = std::abs((camera.x - plane->center.x) * plane->inward.y - (camera.y - plane->center.y) * plane->inward.x);
			if (cameraDepth > -kPlaneMargin && cameraDepth < 300.0f && side < plane->halfWidth + 60.0f) {
				const float playerDepth = std::min(DepthOf(pos), -kPlaneMargin);
				const float t = cameraDepth - playerDepth > 0.001f ? (cameraDepth + kPlaneMargin) / (cameraDepth - playerDepth) : 1.0f;
				camera.x += (pos.x - camera.x) * t;
				camera.y += (pos.y - camera.y) * t;
				if (auto* root = RE::PlayerCamera::GetSingleton()->cameraRoot.get()) {
					root->local.translate = camera;
					RE::NiUpdateData update;
					root->Update(update);
				}
			}
		}
		if (!limit) {
			SetHidden(false);
			return;
		}
		auto*       player = RE::PlayerCharacter::GetSingleton();
		const auto  pos = player->GetPosition();
		auto&       camera = a_state->translation;
		const float dx = camera.x - pos.x;
		const float dy = camera.y - pos.y;
		const float distance = std::hypot(dx, dy);
		if (distance > *limit && distance > 0.001f) {
			const float scale = *limit / distance;
			camera.x = pos.x + dx * scale;
			camera.y = pos.y + dy * scale;
			if (auto* root = RE::PlayerCamera::GetSingleton()->cameraRoot.get()) {
				root->local.translate = camera;
				RE::NiUpdateData update;
				root->Update(update);
			}
		}
		SetHidden(std::min(distance, *limit) < kHidePlayerBelow);
	}
}

namespace Portal::CameraLimit
{
	void Install()
	{
		REL::Relocation<std::uintptr_t> thirdPerson{ RE::VTABLE_ThirdPersonState[0] };
		Hooks::RedirectVfunc(UpdateHook<0>::func, thirdPerson.address(), 0x3, UpdateHook<0>::Thunk);
		REL::Relocation<std::uintptr_t> horse{ RE::VTABLE_HorseCameraState[0] };
		Hooks::RedirectVfunc(UpdateHook<1>::func, horse.address(), 0x3, UpdateHook<1>::Thunk);
		REL::Relocation<std::uintptr_t> dragon{ RE::VTABLE_DragonCameraState[0] };
		Hooks::RedirectVfunc(UpdateHook<2>::func, dragon.address(), 0x3, UpdateHook<2>::Thunk);
		REL::Relocation<std::uintptr_t> firstPerson{ RE::VTABLE_FirstPersonState[0] };
		Hooks::RedirectVfunc(FirstPersonHook::func, firstPerson.address(), 0x3, FirstPersonHook::Thunk);
		REL::Relocation<std::uintptr_t> castSite{ REL::RelocationID(32270, 33007), REL::Relocate(0x1CB, 0x1CF) };
		Hooks::RequireCall(castSite.address(), REL::RelocationID(60554, 61402), "camera: the third-person camera's collision cast");
		Hooks::RedirectCall(CameraCastHook::func, castSite.address(), CameraCastHook::Thunk);
	}

	void SetMergedRoom(const RE::NiPoint3& a_center, const RE::NiPoint3& a_inward, float a_halfWidth, float a_halfHeight, const std::vector<RE::TESObjectCELL*>& a_cells,
		const RE::NiTransform& a_toRoom, RE::bhkWorld* a_world, RE::FormID a_door)
	{
		// Every frame: the cells are copied into the vector kept from the last.
		auto& room = mergedRoom ? *mergedRoom : mergedRoom.emplace();
		room.center = a_center;
		room.inward = a_inward;
		room.halfWidth = a_halfWidth;
		room.halfHeight = a_halfHeight;
		room.cells.assign(a_cells.begin(), a_cells.end());
		room.toRoom = a_toRoom;
		room.toSource = a_toRoom.Invert();
		room.world = a_world;
		room.door = a_door;
	}

	void ClearMergedRoom()
	{
		mergedRoom.reset();
	}

	void Carry(const RE::NiPoint3& a_offsetFromPlayer, float a_seconds)
	{
		carryOffset = a_offsetFromPlayer;
		carrySeconds = a_seconds;
		carryStart = std::chrono::steady_clock::now();
	}

	void Ease(const RE::NiPoint3& a_offset, float a_seconds)
	{
		easeOffset = a_offset;
		easeSeconds = a_seconds;
		easeStart = std::chrono::steady_clock::now();
	}

	void SetPlane(const RE::NiPoint3& a_center, const RE::NiPoint3& a_inward, float a_halfWidth)
	{
		plane = DoorPlane{ a_center, a_inward, a_halfWidth };
	}

	void SetFirstPersonStop(const RE::NiPoint3& a_center, const RE::NiPoint3& a_inward, float a_halfWidth, float a_maxDepth)
	{
		firstPersonStop = FirstPersonStop{ a_center, a_inward, a_halfWidth, a_maxDepth };
	}

	void ClearPlane()
	{
		plane.reset();
	}

	void ClearFirstPersonStop()
	{
		firstPersonStop.reset();
	}

	bool HidePlayer()
	{
		return playerHidden;
	}

	void Set(std::optional<float> a_maxDistance)
	{
		limit = a_maxDistance;
		// The body is only shown again from a third-person camera's update; switched to first
		// person or a menu camera while hidden, it would otherwise stay hidden until the next one.
		if (!limit || !InThirdPerson()) {
			SetHidden(false);
		}
	}
}
