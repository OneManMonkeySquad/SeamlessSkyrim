#pragma once

// The space seen through a doorway, as planes. Shared by the native mask (Render/NativeMask.cpp),
// which cuts draws at these planes, and the merged room's cull (Portal/MergedCull.cpp), which
// leaves out whole shapes beyond them: both must agree on what is seen, or a shape the mask would
// draw gets culled.
//
// With n the door's normal pointing away from the camera's space:
//   X = { P : P lies beyond the door plane (by a margin) and the line of sight from the camera
//         to P passes through the doorway's rectangle/convex polygon }
// X is convex: the door plane and up to 7 planes through the camera and the doorway's edges.
namespace Render::Doorway
{
	// Up to 7 edge planes (+ 1 door plane = 8 hardware SV_ClipDistance slots across two float4s).
	inline constexpr int kMaxEdgePlanes = 7;
	inline constexpr int kMaxPortalPlanes = 8;

	struct Door
	{
		RE::NiPoint3 center;
		RE::NiPoint3 normal;  // into the merged space
		RE::NiPoint3 right;   // horizontal
		RE::NiPoint3 up{ 0.0f, 0.0f, 1.0f };  // perpendicular to normal and right (tilts with framePitch)
		float        halfWidth = 0.0f;
		float        halfHeight = 0.0f;
		bool         cameraMerged = false;
		// Extra depth (game units) clipped only on the far (non-camera) space to slice protruding rocks.
		float farClipExtra = 0.0f;
		// 0 = standard rectangle; 3..7 = convex 2D polygon in (right, up) plane around center (CCW).
		int   vertexCount = 0;
		float polyU[kMaxEdgePlanes]{};
		float polyV[kMaxEdgePlanes]{};
		// Optional raw 7 control points for Freeform mode so the green overlay can label 1-7.
		bool  hasControlPoints = false;
		float ctrlU[kMaxEdgePlanes]{};
		float ctrlV[kMaxEdgePlanes]{};

		// The layout of Render::Backend::SetMergedDoor's array.
		static Door From(const float* a_door)
		{
			Door d;
			d.center = { a_door[0], a_door[1], a_door[2] };
			d.normal = { a_door[3], a_door[4], a_door[5] };
			d.right = { a_door[6], a_door[7], a_door[8] };
			d.halfWidth = a_door[9];
			d.halfHeight = a_door[10];
			d.cameraMerged = a_door[11] > 0.5f;
			return d;
		}

		void ToArray(float (&a_out)[12]) const
		{
			a_out[0] = center.x;
			a_out[1] = center.y;
			a_out[2] = center.z;
			a_out[3] = normal.x;
			a_out[4] = normal.y;
			a_out[5] = normal.z;
			a_out[6] = right.x;
			a_out[7] = right.y;
			a_out[8] = right.z;
			a_out[9] = halfWidth;
			a_out[10] = halfHeight;
			a_out[11] = cameraMerged ? 1.0f : 0.0f;
		}
	};

	// World-space polygon vertices (CCW looking into the portal along `normal`) for rendering & overlay.
	inline void WorldPolygon(const Door& a_door, std::vector<RE::NiPoint3>& a_out)
	{
		a_out.clear();
		const RE::NiPoint3 up = a_door.up;
		if (a_door.vertexCount >= 3 && a_door.vertexCount <= kMaxEdgePlanes) {
			a_out.reserve(static_cast<std::size_t>(a_door.vertexCount));
			for (int i = 0; i < a_door.vertexCount; ++i) {
				a_out.push_back(a_door.center + a_door.right * a_door.polyU[i] + up * a_door.polyV[i]);
			}
			return;
		}
		a_out.reserve(4);
		a_out.push_back(a_door.center - a_door.right * a_door.halfWidth - up * a_door.halfHeight);
		a_out.push_back(a_door.center + a_door.right * a_door.halfWidth - up * a_door.halfHeight);
		a_out.push_back(a_door.center + a_door.right * a_door.halfWidth + up * a_door.halfHeight);
		a_out.push_back(a_door.center - a_door.right * a_door.halfWidth + up * a_door.halfHeight);
	}

	// Within this of the door plane a pixel stays with the camera's space (the two spaces' door
	// frames stand in the same place and would z-fight). The Community Shaders fork uses the same.
	inline constexpr double kMargin = 5.0;
	// Bounds are trusted only this far: a shape counts as wholly on one side of a plane only when
	// its bounding sphere is clear of it by more than this.
	inline constexpr double kBoundSlack = 50.0;

	// Kept where dot(n, P) + d >= 0 (P in world coordinates).
	struct Plane
	{
		double n[3]{};
		double d = 0.0;

