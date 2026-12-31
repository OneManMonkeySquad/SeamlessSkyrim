#include "Render/Native.h"

#include "Hooks.h"
#include "Portal/MergedCull.h"
#include "Portal/PortalManager.h"
#include "Portal/StreetGrass.h"
#include "Render/DoorwayPlanes.h"

#include <bit>

#include <d3d11.h>
#include <d3d11shader.h>
#include <d3dcompiler.h>

#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "dxguid.lib")

// The doorway mask without changing the game's shaders.
//
// The patched Community Shaders discards pixels in its pixel shaders (SeamlessDoorClips in its
// SharedData.hlsli). The game's own shaders can't be changed that way without replacing them, and
// ENB recognises the game's shaders to apply its own effects, so a replaced shader may lose those.
// Instead, for the draws that need it, a geometry shader is put behind the engine's vertex shader:
// it passes every vertex on unchanged and adds clip distances (SV_ClipDistance), which the
// rasterizer cuts at per pixel. The cut is exact: a plane's distance is linear in world space and
// clip distances are interpolated perspective-correctly.
//
// The rule is the fork's (X, see Render/DoorwayPlanes.h). A shape of the space the camera is not
// in is kept inside X (one draw, five clip distances). A shape of the camera's own space is kept
// outside X; that isn't convex, so it is drawn in up to five disjoint convex pieces (not P0; P0 and
// not P1; P0, P1 and not P2; ...). Shapes whose bounds lie wholly on one side are drawn once,
// unchanged or not at all. Through a city gate X has a sixth plane, where its far gate stands.
//
// The geometry shader has to match the vertex shader's outputs exactly, so one is generated per
// output signature from the vertex shader's bytecode (BSGraphics::VertexShader keeps it), compiled
// with d3dcompiler, and checked against the vertex shader by reflection before it is used.
namespace
{
	using Render::Native::LightingSwap;
	using Render::Native::StreetSunSwap;

	// ---- state set from the portal code (main thread, as is rendering) ------------------------
	// Without a lock: it is read at every draw of the game, not only at doors.

	using Render::Doorway::Door;
	using Render::Doorway::Plane;
	using Render::Doorway::Side;
	using Render::Doorway::SideOf;

	std::optional<Door>                 door;
	float                               gatePassage = 0.0f;  // Render::Backend::SetGatePassage
	std::optional<std::array<float, 4>> portalClip;
	std::atomic<bool>                   portalPass = false;
	bool                                ready = false;

	// ---- one draw's cut, worked out at the shader's per-draw setup -------------------------

	// X's planes (1 door + up to 7 edges, or 1 door + 4 edges + city gate passage end).
	constexpr int kPlanesPerPiece = Render::Doorway::kMaxPortalPlanes;
	constexpr int kMaxPieces = Render::Doorway::kMaxPortalPlanes;

	struct Piece
	{
		float planes[kPlanesPerPiece][4];  // clip space; unused ones are (0,0,0,1): distance w > 0
	};

	enum class GroupDraw : std::uint8_t
	{
		kWhole,
		kCut,
		kNot,
	};

	struct Job
	{
		bool  active = false;
		bool  skip = false;  // nothing of the shape shows
		int   pieces = 0;
		Piece piece[kMaxPieces];

		const RE::BSMultiStreamInstanceTriShape* inGroups = nullptr;  // each drawn by a call of its own (GroupDrawHook)
		std::vector<GroupDraw>                   groupDraws;          // one per group of the shape
		std::size_t                              nextGroup = 0;
	} job;

	struct Stats
	{
		std::uint64_t passesCut = 0;
		std::uint64_t passesLeftOut = 0;
		std::uint64_t passesWhole = 0;  // of the other space, wholly seen through the doorway
		std::uint64_t drawsCut = 0;
		std::uint64_t piecesDrawn = 0;
		std::uint64_t drawsUncut = 0;    // a cut was wanted but no geometry shader fits
		std::uint64_t drawsDropped = 0;  // left out at the draw call: no geometry shader fits
		std::uint64_t portalPasses = 0;
		std::uint64_t groups[3]{};  // by GroupDraw
	} stats;

	// The main view's (or portal pass's) row-vector view-projection matrix, camera-relative, and
	// its inverse; recomputed when the matrix or the eye changes.
	struct ClipTransform
	{
		float  matrix[16]{};
		float  eye[3]{};
		double inverse[16]{};
		bool   valid = false;
	} clipTransform;

	bool Invert(const double a_m[16], double a_out[16])
	{
		double inv[16];
		inv[0] = a_m[5] * a_m[10] * a_m[15] - a_m[5] * a_m[11] * a_m[14] - a_m[9] * a_m[6] * a_m[15] + a_m[9] * a_m[7] * a_m[14] + a_m[13] * a_m[6] * a_m[11] - a_m[13] * a_m[7] * a_m[10];
		inv[4] = -a_m[4] * a_m[10] * a_m[15] + a_m[4] * a_m[11] * a_m[14] + a_m[8] * a_m[6] * a_m[15] - a_m[8] * a_m[7] * a_m[14] - a_m[12] * a_m[6] * a_m[11] + a_m[12] * a_m[7] * a_m[10];
		inv[8] = a_m[4] * a_m[9] * a_m[15] - a_m[4] * a_m[11] * a_m[13] - a_m[8] * a_m[5] * a_m[15] + a_m[8] * a_m[7] * a_m[13] + a_m[12] * a_m[5] * a_m[11] - a_m[12] * a_m[7] * a_m[9];
		inv[12] = -a_m[4] * a_m[9] * a_m[14] + a_m[4] * a_m[10] * a_m[13] + a_m[8] * a_m[5] * a_m[14] - a_m[8] * a_m[6] * a_m[13] - a_m[12] * a_m[5] * a_m[10] + a_m[12] * a_m[6] * a_m[9];
		inv[1] = -a_m[1] * a_m[10] * a_m[15] + a_m[1] * a_m[11] * a_m[14] + a_m[9] * a_m[2] * a_m[15] - a_m[9] * a_m[3] * a_m[14] - a_m[13] * a_m[2] * a_m[11] + a_m[13] * a_m[3] * a_m[10];
		inv[5] = a_m[0] * a_m[10] * a_m[15] - a_m[0] * a_m[11] * a_m[14] - a_m[8] * a_m[2] * a_m[15] + a_m[8] * a_m[3] * a_m[14] + a_m[12] * a_m[2] * a_m[11] - a_m[12] * a_m[3] * a_m[10];
		inv[9] = -a_m[0] * a_m[9] * a_m[15] + a_m[0] * a_m[11] * a_m[13] + a_m[8] * a_m[1] * a_m[15] - a_m[8] * a_m[3] * a_m[13] - a_m[12] * a_m[1] * a_m[11] + a_m[12] * a_m[3] * a_m[9];
		inv[13] = a_m[0] * a_m[9] * a_m[14] - a_m[0] * a_m[10] * a_m[13] - a_m[8] * a_m[1] * a_m[14] + a_m[8] * a_m[2] * a_m[13] + a_m[12] * a_m[1] * a_m[10] - a_m[12] * a_m[2] * a_m[9];
		inv[2] = a_m[1] * a_m[6] * a_m[15] - a_m[1] * a_m[7] * a_m[14] - a_m[5] * a_m[2] * a_m[15] + a_m[5] * a_m[3] * a_m[14] + a_m[13] * a_m[2] * a_m[7] - a_m[13] * a_m[3] * a_m[6];
		inv[6] = -a_m[0] * a_m[6] * a_m[15] + a_m[0] * a_m[7] * a_m[14] + a_m[4] * a_m[2] * a_m[15] - a_m[4] * a_m[3] * a_m[14] - a_m[12] * a_m[2] * a_m[7] + a_m[12] * a_m[3] * a_m[6];
		inv[10] = a_m[0] * a_m[5] * a_m[15] - a_m[0] * a_m[7] * a_m[13] - a_m[4] * a_m[1] * a_m[15] + a_m[4] * a_m[3] * a_m[13] + a_m[12] * a_m[1] * a_m[7] - a_m[12] * a_m[3] * a_m[5];
		inv[14] = -a_m[0] * a_m[5] * a_m[14] + a_m[0] * a_m[6] * a_m[13] + a_m[4] * a_m[1] * a_m[14] - a_m[4] * a_m[2] * a_m[13] - a_m[12] * a_m[1] * a_m[6] + a_m[12] * a_m[2] * a_m[5];
		inv[3] = -a_m[1] * a_m[6] * a_m[11] + a_m[1] * a_m[7] * a_m[10] + a_m[5] * a_m[2] * a_m[11] - a_m[5] * a_m[3] * a_m[10] - a_m[9] * a_m[2] * a_m[7] + a_m[9] * a_m[3] * a_m[6];
		inv[7] = a_m[0] * a_m[6] * a_m[11] - a_m[0] * a_m[7] * a_m[10] - a_m[4] * a_m[2] * a_m[11] + a_m[4] * a_m[3] * a_m[10] + a_m[8] * a_m[2] * a_m[7] - a_m[8] * a_m[3] * a_m[6];
		inv[11] = -a_m[0] * a_m[5] * a_m[11] + a_m[0] * a_m[7] * a_m[9] + a_m[4] * a_m[1] * a_m[11] - a_m[4] * a_m[3] * a_m[9] - a_m[8] * a_m[1] * a_m[7] + a_m[8] * a_m[3] * a_m[5];
		inv[15] = a_m[0] * a_m[5] * a_m[10] - a_m[0] * a_m[6] * a_m[9] - a_m[4] * a_m[1] * a_m[10] + a_m[4] * a_m[2] * a_m[9] + a_m[8] * a_m[1] * a_m[6] - a_m[8] * a_m[2] * a_m[5];
		const double det = a_m[0] * inv[0] + a_m[1] * inv[4] + a_m[2] * inv[8] + a_m[3] * inv[12];
		if (std::abs(det) < 1e-30) {
			return false;
		}
		for (int i = 0; i < 16; ++i) {
			a_out[i] = inv[i] / det;
		}
		return true;
	}

