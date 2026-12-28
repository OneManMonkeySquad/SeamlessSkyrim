#pragma once

// A shape drawn mirrored, by a copy of its mesh of its own: every other shape of the model shares
// the original. Not by a mirroring transform: its triangles then wind the other way round, and
// drawn from both sides they are lit as faces seen from behind (ENGINE.md, Two-sided at runtime).
namespace Portal
{
	class MirroredMesh
	{
	public:
		// Mirrored across the plane through a_point with the unit normal a_across, both in the shape's
		// own space. From the thread loading the shape's 3D, or the main thread.
		MirroredMesh(RE::BSTriShape* a_shape, const RE::NiPoint3& a_point, const RE::NiPoint3& a_across);
		// Only once nobody else has the shape's 3D: a copy of it being made would keep this mesh.
		~MirroredMesh();
		MirroredMesh(const MirroredMesh&) = delete;
		MirroredMesh& operator=(const MirroredMesh&) = delete;

		// Main thread: with this mesh, or as modelled.
		void Show(bool a_mirrored);

	private:
		RE::NiPointer<RE::BSTriShape> shape;  // kept alive: the engine must not let go of `mesh`
		RE::BSGraphics::TriShape*     original;
		RE::NiPoint3                  originalCenter, center;  // of the shape's bound
		RE::BSGraphics::TriShape      mesh{};
		std::vector<std::uint8_t>     vertices;
		std::vector<std::uint16_t>    indices;
	};
}