		[[nodiscard]] double At(const RE::NiPoint3& a_point) const { return n[0] * a_point.x + n[1] * a_point.y + n[2] * a_point.z + d; }
		[[nodiscard]] Plane  Flipped() const { return { { -n[0], -n[1], -n[2] }, -d }; }
	};

	inline Plane Through(const RE::NiPoint3& a_point, const RE::NiPoint3& a_normal)
	{
		Plane plane{ { a_normal.x, a_normal.y, a_normal.z }, 0.0 };
		plane.d = -(plane.n[0] * a_point.x + plane.n[1] * a_point.y + plane.n[2] * a_point.z);
		return plane;
	}

	// A plane through the camera and a doorway edge (a_edgePoint along a_along), facing the
	// doorway's centre.
	inline Plane EdgePlane(const RE::NiPoint3& a_eye, const RE::NiPoint3& a_edgePoint, const RE::NiPoint3& a_along, const RE::NiPoint3& a_center)
	{
		RE::NiPoint3 normal = (a_edgePoint - a_eye).Cross(a_along);
		const float  length = normal.Length();
		if (length > 1e-6f) {
			normal = normal / length;
		}
		Plane plane = Through(a_eye, normal);
		return plane.At(a_center) >= 0.0 ? plane : plane.Flipped();
	}

	// X's planes (1 door plane + 4..7 edge planes), seen from a_eye. Returns plane count, or 0
	// when X is empty: the camera isn't on its own space's side of the door plane, so no line of sight
	// passes the doorway into the other space.
	inline int Planes(const Door& a_door, const RE::NiPoint3& a_eye, Plane (&a_out)[kMaxPortalPlanes], float a_extraDepth = 0.0f)
	{
		const auto away = a_door.cameraMerged ? a_door.normal * -1.0f : a_door.normal;
		if ((a_door.center - a_eye).Dot(away) <= 0.0f) {
			return 0;
		}
		a_out[0] = Through(a_door.center, away);
		a_out[0].d -= kMargin + std::max(0.0, static_cast<double>(a_extraDepth));
		const RE::NiPoint3 up = a_door.up;
		if (a_door.vertexCount >= 3 && a_door.vertexCount <= kMaxEdgePlanes) {
			RE::NiPoint3 verts[kMaxEdgePlanes];
			RE::NiPoint3 polyCenter{};
			for (int i = 0; i < a_door.vertexCount; ++i) {
				verts[i] = a_door.center + a_door.right * a_door.polyU[i] + up * a_door.polyV[i];
				polyCenter += verts[i];
			}
			polyCenter = polyCenter / static_cast<float>(a_door.vertexCount);
			for (int i = 0; i < a_door.vertexCount; ++i) {
				const auto& p0 = verts[i];
				const auto& p1 = verts[(i + 1) % a_door.vertexCount];
				a_out[1 + i] = EdgePlane(a_eye, p0, p1 - p0, polyCenter);
			}
			return 1 + a_door.vertexCount;
		}
		a_out[1] = EdgePlane(a_eye, a_door.center + a_door.right * a_door.halfWidth, up, a_door.center);
		a_out[2] = EdgePlane(a_eye, a_door.center - a_door.right * a_door.halfWidth, up, a_door.center);
		a_out[3] = EdgePlane(a_eye, a_door.center + up * a_door.halfHeight, a_door.right, a_door.center);
		a_out[4] = EdgePlane(a_eye, a_door.center - up * a_door.halfHeight, a_door.right, a_door.center);
		return 5;
	}

	// Compatibility overload for 5-plane rectangular doorway callers (PortalRender stand-in mask).
	inline bool Planes(const Door& a_door, const RE::NiPoint3& a_eye, Plane (&a_out)[5])
	{
		Plane     full[kMaxPortalPlanes];
		const int count = Planes(a_door, a_eye, full, 0.0f);
		if (count < 5) {
			return false;
		}
		for (int i = 0; i < 5; ++i) {
			a_out[i] = full[i];
		}
		return true;
	}

	enum class Side
	{
		kInside,   // the whole bound is on the kept side
		kOutside,  // the whole bound is cut away
		kCrosses,
	};

	inline Side SideOf(const Plane& a_plane, const RE::NiPoint3& a_center, float a_radius)
	{
		const double at = a_plane.At(a_center);
		const double reach = a_radius + kBoundSlack;
		return at > reach ? Side::kInside : at < -reach ? Side::kOutside : Side::kCrosses;
	}

	inline Side SideOf(const Plane& a_plane, const RE::NiBound& a_bound)
	{
		return SideOf(a_plane, a_bound.center, a_bound.radius);
	}
}