	// The renderer's current camera (main view, or the portal camera inside the portal pass):
	// SubmitAccumulator loads it into the shadow state, and the vertex shaders project with it.
	bool UpdateClipTransform()
	{
		auto&      shadow = RE::BSGraphics::RendererShadowState::GetSingleton()->GetRuntimeData();
		const auto view = shadow.cameraData.getEye();
		const auto eye = shadow.posAdjust.getEye();
		const auto* m = reinterpret_cast<const float*>(&view.viewProjMat);
		const float e[3] = { eye.x, eye.y, eye.z };
		if (clipTransform.valid && std::memcmp(clipTransform.matrix, m, sizeof(clipTransform.matrix)) == 0 && std::memcmp(clipTransform.eye, e, sizeof(e)) == 0) {
			return true;
		}
		std::memcpy(clipTransform.matrix, m, sizeof(clipTransform.matrix));
		std::memcpy(clipTransform.eye, e, sizeof(e));
		double md[16];
		for (int i = 0; i < 16; ++i) {
			md[i] = m[i];
		}
		clipTransform.valid = Invert(md, clipTransform.inverse);
		return clipTransform.valid;
	}

	// Vertex shaders project camera-relative positions v = P - eye with row vectors:
	// clip = M^T (v, 1). A world plane L becomes (n, n.eye + d) on v, and q = M^-1 L satisfies
	// q . clip = L . (v, 1).
	void ToClipSpace(const Plane& a_plane, float a_out[4])
	{
		const double l[4] = { a_plane.n[0], a_plane.n[1], a_plane.n[2],
			a_plane.n[0] * clipTransform.eye[0] + a_plane.n[1] * clipTransform.eye[1] + a_plane.n[2] * clipTransform.eye[2] + a_plane.d };
		for (int row = 0; row < 4; ++row) {
			double sum = 0.0;
			for (int column = 0; column < 4; ++column) {
				sum += clipTransform.inverse[row * 4 + column] * l[column];
			}
			a_out[row] = static_cast<float>(sum);
		}
	}

	void SetPiece(Piece& a_piece, const Plane* a_planes, int a_count)
	{
		for (int i = 0; i < kPlanesPerPiece; ++i) {
			if (i < a_count) {
				ToClipSpace(a_planes[i], a_piece.planes[i]);
			} else {
				a_piece.planes[i][0] = a_piece.planes[i][1] = a_piece.planes[i][2] = 0.0f;
				a_piece.planes[i][3] = 1.0f;
			}
		}
	}

	// The camera's eye in world coordinates, as the vertex shaders see it.
	RE::NiPoint3 Eye()
	{
		const auto eye = RE::BSGraphics::RendererShadowState::GetSingleton()->GetRuntimeData().posAdjust.getEye();
		return { eye.x, eye.y, eye.z };
	}

	bool InWorldPass()
	{
		const auto& shadow = RE::BSGraphics::RendererShadowState::GetSingleton()->GetRuntimeData();
		if (shadow.depthStencil != RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN) {
			return false;  // shadow maps and other targets
		}
		auto* accumulator = RE::BSShaderAccumulator::GetCurrentAccumulator();
		auto* world = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
		return accumulator && world && accumulator->GetRuntimeData().activeShadowSceneNode == world;
	}

	// Which side of each plane, and of the convex space they enclose.
	struct Sides
	{
		Side of[kPlanesPerPiece];
		bool clear = false;  // wholly outside
		bool within = true;  // wholly inside
	};

	// a_reach: how far the shape goes from its centre towards a plane.
	template <class Reach>
	Sides SidesOf(std::span<const Plane> a_planes, const RE::NiPoint3& a_center, const Reach& a_reach)
	{
		Sides sides;
		for (std::size_t i = 0; i < a_planes.size(); ++i) {
			sides.of[i] = SideOf(a_planes[i], a_center, a_reach(a_planes[i]));
			sides.clear |= sides.of[i] == Side::kOutside;
			sides.within &= sides.of[i] == Side::kInside;
		}
		return sides;
	}

	// Grass and distant trees: the shape has no bound, only the groups it is culled and drawn in.
	const RE::BSMultiStreamInstanceTriShape* InGroups(const RE::BSGeometry* a_shape)
	{
		return a_shape->type.get() == RE::BSGeometry::Type::kMultiStreamInstanceTriShape ? static_cast<const RE::BSMultiStreamInstanceTriShape*>(a_shape) : nullptr;
	}

	// Of all of them, and how each is to be drawn (job.groupDraws).
	Sides PlanGroups(std::span<const Plane> a_planes, const RE::BSMultiStreamInstanceTriShape& a_shape, bool a_cameraSpace)
	{
		const auto* movedBy = Portal::MergedCull::GroupsMovedBy(a_shape);
		const auto& groups = a_shape.GetMultiStreamTrishapeRuntimeData().instanceGroups;
		job.groupDraws.assign(groups.size(), GroupDraw::kNot);
		job.nextGroup = 0;
		std::optional<Sides> all;
		for (std::uint32_t g = 0; g < groups.size(); ++g) {
			const auto* group = groups[g];
			if (!group || !group->isVisible) {
				continue;
			}
			// By the box, not the sphere round it: a cell's grass lies flat, and a third more was cut.
			const auto sides = SidesOf(a_planes, movedBy ? *movedBy * group->center : group->center, [&](const Plane& a_plane) {
				RE::NiPoint3 normal{ static_cast<float>(a_plane.n[0]), static_cast<float>(a_plane.n[1]), static_cast<float>(a_plane.n[2]) };
				if (movedBy) {
					normal = movedBy->rotate.Transpose() * normal * movedBy->scale;
				}
				return std::abs(normal.x) * group->size.x + std::abs(normal.y) * group->size.y + std::abs(normal.z) * group->size.z;
			});
			job.groupDraws[g] = sides.clear ? (a_cameraSpace ? GroupDraw::kWhole : GroupDraw::kNot) :
			                    sides.within ? (a_cameraSpace ? GroupDraw::kNot : GroupDraw::kWhole) :
			                                   GroupDraw::kCut;
			++stats.groups[static_cast<int>(job.groupDraws[g])];
			if (!all) {
				all = sides;
				continue;
			}
			for (std::size_t i = 0; i < a_planes.size(); ++i) {
				all->of[i] = all->of[i] == sides.of[i] ? sides.of[i] : Side::kCrosses;
			}
			all->clear &= sides.clear;
			all->within &= sides.within;
		}
		return all.value_or(Sides{ .clear = true, .within = false });
	}

