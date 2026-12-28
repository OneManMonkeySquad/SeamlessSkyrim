#pragma once

#include "Hooks.h"

// Rigid bodies' places and speeds in game units and Gamebryo's types. A body's own are in Havok's
// units (bhkWorld::GetWorldScale) with the rotation as columns.
namespace Portal::Havok
{
	// A rotation matrix (column vectors, as NiMatrix3 and Havok both use) as Havok's quaternion
	// (x, y, z, w).
	inline RE::hkQuaternion ToQuaternion(const float a_m[3][3])
	{
		float       x, y, z, w;
		const float trace = a_m[0][0] + a_m[1][1] + a_m[2][2];
		if (trace > 0.0f) {
			const float s = std::sqrt(trace + 1.0f) * 2.0f;
			w = 0.25f * s;
			x = (a_m[2][1] - a_m[1][2]) / s;
			y = (a_m[0][2] - a_m[2][0]) / s;
			z = (a_m[1][0] - a_m[0][1]) / s;
		} else if (a_m[0][0] > a_m[1][1] && a_m[0][0] > a_m[2][2]) {
			const float s = std::sqrt(1.0f + a_m[0][0] - a_m[1][1] - a_m[2][2]) * 2.0f;
			w = (a_m[2][1] - a_m[1][2]) / s;
			x = 0.25f * s;
			y = (a_m[0][1] + a_m[1][0]) / s;
			z = (a_m[0][2] + a_m[2][0]) / s;
		} else if (a_m[1][1] > a_m[2][2]) {
			const float s = std::sqrt(1.0f + a_m[1][1] - a_m[0][0] - a_m[2][2]) * 2.0f;
			w = (a_m[0][2] - a_m[2][0]) / s;
			x = (a_m[0][1] + a_m[1][0]) / s;
			y = 0.25f * s;
			z = (a_m[1][2] + a_m[2][1]) / s;
		} else {
			const float s = std::sqrt(1.0f + a_m[2][2] - a_m[0][0] - a_m[1][1]) * 2.0f;
			w = (a_m[1][0] - a_m[0][1]) / s;
			x = (a_m[0][2] + a_m[2][0]) / s;
			y = (a_m[1][2] + a_m[2][1]) / s;
			z = 0.25f * s;
		}
		RE::hkQuaternion q;
		q.vec = RE::hkVector4(x, y, z, w);
		return q;
	}

	inline RE::NiPoint3 ToGame(const RE::hkVector4& a_vector)
	{
		const float inverse = 1.0f / RE::bhkWorld::GetWorldScale();
		return { a_vector.quad.m128_f32[0] * inverse, a_vector.quad.m128_f32[1] * inverse, a_vector.quad.m128_f32[2] * inverse };
	}

	inline RE::hkVector4 ToHavok(const RE::NiPoint3& a_point)
	{
		const float scale = RE::bhkWorld::GetWorldScale();
		return RE::hkVector4(a_point.x * scale, a_point.y * scale, a_point.z * scale, 0.0f);
	}

	// The one world the engine's step jobs step (ID 18870 / 18897), the player's.
	inline RE::bhkWorld* EngineStepped()
	{
		static REL::Relocation<RE::bhkWorld***> current{ REL::RelocationID(514280, 400440) };
		return **current;
	}

	// Whether anything moves in the world when it is stepped (cleared by the console's tcl, and in a
	// street gone indoors from).
	inline bool& Active(RE::bhkWorld* a_world)
	{
		static const auto offset = Hooks::Offset(0xC5F9, 0xC5F9, 0xC5F9, 0xC701);
		return *reinterpret_cast<bool*>(reinterpret_cast<std::uintptr_t>(a_world) + offset);
	}

	// As the engine's attach of the cell walked into does (ID 18976 + 0xCE).
	inline void Activate(RE::bhkWorld* a_world)
	{
		static REL::Relocation<std::uint8_t*> collisionOff{ REL::RelocationID(514184, 400334) };  // the console's tcl
		Active(a_world) = *collisionOff == 0;
	}

	// Where the body has the node it drives, in its world's coordinates (scale 1).
	inline RE::NiTransform PoseOf(RE::bhkRigidBody* a_body)
	{
		RE::hkTransform transform;
		a_body->GetTransform(transform);
		const RE::hkVector4* columns[3] = { &transform.rotation.col0, &transform.rotation.col1, &transform.rotation.col2 };
		RE::NiTransform      pose;
		for (int column = 0; column < 3; ++column) {
			for (int row = 0; row < 3; ++row) {
				pose.rotate.entry[row][column] = columns[column]->quad.m128_f32[row];
			}
		}
		pose.translate = ToGame(transform.translation);
		return pose;
	}

	inline void SetPose(RE::bhkRigidBody* a_body, const RE::NiTransform& a_pose)
	{
		auto position = ToHavok(a_pose.translate);
		auto rotation = ToQuaternion(a_pose.rotate.entry);
		a_body->SetPositionAndRotation(position, rotation);
	}
}