	void PlanPortalPass(const RE::BSRenderPass* a_pass)
	{
		if (!portalClip || !UpdateClipTransform()) {
			return;
		}
		const auto& clip = *portalClip;
		const Plane plane{ { clip[0], clip[1], clip[2] }, -static_cast<double>(clip[3]) };
		switch (InGroups(a_pass->geometry) ? Side::kCrosses : SideOf(plane, a_pass->geometry->worldBound)) {
		case Side::kInside:
			return;
		case Side::kOutside:
			job.active = job.skip = true;
			++stats.passesLeftOut;
			return;
		case Side::kCrosses:
			break;
		}
		job.active = true;
		job.pieces = 1;
		SetPiece(job.piece[0], &plane, 1);
		++stats.passesCut;
	}

	void PlanMerged(const RE::BSRenderPass* a_pass)
	{
		if (!door || !InWorldPass() || Portal::Manager::IsUnmaskedShape(a_pass->geometry)) {
			return;
		}
		const auto* groups = job.inGroups = InGroups(a_pass->geometry);
		const bool  mergedSpace = Portal::Manager::IsMergedShape(a_pass->geometry) || (groups && Portal::StreetGrass::IsMerged(a_pass->geometry));
		const bool  cameraSpace = mergedSpace == door->cameraMerged;
		Plane doorway[kPlanesPerPiece];
		const float extraDepth = cameraSpace ? 0.0f : door->farClipExtra;
		const int   doorCount = Render::Doorway::Planes(*door, Eye(), doorway, extraDepth);
		if (doorCount == 0) {
			if (!cameraSpace) {
				job.active = job.skip = true;
				++stats.passesLeftOut;
			}
			return;
		}

		Plane planes[kPlanesPerPiece];
		for (int i = 0; i < doorCount; ++i) {
			planes[i] = doorway[i];
		}
		int count = doorCount;
		if (gatePassage > 0.0f && count < kPlanesPerPiece) {
			// A city gate: X ends where the far gate stands in the world (the fork's SeamlessDoorClips).
			planes[count++] = Render::Doorway::Through(door->center + door->normal * gatePassage, door->normal * -1.0f);
		}
		const std::span<const Plane> enclosing(planes, count);
		const auto&                  bound = a_pass->geometry->worldBound;
		// The weather's rain and snow are placed by their vertex shader in a cube around the camera:
		// their bound, at the camera in the room, said the street's rain lay wholly outside the doorway.
		const auto* precip = RE::Sky::GetSingleton()->precip;
		const bool  unbounded = a_pass->geometry == precip->currentPrecip.get() || a_pass->geometry == precip->lastPrecip.get();
		const auto [sides, clear, within] = groups ? PlanGroups(enclosing, *groups, cameraSpace) :
		                                             SidesOf(enclosing, bound.center, [&](const Plane&) { return unbounded ? std::numeric_limits<float>::max() : bound.radius; });
		if (!UpdateClipTransform()) {
			return;
		}
		// Asked only of what would be cut or left out: it looks up the scene for each shape.
		if (!mergedSpace && !(cameraSpace ? clear : within) && Portal::Manager::IsSharedOutdoors(a_pass->geometry)) {
			return;
		}
		if (!cameraSpace) {
			// Seen only through the doorway.
			if (clear) {
				job.active = job.skip = true;
				++stats.passesLeftOut;
				return;
			}
			if (within) {
				++stats.passesWhole;
				return;  // wholly in view through the doorway: drawn as it is
			}
			job.active = true;
			job.pieces = 1;
			SetPiece(job.piece[0], planes, count);
			++stats.passesCut;
			return;
		}
		// Seen everywhere except through the doorway.
		if (clear) {
			return;
		}
		if (within) {
			job.active = job.skip = true;
			++stats.passesLeftOut;
			return;
		}
		job.active = true;
		job.pieces = 0;
		for (int k = 0; k < count; ++k) {
			// Piece k: planes 0..k-1 kept, plane k cut away.
			bool empty = sides[k] == Side::kInside;
			for (int i = 0; i < k && !empty; ++i) {
				empty = sides[i] == Side::kOutside;
			}
			if (empty) {
				continue;
			}
			Plane piece[kPlanesPerPiece];
			for (int i = 0; i < k; ++i) {
				piece[i] = planes[i];
			}
			piece[k] = planes[k].Flipped();
			SetPiece(job.piece[job.pieces++], piece, k + 1);
		}
		if (job.pieces == 0) {
			job.skip = true;
		}
		++stats.passesCut;
	}

	// The lighting draw in hand is the portal pass's: it reads the portal's own shadow mask
	// (NativePortalShadows) in place of the main view's.
	bool portalLightingDraw = false;

	void BeginPass(const RE::BSRenderPass* a_pass)
	{
		job.active = false;
		job.skip = false;
		job.pieces = 0;
		job.inGroups = nullptr;
		if (!ready || !a_pass || !a_pass->geometry) {
			return;
		}
		// The portal pass is told apart by its light scene rather than by Begin/EndPortalPass alone:
		// a pass left unended (an exception in between) must not cut the world.
		auto*      accumulator = RE::BSShaderAccumulator::GetCurrentAccumulator();
		auto*      portalScene = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[3];
		const bool portalScenePass = accumulator && portalScene && accumulator->GetRuntimeData().activeShadowSceneNode == portalScene;
		if (portalPass && portalScenePass) {
			PlanPortalPass(a_pass);
		} else if (!portalScenePass) {
			PlanMerged(a_pass);
		}
	}

	void EndPass()
	{
		job.active = false;
	}

	// ---- geometry shaders, one per vertex shader output signature ----------------------------

	struct Element
	{
		std::string                name;
		UINT                       index = 0;
		UINT                       reg = 0;
		BYTE                       mask = 0;
		D3D_REGISTER_COMPONENT_TYPE type = D3D_REGISTER_COMPONENT_UNKNOWN;
		D3D_NAME                   systemValue = D3D_NAME_UNDEFINED;

		bool operator==(const Element& a_other) const
		{
			return _stricmp(name.c_str(), a_other.name.c_str()) == 0 && index == a_other.index && reg == a_other.reg && mask == a_other.mask && type == a_other.type;
		}
	};

	std::optional<std::vector<Element>> Signature(const void* a_bytecode, std::size_t a_size, bool a_output)
	{
		ID3D11ShaderReflection* reflection = nullptr;
		if (FAILED(::D3DReflect(a_bytecode, a_size, IID_ID3D11ShaderReflection, reinterpret_cast<void**>(&reflection))) || !reflection) {
			return std::nullopt;
		}
		D3D11_SHADER_DESC desc{};
		reflection->GetDesc(&desc);
		std::vector<Element> elements;
		const UINT           count = a_output ? desc.OutputParameters : desc.InputParameters;
		for (UINT i = 0; i < count; ++i) {
			D3D11_SIGNATURE_PARAMETER_DESC parameter{};
			if (FAILED(a_output ? reflection->GetOutputParameterDesc(i, &parameter) : reflection->GetInputParameterDesc(i, &parameter))) {
				reflection->Release();
				return std::nullopt;
			}
			if (parameter.Stream != 0) {
				continue;
			}
			elements.push_back({ parameter.SemanticName, parameter.SemanticIndex, parameter.Register, parameter.Mask, parameter.ComponentType, parameter.SystemValueType });
		}
		reflection->Release();
		return elements;
	}

	std::string Key(const std::vector<Element>& a_elements)
	{
		std::string key;
		for (const auto& e : a_elements) {
			key += std::format("{}{}:{}:{:X}:{};", e.name, e.index, e.reg, e.mask, static_cast<int>(e.type));
		}
		return key;
	}

	// HLSL for a pass-through geometry shader over these outputs, or nothing if they can't be
	// passed through (already clipping, or nothing to clip with).
	std::optional<std::string> GeometryShaderSource(std::vector<Element> a_elements)
	{
		std::ranges::sort(a_elements, [](const Element& a, const Element& b) {
			return a.reg != b.reg ? a.reg < b.reg : std::countr_zero(static_cast<unsigned>(a.mask)) < std::countr_zero(static_cast<unsigned>(b.mask));
		});
		std::string members;
		std::string copies;
		int         position = -1;
		for (int i = 0; i < static_cast<int>(a_elements.size()); ++i) {
			const auto& e = a_elements[i];
			const int   components = std::popcount(static_cast<unsigned>(e.mask));
			if (components == 0) {
				return std::nullopt;
			}
			const char* scalar = e.type == D3D_REGISTER_COMPONENT_UINT32 ? "uint" : e.type == D3D_REGISTER_COMPONENT_SINT32 ? "int" : e.type == D3D_REGISTER_COMPONENT_FLOAT32 ? "float" : nullptr;
			if (!scalar) {
				return std::nullopt;
			}
			std::string semantic;
			switch (e.systemValue) {
			case D3D_NAME_UNDEFINED:
				semantic = std::format("{}{}", e.name, e.index);
				break;
			case D3D_NAME_POSITION:
				semantic = "SV_Position";
				position = i;
				break;
			default:
				return std::nullopt;  // clip/cull distances or other system values: leave alone
			}
			members += std::format("\t{}{} f{} : {};\n", scalar, components == 1 ? std::string() : std::to_string(components), i, semantic);
			copies += std::format("\t\to.f{0} = input[i].f{0};\n", i);
		}
		if (position < 0) {
			return std::nullopt;
		}
		// Each piece is the triangle once more with that piece's clip distances (pieces are disjoint,
		// so nothing is drawn twice); no pieces is the shape left out. One instance of the shader per
		// piece: a single invocation may put out only 1024 scalars, which a vertex shader with many
		// outputs filled with fewer than kMaxPieces triangles, and its shapes went uncut.
		// A triangle wholly outside a piece isn't put out: the rasterizer would drop it too, but putting
		// it out is what a geometry shader is slow at.
		return std::format(
			"cbuffer SeamlessClip : register(b0) {{ float4 SeamlessPlanes[{3}]; uint4 SeamlessPieces; }};\n"
			"struct V {{\n{0}}};\n"
			"struct G {{\n{0}\tfloat4 seamlessClip0 : SV_ClipDistance0;\n\tfloat4 seamlessClip1 : SV_ClipDistance1;\n}};\n"
			"[instance({4})]\n"
			"[maxvertexcount(3)]\n"
			"void main(triangle V input[3], uint k : SV_GSInstanceID, inout TriangleStream<G> stream) {{\n"
			"\tif (k >= SeamlessPieces.x) return;\n"
			"\tuint b = k * {5};\n"
			"\tfloat4 clip0[3];\n"
			"\tfloat4 clip1[3];\n"
			"\t[unroll] for (uint j = 0; j < 3; ++j) {{\n"
			"\t\tfloat4 p = input[j].f{2};\n"
			"\t\tclip0[j] = float4(dot(SeamlessPlanes[b], p), dot(SeamlessPlanes[b + 1], p), dot(SeamlessPlanes[b + 2], p), dot(SeamlessPlanes[b + 3], p));\n"
			"\t\tclip1[j] = float4(dot(SeamlessPlanes[b + 4], p), dot(SeamlessPlanes[b + 5], p), dot(SeamlessPlanes[b + 6], p), dot(SeamlessPlanes[b + 7], p));\n"
			"\t}}\n"
			"\tif (any(max(max(clip0[0], clip0[1]), clip0[2]) < 0) || any(max(max(clip1[0], clip1[1]), clip1[2]) < 0)) return;\n"
			"\t[unroll] for (uint i = 0; i < 3; ++i) {{\n"
			"\t\tG o;\n{1}"
			"\t\to.seamlessClip0 = clip0[i];\n"
			"\t\to.seamlessClip1 = clip1[i];\n"
			"\t\tstream.Append(o);\n"
			"\t}}\n"
			"}}\n",
			members, copies, position, kMaxPieces * kPlanesPerPiece, kMaxPieces, kPlanesPerPiece);
	}

	ID3D11DeviceContext* Context()
	{
		return reinterpret_cast<ID3D11DeviceContext*>(RE::BSGraphics::Renderer::GetSingleton()->GetRuntimeData().context);
	}

	ID3D11Device* Device()
	{
		static ID3D11Device* const device = [] {
			ID3D11Device* found = nullptr;
			Context()->GetDevice(&found);
			found->Release();  // the engine holds it for the whole session
			return found;
		}();
		return device;
	}

	struct ShaderCache
	{
		std::unordered_map<const void*, ID3D11GeometryShader*> byVertexShader;  // nullptr: no cut possible; the drawing thread's
		std::mutex                                             lock;            // of the next: BuildAhead's threads add to it
		std::unordered_map<std::string, ID3D11GeometryShader*> bySignature;
		std::atomic<std::uint32_t>                             compiled = 0;
		std::atomic<std::uint32_t>                             failed = 0;
		std::atomic<double>                                    compileMs = 0.0;
	} shaders;

	ID3D11GeometryShader* Build(const std::vector<Element>& a_outputs)
	{
		const auto source = GeometryShaderSource(a_outputs);
		if (!source) {
			return nullptr;
		}
		const auto started = std::chrono::steady_clock::now();
		ID3DBlob*  code = nullptr;
		ID3DBlob*  errors = nullptr;
		const auto result = ::D3DCompile(source->data(), source->size(), "SeamlessClipGS", nullptr, nullptr, "main", "gs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
		shaders.compileMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
		if (FAILED(result) || !code) {
			if (shaders.failed++ < 10) {
				logger::warn("native mask: geometry shader didn't compile: {}\n{}", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?", *source);
			}
			if (errors) {
				errors->Release();
			}
			return nullptr;
		}
		if (errors) {
			errors->Release();
		}
		// It must take exactly what the vertex shader gives, and give the pixel shader the same in
		// the same places; the compiler's packing is assumed to repeat the original's.
		const auto inputs = Signature(code->GetBufferPointer(), code->GetBufferSize(), false);
		const auto outputs = Signature(code->GetBufferPointer(), code->GetBufferSize(), true);
		auto       sorted = a_outputs;
		const auto order = [](const Element& a, const Element& b) { return a.reg != b.reg ? a.reg < b.reg : a.mask < b.mask; };
		std::ranges::sort(sorted, order);
		bool matches = inputs && outputs && inputs->size() == sorted.size() && outputs->size() >= sorted.size();
		if (matches) {
			auto in = *inputs;
			std::ranges::sort(in, order);
			auto out = std::vector<Element>(outputs->begin(), outputs->end());
			std::erase_if(out, [](const Element& e) { return e.systemValue == D3D_NAME_CLIP_DISTANCE; });
			std::ranges::sort(out, order);
			matches = in == sorted && out == sorted;
		}
		ID3D11GeometryShader* shader = nullptr;
		if (!matches) {
			if (shaders.failed++ < 10) {
				logger::warn("native mask: geometry shader's signature doesn't match its vertex shader's (packing differs); those shapes aren't cut:\n{}", *source);
			}
		} else if (FAILED(Device()->CreateGeometryShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader))) {
			shader = nullptr;
			++shaders.failed;
		} else {
			++shaders.compiled;
		}
		code->Release();
		return shader;
	}

	ID3D11GeometryShader* ForOutputsOf(const RE::BSGraphics::VertexShader* a_vertexShader)
	{
		const auto* bytecode = a_vertexShader->rawBytecode;
		const auto  size = a_vertexShader->byteCodeSize;
		// The engine keeps the bytecode right behind the shader; DXBC starts with its magic.
		if (size <= 4 || std::memcmp(bytecode, "DXBC", 4) != 0) {
			return nullptr;
		}
		const auto outputs = Signature(bytecode, size, true);
		if (!outputs) {
			return nullptr;
		}
		const auto key = Key(*outputs);
		{
			std::scoped_lock lock(shaders.lock);
			if (const auto it = shaders.bySignature.find(key); it != shaders.bySignature.end()) {
				return it->second;
			}
		}
		auto*            shader = Build(*outputs);
		std::scoped_lock lock(shaders.lock);
		const auto [it, added] = shaders.bySignature.try_emplace(key, shader);
		if (!added && shader) {
			shader->Release();  // another thread made the same one meanwhile
		}
		return it->second;
	}

	ID3D11GeometryShader* GeometryShaderFor(const RE::BSGraphics::VertexShader* a_vertexShader)
	{
		if (!a_vertexShader) {
			return nullptr;
		}
		if (const auto it = shaders.byVertexShader.find(a_vertexShader); it != shaders.byVertexShader.end()) {
			return it->second;
		}
		auto* shader = ForOutputsOf(a_vertexShader);
		shaders.byVertexShader.emplace(a_vertexShader, shader);
		return shader;
	}

	// One takes ~15 ms to compile. Made at the first draw that needed it, each was a stutter at a door:
	// 19 of them round Riften's gate, four in the frame after walking out of it. So all that a kind of
	// shader can need are made as soon as the game draws with it, the main menu for most.
	void BuildAhead(const RE::BSShader* a_shader)
	{
		std::vector<const RE::BSGraphics::VertexShader*> vertexShaders;
		for (const auto* vertexShader : a_shader->vertexShaders) {
			vertexShaders.push_back(vertexShader);
		}
		Device();  // asked of the context, which is this thread's
		std::thread([name = a_shader->fxpFilename, vertexShaders = std::move(vertexShaders)] {
			::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
			const auto                                started = std::chrono::steady_clock::now();
			std::unordered_set<ID3D11GeometryShader*> made;
			for (const auto* vertexShader : vertexShaders) {
				made.insert(ForOutputsOf(vertexShader));
			}
			logger::info("native mask: '{}': {} geometry shader(s) for {} vertex shader(s) made ahead in {:.0f} ms", name, made.size(), vertexShaders.size(),
				std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
		}).detach();
	}

	// ---- the draw calls ---------------------------------------------------------------------

	ID3D11Buffer* planeBuffer = nullptr;

	// The geometry shader's constants: every piece's planes, and how many pieces.
	struct PlaneBlock
	{
		Piece         piece[kMaxPieces];
		std::uint32_t pieces[4];
	};

	bool EnsurePlaneBuffer()
	{
		if (planeBuffer) {
			return true;
		}
		auto* device = Device();
		if (!device) {
			return false;
		}
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = sizeof(PlaneBlock);
		desc.Usage = D3D11_USAGE_DYNAMIC;
		desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		return SUCCEEDED(device->CreateBuffer(&desc, nullptr, &planeBuffer));
	}

	using DrawIndexed_t = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, INT);
	using Draw_t = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT);
	using DrawIndexedInstanced_t = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT);
	using DrawInstanced_t = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, UINT);

	void STDMETHODCALLTYPE DrawIndexedHook(ID3D11DeviceContext*, UINT, UINT, INT);
	void STDMETHODCALLTYPE DrawHook(ID3D11DeviceContext*, UINT, UINT);
	void STDMETHODCALLTYPE DrawIndexedInstancedHook(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT);
	void STDMETHODCALLTYPE DrawInstancedHook(ID3D11DeviceContext*, UINT, UINT, UINT, UINT);

	// ID3D11DeviceContext slots: DrawIndexed 12, Draw 13, DrawIndexedInstanced 20, DrawInstanced 21.
	constexpr std::size_t kDrawIndexed = 12, kDraw = 13, kDrawIndexedInstanced = 20, kDrawInstanced = 21;

	// Only for the white textures of a portal lighting draw (Neutralized, ENB's slots) and the few
	// shapes left out that no geometry shader fits (dropDraws); the cut and the shadow mask don't go
	// through the draw calls (see Bound). The immediate context's function
	// table lives in the context object itself and the runtime writes it again, several times a
	// frame. So the table is checked, and the hooks put back, before each portal lighting pass; what
	// each table held before is kept per table. A draw after a rewrite still goes past them.
	struct Table
	{
		void**                 slots = nullptr;
		DrawIndexed_t          drawIndexed = nullptr;
		Draw_t                 draw = nullptr;
		DrawIndexedInstanced_t drawIndexedInstanced = nullptr;
		DrawInstanced_t        drawInstanced = nullptr;
	};
	std::vector<Table> tables;
	std::uint32_t      rehooked = 0;  // diagnostics: times a table had lost the hooks

	Table* TableOf(ID3D11DeviceContext* a_context)
	{
		auto** slots = *reinterpret_cast<void***>(a_context);
		for (auto& table : tables) {
			if (table.slots == slots) {
				return &table;
			}
		}
		return nullptr;
	}

	// Other mods' hooks found in a slot that had ours, left in place. Remembered because the check
	// runs at every portal lighting draw and naming a module is a system call.
	std::vector<std::uintptr_t> foreignHooks;

	// A slot that lost our hook is taken back only from the code the context's own functions are in
	// (the runtime's rewrite). Another mod's hook there was put over ours and calls it: taken as the
	// original, ours called it and it called ours until the stack ran out (SkyrimBottlePrototype.dll
	// on ENB's context). Left alone, it still leads to ours, or past it as after a rewrite.
	template <class T>
	void Put(void** a_slots, std::size_t a_index, T a_hook, T& a_original)
	{
		const auto current = reinterpret_cast<std::uintptr_t>(a_slots[a_index]);
		if (current == reinterpret_cast<std::uintptr_t>(a_hook) || std::ranges::contains(foreignHooks, current)) {
			return;
		}
		if (a_original) {
			const auto holder = Hooks::ModuleOf(current);
			if (holder != Hooks::ModuleOf(reinterpret_cast<std::uintptr_t>(a_slots[0]))) {
				foreignHooks.push_back(current);
				logger::info("native backend: {} hooked a draw call after us; its hook is left in place", holder);
				return;
			}
		}
		a_original = reinterpret_cast<T>(a_slots[a_index]);
		REL::safe_write(reinterpret_cast<std::uintptr_t>(&a_slots[a_index]), reinterpret_cast<std::uintptr_t>(a_hook));
	}

	void EnsureHooks(ID3D11DeviceContext* a_context)
	{
		if (!a_context) {
			return;
		}
		auto** slots = *reinterpret_cast<void***>(a_context);
		if (slots[kDrawIndexed] == reinterpret_cast<void*>(&DrawIndexedHook) && slots[kDraw] == reinterpret_cast<void*>(&DrawHook) &&
			slots[kDrawIndexedInstanced] == reinterpret_cast<void*>(&DrawIndexedInstancedHook) && slots[kDrawInstanced] == reinterpret_cast<void*>(&DrawInstancedHook)) {
			return;
		}
		auto* table = TableOf(a_context);
		if (!table) {
			table = &tables.emplace_back();
			table->slots = slots;
		} else {
			++rehooked;
		}
		Put(slots, kDrawIndexed, &DrawIndexedHook, table->drawIndexed);
		Put(slots, kDraw, &DrawHook, table->draw);
		Put(slots, kDrawIndexedInstanced, &DrawIndexedInstancedHook, table->drawIndexedInstanced);
		Put(slots, kDrawInstanced, &DrawInstancedHook, table->drawInstanced);
	}

	// The context the engine draws with: its draw functions (e.g. ID 77282) read this global.
	ID3D11DeviceContext* DrawingContext()
	{
		static REL::Relocation<ID3D11DeviceContext**> context{ REL::RelocationID(524771, 411391) };
		return *context.get();
	}


	// Screen-sized textures an injector binds to the lighting shader beyond the game's own slots
	// (ENB, with its effects on, one at t37: a term of its own that it reads where the sun's mask
	// says shadow). They are made for the main view: in the portal pass, its shapes behind the gate
	// (Tamriel's low-detail Whiterun) showed through the picture's shadows, faint and in the wrong
	// perspective. For the portal pass's lighting draws they are swapped for a white texture of
	// the same size; the slots are found at its first lighting draw.
	constexpr UINT kFirstForeignSlot = 16;
	constexpr UINT kForeignSlots = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT - kFirstForeignSlot;
	struct ForeignSlot
	{
		UINT                      slot;
		ID3D11ShaderResourceView* neutral;
	};
	std::vector<ForeignSlot> foreignSlots;
	bool                     foreignScanned = false;
	struct NeutralTexture
	{
		UINT                      width;
		UINT                      height;
		ID3D11ShaderResourceView* view;
	};
	std::vector<NeutralTexture> neutralTextures;  // kept: a handful of sizes in a session

	ID3D11ShaderResourceView* NeutralOfSize(ID3D11Device* a_device, UINT a_width, UINT a_height)
	{
		for (const auto& neutral : neutralTextures) {
			if (neutral.width == a_width && neutral.height == a_height) {
				return neutral.view;
			}
		}
		const std::vector<std::uint32_t> white(static_cast<std::size_t>(a_width) * a_height, 0xFFFFFFFFu);
		const D3D11_TEXTURE2D_DESC       desc{ a_width, a_height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
		const D3D11_SUBRESOURCE_DATA     data{ white.data(), a_width * 4, 0 };
		ID3D11Texture2D*                 texture = nullptr;
		ID3D11ShaderResourceView*        view = nullptr;
		const bool made = SUCCEEDED(a_device->CreateTexture2D(&desc, &data, &texture)) && SUCCEEDED(a_device->CreateShaderResourceView(texture, nullptr, &view));
		SEAMLESS_ASSERT(made);
		texture->Release();
		neutralTextures.push_back({ a_width, a_height, view });
		return view;
	}

	void ScanForeignSlots(ID3D11DeviceContext* a_context)
	{
		foreignScanned = true;
		const auto before = foreignSlots.size();
		foreignSlots.clear();
		D3D11_TEXTURE2D_DESC screen{};
		reinterpret_cast<ID3D11Texture2D*>(RE::BSGraphics::Renderer::GetSingleton()->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN].texture)->GetDesc(&screen);
		ID3D11ShaderResourceView* views[kForeignSlots]{};
		a_context->PSGetShaderResources(kFirstForeignSlot, kForeignSlots, views);
		ID3D11Device* device = nullptr;
		a_context->GetDevice(&device);
		for (UINT i = 0; i < kForeignSlots; ++i) {
			if (!views[i]) {
				continue;
			}
			ID3D11Resource* resource = nullptr;
			views[i]->GetResource(&resource);
			if (ID3D11Texture2D* texture = nullptr; SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&texture)))) {
				D3D11_TEXTURE2D_DESC desc{};
				texture->GetDesc(&desc);
				if (desc.Width == screen.Width && desc.Height == screen.Height) {
					foreignSlots.push_back({ kFirstForeignSlot + i, NeutralOfSize(device, desc.Width, desc.Height) });
				}
				texture->Release();
			}
			resource->Release();
			views[i]->Release();
		}
		device->Release();
		if (foreignSlots.size() != before) {
			std::string slots;
			for (const auto& foreign : foreignSlots) {
				slots += std::format(" t{}", foreign.slot);
			}
			logger::info("render: portal lighting draws: white texture at{}{} (screen-sized, bound by an injector)", slots, foreignSlots.empty() ? " none" : "");
		}
	}

	// For the length of one portal lighting draw.
	struct Neutralized
	{
		ID3D11DeviceContext*      context;
		ID3D11ShaderResourceView* saved[kForeignSlots]{};
		std::size_t               count = 0;

		explicit Neutralized(ID3D11DeviceContext* a_context) :
			context(a_context)
		{
			if (!portalLightingDraw) {
				return;
			}
			if (!foreignScanned) {
				ScanForeignSlots(context);
			}
			for (const auto& foreign : foreignSlots) {
				context->PSGetShaderResources(foreign.slot, 1, &saved[count++]);
				context->PSSetShaderResources(foreign.slot, 1, &foreign.neutral);
			}
		}
		~Neutralized()
		{
			for (std::size_t i = 0; i < count; ++i) {
				context->PSSetShaderResources(foreignSlots[i].slot, 1, &saved[i]);
				if (saved[i]) {
					saved[i]->Release();
				}
			}
		}
	};

	// A shape to be left out whose vertex shader has no geometry shader to drop it (BindPass).
	bool dropDraws = false;

	template <class F>
	void Masked(ID3D11DeviceContext* a_context, F&& a_draw)
	{
		if (dropDraws) {
			return;
		}
		Neutralized neutralized(a_context);
		a_draw();
	}

	// ---- the cut, bound for the length of one pass ---------------------------------------------

	// Bound between the pass's SetupGeometry and RestoreGeometry, never at the draw call: the
	// runtime rewrites the immediate context's function table in place several times a frame
	// (between two sets of its own functions), and a draw hook put back before each pass still missed
	// one to three passes a frame, drawn uncut or not left out: random shapes of a merged room gone
	// for a frame, a street wall in its doorway, the main view's shadows in the portal pass. The
	// engine itself never binds a geometry shader, and the shadow mask goes through the engine's own
	// record of what is bound, which its draw applies.
	struct Bound
	{
		bool                      cut = false;
		ID3D11GeometryShader*     clipper = nullptr;
		bool                      clipping = false;  // clipper bound now (GroupDrawHook)
		ID3D11GeometryShader*     previousShader = nullptr;
		ID3D11Buffer*             previousBuffer = nullptr;
		bool                      mask = false;
		ID3D11ShaderResourceView* engineMask = nullptr;
	} bound;

	bool Triangles(const RE::BSGeometry* a_shape)
	{
		using Type = RE::BSGeometry::Type;
		const auto type = a_shape->type.get();
		return type != Type::kLines && type != Type::kDynamicLines;
	}

	void BindPass(const RE::BSRenderPass* a_pass)
	{
		// Each SetupGeometry has its RestoreGeometry before the next: otherwise the geometry shader
		// saved as the previous one would be our own, and stay bound for every draw after.
		SEAMLESS_ASSERT(!bound.cut && !bound.mask && !dropDraws);
		auto& state = RE::BSGraphics::RendererShadowState::GetSingleton()->GetRuntimeData();
		if (auto* mask = portalLightingDraw ? Render::Native::PortalShadowMask() : nullptr) {
			bound.mask = true;
			bound.engineMask = reinterpret_cast<ID3D11ShaderResourceView*>(state.PSTexture[14]);
			state.PSTexture[14] = reinterpret_cast<REX::W32::ID3D11ShaderResourceView*>(mask);
			state.PSResourceModifiedBits |= 1u << 14;
		}
		if (!job.active || (job.skip && job.inGroups)) {
			return;
		}
		auto* const clipper = Triangles(a_pass->geometry) ? GeometryShaderFor(state.currentVertexShader) : nullptr;
		const int   pieces = job.skip ? 0 : job.pieces;
		if (!clipper || !EnsurePlaneBuffer()) {
			if (job.skip) {
				// Drawn whole, the shape showed where it is masked away (in the doorway, or the room's
				// through the street's walls). Dropped at the draw call instead: those hooks miss a draw
				// now and then (Bound), so this is the fallback for the few shapes no geometry shader
				// fits (lines, vertex shaders with clip distances of their own), not the rule.
				dropDraws = true;
				EnsureHooks(DrawingContext());
				++stats.drawsDropped;
			} else {
				++stats.drawsUncut;
			}
			return;
		}
		auto*                    context = DrawingContext();
		D3D11_MAPPED_SUBRESOURCE mapped{};
		SEAMLESS_ASSERT(SUCCEEDED(context->Map(planeBuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)));
		auto* block = static_cast<PlaneBlock*>(mapped.pData);
		std::memcpy(block->piece, job.piece, sizeof(Piece) * pieces);
		block->pieces[0] = static_cast<std::uint32_t>(pieces);
		context->Unmap(planeBuffer, 0);
		context->GSGetShader(&bound.previousShader, nullptr, nullptr);
		context->GSGetConstantBuffers(0, 1, &bound.previousBuffer);
		context->GSSetShader(clipper, nullptr, 0);
		context->GSSetConstantBuffers(0, 1, &planeBuffer);
		bound.cut = bound.clipping = true;
		bound.clipper = clipper;
		++stats.drawsCut;
		stats.piecesDrawn += pieces;
	}

	void UnbindPass()
	{
		dropDraws = false;
		if (std::exchange(bound.cut, false)) {
			auto* context = DrawingContext();
			context->GSSetShader(bound.previousShader, nullptr, 0);
			context->GSSetConstantBuffers(0, 1, &bound.previousBuffer);
			if (bound.previousShader) {
				bound.previousShader->Release();
			}
			if (bound.previousBuffer) {
				bound.previousBuffer->Release();
			}
			bound.previousShader = nullptr;
			bound.previousBuffer = nullptr;
		}
		if (std::exchange(bound.mask, false)) {
			auto& state = RE::BSGraphics::RendererShadowState::GetSingleton()->GetRuntimeData();
			state.PSTexture[14] = reinterpret_cast<REX::W32::ID3D11ShaderResourceView*>(bound.engineMask);
			state.PSResourceModifiedBits |= 1u << 14;
		}
	}

	// BSBatchRenderer's draw of a shape in groups (ID 107637): one call for each that is seen. Only those
	// that reach over the doorway's edges go through the geometry shader: one shape holds a kind of grass
	// for a block of 12 by 12 cells, and cutting it whole cost two to three times as much.
	struct GroupDrawHook
	{
		static void Thunk(RE::BSGraphics::Renderer* a_renderer, RE::BSGraphics::TriShape* a_mesh, std::uint32_t a_start, std::int32_t a_triangles, std::int32_t a_instances, RE::BSGraphics::VertexDesc a_layout, RE::BSGraphics::VertexBuffer* a_group)
		{
			if (job.active && job.inGroups) {
				if (job.skip) {
					return;
				}
				const auto& groups = job.inGroups->GetMultiStreamTrishapeRuntimeData().instanceGroups;
				while (!groups[static_cast<std::uint32_t>(job.nextGroup)] || groups[static_cast<std::uint32_t>(job.nextGroup)]->vertexBuffer != a_group) {
					++job.nextGroup;
				}
				const auto draw = job.groupDraws[job.nextGroup];
				if (draw == GroupDraw::kNot) {
					return;
				}
				if (const bool clip = draw == GroupDraw::kCut; bound.cut && clip != bound.clipping) {
					bound.clipping = clip;
					DrawingContext()->GSSetShader(clip ? bound.clipper : bound.previousShader, nullptr, 0);
				}
			}
			func(a_renderer, a_mesh, a_start, a_triangles, a_instances, a_layout, a_group);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// A call through a table the hooks were put into, or (another mod having copied our pointer
	// into a table of its own) any table: then the first one's originals are the best guess.
	const Table& Originals(ID3D11DeviceContext* a_context)
	{
		const auto* table = TableOf(a_context);
		return table ? *table : tables.front();
	}

	void STDMETHODCALLTYPE DrawIndexedHook(ID3D11DeviceContext* a_context, UINT a_count, UINT a_start, INT a_base)
	{
		const auto original = Originals(a_context).drawIndexed;
		Masked(a_context, [&] { original(a_context, a_count, a_start, a_base); });
	}

	void STDMETHODCALLTYPE DrawHook(ID3D11DeviceContext* a_context, UINT a_count, UINT a_start)
	{
		const auto original = Originals(a_context).draw;
		Masked(a_context, [&] { original(a_context, a_count, a_start); });
	}

	void STDMETHODCALLTYPE DrawIndexedInstancedHook(ID3D11DeviceContext* a_context, UINT a_count, UINT a_instances, UINT a_start, INT a_base, UINT a_startInstance)
	{
		const auto original = Originals(a_context).drawIndexedInstanced;
		Masked(a_context, [&] { original(a_context, a_count, a_instances, a_start, a_base, a_startInstance); });
	}

	void STDMETHODCALLTYPE DrawInstancedHook(ID3D11DeviceContext* a_context, UINT a_count, UINT a_instances, UINT a_start, UINT a_startInstance)
	{
		const auto original = Originals(a_context).drawInstanced;
		Masked(a_context, [&] { original(a_context, a_count, a_instances, a_start, a_startInstance); });
	}

	// ---- the shaders' per-draw setup -----------------------------------------------------------

	// BSShader vfuncs 6 (SetupGeometry) and 7 (RestoreGeometry) bracket each pass's draw in the
	// batch renderer (SetupAndDrawPass, ID 107644): the cut is planned and bound at the first and
	// dropped at the second, and the draw calls between them get it.
	template <int Shader>
	struct SetupGeometryHook
	{
		static void Thunk(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, std::uint32_t a_flags)
		{
			if (static bool ahead = false; !std::exchange(ahead, true)) {
				BuildAhead(a_shader);
			}
			BeginPass(a_pass);
			if constexpr (Shader == 0) {
				auto*      accumulator = RE::BSShaderAccumulator::GetCurrentAccumulator();
				auto*      portalScene = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[3];
				portalLightingDraw = portalPass && accumulator && portalScene && accumulator->GetRuntimeData().activeShadowSceneNode == portalScene;
				if (portalLightingDraw) {
					EnsureHooks(DrawingContext());
				}
				const LightingSwap swap(a_shader, a_pass);
				func(a_shader, a_pass, a_flags);
			} else if constexpr (Shader == 2) {
				// Guard against BSEffectShader::SetupGeometry reading NiLight::fade (+0x134) from a null
				// sunLight->light when drawing sky/cloud effects (e.g. INV_CloudShape02_O) in SeamlessPortalScene.
				if (!a_pass || !a_pass->geometry || !a_pass->shaderProperty || !a_pass->shaderProperty->material) {
					job.active = true;
					job.skip = true;
					return;
				}
				auto*        accumulator = RE::BSShaderAccumulator::GetCurrentAccumulator();
				auto*        scene = accumulator ? accumulator->GetRuntimeData().activeShadowSceneNode : nullptr;
				RE::BSLight* savedSun = nullptr;
				bool         swappedSun = false;
				if (scene) {
					auto& sdata = scene->GetRuntimeData();
					if (!sdata.sunLight || !sdata.sunLight->light) {
						auto* world = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
						if (world && world != scene && world->GetRuntimeData().sunLight && world->GetRuntimeData().sunLight->light) {
							savedSun = sdata.sunLight;
							sdata.sunLight = world->GetRuntimeData().sunLight;
							swappedSun = true;
							static bool logged = false;
							if (!std::exchange(logged, true)) {
								logger::info("native mask: prevented null sunLight crash in BSEffectShader (borrowed world sunLight)");
							}
						} else {
							static bool loggedSkip = false;
							if (!std::exchange(loggedSkip, true)) {
								logger::info("native mask: skipped BSEffectShader pass with null sunLight");
							}
							job.active = true;
							job.skip = true;
							return;
						}
					}
				}
				func(a_shader, a_pass, a_flags);
				if (swappedSun && scene) {
					scene->GetRuntimeData().sunLight = savedSun;
				}
			} else if constexpr (Shader == 5) {
				const StreetSunSwap swap;
				func(a_shader, a_pass, a_flags);
			} else {
				func(a_shader, a_pass, a_flags);
			}
			BindPass(a_pass);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	template <int Shader>
	struct RestoreGeometryHook
	{
		static void Thunk(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, std::uint32_t a_flags)
		{
			func(a_shader, a_pass, a_flags);
			UnbindPass();
			EndPass();
			portalLightingDraw = false;
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// BSShader vfunc 2. The street's shapes get the sun's shadow bits (DrawPassHook), but the game has
	// no shader with them for distant objects, and what it has no shader for it doesn't draw: the
	// mountains through a doorway were their depth alone, fogged to a flat blue. Outdoors they are
	// drawn without the bits.
	struct LightingTechniqueHook
	{
		static bool Thunk(RE::BSShader* a_shader, std::uint32_t a_technique)
		{
			using Flag = RE::BSLightingShader::TechniqueFlag;
			constexpr auto kSunShadow = static_cast<std::uint32_t>(Flag::kShadowDir) | static_cast<std::uint32_t>(Flag::kDefShadow);
			return func(a_shader, a_technique) || ((a_technique & kSunShadow) && func(a_shader, a_technique & ~kSunShadow));
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// BSShader vfunc 2. The distant trees' light is uploaded here, once for all of them, where the
	// other shaders' is with each pass.
	struct TreeTechniqueHook
	{
		static bool Thunk(RE::BSShader* a_shader, std::uint32_t a_technique)
		{
			const StreetSunSwap swap;
			return func(a_shader, a_technique);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	template <int Shader>
	void HookShader(REL::VariantID a_vtable)
	{
		REL::Relocation<std::uintptr_t> vtable{ a_vtable };
		Hooks::RedirectVfunc(SetupGeometryHook<Shader>::func, vtable.address(), 0x6, SetupGeometryHook<Shader>::Thunk);
		Hooks::RedirectVfunc(RestoreGeometryHook<Shader>::func, vtable.address(), 0x7, RestoreGeometryHook<Shader>::Thunk);
	}

}

namespace Render::Native
{
	bool Install()
	{
		auto* context = DrawingContext();
		if (!context) {
			logger::error("native backend: no device context; seamless rendering off");
			return false;
		}
		// Everything the cut needs from the engine's structures, checked once.
		SEAMLESS_ASSERT(offsetof(RE::BSGraphics::VertexShader, rawBytecode) == 0x68);
		// With ENB the engine's context is ENB's; its table is hooked the same way.
		EnsureHooks(context);
		HookShader<0>(RE::VTABLE_BSLightingShader[0]);
		HookShader<1>(RE::VTABLE_BSUtilityShader[0]);
		HookShader<2>(RE::VTABLE_BSEffectShader[0]);
		// The weather's rain and snow, let into an interior while the street is merged in.
		HookShader<3>(RE::VTABLE_BSParticleShader[0]);
		// A street's water is one plane per cell, running on under its houses: uncut, Riverwood's river
		// stood waist-deep in the basement of Alvor's house.
		HookShader<4>(RE::VTABLE_BSWaterShader[0]);
		HookShader<5>(RE::VTABLE_BSGrassShader[0]);
		HookShader<6>(RE::VTABLE_BSDistantTreeShader[0]);
		REL::Relocation<std::uintptr_t> lightingShader{ RE::VTABLE_BSLightingShader[0] };
		Hooks::RedirectVfunc(LightingTechniqueHook::func, lightingShader.address(), 0x2, LightingTechniqueHook::Thunk);
		REL::Relocation<std::uintptr_t> treeShader{ RE::VTABLE_BSDistantTreeShader[0] };
		Hooks::RedirectVfunc(TreeTechniqueHook::func, treeShader.address(), 0x2, TreeTechniqueHook::Thunk);
		REL::Relocation<std::uintptr_t> groupDraw{ REL::RelocationID(100847, 107637), REL::Relocate(0x745, 0x726) };
		Hooks::RequireCall(groupDraw.address(), REL::RelocationID(75479, 77265), "native backend: a group of grass drawn");
		Hooks::RedirectCall(GroupDrawHook::func, groupDraw.address(), GroupDrawHook::Thunk);
		Render::Native::InstallLightingHooks();
		Render::Native::InstallMergedSunHooks();
		ready = true;
		logger::info("native backend: shader setup and draw hooks installed (context {:X})", reinterpret_cast<std::uintptr_t>(context));
		return true;
	}

	bool Ready()
	{
		return ready;
	}

	void SetDoor(const float* a_door)
	{
		if (!a_door) {
			door.reset();
			return;
		}
		door = Door::From(a_door);
	}

	void SetDoorShape(const Render::Doorway::Door* a_door)
	{
		if (!a_door) {
			door.reset();
			return;
		}
		door = *a_door;
	}

	void SetGatePassage(float a_depth)
	{
		gatePassage = a_depth;
	}

	bool MergedDoorSet()
	{
		return door.has_value();
	}

	void SetPortalClip(const float* a_plane)
	{
		if (!a_plane) {
			portalClip.reset();
		} else {
			portalClip = std::array<float, 4>{ a_plane[0], a_plane[1], a_plane[2], a_plane[3] };
		}
	}

	void SetPortalPass(bool a_active)
	{
		portalPass = a_active;
		if (a_active) {
			++stats.portalPasses;
			foreignScanned = false;
		}
		job.active = false;
	}

	json DescribeMask()
	{
		auto*  context = DrawingContext();
		auto** vtable = context ? *reinterpret_cast<void***>(context) : nullptr;
		return {
			{ "context", std::format("{:X}", reinterpret_cast<std::uintptr_t>(context)) },
			{ "contextVtable", std::format("{:X}", reinterpret_cast<std::uintptr_t>(vtable)) },
			{ "drawIndexedHooked", vtable && vtable[12] == reinterpret_cast<void*>(&DrawIndexedHook) },
			{ "functionTables", tables.size() },
			{ "rehooked", rehooked },
			{ "ready", ready },
			{ "doorSet", door.has_value() },
			{ "cameraMerged", door && door->cameraMerged },
			{ "portalPass", portalPass.load() },
			{ "passesCut", stats.passesCut },
			{ "passesLeftOut", stats.passesLeftOut },
			{ "passesWhole", stats.passesWhole },
			{ "groups", { { "whole", stats.groups[0] }, { "cut", stats.groups[1] }, { "not", stats.groups[2] } } },
			{ "drawsCut", stats.drawsCut },
			{ "piecesDrawn", stats.piecesDrawn },
			{ "drawsUncut", stats.drawsUncut },
			{ "drawsDropped", stats.drawsDropped },
			{ "portalPasses", stats.portalPasses },
			{ "geometryShaders", shaders.compiled.load() },
			{ "geometryShaderFailures", shaders.failed.load() },
			{ "vertexShadersSeen", shaders.byVertexShader.size() },
			{ "compileMs", shaders.compileMs.load() },
			{ "mergedSun", Render::Native::DescribeMergedSun() },
		};
	}
}
