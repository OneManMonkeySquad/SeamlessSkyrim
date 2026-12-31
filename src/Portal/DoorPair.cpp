#include "Portal/DoorPair.h"

#include "Hooks.h"
#include "Paths.h"
#include "Portal/MirroredMesh.h"
#include "Portal/Pristine.h"
#include "Render/Backend.h"

namespace Portal::Doors
{
	RE::TESObjectREFR* Door(RE::FormID a_id)
	{
		auto* door = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_id);
		if (!door || !door->Get3D()) {
			throw std::runtime_error(std::format("door {:08X} has no 3D", a_id));
		}
		return door;
	}

	// ---- the door's own geometry -------------------------------------------------------------
	// The base object's bounds (OBND) are no measure of the panel: a load door's mesh also holds a
	// box behind the panel that hides the void behind a closed door ("DoorToBlack"), handles,
	// sometimes a frame or a piece of wall. The shack door of Whiterun's guard house is 51 units
	// deep for an 8 unit panel; centred on those bounds, every doorway was mapped 20-30 units off
	// (both doors of a pair carry the box on opposite sides) and the portal stood that far in
	// front of the door. The panel is measured from the mesh instead: the leaves are the nodes the
	// door's own opening animation turns, and its faces are where most of its surface faces the
	// doorway (a handle or the box's side walls hardly do).
	namespace
	{
		// Every caller is on the main thread (player update, render hooks, the menu, bridge commands
		// run as main-thread tasks) but for the doors' 3D being loaded (Clone3DHook), which keeps it
		// no longer than to look something up: the main thread waits meanwhile.
		// Recursive: Swing measures and reads under the same lock.
		std::recursive_mutex geometryLock;

		// ---- Open cave (AutoLoadDoor) ray-fitted doorway frame --------------------------------
		float caveInsetPercent = 62.0f;  // 15..95% of marker->door distance (deeper by default behind entrance rocks)
		float caveWidthScale = 1.0f;     // 0.6..1.5
		float caveHeightScale = 1.0f;    // 0.6..1.5

		struct AutoCaveBox
		{
			RE::NiPoint3 center;
			RE::NiPoint3 right;
			RE::NiPoint3 inDir;
			float        outYaw = 0.0f;
			float        floorZ = 0.0f;
			float        halfWidth = 115.0f;
			float        halfDepth = 16.0f;
			float        halfHeight = 115.0f;
			bool         rayMeasured = false;
		};

		std::unordered_map<RE::FormID, AutoCaveBox> autoCaveCache;  // under geometryLock

		bool IsAutoCaveImpl(RE::TESObjectREFR* a_door)
		{
			auto* base = a_door ? a_door->GetBaseObject() : nullptr;
			return base && base->Is(RE::FormType::Door) &&
			       base->As<RE::TESObjectDOOR>()->flags.any(RE::TESObjectDOOR::Flag::kAutomatic);
		}

		std::optional<float> CaveRayDistance(RE::bhkWorld* a_world, const RE::NiPoint3& a_from, const RE::NiPoint3& a_dir, float a_maxDist)
		{
			if (!a_world || a_maxDist <= 1.0f) {
				return std::nullopt;
			}
			const float     scale = RE::bhkWorld::GetWorldScale();
			const auto      to = a_from + a_dir * a_maxDist;
			RE::bhkPickData pick;
			pick.rayInput.from = RE::hkVector4(a_from.x * scale, a_from.y * scale, a_from.z * scale, 0.0f);
			pick.rayInput.to = RE::hkVector4(to.x * scale, to.y * scale, to.z * scale, 0.0f);
			pick.rayInput.filterInfo.SetCollisionLayer(RE::COL_LAYER::kCharController);
			if (!a_world->PickObject(pick) || !pick.rayOutput.HasHit()) {
				return std::nullopt;
			}
			return std::clamp(pick.rayOutput.hitFraction * a_maxDist, 0.0f, a_maxDist);
		}

		std::optional<AutoCaveBox> AutoCaveFrame(RE::TESObjectREFR* a_door)
		{
			if (!IsAutoCaveImpl(a_door)) {
				return std::nullopt;
			}
			auto* tp = a_door->extraList.GetByType<RE::ExtraTeleport>();
			auto  linked = tp && tp->teleportData ? tp->teleportData->linkedDoor.get() : nullptr;
			auto* back = linked ? linked->extraList.GetByType<RE::ExtraTeleport>() : nullptr;
			if (!back || !back->teleportData) {
				return std::nullopt;
			}
			auto* cell = a_door->GetParentCell();
			auto* world = (cell && cell->cellState.get() == RE::TESObjectCELL::CellState::kAttached) ? cell->GetbhkWorld() : nullptr;
			const auto id = a_door->GetFormID();
			if (world) {
				std::scoped_lock lock(geometryLock);
				if (const auto it = autoCaveCache.find(id); it != autoCaveCache.end() && it->second.rayMeasured) {
					return it->second;
				}
			}
			const auto&        markerPos = back->teleportData->position;
			const float        outYaw = back->teleportData->rotation.z;
			const RE::NiPoint3 inDir{ -std::sin(outYaw), -std::cos(outYaw), 0.0f };
			const RE::NiPoint3 right{ -inDir.y, inDir.x, 0.0f };
			const auto         doorPos = a_door->GetPosition();
			const float        horizDist = std::hypot(doorPos.x - markerPos.x, doorPos.y - markerPos.y);
			float              inset = std::clamp(horizDist * (caveInsetPercent / 100.0f), 120.0f, 520.0f);

			AutoCaveBox box;
			box.inDir = inDir;
			box.right = right;
			box.outYaw = outYaw;
			box.halfDepth = 16.0f;

			if (!world) {
				box.floorZ = markerPos.z;
				box.halfWidth = 115.0f * caveWidthScale;
				box.halfHeight = 115.0f * caveHeightScale;
				box.center = { markerPos.x + inDir.x * inset, markerPos.y + inDir.y * inset, box.floorZ + box.halfHeight - 2.0f };
				box.rayMeasured = false;
				return box;
			}

			// 3-ray wall probe so a single protruding side boulder does not push the portal out into the foreground.
			{
				bool  allBlocked = true;
				float furthestHit = 0.0f;
				for (const float sideOffset : { -35.0f, 0.0f, 35.0f }) {
					const RE::NiPoint3 origin{ markerPos.x + right.x * sideOffset, markerPos.y + right.y * sideOffset, markerPos.z + 90.0f };
					if (const auto hit = CaveRayDistance(world, origin, inDir, inset + 30.0f)) {
						if (*hit < inset + 10.0f) {
							furthestHit = std::max(furthestHit, *hit);
						} else {
							allBlocked = false;
						}
					} else {
						allBlocked = false;
					}
				}
				if (allBlocked && furthestHit > 0.0f) {
					inset = std::max(70.0f, furthestHit - 14.0f);
				}
			}
			float cx = markerPos.x + inDir.x * inset;
			float cy = markerPos.y + inDir.y * inset;

			const float floorZ = [&]() {
				if (const auto hit = CaveRayDistance(world, { cx, cy, markerPos.z + 180.0f }, { 0.0f, 0.0f, -1.0f }, 380.0f)) {
					return (markerPos.z + 180.0f) - *hit;
				}
				return markerPos.z;
			}();

			const float ceilZ = [&]() {
				if (const auto hit = CaveRayDistance(world, { cx, cy, floorZ + 55.0f }, { 0.0f, 0.0f, 1.0f }, 280.0f)) {
					return std::clamp(floorZ + 55.0f + *hit, floorZ + 145.0f, floorZ + 260.0f);
				}
				return floorZ + 220.0f;
			}();

			const auto measureSide = [&](const RE::NiPoint3& a_sideDir) {
				float best = 0.0f;
				bool  any = false;
				for (const float h : { 70.0f, 125.0f }) {
					if (const auto hit = CaveRayDistance(world, { cx, cy, floorZ + h }, a_sideDir, 220.0f)) {
						best = any ? std::max(best, *hit) : *hit;
						any = true;
					}
				}
				return std::clamp(any ? best : 110.0f, 55.0f, 185.0f);
			};
			const float leftDist = measureSide(right * -1.0f);
			const float rightDist = measureSide(right);
			const float lateralShift = std::clamp(0.5f * (rightDist - leftDist), -75.0f, 75.0f);
			cx += right.x * lateralShift;
			cy += right.y * lateralShift;

			const float halfWidth = std::clamp((0.5f * (leftDist + rightDist) + 12.0f) * caveWidthScale, 65.0f, 175.0f);
			const float bottom = floorZ - 2.0f;
			const float top = floorZ + std::clamp((ceilZ - floorZ + 8.0f) * caveHeightScale, 130.0f, 270.0f);

			box.floorZ = floorZ;
			box.halfWidth = halfWidth;
			box.halfHeight = 0.5f * (top - bottom);
			box.center = { cx, cy, 0.5f * (bottom + top) };
			box.rayMeasured = true;

			{
				std::scoped_lock lock(geometryLock);
				const auto       prev = autoCaveCache.find(id);
				const bool       changed = prev == autoCaveCache.end() ||
				                           prev->second.center.GetDistance(box.center) > 0.5f ||
				                           std::abs(prev->second.halfWidth - box.halfWidth) > 0.5f ||
				                           std::abs(prev->second.halfHeight - box.halfHeight) > 0.5f;
				autoCaveCache[id] = box;
				if (changed) {
					logger::info("portal: auto-cave {:08X} fitted at ({:.0f},{:.0f},{:.0f}) inset={:.0f} floorZ={:.0f} w={:.0f} h={:.0f} (L={:.0f} R={:.0f})",
						id, box.center.x, box.center.y, box.center.z, inset, floorZ, box.halfWidth * 2.0f, box.halfHeight * 2.0f, leftDist, rightDist);
				}
			}
			return box;
		}

		// A door swung open (Swing).
		struct SwungDoor
		{
			struct Leaf
			{
				RE::NiPointer<RE::NiAVObject> node;
				RE::NiTransform               closedLocal;
			};
			std::vector<Leaf>                                closed;    // its leaves as they were closed
			std::vector<RE::NiPointer<RE::BSShaderProperty>> twoSided;  // drawn from behind too (Leaf::oneSided), to be put back
			std::vector<LeafBox>                             boxes;     // its leaves as they stand now
			// How far its leaves stand out of its middle, and towards which side (SwungAwayPlane).
			RE::NiPoint3 side;  // horizontal unit vector, where the door is drawn
			float        reach = 0.0f;
		};
		std::unordered_map<RE::FormID, SwungDoor> swungDoors;  // under geometryLock
		// The pairs compared so far (Compare).
		struct HingePair
		{
			RE::FormID key;       // the pair's correction door
			RE::FormID other;
			bool       opposite;  // hung on opposite jambs
		};
		std::vector<HingePair> hingePairs;

		// The door's leaf swings around its other end, mirrored so that its handle isn't there (Mirror):
		// the door that isn't the correction door where the pair is hung on opposite jambs, so that both
		// hinge on the same one; with the pair set to hinge on the other side (HingeSwapped), the other
		// way around.
		bool Flipped(RE::FormID a_door)
		{
			const auto it = std::ranges::find_if(hingePairs, [&](const HingePair& a_pair) { return a_pair.key == a_door || a_pair.other == a_door; });
			return it != hingePairs.end() && (it->opposite && a_door == it->other) != HingeSwapped(it->key);
		}

		const RE::NiTransform* ClosedLocal(RE::FormID a_door, const RE::NiAVObject* a_node)
		{
			const auto it = swungDoors.find(a_door);
			if (it != swungDoors.end()) {
				for (const auto& leaf : it->second.closed) {
					if (leaf.node.get() == a_node) {
						return &leaf.closedLocal;
					}
				}
			}
			return nullptr;
		}

		// The nodes the door's opening animation moves (NiMultiTargetTransformController targets),
		// outermost only: a handle animated on its panel moves with it.
		std::vector<RE::NiAVObject*> AnimatedNodes(RE::NiAVObject* a_root)
		{
			std::vector<RE::NiAVObject*> nodes;
			for (auto* controller = a_root->GetControllers(); controller; controller = controller->next.get()) {
				auto* multi = netimmerse_cast<RE::NiMultiTargetTransformController*>(controller);
				for (std::uint16_t i = 0; multi && multi->targets && i < multi->numInterps; ++i) {
					auto* target = multi->targets[i];
					if (target && target != a_root && std::ranges::find(nodes, target) == nodes.end()) {
						nodes.push_back(target);
					}
				}
			}
			std::erase_if(nodes, [&](RE::NiAVObject* a_node) {
				for (auto* parent = a_node->parent; parent && parent != a_root; parent = parent->parent) {
					if (std::ranges::find(nodes, parent) != nodes.end()) {
						return true;
					}
				}
				return false;
			});
			return nodes;
		}

		// a_visit(a, b, c) for each triangle of the shape, put through a_toRoot. False when the
		// shape keeps no copy of its mesh in memory.
		template <class F>
		bool ForEachTriangle(RE::BSGeometry* a_shape, const RE::NiTransform& a_toRoot, F&& a_visit)
		{
			auto* triShape = netimmerse_cast<RE::BSTriShape*>(a_shape);
			auto& data = a_shape->GetGeometryRuntimeData();
			auto* mesh = data.rendererData;
			if (!triShape || !mesh || !mesh->rawVertexData || !mesh->rawIndexData) {
				return false;
			}
			const auto          desc = *reinterpret_cast<const std::uint64_t*>(&data.vertexDesc);
			const std::uint32_t stride = static_cast<std::uint32_t>(desc & 0xF) * 4;  // positions first, as floats
			const auto&         counts = triShape->GetTrishapeRuntimeData();
			if (stride < 12) {
				return false;
			}
			const auto vertex = [&](std::uint16_t a_index) {
				const auto* p = reinterpret_cast<const float*>(mesh->rawVertexData + static_cast<std::size_t>(a_index) * stride);
				return a_toRoot * RE::NiPoint3{ p[0], p[1], p[2] };
			};
			for (std::uint32_t t = 0; t < counts.triangleCount; ++t) {
				const auto* index = mesh->rawIndexData + static_cast<std::size_t>(t) * 3;
				if (index[0] < counts.vertexCount && index[1] < counts.vertexCount && index[2] < counts.vertexCount) {
					a_visit(vertex(index[0]), vertex(index[1]), vertex(index[2]));
				}
			}
			return true;
		}

		struct Box
		{
			RE::NiPoint3 min{ FLT_MAX, FLT_MAX, FLT_MAX };
			RE::NiPoint3 max{ -FLT_MAX, -FLT_MAX, -FLT_MAX };

			void Add(const RE::NiPoint3& a_point)
			{
				min = { std::min(min.x, a_point.x), std::min(min.y, a_point.y), std::min(min.z, a_point.z) };
				max = { std::max(max.x, a_point.x), std::max(max.y, a_point.y), std::max(max.z, a_point.z) };
			}
			[[nodiscard]] bool Empty() const { return min.x > max.x; }
		};

		struct Leaf
		{
			RE::NiPointer<RE::NiAVObject> node;
			RE::NiTransform               shut;   // its local transform with the door shut (ShutLocal)
			Box                           box;    // its shapes, in the door's space (Geometry::upright)
			RE::NiPoint3                  pivot;  // its origin there: what its animation turns it around
			bool                          hingeHigh = false;  // as modelled, it hangs at the high end of its width
			// Modelled from the front only: a load door's back faces the other cell and was never
			// seen until a doorway showed it swung open (Markarth's Dwemer doors, empty but for their
			// carvings' rims).
			bool oneSided = false;
		};

		// a_object's transform in the door's model space (its 3D root's frame), with the door shut.
		RE::NiTransform ToRoot(const std::vector<Leaf>& a_leaves, const RE::NiAVObject* a_object, const RE::NiAVObject* a_root)
		{
			RE::NiTransform result;
			for (auto* node = a_object; node && node != a_root; node = node->parent) {
				const auto leaf = std::ranges::find(a_leaves, node, [](const Leaf& a_leaf) { return a_leaf.node.get(); });
				result = (leaf != a_leaves.end() ? leaf->shut : node->local) * result;
			}
			return result;
		}

		// How far open (0 shut .. 1 open) a leaf stands through one of its door's own animations,
		// sampled evenly over its length.
		constexpr std::size_t kMotionSamples = 64;
		struct Motion
		{
			float              seconds = 0.0f;
			std::vector<float> amount;
		};

		struct Geometry
		{
			RE::NiPointer<RE::NiAVObject> root;  // the 3D measured; a reloaded door is measured anew
			// The door's "Open" and "Close" animations, as a door opened by the game plays them.
			Motion opening, shutting;
			Box                           panel;  // the leaves; along the thin axis, their faces
			bool                          thinX = false;
			bool                          measured = false;  // false: the base object's bounds
			bool                          hingeKnown = false;  // a single leaf that shows where its hinge is
			// Model space to the door's space, where every box above is: the model turned so that its
			// z is up (Upright).
			RE::NiMatrix3 upright;
			std::vector<Leaf>             leaves;  // the root itself when nothing is animated
			// Shapes the leaves don't move, with their extent: a frame stays, the box behind the
			// panel goes with the panel (Open).
			std::vector<std::pair<RE::NiPointer<RE::BSGeometry>, Box>> fixed;
		};

		std::unordered_map<RE::FormID, Geometry>   geometries;  // under geometryLock

		// A model isn't always made standing: Castle Dour's doors (SDoorJail02Load.nif) are modelled
		// lying down, their references turned 90 degrees about x to stand them up. Everything here
		// takes z as up and the panel as across x or y; measured in the model's own axes, such a
		// door swung its leaves about the wrong axis and was mapped turned 90 degrees. The axes are
		// put in the order that makes the model's upward axis z (a turn by quarters).
		// From the reference's angles, not its 3D: the far door of a pair may have none.
		RE::NiMatrix3 Upright(const RE::TESObjectREFR* a_door)
		{
			const auto  up = RE::NiMatrix3(a_door->GetAngle()).Transpose() * RE::NiPoint3{ 0.0f, 0.0f, 1.0f };
			const float along[3] = { up.x, up.y, up.z };
			int         axis = 2;
			for (int i = 0; i < 2; ++i) {
				if (std::abs(along[i]) > std::abs(along[axis])) {
					axis = i;
				}
			}
			const float   sign = along[axis] >= 0.0f ? 1.0f : -1.0f;
			RE::NiMatrix3 upright({ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f });
			upright.entry[0][(axis + 1) % 3] = sign;  // the sign twice: still a turn, not a mirror
			upright.entry[1][(axis + 2) % 3] = 1.0f;
			upright.entry[2][axis] = sign;
			return upright;
		}

		RE::NiTransform Turned(const RE::NiMatrix3& a_rotate, const RE::NiTransform& a_transform)
		{
			RE::NiTransform turn;
			turn.rotate = a_rotate;
			return turn * a_transform;
		}

		// NiQuatTransform, which CommonLib only declares: an interpolator's value.
		struct QuatTransform
		{
			RE::NiPoint3     translate;
			RE::NiQuaternion rotate;
			float            scale;
		};
		static_assert(sizeof(QuatTransform) == 0x20);

		RE::NiControllerManager* Sequences(RE::NiAVObject* a_root)
		{
			for (auto* controller = a_root->GetControllers(); controller; controller = controller->next.get()) {
				if (auto* manager = netimmerse_cast<RE::NiControllerManager*>(controller)) {
					return manager;
				}
			}
			return nullptr;
		}

		// Only a transform controller's: a node can also carry a visibility or a colour track,
		// whose interpolator fills no transform.
		RE::NiInterpolator* LeafInterpolator(RE::NiControllerSequence* a_sequence, const RE::NiAVObject* a_leaf)
		{
			for (std::uint32_t i = 0; i < a_sequence->arraySize; ++i) {
				const auto& tag = a_sequence->idTagArray.data()[i];
				if (tag.avObjectName == a_leaf->name && tag.ctlrType == "NiTransformController") {
					return a_sequence->interpArray.data()[i].interpolator.get();
				}
			}
			return nullptr;
		}

		QuatTransform PoseAt(RE::NiInterpolator* a_interpolator, float a_time)
		{
			QuatTransform value{};
			a_interpolator->Update1(a_time, nullptr, reinterpret_cast<RE::NiQuatTransform&>(value));
			return value;
		}

		// A leaf's local transform with the door shut: where its "Open" animation starts from. Not how
		// it stands: a door can come loaded as "Close" starts and stay so, a few degrees open. Measured
		// like that Whiterun's gateway was 8 units off, and the step in it held the player short of the
		// crossing.
		RE::NiTransform ShutLocal(RE::NiAVObject* a_root, const RE::NiAVObject* a_leaf)
		{
			auto  shut = a_leaf->local;
			auto* manager = Sequences(a_root);
			auto* open = manager ? manager->GetSequenceByName("Open") : nullptr;
			auto* interpolator = open ? LeafInterpolator(open, a_leaf) : nullptr;
			if (!interpolator) {
				return shut;
			}
			const auto pose = PoseAt(interpolator, open->beginKeyTime);
			// -FLT_MAX: a part the animation leaves alone.
			if (pose.translate.x != -FLT_MAX) {
				shut.translate = pose.translate;
			}
			if (pose.rotate.w != -FLT_MAX) {
				const auto [w, x, y, z] = std::array{ pose.rotate.w, pose.rotate.x, pose.rotate.y, pose.rotate.z };
				shut.rotate = RE::NiMatrix3(
					{ 1.0f - 2.0f * (y * y + z * z), 2.0f * (x * y - w * z), 2.0f * (x * z + w * y) },
					{ 2.0f * (x * y + w * z), 1.0f - 2.0f * (x * x + z * z), 2.0f * (y * z - w * x) },
					{ 2.0f * (x * z - w * y), 2.0f * (y * z + w * x), 1.0f - 2.0f * (x * x + y * y) });
			}
			return shut;
		}

		// For a door whose mesh has no animation: the game never moves it, so there is nothing to
		// copy. Eased both ways over the length of a common door's.
		Motion StillDoorMotion(bool a_opening)
		{
			Motion motion{ 1.0f, std::vector<float>(kMotionSamples) };
			for (std::size_t i = 0; i < kMotionSamples; ++i) {
				const float t = static_cast<float>(i) / static_cast<float>(kMotionSamples - 1);
				const float eased = 0.5f - 0.5f * std::cos(std::numbers::pi_v<float> * t);
				motion.amount[i] = a_opening ? eased : 1.0f - eased;
			}
			return motion;
		}

		// The door's own "Open" and "Close" animations (its NiControllerManager's sequences), as the
		// first of a_leaves that "Open" moves: how far it has turned from shut, as a share of how far
		// "Open" turns it. A leaf that slides instead of turning, by how far it has moved. A leaf
		// "Open" leaves where it is (a latch, a frame piece the controller also targets) has no
		// share to give: every amount divided by its zero movement.
		std::optional<std::pair<Motion, Motion>> OwnMotion(RE::NiAVObject* a_root, const std::vector<RE::NiAVObject*>& a_leaves)
		{
			auto* manager = Sequences(a_root);
			auto* open = manager ? manager->GetSequenceByName("Open") : nullptr;
			auto* close = manager ? manager->GetSequenceByName("Close") : nullptr;
			if (!open || !close) {
				return std::nullopt;
			}
			for (auto* leaf : a_leaves) {
				auto* openInterpolator = LeafInterpolator(open, leaf);
				auto* closeInterpolator = LeafInterpolator(close, leaf);
				if (!openInterpolator || !closeInterpolator) {
					continue;
				}
				const auto shut = PoseAt(openInterpolator, open->beginKeyTime);
				const auto turned = [&](const QuatTransform& a_value) {
					const float dot = std::abs(a_value.rotate.w * shut.rotate.w + a_value.rotate.x * shut.rotate.x + a_value.rotate.y * shut.rotate.y + a_value.rotate.z * shut.rotate.z);
					return 2.0f * std::acos(std::min(dot, 1.0f));
				};
				const auto  moved = [&](const QuatTransform& a_value) { return a_value.translate.GetDistance(shut.translate); };
				const auto  opened = PoseAt(openInterpolator, open->endKeyTime);
				const bool  slides = turned(opened) < RE::deg_to_rad(1.0f);
				const float full = slides ? moved(opened) : turned(opened);
				constexpr float kStill = 1.0f;  // units: under this the leaf doesn't slide either
				if (slides && full < kStill) {
					continue;
				}
				const auto sample = [&](RE::NiControllerSequence* a_sequence, RE::NiInterpolator* a_interpolator) {
					Motion motion{ (a_sequence->endKeyTime - a_sequence->beginKeyTime) / a_sequence->frequency, std::vector<float>(kMotionSamples) };
					for (std::size_t i = 0; i < kMotionSamples; ++i) {
						const float t = static_cast<float>(i) / static_cast<float>(kMotionSamples - 1);
						const auto  value = PoseAt(a_interpolator, a_sequence->beginKeyTime + t * (a_sequence->endKeyTime - a_sequence->beginKeyTime));
						motion.amount[i] = (slides ? moved(value) : turned(value)) / full;
					}
					return motion;
				};
				return std::pair{ sample(open, openInterpolator), sample(close, closeInterpolator) };
			}
			return std::nullopt;
		}

		float AmountAt(const Motion& a_motion, float a_t)
		{
			const float at = std::clamp(a_t, 0.0f, 1.0f) * static_cast<float>(a_motion.amount.size() - 1);
			const auto  i = std::min(static_cast<std::size_t>(at), a_motion.amount.size() - 2);
			const float f = at - static_cast<float>(i);
			return a_motion.amount[i] + (a_motion.amount[i + 1] - a_motion.amount[i]) * f;
		}

		// a_root: a_door's 3D, or its model as in the files. From any thread.
		Geometry Measure(RE::TESObjectREFR* a_door, RE::NiAVObject* a_root)
		{
			Geometry geometry;
			geometry.root.reset(a_root);
			geometry.upright = Upright(a_door);
			// a_object's transform in the door's space.
			const auto toDoor = [&](const RE::NiAVObject* a_object) { return Turned(geometry.upright, ToRoot(geometry.leaves, a_object, a_root)); };
			const auto animated = AnimatedNodes(a_root);
			const auto leafOf = [&](const RE::NiAVObject* a_object) -> int {
				for (auto* node = a_object; node && node != a_root; node = node->parent) {
					if (const auto it = std::ranges::find(animated, node); it != animated.end()) {
						return static_cast<int>(it - animated.begin());
					}
				}
				return animated.empty() ? 0 : -1;
			};
			if (animated.empty()) {
				geometry.leaves.push_back({ RE::NiPointer<RE::NiAVObject>(a_root), a_root->local });
			}
			for (auto* node : animated) {
				geometry.leaves.push_back({ RE::NiPointer<RE::NiAVObject>(node), ShutLocal(a_root, node) });
				geometry.leaves.back().pivot = toDoor(node).translate;
			}
			if (const auto own = OwnMotion(a_root, animated)) {
				std::tie(geometry.opening, geometry.shutting) = *own;
			} else {
				geometry.opening = StillDoorMotion(true);
				geometry.shutting = StillDoorMotion(false);
			}

			struct Triangle
			{
				RE::NiPoint3 a, b, c;
				int          leaf;
			};
			std::vector<Triangle> panelTriangles;
			bool                  complete = true;
			RE::BSVisit::TraverseScenegraphGeometries(a_root, [&](RE::BSGeometry* a_shape) {
				// Left over in the mesh, never drawn: High Hrothgar's courtyard door has a third leaf
				// 3700 units off, and its doorway was taken to be as wide as that.
				if (!a_shape->GetGeometryRuntimeData().shaderProperty) {
					return RE::BSVisit::BSVisitControl::kContinue;
				}
				const int  leaf = leafOf(a_shape);
				Box        box;
				complete &= ForEachTriangle(a_shape, toDoor(a_shape), [&](const RE::NiPoint3& a, const RE::NiPoint3& b, const RE::NiPoint3& c) {
					box.Add(a);
					box.Add(b);
					box.Add(c);
					if (leaf >= 0) {
						panelTriangles.push_back({ a, b, c, leaf });
					}
				});
				if (box.Empty()) {
					return RE::BSVisit::BSVisitControl::kContinue;
				}
				if (leaf >= 0) {
					auto& leafBox = geometry.leaves[leaf].box;
					leafBox.Add(box.min);
					leafBox.Add(box.max);
				} else {
					geometry.fixed.emplace_back(RE::NiPointer<RE::BSGeometry>(a_shape), box);
				}
				return RE::BSVisit::BSVisitControl::kContinue;
			});
			for (const auto& leaf : geometry.leaves) {
				if (!leaf.box.Empty()) {
					geometry.panel.Add(leaf.box.min);
					geometry.panel.Add(leaf.box.max);
				}
			}
			const auto wide = [&](const RE::NiPoint3& a_point) { return geometry.thinX ? a_point.y : a_point.x; };
			const auto thin = [&](const RE::NiPoint3& a_point) { return geometry.thinX ? a_point.x : a_point.y; };
			// At the end its animation turns the leaf around (its origin). Not animated: the low end,
			// unless the handle tells (below).
			const auto findHinges = [&]() {
				for (auto& leaf : geometry.leaves) {
					leaf.hingeHigh = !animated.empty() && std::abs(wide(leaf.pivot) - wide(leaf.box.max)) < std::abs(wide(leaf.pivot) - wide(leaf.box.min));
				}
			};
			if (!complete || geometry.panel.Empty()) {
				const auto& bound = a_door->GetBaseObject()->boundData;
				geometry.panel = {};
				geometry.panel.Add(geometry.upright * RE::NiPoint3{ static_cast<float>(bound.boundMin.x), static_cast<float>(bound.boundMin.y), static_cast<float>(bound.boundMin.z) });
				geometry.panel.Add(geometry.upright * RE::NiPoint3{ static_cast<float>(bound.boundMax.x), static_cast<float>(bound.boundMax.y), static_cast<float>(bound.boundMax.z) });
				geometry.thinX = (geometry.panel.max.x - geometry.panel.min.x) < (geometry.panel.max.y - geometry.panel.min.y);
				for (auto& leaf : geometry.leaves) {
					leaf.box = geometry.panel;
				}
				geometry.fixed.clear();
				findHinges();
				return geometry;
			}
			geometry.measured = true;
			geometry.thinX = (geometry.panel.max.x - geometry.panel.min.x) < (geometry.panel.max.y - geometry.panel.min.y);
			findHinges();

			// The faces: surface facing along the thin axis, by where it is on that axis (1 unit
			// steps); the outermost steps holding a good share of the most are the panel's faces.
			std::map<int, float> facing;
			for (const auto& t : panelTriangles) {
				const auto  normal = (t.b - t.a).Cross(t.c - t.a);  // length: twice the area
				const float along = 0.5f * std::abs(geometry.thinX ? normal.x : normal.y);
				const float at = (geometry.thinX ? t.a.x + t.b.x + t.c.x : t.a.y + t.b.y + t.c.y) / 3.0f;
				facing[static_cast<int>(std::floor(at))] += along;
			}
			float most = 0.0f;
			for (const auto& [at, area] : facing) {
				most = std::max(most, area);
			}
			int front = INT_MAX, back = INT_MIN;
			for (const auto& [at, area] : facing) {
				if (area >= 0.25f * most) {
					front = std::min(front, at);
					back = std::max(back, at);
				}
			}
			// A leaf whose surface faces one way along the thin axis only (a tenth the other way at
			// most: a carving's rim, a handle's back).
			std::vector<std::array<float, 2>> sides(geometry.leaves.size());
			for (const auto& t : panelTriangles) {
				const auto  normal = (t.b - t.a).Cross(t.c - t.a);
				const float along = geometry.thinX ? normal.x : normal.y;
				sides[t.leaf][along >= 0.0f ? 0 : 1] += std::abs(along);
			}
			for (std::size_t i = 0; i < geometry.leaves.size(); ++i) {
				geometry.leaves[i].oneSided = std::min(sides[i][0], sides[i][1]) < 0.1f * std::max(sides[i][0], sides[i][1]);
			}
			if (front <= back) {
				auto& low = geometry.thinX ? geometry.panel.min.x : geometry.panel.min.y;
				auto& high = geometry.thinX ? geometry.panel.max.x : geometry.panel.max.y;
				low = std::max(low, static_cast<float>(front));
				high = std::min(high, static_cast<float>(back + 1));
			}
			geometry.hingeKnown = animated.size() == 1;
			if (animated.empty()) {
				// The handle is what alone stands out of the panel at a hand's height, close to one end:
				// the hinge is at the other. A frame or the box behind the panel stands out all along it.
				const auto& box = geometry.leaves.front().box;
				float       low = FLT_MAX, high = -FLT_MAX;  // as a share of the width
				for (const auto& t : panelTriangles) {
					const auto  middle = (t.a + t.b + t.c) / 3.0f;
					const float up = (middle.z - box.min.z) / (box.max.z - box.min.z);
					const bool  standsOut = thin(middle) < thin(geometry.panel.min) - 0.5f || thin(middle) > thin(geometry.panel.max) + 0.5f;
					if (standsOut && up > 0.25f && up < 0.65f) {
						const float along = (wide(middle) - wide(box.min)) / (wide(box.max) - wide(box.min));
						low = std::min(low, along);
						high = std::max(high, along);
					}
				}
				constexpr float kCloseToEnd = 0.2f;
				const bool      found = low <= high;
				const bool      atLowEnd = found && high < kCloseToEnd;
				geometry.hingeKnown = atLowEnd || (found && low > 1.0f - kCloseToEnd);
				geometry.leaves.front().hingeHigh = atLowEnd;
			}
			return geometry;
		}

		// Where a door model has its hinge, in the door's space.
		struct ModelHinge
		{
			RE::BSFixedString model;
			RE::NiMatrix3     upright;
			bool              known;  // Geometry::hingeKnown
			bool              high;   // Leaf::hingeHigh
			bool              thinX;
			RE::NiPoint3      middle;  // of the leaf
		};
		std::vector<ModelHinge> modelHinges;  // under geometryLock; some dozens

		std::vector<ModelHinge>::const_iterator FindHinge(const RE::TESObjectREFR* a_door)
		{
			const auto& model = a_door->GetBaseObject()->As<RE::TESObjectDOOR>()->model;
			const auto  upright = Upright(a_door);
			return std::ranges::find_if(std::as_const(modelHinges), [&](const ModelHinge& a_hinge) { return a_hinge.model == model && a_hinge.upright == upright; });
		}

		// As first measured, before any door of the model was mirrored: a later one can be measured
		// with its handle on the other side.
		ModelHinge RememberHinge(const RE::TESObjectREFR* a_door, const Geometry& a_geometry)
		{
			std::scoped_lock lock(geometryLock);
			if (const auto it = FindHinge(a_door); it != modelHinges.end()) {
				return *it;
			}
			const auto& leaf = a_geometry.leaves.front();
			modelHinges.push_back({ a_door->GetBaseObject()->As<RE::TESObjectDOOR>()->model, a_geometry.upright, a_geometry.hingeKnown, leaf.hingeHigh, a_geometry.thinX, (leaf.box.min + leaf.box.max) * 0.5f });
			return modelHinges.back();
		}

		// a_root: the door's 3D, null when it has none. From any thread, without geometryLock: the
		// model may have to be read from disk.
		ModelHinge HingeOf(RE::TESObjectREFR* a_door, RE::NiAVObject* a_root)
		{
			{
				std::scoped_lock lock(geometryLock);
				if (const auto it = FindHinge(a_door); it != modelHinges.end()) {
					return *it;
				}
			}
			RE::NiPointer<RE::NiNode> model;
			if (!a_root) {
				const auto& path = a_door->GetBaseObject()->As<RE::TESObjectDOOR>()->model;
				RE::BSModelDB::Demand(path.c_str(), model, {});
				if (!model) {
					// The file is missing: the engine shows no door there either.
					std::scoped_lock lock(geometryLock);
					modelHinges.push_back({ path, Upright(a_door) });
					return modelHinges.back();
				}
				a_root = model.get();
			}
			return RememberHinge(a_door, Measure(a_door, a_root));
		}

		// The door's geometry, measured the first time it's asked for with this 3D.
		Geometry& GeometryOf(RE::TESObjectREFR* a_door)
		{
			auto* root = a_door->Get3D();
			auto& geometry = geometries[a_door->GetFormID()];
			if (geometry.root.get() != root) {
				geometry = Measure(a_door, root);
				if (geometry.leaves.size() == 1) {
					geometry.leaves.front().hingeHigh = RememberHinge(a_door, geometry).high;
				}
				const auto id = a_door->GetFormID();
				logger::info("portal: door {:08X}: opens over {:.2f} s, shuts over {:.2f} s{}", id, geometry.opening.seconds, geometry.shutting.seconds,
					geometry.leaves.front().node.get() == root ? " (not animated)" : "");
				logger::info("portal: door {:08X}: {} ({:.1f},{:.1f},{:.1f})..({:.1f},{:.1f},{:.1f}), {} leaf/leaves ({} without a back), {} fixed shape(s)", id, geometry.measured ? "panel" : "mesh not readable, its bounds",
					geometry.panel.min.x, geometry.panel.min.y, geometry.panel.min.z, geometry.panel.max.x, geometry.panel.max.y, geometry.panel.max.z,
					geometry.leaves.size(), std::ranges::count_if(geometry.leaves, [](const Leaf& a_leaf) { return a_leaf.oneSided; }), geometry.fixed.size());
			}
			return geometry;
		}

		// ---- both doors of a pair hung on one jamb ---------------------------------------------

		// The hinge is on the right of whoever has come through the pair and turned back to a_door:
		// a_arrival is where they stand.
		bool HingeOnRight(const RE::TESObjectREFR* a_door, const ModelHinge& a_hinge, const RE::NiPoint3& a_arrival)
		{
			const auto viewer = a_hinge.upright * (RE::NiMatrix3(a_door->GetAngle()).Transpose() * (a_arrival - a_door->GetPosition())) / a_door->GetScale() - a_hinge.middle;
			const bool rightIsHigh = a_hinge.thinX ? viewer.x > 0.0f : viewer.y < 0.0f;
			return a_hinge.high == rightIsHigh;
		}

		// Notes whether the pair is hung on opposite jambs, once. From the models and where the two
		// doors stand, not their 3D: a door is mirrored before it can be seen (Clone3DHook), when the
		// other one mostly isn't loaded. From any thread, without geometryLock (HingeOf).
		void Compare(RE::TESObjectREFR* a_door, RE::NiAVObject* a_root, RE::TESObjectREFR* a_linked, RE::NiAVObject* a_linkedRoot)
		{
			const auto key = CorrectionDoor(a_door, a_linked)->GetFormID();
			const auto other = key == a_door->GetFormID() ? a_linked->GetFormID() : a_door->GetFormID();
			const auto compared = [&]() { return std::ranges::any_of(hingePairs, [&](const HingePair& a_pair) { return a_pair.key == key && a_pair.other == other; }); };
			{
				std::scoped_lock lock(geometryLock);
				if (compared()) {
					return;
				}
			}
			// Double doors hinge on both jambs from either side, and a hinge that is only guessed tells
			// nothing: left as they are.
			const auto here = HingeOf(a_door, a_root);
			const auto there = HingeOf(a_linked, a_linkedRoot);
			// Where one arrives by a door is kept with the one gone in by.
			const auto arrival = [](RE::TESObjectREFR* a_by) { return a_by->extraList.GetByType<RE::ExtraTeleport>()->teleportData->position; };
			// The two are seen from opposite sides: one hinge would be on the right of one, on the left
			// of the other.
			const bool opposite = here.known && there.known && HingeOnRight(a_door, here, arrival(a_linked)) == HingeOnRight(a_linked, there, arrival(a_door));
			std::scoped_lock lock(geometryLock);
			if (compared()) {
				return;  // meanwhile, by the other door's thread
			}
			hingePairs.push_back({ key, other, opposite });
			if (opposite) {
				logger::info("portal: door {:08X} hinges on the other jamb from {:08X}: one of them mirrored", other, key);
			}
		}

		// The 3Ds whose leaf has been mirrored.
		struct MirroredDoor
		{
			RE::NiPointer<RE::NiAVObject>              root;
			std::vector<std::unique_ptr<MirroredMesh>> meshes;
			bool                                       shown = true;  // false: as modelled again (HingeSwapped changed)
			bool                                       alone = false;  // nobody else held it at the last look (ForgetUnloaded)
		};
		// Never destroyed: when the game quits, the renderer is gone by then.
		auto& mirroredDoors = *new std::vector<MirroredDoor>;  // under geometryLock; the loaded doors

		// The door's leaf mirrored in place if it swings around its other end, so that its handle and
		// its hinges' ironwork are where they belong; as modelled if not. Not where the hinge is only
		// guessed (Geometry::hingeKnown): swung around the other end is then the correction itself.
		// From the thread loading a_root, or the main thread; without geometryLock.
		void Mirror(RE::TESObjectREFR* a_door, RE::NiAVObject* a_root)
		{
			const bool known = HingeOf(a_door, a_root).known;
			{
				std::scoped_lock lock(geometryLock);
				const bool       mirrored = known && Flipped(a_door->GetFormID());
				// By the 3D, not the door: the engine can hand one it kept to another door.
				const auto it = std::ranges::find(mirroredDoors, a_root, [](const MirroredDoor& a_mirrored) { return a_mirrored.root.get(); });
				if (it != mirroredDoors.end()) {
					if (it->shown != mirrored) {
						it->shown = mirrored;
						for (auto& mesh : it->meshes) {
							mesh->Show(mirrored);
						}
					}
					return;
				}
				if (!mirrored) {
					return;
				}
			}
			const auto  geometry = Measure(a_door, a_root);
			const auto& leaf = geometry.leaves.front();
			const auto  middle = (leaf.box.min + leaf.box.max) * 0.5f;
			const auto  across = geometry.thinX ? RE::NiPoint3{ 0.0f, 1.0f, 0.0f } : RE::NiPoint3{ 1.0f, 0.0f, 0.0f };
			MirroredDoor door{ geometry.root };
			RE::BSVisit::TraverseScenegraphGeometries(leaf.node.get(), [&](RE::BSGeometry* a_shape) {
				if (a_shape->GetGeometryRuntimeData().shaderProperty) {
					const auto toShape = Turned(geometry.upright, ToRoot(geometry.leaves, a_shape, a_root)).Invert();
					door.meshes.push_back(std::make_unique<MirroredMesh>(netimmerse_cast<RE::BSTriShape*>(a_shape), toShape * middle, toShape.rotate * across));
				}
				return RE::BSVisit::BSVisitControl::kContinue;
			});
			logger::info("portal: door {:08X}: mirrored, {} shape(s)", a_door->GetFormID(), door.meshes.size());
			std::scoped_lock lock(geometryLock);
			mirroredDoors.push_back(std::move(door));
		}
	}

	// The door's world transform as if it were closed.
	RE::NiTransform ClosedWorld(RE::TESObjectREFR* a_door, RE::NiAVObject* a_door3D)
	{
		std::scoped_lock lock(geometryLock);
		const auto*      closed = ClosedLocal(a_door->GetFormID(), a_door3D);
		if (!closed) {
			return a_door3D->world;
		}
		return a_door3D->parent ? a_door3D->parent->world * *closed : *closed;
	}

	// Its cell's 3D, when the door hangs under it (it may not: a persistent door's 3D borrowed
	// elsewhere).
	RE::NiAVObject* CellNodeAbove(RE::TESObjectREFR* a_door, RE::NiAVObject* a_door3D)
	{
		auto* cell = a_door->GetParentCell();
		auto* loaded = cell ? cell->GetRuntimeData().loadedData : nullptr;
		auto* cell3D = loaded ? loaded->cell3D.get() : nullptr;
		for (auto* node = a_door3D->parent; cell3D && node; node = node->parent) {
			if (node == cell3D) {
				return cell3D;
			}
		}
		return nullptr;
	}

	// A cell merged into another space (render-merge) has its whole 3D moved, and the door's world
	// transform with it; the door pair maps between the cells' own coordinates.
	RE::NiTransform ToShown(RE::TESObjectREFR* a_door)
	{
		auto* door3D = a_door->Get3D();
		if (!door3D) {
			return {};
		}
		if (auto* cell3D = CellNodeAbove(a_door, door3D)) {
			return cell3D->world;
		}
		// A worldspace built like a dungeon (Labyrinthian's) hangs its doors in rooms of its own, not
		// in a cell: taken for unmoved, the way out of its merged copy led to the interior's own
		// coordinates, far off, and the game hung there.
		return Manager::StreetNodePlacement(door3D).value_or(RE::NiTransform{});
	}

	RE::NiTransform Placement(RE::TESObjectREFR* a_door)
	{
		return ToShown(a_door).Invert() * ClosedWorld(a_door, a_door->Get3D());
	}

	// The door's space (Geometry::upright) to its cell's own coordinates.
	RE::NiTransform DoorFrame(RE::TESObjectREFR* a_door)
	{
		RE::NiTransform upright;
		{
			std::scoped_lock lock(geometryLock);
			upright.rotate = GeometryOf(a_door).upright;
		}
		return Placement(a_door) * upright.Invert();
	}

	void Swing(RE::TESObjectREFR* a_door, const RE::NiPoint3& a_room, float a_amount, RE::FormID a_settings)
	{
		if (IsAutoCaveImpl(a_door)) {
			return;
		}
		const float degrees = SwingDegrees(a_settings);
		const auto  leafShift = LeavesShifted(a_settings);
		auto* door3D = a_door ? a_door->Get3D() : nullptr;
		if (!door3D || !a_door->GetBaseObject()) {
			return;
		}
		const auto id = a_door->GetFormID();
		std::scoped_lock lock(geometryLock);
		const auto&      geometry = GeometryOf(a_door);
		auto&            door = swungDoors[id];
		auto&            swung = door.closed;
		if (!swung.empty() && (swung.size() != geometry.leaves.size() || swung.front().node != geometry.leaves.front().node)) {
			// The door's 3D was reloaded: its new leaves are closed. The old ones are put back:
			// that 3D may live on as what the next door of its model is copied from (Pristine).
			for (auto& leaf : swung) {
				leaf.node->local = leaf.closedLocal;
				Pristine::MovedBack(leaf.node.get());
			}
			swung.clear();
		}
		if (swung.empty()) {
			for (const auto& leaf : geometry.leaves) {
				// A door not animated is its own leaf, and may have been moved since it was measured.
				const auto shut = leaf.node.get() == door3D ? door3D->local : leaf.shut;
				swung.push_back({ leaf.node, shut });
				Pristine::Moved(leaf.node.get(), shut);
			}
			// Swung open, a leaf shows its back to whoever looks through the doorway, from either
			// side. Without one, its front is drawn there too; the lighting shader turns the normals
			// of faces seen from behind.
			for (const auto& leaf : geometry.leaves) {
				if (!leaf.oneSided) {
					continue;
				}
				RE::BSVisit::TraverseScenegraphGeometries(leaf.node.get(), [&](RE::BSGeometry* a_shape) {
					auto* property = a_shape->GetGeometryRuntimeData().shaderProperty.get();
					if (property->flags.none(RE::BSShaderProperty::EShaderPropertyFlag::kTwoSided)) {
						Pristine::TwoSided(property);
						door.twoSided.emplace_back(property);
					}
					return RE::BSVisit::BSVisitControl::kContinue;
				});
			}
		}
		const auto closedWorld = ClosedWorld(a_door, door3D);
		const auto room = geometry.upright * (closedWorld.rotate.Transpose() * a_room);
		RE::NiTransform upright;
		upright.rotate = geometry.upright;
		const bool wideX = !geometry.thinX;
		RE::NiPoint3 roomFlat{ room.x, room.y, 0.0f };
		roomFlat.Unitize();
		float reach = 0.0f;
		door.boxes.clear();
		const auto toWorld = closedWorld * upright.Invert();
		for (std::size_t i = 0; i < geometry.leaves.size() && i < swung.size(); ++i) {
			const auto& leaf = geometry.leaves[i];
			auto*       node = swung[i].node.get();
			const float low = wideX ? leaf.box.min.x : leaf.box.min.y;
			const float high = wideX ? leaf.box.max.x : leaf.box.max.y;
			const bool  hingeHigh = leaf.hingeHigh != Flipped(id);
			const float        hingeEnd = hingeHigh ? high : low;
			const float        span = (high - low) * (hingeHigh ? -1.0f : 1.0f);
			const float        thinMiddle = wideX ? 0.5f * (leaf.box.min.y + leaf.box.max.y) : 0.5f * (leaf.box.min.x + leaf.box.max.x);
			const RE::NiPoint3 hinge = wideX ? RE::NiPoint3{ hingeEnd, thinMiddle, 0.0f } : RE::NiPoint3{ thinMiddle, hingeEnd, 0.0f };
			const RE::NiPoint3 free = wideX ? RE::NiPoint3{ span, 0.0f, 0.0f } : RE::NiPoint3{ 0.0f, span, 0.0f };
			const float        sign = (-free.y * room.x + free.x * room.y) >= 0.0f ? 1.0f : -1.0f;  // the free end turns towards the room
			const float        angle = sign * a_amount * RE::deg_to_rad(degrees);
			const float        c = std::cos(angle), s = std::sin(angle);
			RE::NiTransform    turn;  // in the door's space
			turn.rotate = RE::NiMatrix3({ c, -s, 0.0f }, { s, c, 0.0f }, { 0.0f, 0.0f, 1.0f });
			turn.translate = hinge - turn.rotate * hinge;
			// Moved as set for the pair (LeafShift), as far as it has swung: the door on the player's
			// side swings into the other side's frame, which wasn't made for it. Shut it stands where
			// it always does.
			{
				RE::NiPoint3 towardsMiddle = free;
				towardsMiddle.Unitize();
				turn.translate += (towardsMiddle * leafShift.middle + roomFlat * leafShift.further) * (a_amount / closedWorld.scale);
			}
			const float thinHalf = wideX ? 0.5f * (leaf.box.max.y - leaf.box.min.y) : 0.5f * (leaf.box.max.x - leaf.box.min.x);
			reach = std::max(reach, std::max((turn * hinge - hinge).Dot(roomFlat), (turn * (hinge + free) - hinge).Dot(roomFlat)) + thinHalf);
			{
				auto across = toWorld.rotate * (turn.rotate * RE::NiPoint3{ wideX ? 1.0f : 0.0f, wideX ? 0.0f : 1.0f, 0.0f });
				across.z = 0.0f;
				across.Unitize();
				const float scale = closedWorld.scale;
				door.boxes.push_back({ toWorld * (turn * ((leaf.box.min + leaf.box.max) * 0.5f)), across, 0.5f * (high - low) * scale, thinHalf * scale,
					0.5f * (leaf.box.max.z - leaf.box.min.z) * scale });
			}
			if (node == door3D) {
				node->local = swung[i].closedLocal * upright.Invert() * turn * upright;
			} else {
				// The leaf's parent, in the door's space: the turn is carried into the leaf's own frame.
				const auto parent = upright * (node->parent ? ToRoot(geometry.leaves, node->parent, door3D) : RE::NiTransform{});
				node->local = parent.Invert() * turn * parent * swung[i].closedLocal;
			}
		}
		door.side = { a_room.x, a_room.y, 0.0f };
		door.side.Unitize();
		door.reach = reach * closedWorld.scale;
		RE::NiUpdateData update;
		door3D->Update(update);
	}

	std::optional<std::array<float, 4>> SwungAwayPlane(RE::TESObjectREFR* a_door, const RE::NiPoint3& a_viewer)
	{
		std::scoped_lock lock(geometryLock);
		const auto       it = swungDoors.find(a_door->GetFormID());
		if (it == swungDoors.end()) {
			return std::nullopt;
		}
		const auto center = ShownCenter(a_door);
		const auto side = it->second.side;
		if (side.Dot(center - a_viewer) <= 0.0f) {
			return std::nullopt;
		}
		return std::array<float, 4>{ side.x, side.y, side.z, side.Dot(center) + it->second.reach };
	}

	std::vector<LeafBox> SwungLeaves(RE::FormID a_door)
	{
		std::scoped_lock lock(geometryLock);
		const auto       it = swungDoors.find(a_door);
		return it != swungDoors.end() ? it->second.boxes : std::vector<LeafBox>{};
	}

	void LeafShapes(RE::TESObjectREFR* a_door, std::vector<const RE::BSGeometry*>& a_out)
	{
		a_out.clear();
		std::scoped_lock lock(geometryLock);
		for (const auto& leaf : GeometryOf(a_door).leaves) {
			RE::BSVisit::TraverseScenegraphGeometries(leaf.node.get(), [&](RE::BSGeometry* a_shape) {
				a_out.push_back(a_shape);
				return RE::BSVisit::BSVisitControl::kContinue;
			});
		}
	}

	float SwingAmount(RE::TESObjectREFR* a_door, float a_t, bool a_opening)
	{
		std::scoped_lock lock(geometryLock);
		const auto&      geometry = GeometryOf(a_door);
		// a_t is how far open the swing has got, so shutting runs it from 1 down to 0: "Close" is
		// played from its end backwards in a_t, forwards in time.
		return a_opening ? AmountAt(geometry.opening, a_t) : AmountAt(geometry.shutting, 1.0f - a_t);
	}

	float SwingSeconds(RE::TESObjectREFR* a_door, bool a_opening)
	{
		std::scoped_lock lock(geometryLock);
		const auto&      geometry = GeometryOf(a_door);
		return (a_opening ? geometry.opening : geometry.shutting).seconds;
	}

	void Unswing(RE::FormID a_door)
	{
		std::scoped_lock lock(geometryLock);
		const auto       it = swungDoors.find(a_door);
		if (it == swungDoors.end()) {
			return;
		}
		for (auto& leaf : it->second.closed) {
			leaf.node->local = leaf.closedLocal;
			Pristine::MovedBack(leaf.node.get());
		}
		for (auto& property : it->second.twoSided) {
			Pristine::OneSided(property.get());
		}
		auto* door = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_door);
		auto* door3D = door ? door->Get3D() : nullptr;
		swungDoors.erase(it);
		if (door3D) {
			RE::NiUpdateData update;
			door3D->Update(update);
		}
	}

	void ForgetUnloaded()
	{
		std::scoped_lock lock(geometryLock);
		std::erase_if(geometries, [](const auto& a_entry) {
			auto* door = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_entry.first);
			return !door || door->Get3D() != a_entry.second.root.get();
		});
		// One still held by someone else is a door, on its way to be one, or what the engine makes the
		// next door of its model from. Twice in a row: one just made is held here before the engine
		// takes it (Clone3DHook).
		std::erase_if(mirroredDoors, [](MirroredDoor& a_door) { return std::exchange(a_door.alone, a_door.root->GetRefCount() == 1) && a_door.alone; });
	}

	namespace
	{
		// A box in the door's space, placed like the door (see Corners for the bit order).
		std::array<RE::NiPoint3, 8> CornersOf(RE::TESObjectREFR* a_door, const Box& a_box)
		{
			const auto                  world = DoorFrame(a_door);
			std::array<RE::NiPoint3, 8> corners;
			for (int i = 0; i < 8; ++i) {
				const RE::NiPoint3 local{ i & 1 ? a_box.max.x : a_box.min.x, i & 2 ? a_box.max.y : a_box.min.y, i & 4 ? a_box.max.z : a_box.min.z };
				corners[i] = world * local;
			}
			return corners;
		}
	}

	std::array<RE::NiPoint3, 8> Corners(RE::TESObjectREFR* a_door)
	{
		if (const auto cave = AutoCaveFrame(a_door)) {
			std::array<RE::NiPoint3, 8> corners;
			for (int i = 0; i < 8; ++i) {
				const float sR = (i & 1) ? cave->halfWidth : -cave->halfWidth;
				const float sD = (i & 2) ? cave->halfDepth : -cave->halfDepth;
				const float sH = (i & 4) ? cave->halfHeight : -cave->halfHeight;
				corners[i] = cave->center + cave->right * sR + cave->inDir * sD + RE::NiPoint3{ 0.0f, 0.0f, sH };
			}
			return corners;
		}
		Box box;
		{
			std::scoped_lock lock(geometryLock);
			box = GeometryOf(a_door).panel;
		}
		return CornersOf(a_door, box);
	}

	RE::NiPoint3 Center(RE::TESObjectREFR* a_door)
	{
		if (const auto cave = AutoCaveFrame(a_door)) {
			return cave->center;
		}
		RE::NiPoint3 sum;
		for (const auto& c : Corners(a_door)) {
			sum += c;
		}
		return sum / 8.0f;
	}

	std::array<RE::NiPoint3, 4> Quad(RE::TESObjectREFR* a_door, const RE::NiPoint3& a_viewer, bool a_behindPanel, bool a_wholeMesh)
	{
		if (const auto cave = AutoCaveFrame(a_door)) {
			const auto         c = Corners(a_door);
			const RE::NiPoint3 outward = cave->inDir;
			const bool         maxSide = (a_viewer - cave->center).Dot(outward) > 0.0f;
			const bool         maxFace = maxSide != a_behindPanel;
			const int          face = maxFace ? 2 : 0;
			const auto         shift = outward * (maxFace ? 2.0f : -2.0f);
			return { c[face] + shift, c[face | 1] + shift, c[face | 4] + shift, c[face | 5] + shift };
		}
		bool thinX;
		Box  box;
		{
			std::scoped_lock lock(geometryLock);
			const auto& geometry = GeometryOf(a_door);
			thinX = geometry.thinX;
			box = geometry.panel;
			if (a_wholeMesh) {
				// Across and up only: the faces stay the panel's.
				for (const auto& [shape, extent] : geometry.fixed) {
					(thinX ? box.min.y : box.min.x) = std::min(thinX ? box.min.y : box.min.x, thinX ? extent.min.y : extent.min.x);
					(thinX ? box.max.y : box.max.x) = std::max(thinX ? box.max.y : box.max.x, thinX ? extent.max.y : extent.max.x);
					box.min.z = std::min(box.min.z, extent.min.z);
					box.max.z = std::max(box.max.z, extent.max.z);
				}
			}
		}
		const auto c = CornersOf(a_door, box);
		const int  thinBit = thinX ? 1 : 2;
		const int  wideBit = thinX ? 2 : 1;
		RE::NiPoint3 outward = c[thinBit] - c[0];
		outward.Unitize();
		const bool maxSide = (a_viewer - (c[0] + c[7]) * 0.5f).Dot(outward) > 0.0f;
		// The panel's max face is the viewer's when maxSide; the quad goes 2 units off the chosen face,
		// away from the panel.
		const bool maxFace = maxSide != a_behindPanel;
		const int  face = maxFace ? thinBit : 0;
		const auto shift = outward * (maxFace ? 2.0f : -2.0f);
		return { c[face] + shift, c[face | wideBit] + shift, c[face | 4] + shift, c[face | wideBit | 4] + shift };
	}

	std::array<RE::NiPoint3, 4> ShownQuad(RE::TESObjectREFR* a_door, const RE::NiPoint3& a_viewer, bool a_behindPanel, bool a_wholeMesh)
	{
		const auto toShown = ToShown(a_door);
		auto       quad = Quad(a_door, toShown.Invert() * a_viewer, a_behindPanel, a_wholeMesh);
		for (auto& corner : quad) {
			corner = toShown * corner;
		}
		return quad;
	}

	RE::NiPoint3 ShownCenter(RE::TESObjectREFR* a_door)
	{
		return ToShown(a_door) * Center(a_door);
	}

	PanelSize Size(RE::TESObjectREFR* a_door)
	{
		if (const auto cave = AutoCaveFrame(a_door)) {
			return { cave->halfWidth, cave->halfDepth, cave->halfHeight };
		}
		Box   box;
		bool  thinX;
		{
			std::scoped_lock lock(geometryLock);
			const auto& geometry = GeometryOf(a_door);
			box = geometry.panel;
			thinX = geometry.thinX;
		}
		// In its cell's own coordinates: a street merged into an interior is drawn scaled
		// (PlacementOf), and its door with it.
		const float scale = Placement(a_door).scale;
		const float x = box.max.x - box.min.x, y = box.max.y - box.min.y;
		return { 0.5f * scale * (thinX ? y : x), 0.5f * scale * (thinX ? x : y), 0.5f * scale * (box.max.z - box.min.z) };
	}

	namespace
	{
		// The shapes standing behind the panel, away from the door's own side (where its partner's
		// marker puts whoever comes through): the box that hides the void behind a closed door.
		std::vector<RE::NiPointer<RE::BSGeometry>> BehindPanel(RE::TESObjectREFR* a_door)
		{
			if (IsAutoCaveImpl(a_door)) {
				return {};
			}
			auto* teleport = a_door->extraList.GetByType<RE::ExtraTeleport>();
			auto  partner = teleport && teleport->teleportData ? teleport->teleportData->linkedDoor.get() : nullptr;
			auto* partnerTeleport = partner ? partner->extraList.GetByType<RE::ExtraTeleport>() : nullptr;
			if (!partnerTeleport || !partnerTeleport->teleportData) {
				return {};
			}
			const auto  front = DoorFrame(a_door).Invert() * partnerTeleport->teleportData->position;
			std::scoped_lock lock(geometryLock);
			const auto& geometry = GeometryOf(a_door);
			if (!geometry.measured) {
				return {};
			}
			const auto  along = [&](const RE::NiPoint3& a_point) { return geometry.thinX ? a_point.x : a_point.y; };
			const float low = along(geometry.panel.min), high = along(geometry.panel.max);
			const bool  frontHigh = along(front) > 0.5f * (low + high);
			std::vector<RE::NiPointer<RE::BSGeometry>> behind;
			for (const auto& [shape, box] : geometry.fixed) {
				// Reaching out behind the panel and nowhere in front of its face (the dragon door's box
				// starts inside the panel's thickness); a frame reaches out on both sides.
				const bool isBehind = frontHigh ? along(box.max) <= high + 1.0f && along(box.min) < low : along(box.min) >= low - 1.0f && along(box.max) > high;
				// An unlit box reaching further out behind than in front hides the void too, though its
				// walls start in front of the panel, inside the frame: the Nordic barrows' small load
				// door's (NorDoorSmLoad01) reaches 12 units out in front and 25 behind. Left drawn, the
				// open doorway was veiled dark by the door's own, and black by the far door's.
				const float inFront = frontHigh ? along(box.max) - high : low - along(box.min);
				const float outBehind = frontHigh ? low - along(box.min) : along(box.max) - high;
				const bool  unlit = netimmerse_cast<RE::BSEffectShaderProperty*>(shape->GetGeometryRuntimeData().shaderProperty.get()) != nullptr;
				if (isBehind || (unlit && outBehind > inFront)) {
					behind.push_back(shape);
				}
			}
			return behind;
		}
	}

	namespace
	{
		// The floor in front of a pair's two doors, above their panels' middles (MeetFloors).
		struct Floors
		{
			float key = 0.0f;  // the CorrectionDoor's
			float other = 0.0f;
			bool  apart = false;  // far enough from one another to be made to meet
		};

		// What is known of a pair, under its CorrectionDoor. As constructed: the built-in settings.
		struct DoorData
		{
			float                       turn = 0.0f;  // degrees
			float                       swing = kSwingDegrees;
			LeafShift                   leaves;
			RE::NiPoint3                shift;  // its height 0: left to the floors (HeightOf)
			bool                        portalOff = false;
			bool                        opensInward = false;
			bool                        alwaysOpen = false;
			bool                        farPicture = false;
			bool                        hingeSwapped = false;
			std::optional<Floors>   floors;  // measured, not a setting; none before
			WindowTune              window;
			std::vector<RE::FormID> hidden;
			std::vector<RE::FormID> protectedObjs;
		};
		std::mutex                                  correctionsLock;
		std::unordered_map<RE::FormID, DoorData>    doorData;         // under correctionsLock
		std::unordered_map<RE::FormID, WindowTune>  sideWindowTunes;  // under correctionsLock (per-side override on source door)
		bool                                        correctionsLoaded = false;

		// The doors the mod ships with. Never written: an update replaces it, which would take the
		// player's own tunings with it if they were kept here too.
		std::filesystem::path DefaultsFile()
		{
			return Paths::PluginDirectory() / "SeamlessSkyrim_Doors.ini";
		}

		// The doors tuned in game. No release ships it, so no update replaces it.
		std::filesystem::path TuningsFile()
		{
			return Paths::PluginDirectory() / "SeamlessSkyrim_Doors_User.ini";
		}

		// "Skyrim.esm|01A6F5": the same door whatever the load order.
		std::string CorrectionKey(RE::FormID a_door)
		{
			auto* form = RE::TESForm::LookupByID(a_door);
			auto* file = form ? form->GetFile(0) : nullptr;
			if (!file) {
				return std::format("{:08X}", a_door);
			}
			const auto local = file->IsLight() ? (a_door & 0xFFF) : (a_door & 0xFFFFFF);
			return std::format("{}|{:06X}", file->GetFilename(), local);
		}

		// The file's lines by section, read by hand: the system's own reader (GetPrivateProfileSection)
		// gives up to 32767 characters of a section and drops the rest without a word, the last
		// entry cut in the middle. A patcher's list for a whole load order is longer than that.
		using Sections = std::vector<std::pair<std::wstring, std::vector<std::wstring>>>;
		Sections ReadSections(const std::filesystem::path& a_file)
		{
			std::ifstream     stream(a_file, std::ios::binary);
			const std::string bytes{ std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>() };
			std::wstring      text;
			if (bytes.starts_with("\xFF\xFE")) {
				text.assign(reinterpret_cast<const wchar_t*>(bytes.data() + 2), (bytes.size() - 2) / sizeof(wchar_t));
			} else {
				// As the system's writer (WritePrivateProfileString, SaveCorrection) leaves it.
				text.resize(bytes.size());
				text.resize(::MultiByteToWideChar(CP_ACP, 0, bytes.data(), static_cast<int>(bytes.size()), text.data(), static_cast<int>(text.size())));
			}
			const auto trimmed = [](std::wstring_view a_text) {
				const auto first = a_text.find_first_not_of(L" \t\r");
				const auto last = a_text.find_last_not_of(L" \t\r");
				return first == std::wstring_view::npos ? std::wstring_view{} : a_text.substr(first, last - first + 1);
			};
			Sections sections;
			for (std::size_t at = 0; at < text.size();) {
				const auto end = std::min(text.find(L'\n', at), text.size());
				const auto line = trimmed(std::wstring_view(text).substr(at, end - at));
				at = end + 1;
				if (line.empty() || line.front() == L';') {
					continue;
				}
				if (line.front() == L'[' && line.back() == L']') {
					sections.emplace_back(line.substr(1, line.size() - 2), std::vector<std::wstring>{});
				} else if (!sections.empty()) {
					sections.back().second.emplace_back(line);
				}
			}
			return sections;
		}

		// Every section's entries are Plugin.esp|localID=value; a_use gets the door and the value. An
		// empty a_section: the entries of every section.
		void ForEachEntry(const Sections& a_sections, std::wstring_view a_section, const std::function<void(RE::FormID, const wchar_t*)>& a_use)
		{
			auto* handler = RE::TESDataHandler::GetSingleton();
			for (const auto& [name, entries] : a_sections) {
				if (!a_section.empty() && ::_wcsnicmp(name.c_str(), a_section.data(), std::max(name.size(), a_section.size())) != 0) {
					continue;
				}
				for (const auto& entry : entries) {
					const auto equals = entry.find(L'=');
					const auto bar = entry.find(L'|');
					if (equals == std::wstring::npos || bar == std::wstring::npos || bar > equals) {
						continue;
					}
					const std::string file = Paths::Narrow(std::wstring_view(entry).substr(0, bar));
					const auto        local = static_cast<RE::FormID>(std::wcstoul(entry.substr(bar + 1, equals - bar - 1).c_str(), nullptr, 16));
					if (const auto id = handler->LookupFormID(local, file)) {
						a_use(id, entry.c_str() + equals + 1);
					}
				}
			}
		}

		// Under correctionsLock.
		void Apply(const Sections& a_sections)
		{
			const auto each = [&](std::wstring_view a_section, const std::function<void(DoorData&, const wchar_t*)>& a_use) {
				ForEachEntry(a_sections, a_section, [&](RE::FormID a_door, const wchar_t* a_value) { a_use(doorData[a_door], a_value); });
			};
			each(L"DoorTurn", [](DoorData& a_door, const wchar_t* a_value) { a_door.turn = std::wcstof(a_value, nullptr); });
			// The older [DoorOpen] and [DoorShift] were made against doors measured by their bounds:
			// the hinge guessed from them, the shift mostly making up for the bounds' depth. Against
			// the measured panel neither means the same, so they are left unread, as is [DoorHinge],
			// the other end of the leaf for a hinge, which a smaller swing angle made unneeded.
			each(L"DoorSwing", [](DoorData& a_door, const wchar_t* a_value) { a_door.swing = std::wcstof(a_value, nullptr); });
			// [DoorLeaves] =towards the middle,further in
			each(L"DoorLeaves", [](DoorData& a_door, const wchar_t* a_value) {
				LeafShift shift;
				if (std::swscanf(a_value, L"%f,%f", &shift.middle, &shift.further) == 2) {
					a_door.leaves = shift;
				}
			});
			// [DoorOffset] =x,y,z
			each(L"DoorOffset", [](DoorData& a_door, const wchar_t* a_value) {
				RE::NiPoint3 shift;
				if (std::swscanf(a_value, L"%f,%f,%f", &shift.x, &shift.y, &shift.z) == 3) {
					a_door.shift = shift;
				}
			});
			// [DoorPortal] =0: the pair's portal switched off.
			each(L"DoorPortal", [](DoorData& a_door, const wchar_t* a_value) { a_door.portalOff = std::wcstol(a_value, nullptr, 10) == 0; });
			for (const auto& [section, setting] : { std::pair{ L"DoorOpensIn", &DoorData::opensInward }, std::pair{ L"DoorAlwaysOpen", &DoorData::alwaysOpen },
					 std::pair{ L"DoorFarPicture", &DoorData::farPicture }, std::pair{ L"DoorHingeSwapped", &DoorData::hingeSwapped } }) {
				each(section, [setting](DoorData& a_door, const wchar_t* a_value) { a_door.*setting = std::wcstol(a_value, nullptr, 10) != 0; });
			}
			const auto parseWindowPos = [](WindowTune& a_w, const wchar_t* a_value) {
				std::swscanf(a_value, L"%f,%f,%f,%f,%f", &a_w.frameX, &a_w.frameY, &a_w.frameZ, &a_w.frameYaw, &a_w.framePitch);
				a_w.framePitch = std::clamp(a_w.framePitch, -60.0f, 60.0f);
			};
			const auto parseWindowEdges = [](WindowTune& a_w, const wchar_t* a_value) {
				std::swscanf(a_value, L"%f,%f,%f,%f", &a_w.leftDelta, &a_w.rightDelta, &a_w.topDelta, &a_w.bottomDelta);
			};
			const auto parseWindowShape = [](WindowTune& a_w, const wchar_t* a_value) {
				int shapeInt = 0;
				if (std::swscanf(a_value, L"%d,%f,%f,%f,%f,%f", &shapeInt, &a_w.topLeftCut, &a_w.topRightCut, &a_w.bottomLeftCut, &a_w.bottomRightCut, &a_w.farClipExtra) >= 1) {
					a_w.shape = static_cast<PortalShape>(std::clamp(shapeInt, 0, 4));
					a_w.topLeftCut = std::clamp(a_w.topLeftCut, 0.0f, 0.95f);
					a_w.topRightCut = std::clamp(a_w.topRightCut, 0.0f, 0.95f);
					a_w.bottomLeftCut = std::clamp(a_w.bottomLeftCut, 0.0f, 0.95f);
					a_w.bottomRightCut = std::clamp(a_w.bottomRightCut, 0.0f, 0.95f);
					a_w.farClipExtra = std::clamp(a_w.farClipExtra, 0.0f, 400.0f);
				}
			};
			const auto parsePoints = [](WindowTune& a_w, const wchar_t* a_value) {
				if (std::swscanf(a_value, L"%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f",
					&a_w.ptU[0], &a_w.ptV[0], &a_w.ptU[1], &a_w.ptV[1], &a_w.ptU[2], &a_w.ptV[2],
					&a_w.ptU[3], &a_w.ptV[3], &a_w.ptU[4], &a_w.ptV[4], &a_w.ptU[5], &a_w.ptV[5],
					&a_w.ptU[6], &a_w.ptV[6]) == 14) {
					for (int i = 0; i < 7; ++i) {
						a_w.ptU[i] = std::clamp(a_w.ptU[i], -1.8f, 1.8f);
						a_w.ptV[i] = std::clamp(a_w.ptV[i], -1.8f, 1.8f);
					}
					a_w.freeformInit = true;
				}
			};
			each(L"DoorWindowPos", [&](DoorData& a_door, const wchar_t* a_value) { parseWindowPos(a_door.window, a_value); });
			each(L"DoorWindowEdges", [&](DoorData& a_door, const wchar_t* a_value) { parseWindowEdges(a_door.window, a_value); });
			each(L"DoorWindowShape", [&](DoorData& a_door, const wchar_t* a_value) { parseWindowShape(a_door.window, a_value); });
			each(L"DoorWindowPoints", [&](DoorData& a_door, const wchar_t* a_value) { parsePoints(a_door.window, a_value); });
			ForEachEntry(a_sections, L"DoorSideWindowPos", [&](RE::FormID a_door, const wchar_t* a_value) { parseWindowPos(sideWindowTunes[a_door], a_value); });
			ForEachEntry(a_sections, L"DoorSideWindowEdges", [&](RE::FormID a_door, const wchar_t* a_value) { parseWindowEdges(sideWindowTunes[a_door], a_value); });
			ForEachEntry(a_sections, L"DoorSideWindowShape", [&](RE::FormID a_door, const wchar_t* a_value) { parseWindowShape(sideWindowTunes[a_door], a_value); });
			ForEachEntry(a_sections, L"DoorSideWindowPoints", [&](RE::FormID a_door, const wchar_t* a_value) { parsePoints(sideWindowTunes[a_door], a_value); });
			each(L"DoorHidden", [](DoorData& a_door, const wchar_t* a_value) {
				auto*             handler = RE::TESDataHandler::GetSingleton();
				std::wstring_view rest(a_value);
				while (!rest.empty()) {
					const auto comma = rest.find(L',');
					const auto token = comma == std::wstring_view::npos ? rest : rest.substr(0, comma);
					rest = comma == std::wstring_view::npos ? std::wstring_view{} : rest.substr(comma + 1);
					const auto bar = token.find(L'|');
					if (bar == std::wstring_view::npos) {
						continue;
					}
					const std::string file = Paths::Narrow(token.substr(0, bar));
					const auto        local = static_cast<RE::FormID>(std::wcstoul(std::wstring(token.substr(bar + 1)).c_str(), nullptr, 16));
					if (const auto id = handler->LookupFormID(local, file); id != 0 && std::ranges::find(a_door.hidden, id) == a_door.hidden.end()) {
						a_door.hidden.push_back(id);
					}
				}
			});
			each(L"DoorProtected", [](DoorData& a_door, const wchar_t* a_value) {
				auto*             handler = RE::TESDataHandler::GetSingleton();
				std::wstring_view rest(a_value);
				while (!rest.empty()) {
					const auto comma = rest.find(L',');
					const auto token = comma == std::wstring_view::npos ? rest : rest.substr(0, comma);
					rest = comma == std::wstring_view::npos ? std::wstring_view{} : rest.substr(comma + 1);
					const auto bar = token.find(L'|');
					if (bar == std::wstring_view::npos) {
						continue;
					}
					const std::string file = Paths::Narrow(token.substr(0, bar));
					const auto        local = static_cast<RE::FormID>(std::wcstoul(std::wstring(token.substr(bar + 1)).c_str(), nullptr, 16));
					if (const auto id = handler->LookupFormID(local, file); id != 0 && std::ranges::find(a_door.protectedObjs, id) == a_door.protectedObjs.end()) {
						a_door.protectedObjs.push_back(id);
					}
				}
			});
		}

		WindowTune MirrorWindowForOtherSide(const WindowTune& a_w)
		{
			WindowTune m = a_w;
			m.frameX = -a_w.frameX;
			m.frameY = -a_w.frameY;
			m.framePitch = -a_w.framePitch;
			m.leftDelta = a_w.rightDelta;
			m.rightDelta = a_w.leftDelta;
			m.topLeftCut = a_w.topRightCut;
			m.topRightCut = a_w.topLeftCut;
			m.bottomLeftCut = a_w.bottomRightCut;
			m.bottomRightCut = a_w.bottomLeftCut;
			for (int i = 0; i < 7; ++i) {
				m.ptU[i] = -a_w.ptU[i];
			}
			return m;
		}

		void LoadCorrections()
		{
			if (std::exchange(correctionsLoaded, true)) {
				return;
			}
			Apply(ReadSections(DefaultsFile()));
			// A door the player tuned takes none of the shipped settings: an entry missing from the
			// tunings means the built-in default (a portal switched back on, a door no longer shifted),
			// not the shipped value. SaveCorrection always writes [DoorPortal], so a tuned door is in
			// the file even when all its settings are the built-in ones.
			const auto tunings = ReadSections(TuningsFile());
			ForEachEntry(tunings, {}, [](RE::FormID a_door, const wchar_t*) {
				doorData.erase(a_door);
				sideWindowTunes.erase(a_door);
			});
			const auto shipped = doorData.size();
			Apply(tunings);
			logger::info("portal: settings loaded for {} door(s) as shipped, {} tuned by the player", shipped, doorData.size() - shipped);
		}

		// Under correctionsLock.
		const DoorData& DataOf(RE::FormID a_door)
		{
			static const DoorData builtIn;
			LoadCorrections();
			const auto it = doorData.find(a_door);
			return it != doorData.end() ? it->second : builtIn;
		}

		template <class T>
		T Get(RE::FormID a_door, T DoorData::* a_setting)
		{
			std::scoped_lock lock(correctionsLock);
			return DataOf(a_door).*a_setting;
		}

		template <class T>
		void Set(RE::FormID a_door, T DoorData::* a_setting, const std::type_identity_t<T>& a_value)
		{
			std::scoped_lock lock(correctionsLock);
			LoadCorrections();
			doorData[a_door].*a_setting = a_value;
		}

		RE::NiTransform TurnAround(float a_radians, const RE::NiPoint3& a_center)
		{
			const float     c = std::cos(a_radians), s = std::sin(a_radians);
			RE::NiTransform turn;
			turn.rotate = RE::NiMatrix3({ c, -s, 0.0f }, { s, c, 0.0f }, { 0.0f, 0.0f, 1.0f });
			turn.translate = a_center - turn.rotate * a_center;
			return turn;
		}
	}

	RE::TESObjectREFR* CorrectionDoor(RE::TESObjectREFR* a_source, RE::TESObjectREFR* a_linked)
	{
		// A persistent street door has no parent cell while the player is indoors (a save loaded
		// there): told by its worldspace, as the manager's Outdoors does. Taken for indoors, the
		// menu stored a door's settings under the pair's other door, where the swing never read them.
		const auto outdoors = [](RE::TESObjectREFR* a_door) {
			auto* cell = a_door->GetParentCell();
			return cell ? !cell->IsInteriorCell() : a_door->GetWorldspace() != nullptr;
		};
		const bool sourceOut = outdoors(a_source);
		const bool linkedOut = outdoors(a_linked);
		return CorrectionDoor(a_source->GetFormID(), sourceOut, a_linked->GetFormID(), linkedOut) == a_source->GetFormID() ? a_source : a_linked;
	}

	RE::FormID CorrectionDoor(RE::FormID a_source, bool a_sourceOutdoors, RE::FormID a_linked, bool a_linkedOutdoors)
	{
		if (a_sourceOutdoors != a_linkedOutdoors) {
			return a_sourceOutdoors ? a_source : a_linked;
		}
		return a_source < a_linked ? a_source : a_linked;
	}

	namespace
	{
		struct Latch
		{
			RE::FormID a, b;  // the pair, lower ID first
			RE::FormID into;  // the door of the space it opens into
		};
		std::mutex         latchLock;
		std::vector<Latch> latches;  // a door or two at a time

		std::vector<Latch>::iterator FindLatch(RE::FormID a_door, RE::FormID a_linked)
		{
			const auto a = std::min(a_door, a_linked), b = std::max(a_door, a_linked);
			return std::ranges::find_if(latches, [&](const Latch& l) { return l.a == a && l.b == b; });
		}
	}

	void LatchSwing(RE::FormID a_door, RE::FormID a_linked, RE::FormID a_into)
	{
		std::scoped_lock lock(latchLock);
		const auto       it = FindLatch(a_door, a_linked);
		if (it != latches.end()) {
			latches.erase(it);
		}
		if (a_into == a_door || a_into == a_linked) {
			latches.push_back({ std::min(a_door, a_linked), std::max(a_door, a_linked), a_into });
		}
	}

	RE::FormID LatchedSwing(RE::FormID a_door, RE::FormID a_linked)
	{
		std::scoped_lock lock(latchLock);
		const auto       it = FindLatch(a_door, a_linked);
		return it != latches.end() ? it->into : 0;
	}

	std::vector<LeafEdge> LeafEdges(RE::TESObjectREFR* a_door)
	{
		std::vector<LeafEdge> edges;
		auto*                 door3D = a_door ? a_door->Get3D() : nullptr;
		if (!door3D || !a_door->GetBaseObject()) {
			return edges;
		}
		std::scoped_lock lock(geometryLock);
		const auto&      geometry = GeometryOf(a_door);
		RE::NiTransform upright;
		upright.rotate = geometry.upright;
		const auto toWorld = ClosedWorld(a_door, door3D) * upright.Invert();
		const float scale = ClosedWorld(a_door, door3D).scale;
		const bool  wideX = !geometry.thinX;
		for (const auto& leaf : geometry.leaves) {
			const float low = wideX ? leaf.box.min.x : leaf.box.min.y;
			const float high = wideX ? leaf.box.max.x : leaf.box.max.y;
			const bool  hingeHigh = leaf.hingeHigh != Flipped(a_door->GetFormID());
			const float hingeEnd = hingeHigh ? high : low;
			const float freeEnd = hingeHigh ? low : high;
			const float thinMiddle = wideX ? 0.5f * (leaf.box.min.y + leaf.box.max.y) : 0.5f * (leaf.box.min.x + leaf.box.max.x);
			const float zMiddle = 0.5f * (leaf.box.min.z + leaf.box.max.z);
			const auto  at = [&](float a_along) {
                return toWorld * (wideX ? RE::NiPoint3{ a_along, thinMiddle, zMiddle } : RE::NiPoint3{ thinMiddle, a_along, zMiddle });
			};
			const float thinHalf = wideX ? 0.5f * (leaf.box.max.y - leaf.box.min.y) : 0.5f * (leaf.box.max.x - leaf.box.min.x);
			edges.push_back({ at(hingeEnd), at(freeEnd), 0.5f * (leaf.box.max.z - leaf.box.min.z) * scale, thinHalf * scale });
		}
		return edges;
	}

	RE::FormID SwingingDoor(RE::FormID a_source, bool a_sourceOutdoors, RE::FormID a_linked, bool a_linkedOutdoors)
	{
		if (const auto latched = LatchedSwing(a_source, a_linked)) {
			return latched;
		}
		const auto key = CorrectionDoor(a_source, a_sourceOutdoors, a_linked, a_linkedOutdoors);
		return OpensInward(key) == (key == a_source) ? a_linked : a_source;
	}

	float Correction(RE::FormID a_door) { return Get(a_door, &DoorData::turn); }
	void  SetCorrection(RE::FormID a_door, float a_degrees) { Set(a_door, &DoorData::turn, a_degrees); }

	void SaveCorrection(RE::FormID a_door, RE::FormID a_other)
	{
		const auto door = [&] { std::scoped_lock lock(correctionsLock); return DataOf(a_door); }();
		const auto key = CorrectionKey(a_door);
		const auto file = TuningsFile();
		const auto wkey = Paths::Widen(key);
		// Not a_kept: the entry is taken out, which leaves the built-in setting.
		const auto write = [&](const wchar_t* a_section, bool a_kept, const std::wstring& a_value) {
			::WritePrivateProfileStringW(a_section, wkey.c_str(), a_kept ? a_value.c_str() : nullptr, file.c_str());
		};
		write(L"DoorTurn", door.turn != 0.0f, std::format(L"{:.2f}", door.turn));
		write(L"DoorSwing", door.swing != kSwingDegrees, std::format(L"{:.0f}", door.swing));
		write(L"DoorLeaves", door.leaves.middle != 0.0f || door.leaves.further != 0.0f, std::format(L"{:.1f},{:.1f}", door.leaves.middle, door.leaves.further));
		const auto& shift = door.shift;
		write(L"DoorOffset", shift.x != 0.0f || shift.y != 0.0f || shift.z != 0.0f, std::format(L"{:.1f},{:.1f},{:.1f}", shift.x, shift.y, shift.z));
		// Written even when on: it keeps the door in the file, so LoadCorrections lets none of the
		// shipped settings back in.
		write(L"DoorPortal", true, door.portalOff ? L"0" : L"1");
		write(L"DoorOpensIn", door.opensInward, L"1");
		write(L"DoorAlwaysOpen", door.alwaysOpen, L"1");
		write(L"DoorFarPicture", door.farPicture, L"1");
		write(L"DoorHingeSwapped", door.hingeSwapped, L"1");

		const auto writeWindow = [&](const std::wstring& a_wkey, const wchar_t* a_posSec, const wchar_t* a_edgeSec, const wchar_t* a_shapeSec, const wchar_t* a_ptsSec, const WindowTune& a_w, bool a_forceClear) {
			const bool hasPos = !a_forceClear && (a_w.frameX != 0.0f || a_w.frameY != 0.0f || a_w.frameZ != 0.0f || a_w.frameYaw != 0.0f || a_w.framePitch != 0.0f);
			const auto posVal = std::format(L"{:.1f},{:.1f},{:.1f},{:.1f},{:.1f}", a_w.frameX, a_w.frameY, a_w.frameZ, a_w.frameYaw, a_w.framePitch);
			::WritePrivateProfileStringW(a_posSec, a_wkey.c_str(), hasPos ? posVal.c_str() : nullptr, file.c_str());

			const bool hasEdges = !a_forceClear && (a_w.leftDelta != 0.0f || a_w.rightDelta != 0.0f || a_w.topDelta != 0.0f || a_w.bottomDelta != 0.0f);
			const auto edgesVal = std::format(L"{:.1f},{:.1f},{:.1f},{:.1f}", a_w.leftDelta, a_w.rightDelta, a_w.topDelta, a_w.bottomDelta);
			::WritePrivateProfileStringW(a_edgeSec, a_wkey.c_str(), hasEdges ? edgesVal.c_str() : nullptr, file.c_str());

			const bool hasShape = !a_forceClear && (a_w.shape != PortalShape::kRectangle || a_w.topLeftCut != 0.0f || a_w.topRightCut != 0.0f ||
			                      a_w.bottomLeftCut != 0.0f || a_w.bottomRightCut != 0.0f || a_w.farClipExtra != 0.0f);
			const auto shapeVal = std::format(L"{},{:.3f},{:.3f},{:.3f},{:.3f},{:.1f}",
				static_cast<int>(a_w.shape), a_w.topLeftCut, a_w.topRightCut, a_w.bottomLeftCut, a_w.bottomRightCut, a_w.farClipExtra);
			::WritePrivateProfileStringW(a_shapeSec, a_wkey.c_str(), hasShape ? shapeVal.c_str() : nullptr, file.c_str());

			const bool hasPts = !a_forceClear && a_w.freeformInit && a_w.shape == PortalShape::kFreeform;
			const auto ptsVal = std::format(L"{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f}",
				a_w.ptU[0], a_w.ptV[0], a_w.ptU[1], a_w.ptV[1], a_w.ptU[2], a_w.ptV[2],
				a_w.ptU[3], a_w.ptV[3], a_w.ptU[4], a_w.ptV[4], a_w.ptU[5], a_w.ptV[5],
				a_w.ptU[6], a_w.ptV[6]);
			::WritePrivateProfileStringW(a_ptsSec, a_wkey.c_str(), hasPts ? ptsVal.c_str() : nullptr, file.c_str());
		};

		writeWindow(wkey, L"DoorWindowPos", L"DoorWindowEdges", L"DoorWindowShape", L"DoorWindowPoints", door.window, false);

		const auto saveSide = [&](RE::FormID a_sideId) {
			const auto swkey = Paths::Widen(CorrectionKey(a_sideId));
			WindowTune sw{};
			bool       hasSide = false;
			{
				std::scoped_lock lock(correctionsLock);
				LoadCorrections();
				if (const auto it = sideWindowTunes.find(a_sideId); it != sideWindowTunes.end()) {
					sw = it->second;
					hasSide = true;
				}
			}
			writeWindow(swkey, L"DoorSideWindowPos", L"DoorSideWindowEdges", L"DoorSideWindowShape", L"DoorSideWindowPoints", sw, !hasSide);
		};
		saveSide(a_door);
		saveSide(a_other);

		std::wstring hiddenVal;
		for (std::size_t i = 0; i < door.hidden.size(); ++i) {
			if (i > 0) {
				hiddenVal += L',';
			}
			hiddenVal += Paths::Widen(CorrectionKey(door.hidden[i]));
		}
		write(L"DoorHidden", !door.hidden.empty(), hiddenVal);

		std::wstring protectedVal;
		for (std::size_t i = 0; i < door.protectedObjs.size(); ++i) {
			if (i > 0) {
				protectedVal += L',';
			}
			protectedVal += Paths::Widen(CorrectionKey(door.protectedObjs[i]));
		}
		write(L"DoorProtected", !door.protectedObjs.empty(), protectedVal);

		logger::info("portal: door {} saved: turned {:.2f} degrees, shift ({:.1f},{:.1f},{:.1f}), window shape={} pitch={:.1f} farClip={:.1f} hidden={} protected={}, opens by {:.0f} degrees{}{}{}{}{}",
			key, door.turn, shift.x, shift.y, shift.z, static_cast<int>(door.window.shape), door.window.framePitch, door.window.farClipExtra, door.hidden.size(), door.protectedObjs.size(), door.swing,
			door.portalOff ? ", portal off" : ", portal on", door.opensInward ? ", opens inward" : "", door.alwaysOpen ? ", always open" : "",
			door.farPicture ? ", picture from afar" : "", door.hingeSwapped ? ", hinged on the other side" : "");
	}

	void ResetAllForDoor(RE::FormID a_door, RE::FormID a_other)
	{
		std::scoped_lock lock(correctionsLock);
		LoadCorrections();
		doorData.erase(a_door);
		sideWindowTunes.erase(a_door);
		sideWindowTunes.erase(a_other);
		logger::info("portal: door {:08X} reset to built-in defaults (unsaved)", a_door);
	}

	void SeedFreeformPoints(WindowTune& a_tune, int a_preset)
	{
		a_tune.freeformInit = true;
		if (a_preset == 1) {
			constexpr float u[7]{ -1.0f, 1.0f, 1.0f, 0.58f, 0.0f, -0.58f, -1.0f };
			constexpr float v[7]{ -1.0f, -1.0f, 0.25f, 0.85f, 1.0f, 0.85f, 0.25f };
			for (int i = 0; i < 7; ++i) {
				a_tune.ptU[i] = u[i];
				a_tune.ptV[i] = v[i];
			}
		} else if (a_preset == 2) {
			constexpr float u[7]{ -1.0f, 1.0f, 1.0f, 0.35f, -0.35f, -1.0f, -1.0f };
			constexpr float v[7]{ -1.0f, -1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f };
			for (int i = 0; i < 7; ++i) {
				a_tune.ptU[i] = u[i];
				a_tune.ptV[i] = v[i];
			}
		} else {
			constexpr float kStep = (2.0f * RE::NI_PI) / 7.0f;
			for (int i = 0; i < 7; ++i) {
				const float theta = -0.5f * RE::NI_PI + (static_cast<float>(i) + 0.5f) * kStep;
				a_tune.ptU[i] = std::cos(theta);
				a_tune.ptV[i] = std::sin(theta);
			}
		}
	}

	WindowTune Window(RE::FormID a_door) { return Get(a_door, &DoorData::window); }
	void       SetWindow(RE::FormID a_door, const WindowTune& a_tune) { Set(a_door, &DoorData::window, a_tune); }

	bool HasSeparateSideWindow(RE::FormID a_source)
	{
		std::scoped_lock lock(correctionsLock);
		LoadCorrections();
		return sideWindowTunes.contains(a_source);
	}

	WindowTune SideWindow(RE::FormID a_source, RE::FormID a_key)
	{
		std::scoped_lock lock(correctionsLock);
		LoadCorrections();
		if (const auto it = sideWindowTunes.find(a_source); it != sideWindowTunes.end()) {
			return it->second;
		}
		const WindowTune shared = DataOf(a_key).window;
		return (a_source == a_key) ? shared : MirrorWindowForOtherSide(shared);
	}

	void SetSeparateSideWindow(RE::FormID a_source, RE::FormID a_key, bool a_separate)
	{
		std::scoped_lock lock(correctionsLock);
		LoadCorrections();
		if (a_separate) {
			if (!sideWindowTunes.contains(a_source)) {
				const WindowTune shared = DataOf(a_key).window;
				sideWindowTunes[a_source] = (a_source == a_key) ? shared : MirrorWindowForOtherSide(shared);
			}
		} else {
			sideWindowTunes.erase(a_source);
		}
	}

	void SetSideWindow(RE::FormID a_source, RE::FormID a_key, const WindowTune& a_tune)
	{
		std::scoped_lock lock(correctionsLock);
		LoadCorrections();
		if (sideWindowTunes.contains(a_source)) {
			sideWindowTunes[a_source] = a_tune;
			return;
		}
		doorData[a_key].window = (a_source == a_key) ? a_tune : MirrorWindowForOtherSide(a_tune);
	}

	WindowTune MirroredOtherSideWindow(RE::FormID a_otherSource, RE::FormID a_key)
	{
		return MirrorWindowForOtherSide(SideWindow(a_otherSource, a_key));
	}

	std::vector<RE::FormID> HiddenObjects(RE::FormID a_door) { return Get(a_door, &DoorData::hidden); }

	void AddHiddenObject(RE::FormID a_door, RE::FormID a_ref)
	{
		if (a_ref == 0) {
			return;
		}
		std::scoped_lock lock(correctionsLock);
		LoadCorrections();
		auto& data = doorData[a_door];
		std::erase(data.protectedObjs, a_ref);
		if (std::ranges::find(data.hidden, a_ref) == data.hidden.end()) {
			data.hidden.push_back(a_ref);
			logger::info("portal: door {:08X} marked object {:08X} hidden", a_door, a_ref);
		}
	}

	void RemoveHiddenObject(RE::FormID a_door, RE::FormID a_ref)
	{
		std::scoped_lock lock(correctionsLock);
		LoadCorrections();
		if (const auto it = doorData.find(a_door); it != doorData.end()) {
			std::erase(it->second.hidden, a_ref);
			logger::info("portal: door {:08X} restored object {:08X}", a_door, a_ref);
		}
	}

	void ClearHiddenObjects(RE::FormID a_door)
	{
		std::scoped_lock lock(correctionsLock);
		LoadCorrections();
		if (const auto it = doorData.find(a_door); it != doorData.end()) {
			it->second.hidden.clear();
		}
		logger::info("portal: door {:08X} cleared all hidden objects", a_door);
	}

	std::vector<RE::FormID> ProtectedObjects(RE::FormID a_door) { return Get(a_door, &DoorData::protectedObjs); }

	void AddProtectedObject(RE::FormID a_door, RE::FormID a_ref)
	{
		if (a_ref == 0) {
			return;
		}
		std::scoped_lock lock(correctionsLock);
		LoadCorrections();
		auto& data = doorData[a_door];
		std::erase(data.hidden, a_ref);
		if (std::ranges::find(data.protectedObjs, a_ref) == data.protectedObjs.end()) {
			data.protectedObjs.push_back(a_ref);
			logger::info("portal: door {:08X} marked object {:08X} protected (occludes portal)", a_door, a_ref);
		}
	}

	void RemoveProtectedObject(RE::FormID a_door, RE::FormID a_ref)
	{
		std::scoped_lock lock(correctionsLock);
		LoadCorrections();
		if (const auto it = doorData.find(a_door); it != doorData.end()) {
			std::erase(it->second.protectedObjs, a_ref);
			logger::info("portal: door {:08X} unprotected object {:08X}", a_door, a_ref);
		}
	}

	void ClearProtectedObjects(RE::FormID a_door)
	{
		std::scoped_lock lock(correctionsLock);
		LoadCorrections();
		if (const auto it = doorData.find(a_door); it != doorData.end()) {
			it->second.protectedObjs.clear();
		}
		logger::info("portal: door {:08X} cleared all protected objects", a_door);
	}

	bool IsAutoCave(RE::TESObjectREFR* a_door) { return IsAutoCaveImpl(a_door); }

	void  SetCaveInsetPercent(float a_percent) { caveInsetPercent = std::clamp(a_percent, 15.0f, 95.0f); }
	float CaveInsetPercent() { return caveInsetPercent; }
	void  SetCaveWidthScale(float a_scale) { caveWidthScale = std::clamp(a_scale, 0.6f, 1.5f); }
	float CaveWidthScale() { return caveWidthScale; }
	void  SetCaveHeightScale(float a_scale) { caveHeightScale = std::clamp(a_scale, 0.6f, 1.5f); }
	float CaveHeightScale() { return caveHeightScale; }

	void InvalidateAutoCaves()
	{
		std::scoped_lock lock(geometryLock);
		autoCaveCache.clear();
	}

	::Render::Doorway::Door BuildDoorwayShape(const Mapping& a_mapping, RE::FormID a_source, RE::FormID a_key, bool a_shut, bool a_cameraInside)
	{
		WindowTune w = SideWindow(a_source, a_key);
		// The merged space is culled by this shape too: cut smaller than the renderer masks, it was
		// missing from the doorway's corners.
		if (!::Render::Backend::ShapesDoorways()) {
			w.shape = PortalShape::kRectangle;
			w.framePitch = 0.0f;
			w.farClipExtra = 0.0f;
		}

		const float fx = w.frameX;
		const float fy = w.frameY;
		const float fz = w.frameZ;
		const float lDelta = w.leftDelta;
		const float rDelta = w.rightDelta;
		const float tlCut = std::clamp(w.topLeftCut, 0.0f, 0.95f);
		const float trCut = std::clamp(w.topRightCut, 0.0f, 0.95f);
		const float blCut = std::clamp(w.bottomLeftCut, 0.0f, 0.95f);
		const float brCut = std::clamp(w.bottomRightCut, 0.0f, 0.95f);

		RE::NiPoint3 baseInward{ a_mapping.inward.x, a_mapping.inward.y, 0.0f };
		baseInward.Unitize();
		RE::NiPoint3 baseRight{ baseInward.y, -baseInward.x, 0.0f };

		// The mask's plane lies a little beyond the door's middle (Render::Doorway::kMargin): a panel
		// shut on it was drawn neither as the player's space nor as the merged one. Shut, the doorway
		// is masked from just behind the panel (the player's door stands in it), or the shut panel was
		// cut away with the space behind it, the sky showing. Not while open: the camera, walking
		// through, came to stand beyond the plane before the crossing, and the room wasn't masked at
		// all.
		const float  clear = a_mapping.halfDepth + static_cast<float>(::Render::Doorway::kMargin) + 1.0f;
		RE::NiPoint3 center = a_mapping.sourceCenter + baseInward * (a_shut ? clear : 0.0f);
		center += baseRight * fx + baseInward * fy + RE::NiPoint3{ 0.0f, 0.0f, fz };

		RE::NiPoint3 inward = baseInward;
		if (w.frameYaw != 0.0f) {
			const float rad = RE::deg_to_rad(w.frameYaw);
			const float c = std::cos(rad), s = std::sin(rad);
			inward = { baseInward.x * c + baseInward.y * s, -baseInward.x * s + baseInward.y * c, 0.0f };
			inward.Unitize();
		}
		const RE::NiPoint3 right{ inward.y, -inward.x, 0.0f };
		RE::NiPoint3       up{ 0.0f, 0.0f, 1.0f };
		if (w.framePitch != 0.0f) {
			const float pr = RE::deg_to_rad(std::clamp(w.framePitch, -60.0f, 60.0f));
			const float pc = std::cos(pr), ps = std::sin(pr);
			const auto  n0 = inward;
			const auto  u0 = up;
			inward = n0 * pc - u0 * ps;
			inward.Unitize();
			up = n0 * ps + u0 * pc;
			up.Unitize();
		}

		const float L = std::max(10.0f, a_mapping.halfWidth + lDelta);
		const float R = std::max(10.0f, a_mapping.halfWidth + rDelta);
		const float B = std::max(10.0f, a_mapping.halfHeight + w.bottomDelta);
		const float T = std::max(10.0f, a_mapping.halfHeight + w.topDelta);

		center += right * (0.5f * (R - L)) + up * (0.5f * (T - B));
		const float halfW = 0.5f * (L + R);
		const float halfH = 0.5f * (T + B);

		::Render::Doorway::Door d;
		d.center = center;
		d.normal = inward;
		d.right = right;
		d.up = up;
		d.halfWidth = halfW;
		d.halfHeight = halfH;
		d.cameraMerged = a_cameraInside;
		d.farClipExtra = std::clamp(w.farClipExtra, 0.0f, 400.0f);
		d.vertexCount = 0;

		const auto addUnique = [&](std::vector<std::pair<float, float>>& a_pts, float u, float v) {
			if (!a_pts.empty()) {
				const auto& last = a_pts.back();
				if (std::hypot(u - last.first, v - last.second) < 1.0f) {
					return;
				}
			}
			a_pts.emplace_back(u, v);
		};

		if (w.shape == PortalShape::kArch) {
			const float aTL = std::clamp(tlCut > 0.0f ? tlCut : 0.42f, 0.05f, 0.95f);
			const float aTR = std::clamp(trCut > 0.0f ? trCut : 0.42f, 0.05f, 0.95f);
			d.vertexCount = 6;
			d.polyU[0] = -halfW;                d.polyV[0] = -halfH;
			d.polyU[1] = halfW;                 d.polyV[1] = -halfH;
			d.polyU[2] = halfW;                 d.polyV[2] = halfH * (1.0f - aTR);
			d.polyU[3] = halfW * (1.0f - aTR);  d.polyV[3] = halfH;
			d.polyU[4] = -halfW * (1.0f - aTL); d.polyV[4] = halfH;
			d.polyU[5] = -halfW;                d.polyV[5] = halfH * (1.0f - aTL);
		} else if (w.shape == PortalShape::kOval) {
			constexpr int   kSides = 7;
			d.vertexCount = kSides;
			constexpr float kStep = (2.0f * RE::NI_PI) / static_cast<float>(kSides);
			for (int i = 0; i < kSides; ++i) {
				const float theta = -0.5f * RE::NI_PI + (static_cast<float>(i) + 0.5f) * kStep;
				d.polyU[i] = halfW * std::cos(theta);
				d.polyV[i] = halfH * std::sin(theta);
			}
		} else if (w.shape == PortalShape::kCustom) {
			const float cBL = std::clamp(blCut, 0.0f, 0.92f);
			const float cBR = std::clamp(brCut, 0.0f, 0.92f);
			const float cTR = std::clamp(trCut, 0.0f, 0.92f);
			const float cTL = std::clamp(tlCut, 0.0f, 0.92f);
			std::vector<std::pair<float, float>> pts;
			pts.reserve(8);
			if (cBL > 0.02f) {
				addUnique(pts, -halfW, -halfH * (1.0f - cBL));
				addUnique(pts, -halfW * (1.0f - cBL), -halfH);
			} else {
				addUnique(pts, -halfW, -halfH);
			}
			if (cBR > 0.02f) {
				addUnique(pts, halfW * (1.0f - cBR), -halfH);
				addUnique(pts, halfW, -halfH * (1.0f - cBR));
			} else {
				addUnique(pts, halfW, -halfH);
			}
			if (cTR > 0.02f) {
				addUnique(pts, halfW, halfH * (1.0f - cTR));
				addUnique(pts, halfW * (1.0f - cTR), halfH);
			} else {
				addUnique(pts, halfW, halfH);
			}
			if (cTL > 0.02f) {
				addUnique(pts, -halfW * (1.0f - cTL), halfH);
				addUnique(pts, -halfW, halfH * (1.0f - cTL));
			} else {
				addUnique(pts, -halfW, halfH);
			}
			while (pts.size() > 3 && std::hypot(pts.back().first - pts.front().first, pts.back().second - pts.front().second) < 1.0f) {
				pts.pop_back();
			}
			if (pts.size() > static_cast<std::size_t>(::Render::Doorway::kMaxEdgePlanes)) {
				const auto        topMidU = 0.5f * (cTL - cTR) * halfW;
				const std::size_t trIdx = pts.size() - 3;
				pts[trIdx] = { topMidU, halfH };
				pts.erase(pts.begin() + static_cast<std::ptrdiff_t>(trIdx + 1));
			}
			if (pts.size() >= 3 && pts.size() <= static_cast<std::size_t>(::Render::Doorway::kMaxEdgePlanes)) {
				d.vertexCount = static_cast<int>(pts.size());
				for (int i = 0; i < d.vertexCount; ++i) {
					d.polyU[i] = pts[static_cast<std::size_t>(i)].first;
					d.polyV[i] = pts[static_cast<std::size_t>(i)].second;
				}
			}
		} else if (w.shape == PortalShape::kFreeform) {
			if (!w.freeformInit) {
				SeedFreeformPoints(w, 0);
			}
			d.hasControlPoints = true;
			std::vector<std::pair<float, float>> pts;
			pts.reserve(7);
			for (int i = 0; i < 7; ++i) {
				const float u = std::clamp(w.ptU[i], -1.8f, 1.8f) * halfW;
				const float v = std::clamp(w.ptV[i], -1.8f, 1.8f) * halfH;
				d.ctrlU[i] = u;
				d.ctrlV[i] = v;
				pts.emplace_back(u, v);
			}
			std::ranges::sort(pts, [](const auto& a, const auto& b) {
				return a.first != b.first ? a.first < b.first : a.second < b.second;
			});
			const auto cross = [](const std::pair<float, float>& o, const std::pair<float, float>& a, const std::pair<float, float>& b) {
				return (a.first - o.first) * (b.second - o.second) - (a.second - o.second) * (b.first - o.first);
			};
			std::vector<std::pair<float, float>> hull;
			hull.reserve(14);
			for (const auto& p : pts) {
				while (hull.size() >= 2 && cross(hull[hull.size() - 2], hull.back(), p) <= 1e-3f) {
					hull.pop_back();
				}
				hull.push_back(p);
			}
			const std::size_t lowerSize = hull.size() + 1;
			for (auto it = pts.rbegin(); it != pts.rend(); ++it) {
				while (hull.size() >= lowerSize && cross(hull[hull.size() - 2], hull.back(), *it) <= 1e-3f) {
					hull.pop_back();
				}
				hull.push_back(*it);
			}
			if (hull.size() > 1) {
				hull.pop_back();
			}
			if (hull.size() >= 3 && hull.size() <= static_cast<std::size_t>(::Render::Doorway::kMaxEdgePlanes)) {
				d.vertexCount = static_cast<int>(hull.size());
				for (int i = 0; i < d.vertexCount; ++i) {
					d.polyU[i] = hull[static_cast<std::size_t>(i)].first;
					d.polyV[i] = hull[static_cast<std::size_t>(i)].second;
				}
			}
		}

		return d;
	}

	namespace
	{
		// The floors' height only counts where none was set by hand, and a height of 0 is none: every door
		// moved sideways or further in before floors were measured has it in the doors files.
		bool FloorsMeet(const DoorData& a_door) { return a_door.shift.z == 0.0f && a_door.floors && a_door.floors->apart; }

		float HeightOf(const DoorData& a_door) { return FloorsMeet(a_door) ? a_door.floors->key - a_door.floors->other : a_door.shift.z; }
	}

	RE::NiPoint3 Shift(RE::FormID a_door)
	{
		std::scoped_lock lock(correctionsLock);
		const auto& door = DataOf(a_door);
		return { door.shift.x, door.shift.y, HeightOf(door) };
	}

	void SetShift(RE::FormID a_door, const RE::NiPoint3& a_shift)
	{
		std::scoped_lock lock(correctionsLock);
		LoadCorrections();
		auto& door = doorData[a_door];
		// The menu hands back what Shift gave it with one of the three changed: a height the floors gave
		// stays theirs.
		door.shift = { a_shift.x, a_shift.y, a_shift.z == HeightOf(door) ? door.shift.z : a_shift.z };
	}

	namespace
	{
		// The floor right in front of a_door above its panel's middle. a_outward: away from the door, on
		// the side one stands on in front of it.
		std::optional<float> FloorAtDoor(RE::TESObjectREFR* a_door, const RE::NiPoint3& a_outward)
		{
			auto* cell = a_door ? a_door->GetParentCell() : nullptr;
			auto* world = (cell && cell->cellState.get() == RE::TESObjectCELL::CellState::kAttached) ? cell->GetbhkWorld() : nullptr;
			if (!world) {
				return std::nullopt;
			}
			const auto  center = Center(a_door);
			const auto  size = Size(a_door);
			const float scale = RE::bhkWorld::GetWorldScale();
			const bool  isCave = IsAutoCaveImpl(a_door);
			const float reach = size.halfHeight + (isCave ? 140.0f : 100.0f);
			// Where one walks: beside the way through a wide portal (the Soul Cairn's) lie other floors.
			const float aside = isCave ? std::min(0.35f * size.halfWidth, 45.0f) : std::min(0.4f * size.halfWidth, 30.0f);
			const float startUp = isCave ? std::min(size.halfHeight * 0.5f, 60.0f) : 0.0f;
			const float depths[3] = { isCave ? 12.0f : 10.0f, isCave ? 24.0f : 16.0f, isCave ? 36.0f : 22.0f };

			std::vector<float> heights;
			for (const float depth : depths) {
				for (const float side : { -aside, 0.0f, aside }) {
					const auto at = center + a_outward * (size.halfDepth + depth) + RE::NiPoint3{ a_outward.y, -a_outward.x, 0.0f } * side;
					// Down through what isn't floor: somebody, a loose thing, a door's leaf standing open.
					float from = startUp;
					for (int hits = 0; hits < 4; ++hits) {
						RE::bhkPickData pick;
						pick.rayInput.from = RE::hkVector4(at.x * scale, at.y * scale, (at.z + from) * scale, 0.0f);
						pick.rayInput.to = RE::hkVector4(at.x * scale, at.y * scale, (at.z - reach) * scale, 0.0f);
						pick.rayInput.filterInfo.SetCollisionLayer(RE::COL_LAYER::kCharController);
						if (!world->PickObject(pick) || !pick.rayOutput.HasHit()) {
							break;
						}
						const auto* hit = pick.rayOutput.rootCollidable;
						const float height = from - (from + reach) * pick.rayOutput.hitFraction;
						auto*       ref = RE::TESHavokUtilities::FindCollidableRef(*hit);
						constexpr std::int8_t kEntity = 1;  // hkpWorldObject::BroadPhaseType; the others have no motion
						if (hit->broadPhaseHandle.type == kEntity && hit->GetOwner<RE::hkpRigidBody>()->motion.type == RE::hkpMotion::MotionType::kFixed && !(ref && ref->GetBaseObject()->Is(RE::FormType::Door)) &&
							hit->GetCollisionLayer() != RE::COL_LAYER::kNonCollidable) {
							heights.push_back(height);
							break;
						}
						from = height - 1.0f;
					}
				}
			}
			if (heights.size() < 5) {
				return std::nullopt;
			}
			std::ranges::nth_element(heights, heights.begin() + heights.size() / 2);
			return heights[heights.size() / 2];
		}
	}

	bool MeetFloors(const Manager::Active& a_portal)
	{
		auto*      source = Door(a_portal.sourceDoor);
		auto*      linked = Door(a_portal.linkedDoor);
		auto*      key = CorrectionDoor(source, linked);
		const auto id = key->GetFormID();
		if (Get(id, &DoorData::floors)) {
			return false;
		}
		Floors measured;
		const bool anyCave = IsAutoCaveImpl(source) || IsAutoCaveImpl(linked);
		if (anyCave) {
			// Auto-caves anchor both frames directly at their ray-measured floorZ inside Compute(),
			// so only mark floors measured without adding a second vertical offset.
			(void)AutoCaveFrame(source);
			(void)AutoCaveFrame(linked);
		} else if (source->GetParentCell()->IsInteriorCell() || linked->GetParentCell()->IsInteriorCell()) {
			const auto mapping = Compute(a_portal);
			const auto onward = mapping.toLinked.rotate * mapping.inward;
			const auto here = FloorAtDoor(source, -mapping.inward);
			const auto there = FloorAtDoor(linked, onward);
			if (here && there) {
				// Less is the measurement's noise and a threshold's height; >220 is an anomalous cliff drop.
				constexpr float kApart = 5.0f;
				constexpr float kMaxDiff = 220.0f;
				const float     diff = std::abs(*here - *there);
				if (diff <= kMaxDiff) {
					measured = { key == source ? *here : *there, key == source ? *there : *here, diff > kApart };
					if (measured.apart) {
						logger::info("portal: doors {:08X} and {:08X} stand in their floors differently ({:.1f} and {:.1f} from the middle); the floors made to meet", a_portal.sourceDoor, a_portal.linkedDoor, *here, *there);
					}
				} else {
					logger::warn("portal: doors {:08X} and {:08X} floor difference too large ({:.1f} units); keeping middle on middle", a_portal.sourceDoor, a_portal.linkedDoor, diff);
				}
			} else {
				logger::info("portal: no floor found in front of door {:08X}; the pair stays middle on middle", (here ? linked : source)->GetFormID());
			}
		}
		Set(id, &DoorData::floors, measured);
		return measured.apart;
	}

	json DescribeFloors(RE::FormID a_key)
	{
		std::scoped_lock lock(correctionsLock);
		const auto& door = DataOf(a_key);
		return door.floors ? json{ { "key", door.floors->key }, { "other", door.floors->other }, { "apart", door.floors->apart }, { "byHand", door.shift.z != 0.0f } } : json();
	}

	RE::NiPoint3 Pivot(RE::TESObjectREFR* a_door, RE::TESObjectREFR* a_linked)
	{
		auto       pivot = Center(a_door);
		const auto key = CorrectionDoor(a_door, a_linked);
		std::scoped_lock lock(correctionsLock);
		const auto& door = DataOf(key->GetFormID());
		if (FloorsMeet(door)) {
			pivot.z += key == a_door ? door.floors->key : door.floors->other;
		}
		return pivot;
	}

	bool PortalOff(RE::FormID a_door) { return Get(a_door, &DoorData::portalOff); }
	void SetPortalOff(RE::FormID a_door, bool a_off) { Set(a_door, &DoorData::portalOff, a_off); }

	namespace
	{
		// A door as its reference places it, by its base object's bounds: the measured panel needs the
		// 3D, and the far door of a pair is mostly unloaded.
		struct Stature
		{
			float high;
			float narrow;  // the smaller of the extents across
			float wide;
			float lower;  // its lower edge, in its cell's coordinates
		};

		Stature StatureOf(const RE::TESObjectREFR* a_door)
		{
			const auto&        bound = a_door->GetBaseObject()->boundData;
			const RE::NiPoint3 min{ static_cast<float>(bound.boundMin.x), static_cast<float>(bound.boundMin.y), static_cast<float>(bound.boundMin.z) };
			const RE::NiPoint3 max{ static_cast<float>(bound.boundMax.x), static_cast<float>(bound.boundMax.y), static_cast<float>(bound.boundMax.z) };
			const float        scale = a_door->GetScale();
			const auto         size = (max - min) * scale;
			const float        extent[3] = { size.x, size.y, size.z };
			// The engine's rotation from the angles (as the reference's 3D gets it): with EulerAnglesToAxesZXY
			// Ilinalta's Deep's tilted trapdoor (00015E11, angles -30.7, -66.1, 308.4) came out standing.
			const RE::NiMatrix3 placed(a_door->GetAngle());
			// The world's up in the model's axes. Some are modelled standing and laid down by the
			// reference (ShipTrapdoor01, 114 x 10 x 104).
			const float up[3] = { std::abs(placed.entry[2][0]), std::abs(placed.entry[2][1]), std::abs(placed.entry[2][2]) };
			const int   axis = up[0] > up[1] ? (up[0] > up[2] ? 0 : 2) : (up[1] > up[2] ? 1 : 2);
			const float across[2] = { extent[(axis + 1) % 3], extent[(axis + 2) % 3] };
			const float middle = a_door->GetPosition().z + (placed * ((min + max) * (0.5f * scale))).z;
			return { extent[axis], std::min(across[0], across[1]), std::max(across[0], across[1]), middle - 0.5f * extent[axis] };
		}
	}

	bool IsClimbed(RE::TESObjectREFR* a_door)
	{
		// A cave mouth's marker is as flat as a trapdoor, whatever the cave is like: 299 of the 309 in
		// Skyrim.esm and the DLCs were taken for one.
		if (IsAutoCaveImpl(a_door)) {
			return false;
		}
		const auto door = StatureOf(a_door);
		// Lying in a floor or ceiling. The bounds also hold the box behind the panel, but in Skyrim.esm
		// that leaves every trapdoor (WinterholdTrapdoor01: 96 x 96 x 33, NorShaftTrapDoor01: 510 x 510
		// x 102) at least twice as long as it is high either way, and every standing door taller than
		// it is deep.
		if (door.high < 0.5f * door.narrow) {
			return true;
		}
		// A ladder. Its hatch may stand too steep to be told (Septimus Signus's outpost: 58 degrees) or
		// be no hatch at all (the well of Fort Greenwall). Over the 1,695 paired doors of a load order
		// ladders are 84 to 121 wide and 3.3 to 5.1 times as tall (one 2.5, under a flat hatch); the
		// narrowest doors as tall for their width are 193 wide (`SOVDoorTallL`).
		if (door.high > 3.0f * door.wide && door.wide < 150.0f) {
			return true;
		}
		// Its far door hangs higher above where people come out than anyone can jump (76 units): used
		// from below it opened and couldn't be walked into (Fort Sungard's sewer hole, 190 up the
		// wall). The others of that load order are under 90.
		const auto* way = a_door->extraList.GetByType<RE::ExtraTeleport>()->teleportData;
		return StatureOf(way->linkedDoor.get().get()).lower - way->position.z > 130.0f;
	}

	Standing StandingOf(RE::TESObjectREFR* a_door)
	{
		RE::NiPointer<RE::NiNode> model;
		RE::BSModelDB::Demand(a_door->GetBaseObject()->As<RE::TESObjectDOOR>()->model.c_str(), model, {});
		if (!model) {
			throw std::runtime_error(std::format("door {:08X}: its model isn't there", a_door->GetFormID()));
		}
		const auto      geometry = Measure(a_door, model.get());
		RE::NiTransform placed, upright;
		placed.rotate = RE::NiMatrix3(a_door->GetAngle());
		placed.translate = a_door->GetPosition();
		placed.scale = a_door->GetScale();
		upright.rotate = geometry.upright;
		const auto& panel = geometry.panel;
		const auto  linked = a_door->extraList.GetByType<RE::ExtraTeleport>()->teleportData->linkedDoor.get();
		return { placed * upright.Invert() * ((panel.min + panel.max) * 0.5f), 0.5f * (panel.max.z - panel.min.z) * placed.scale,
			linked->extraList.GetByType<RE::ExtraTeleport>()->teleportData->position };
	}

	bool OpensInward(RE::FormID a_door) { return Get(a_door, &DoorData::opensInward); }
	void SetOpensInward(RE::FormID a_door, bool a_inward) { Set(a_door, &DoorData::opensInward, a_inward); }

	bool HingeSwapped(RE::FormID a_door) { return Get(a_door, &DoorData::hingeSwapped); }
	void SetHingeSwapped(RE::FormID a_door, bool a_swapped) { Set(a_door, &DoorData::hingeSwapped, a_swapped); }

	bool AlwaysOpen(RE::FormID a_door) { return Get(a_door, &DoorData::alwaysOpen); }
	void SetAlwaysOpen(RE::FormID a_door, bool a_open) { Set(a_door, &DoorData::alwaysOpen, a_open); }

	std::vector<RE::FormID> AlwaysOpenDoors()
	{
		std::scoped_lock lock(correctionsLock);
		LoadCorrections();
		std::vector<RE::FormID> open;
		for (const auto& [id, door] : doorData) {
			if (door.alwaysOpen) {
				open.push_back(id);
			}
		}
		return open;
	}

	bool PictureFromAfar(RE::FormID a_door) { return Get(a_door, &DoorData::farPicture); }
	void SetPictureFromAfar(RE::FormID a_door, bool a_picture) { Set(a_door, &DoorData::farPicture, a_picture); }

	float SwingDegrees(RE::FormID a_door) { return Get(a_door, &DoorData::swing); }
	void  SetSwingDegrees(RE::FormID a_door, float a_degrees) { Set(a_door, &DoorData::swing, a_degrees); }

	LeafShift LeavesShifted(RE::FormID a_door) { return Get(a_door, &DoorData::leaves); }
	void      SetLeavesShifted(RE::FormID a_door, const LeafShift& a_shift) { Set(a_door, &DoorData::leaves, a_shift); }

	Mapping Compute(const Manager::Active& a_portal)
	{
		// The source door's teleport marker is where you appear inside and which way you face; the
		// linked door's marker is where you appear outside, facing away from the door.
		const auto yawOf = [](RE::TESObjectREFR* a_door) {
			auto* teleport = a_door->extraList.GetByType<RE::ExtraTeleport>();
			if (!teleport || !teleport->teleportData) {
				throw std::runtime_error(std::format("door {:08X} has no teleport marker", a_door->GetFormID()));
			}
			return teleport->teleportData->rotation.z;
		};
		// A doorway is mapped square onto the other: each door's facing is its panel's normal, the
		// marker only picks which of its two sides. Markers aren't always square to their door: the one
		// inside Solitude's gate faces 48 degrees up the street, and the outside was shown that much
		// turned; the Smelter Overseer's House's street door 17, Whiterun's shops 4 to 11, turned back
		// by hand before. (The door meshes' own rotations can't be used for this: the meshes aren't
		// placed consistently.)
		const auto facing = [](RE::TESObjectREFR* a_door, float a_markerYaw) {
			const auto corners = Corners(a_door);
			bool       thinX;
			{
				std::scoped_lock lock(geometryLock);
				thinX = GeometryOf(a_door).thinX;
			}
			const auto  normal = corners[thinX ? 1 : 2] - corners[0];
			const float yaw = std::atan2(normal.x, normal.y);
			return std::cos(yaw - a_markerYaw) >= 0.0f ? yaw : yaw + RE::NI_PI;
		};
		// A frame whose local +y is the heading `a_yaw` (Skyrim: forward = (sin, cos)), +z up.
		const auto frame = [](float a_yaw, const RE::NiPoint3& a_origin) {
			const float     s = std::sin(a_yaw), c = std::cos(a_yaw);
			RE::NiTransform t;
			t.rotate = RE::NiMatrix3({ c, s, 0.0f }, { -s, c, 0.0f }, { 0.0f, 0.0f, 1.0f });
			t.translate = a_origin;
			return t;
		};
		auto*       source = Door(a_portal.sourceDoor);
		auto*       linked = Door(a_portal.linkedDoor);
		const auto  caveSrc = AutoCaveFrame(source);
		const auto  caveLnk = AutoCaveFrame(linked);
		// Outside: walking into the source door = facing opposite to how you come out of it.
		const float inYaw = caveSrc ? caveSrc->outYaw + RE::NI_PI : facing(source, yawOf(linked) + RE::NI_PI);
		const float outYaw = caveLnk ? caveLnk->outYaw : facing(linked, yawOf(source));
		// For auto-caves, anchor both frames at exact floor height so differing rock arch heights
		// never produce a vertical step or sky-blue gap under the floor.
		const auto floorAnchor = [](RE::TESObjectREFR* a_door, const std::optional<AutoCaveBox>& a_cave) {
			if (a_cave) {
				return RE::NiPoint3{ a_cave->center.x, a_cave->center.y, a_cave->floorZ };
			}
			const auto c = Center(a_door);
			return RE::NiPoint3{ c.x, c.y, c.z - Size(a_door).halfHeight };
		};
		const auto  outside = (caveSrc || caveLnk) ? frame(inYaw, floorAnchor(source, caveSrc)) : frame(inYaw, Center(source));
		const auto  inside = (caveSrc || caveLnk) ? frame(outYaw, floorAnchor(linked, caveLnk)) : frame(outYaw, Center(linked));

		// A gate's two doors can be one mesh placed at different sizes: Whiterun's is 10% larger on
		// the city side. Seen through either, the other side's gateway didn't fill the one it was seen
		// in (its arch lower, its threshold higher). Mapped scaled by their ratio around the doorway,
		// the two gateways are one: the camera behind stands that much nearer (or further from) the
		// far gate, which looks the same as that side drawn larger. A street seen from a room is
		// scaled where it is merged instead (PlacementOf). Only one mesh (by its model: the two sides'
		// base doors can be two forms): two different gates'
		// heights say nothing about their scale, and a scaled mapping also moves where the player
		// and the people walking through come out. Within 1% it is the measurement's noise.
		RE::NiTransform grow;
		const auto modelOf = [](RE::TESObjectREFR* a_door) { return a_door->GetBaseObject()->As<RE::TESModel>()->GetModel(); };
		if (!caveSrc && !caveLnk && !source->GetParentCell()->IsInteriorCell() && !linked->GetParentCell()->IsInteriorCell() && _stricmp(modelOf(source), modelOf(linked)) == 0) {
			const float ratio = Size(linked).halfHeight / Size(source).halfHeight;
			if (std::abs(ratio - 1.0f) > 0.01f) {
				grow.scale = ratio;
			}
		}
		Mapping mapping;
		mapping.toLinked = inside * grow * outside.Invert();
		mapping.sourceCenter = Center(source);
		mapping.inward = { std::sin(inYaw), std::cos(inYaw), 0.0f };
		// The hand correction turns the inside around its own door: seen from the door that holds
		// it, the other side's picture turns; from the other side, the way back turns the opposite way.
		auto* key = CorrectionDoor(source, linked);
		if (const float degrees = Correction(key->GetFormID()); degrees != 0.0f) {
			const float turn = RE::deg_to_rad(degrees);
			if (key == source) {
				mapping.toLinked = TurnAround(turn, Center(linked)) * mapping.toLinked;
			} else {
				mapping.toLinked = mapping.toLinked * TurnAround(-turn, Center(source));
			}
		}
		// The shift moves the inside's picture in the key door's space (from there, toLinked reads
		// a point d further back; the way back adds d again).
		if (const auto shift = Shift(key->GetFormID()); shift.x != 0.0f || shift.y != 0.0f || shift.z != 0.0f) {
			const float  yaw = key == source ? inYaw : outYaw + RE::NI_PI;  // walking into the key door
			const RE::NiPoint3 in{ std::sin(yaw), std::cos(yaw), 0.0f };
			const RE::NiPoint3 right{ in.y, -in.x, 0.0f };
			RE::NiTransform move;
			move.translate = right * shift.x + in * shift.y + RE::NiPoint3{ 0.0f, 0.0f, shift.z };
			if (key == source) {
				mapping.toLinked = mapping.toLinked * move.Invert();
			} else {
				mapping.toLinked = move * mapping.toLinked;
			}
		}
		// Read off the mapping itself (where heading 0 ends up), so a walker arrives facing the way
		// the doorway showed: kept as a sum next to it, a hand correction turned the two apart by
		// twice its angle.
		const auto ahead = mapping.toLinked.rotate * RE::NiPoint3{ 0.0f, 1.0f, 0.0f };
		mapping.yawDelta = std::atan2(ahead.x, ahead.y);
		const auto size = Size(source);
		mapping.halfWidth = size.halfWidth;
		mapping.halfDepth = size.halfDepth;
		mapping.halfHeight = size.halfHeight;
		return mapping;
	}

	std::optional<Mapping> TryCompute(const Manager::Active& a_portal)
	{
		const auto has3D = [](RE::FormID a_id) {
			auto* door = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_id);
			return door && door->Get3D();
		};
		if (!has3D(a_portal.sourceDoor) || !has3D(a_portal.linkedDoor)) {
			return std::nullopt;
		}
		return Compute(a_portal);
	}

	At Locate(const Mapping& a_mapping, const RE::NiPoint3& a_point)
	{
		const auto offset = a_point - a_mapping.sourceCenter;
		return { offset.x * a_mapping.inward.x + offset.y * a_mapping.inward.y, offset.x * a_mapping.inward.y - offset.y * a_mapping.inward.x, offset.z + a_mapping.halfHeight };
	}

	bool InOpening(const Mapping& a_mapping, const At& a_at)
	{
		return std::abs(a_at.side) < a_mapping.halfWidth && a_at.up > -8.0f && a_at.up < 2.0f * a_mapping.halfHeight;
	}

	void MatchHinges(const Manager::Active& a_portal)
	{
		auto* source = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_portal.sourceDoor);
		auto* linked = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_portal.linkedDoor);
		if (!source || !source->Get3D() || !linked || !linked->Get3D()) {
			return;  // a door still loading
		}
		Compare(source, source->Get3D(), linked, linked->Get3D());
		Mirror(source, source->Get3D());
		Mirror(linked, linked->Get3D());
	}

	std::size_t MirroredDoors()
	{
		std::scoped_lock lock(geometryLock);
		return mirroredDoors.size();
	}

	RE::NiPointer<RE::TESObjectREFR> DoorwayTo(RE::TESObjectREFR* a_door)
	{
		auto* base = a_door->GetBaseObject()->As<RE::TESObjectDOOR>();
		// A marker door is no doorway: unseen, used by scripts (Riften's prison marker, which takes
		// an arrested player to the jail). Its portal stood in the open street, next to the keep.
		if (base->IsMarker()) {
			return nullptr;
		}
		// Nor is an automatic door (a cave mouth): nobody uses it, the engine sends the player
		// through from a distance (ENGINE.md, Doors). Taken for a seamless door, its activation
		// was swallowed as a use, and the Mist menu the engine had opened for the trip stayed open
		// over the HUD and every other menu.
		if (base->flags.any(RE::TESObjectDOOR::Flag::kAutomatic) && !Manager::SeamlessCaves()) {
			return nullptr;
		}
		auto* teleport = a_door->extraList.GetByType<RE::ExtraTeleport>();
		auto  linked = teleport && teleport->teleportData ? teleport->teleportData->linkedDoor.get() : nullptr;
		if (!linked) {
			return nullptr;
		}
		// A door that leads one way only (its far door takes nobody back) has no marker to map the far
		// doorway by. Left to the engine, as without the mod: every door pair after this is taken to
		// have both markers.
		auto* back = linked->extraList.GetByType<RE::ExtraTeleport>();
		if (!back || !back->teleportData) {
			return nullptr;
		}
		return linked;
	}

	namespace
	{
		// A reference's 3D as the engine has just built it (TESObjectREFR::Load3D), mostly on one of the
		// threads loading them: nobody has seen it yet. Mirrored later, when its door opens (the far
		// door is loaded by then), its handle jumped across the door in front of the player.
		struct Clone3DHook
		{
			static RE::NiAVObject* Thunk(RE::TESObjectDOOR* a_base, RE::TESObjectREFR* a_door)
			{
				auto* root = func(a_base, a_door);
				if (!root || !a_door || !Manager::Enabled()) {
					return root;
				}
				const auto linked = DoorwayTo(a_door);
				if (!linked || IsClimbed(a_door) || IsClimbed(linked.get()) || PortalOff(a_door->GetFormID()) || PortalOff(linked->GetFormID())) {
					return root;
				}
				// Held by nobody yet (its count is 0): the first to let go of it here would delete it.
				root->IncRefCount();
				Compare(a_door, root, linked.get(), nullptr);
				Mirror(a_door, root);
				_InterlockedDecrement(reinterpret_cast<volatile long*>(&root->_refCount));
				return root;
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};
	}

	void InstallCloneHook()
	{
		REL::Relocation<std::uintptr_t> vtable{ RE::VTABLE_TESObjectDOOR[0] };
		Hooks::RequireVfunc(vtable.address(), 0x4A, REL::RelocationID(17532, 17934), "portal: a door's 3D");
		Hooks::RedirectVfunc(Clone3DHook::func, vtable.address(), 0x4A, Clone3DHook::Thunk);
	}

	namespace
	{
		// One door can be held open twice at once: as the portal door of the space the player is in
		// and as the door they just came out of (Travel). Its original collision is recorded by the
		// first opener and restored when the last one lets go.
		struct Shared
		{
			int                                                                  opens = 0;
			int                                                                  hides = 0;
			int                                                                  passables = 0;
			int                                                                  walkables = 0;  // openers not solid (OpenState::solid)
			std::vector<std::pair<RE::NiPointer<RE::NiAVObject>, RE::COL_LAYER>> layers;
			std::vector<RE::NiPointer<RE::BSGeometry>>                           hiddenShapes;
			std::vector<RE::NiPointer<RE::BSGeometry>>                           behindShapes;
			// Taken out of the Havok world while the door is passable (HideBodies), and the 3D they
			// belong to: put back only into that.
			std::vector<RE::NiPointer<RE::bhkWorldObject>>                       removedBodies;
			RE::NiPointer<RE::NiAVObject>                                        bodiesOf;
			// The 3D all of the above was done to (see Rebuilt).
			RE::NiPointer<RE::NiAVObject>                                        root;
		};

		// The layer change alone didn't stop a city gate: Whiterun's gate kept the player 25 units
		// short of its doorway (in first person often just short enough for the crossing, which needs
		// the camera at the picture, not to happen), and it stopped rays as well.
		void HideBodies(RE::NiAVObject* a_door3D, Shared& a_shared)
		{
			a_shared.bodiesOf.reset(a_door3D);
			RE::BSVisit::TraverseScenegraphObjects(a_door3D, [&](RE::NiAVObject* a_object) {
				auto* collision = a_object->collisionObject ? a_object->collisionObject->AsBhkNiCollisionObject() : nullptr;
				if (collision && collision->body && collision->body->GetWorld1()) {
					a_shared.removedBodies.emplace_back(collision->body);
					collision->body->RemoveFromCurrentWorld();
				}
				return RE::BSVisit::BSVisitControl::kContinue;
			});
		}

		void PutBack(RE::TESObjectREFR* a_door, const RE::NiAVObject* a_bodiesOf, const std::vector<RE::NiPointer<RE::bhkWorldObject>>& a_bodies)
		{
			auto* cell = a_door ? a_door->GetParentCell() : nullptr;
			auto* world = cell ? cell->GetbhkWorld() : nullptr;
			// Only into the 3D they came from, still standing in an attached cell: a cell let go in the
			// meantime has taken its world apart, and a reloaded door has bodies of its own.
			if (world && a_door->Get3D() == a_bodiesOf && cell->cellState.get() == RE::TESObjectCELL::CellState::kAttached) {
				for (auto& body : a_bodies) {
					if (!body->GetWorld1()) {
						body->MoveToWorld(world);
					}
				}
			}
		}

		// Bodies of passable doors across a load of a save (HoldBodiesForLoad).
		struct HeldForLoad
		{
			RE::FormID                                       door;
			RE::NiPointer<RE::NiAVObject>                    root;
			std::vector<RE::NiPointer<RE::bhkWorldObject>>   bodies;
		};
		std::vector<HeldForLoad> heldForLoad;

		void ShowBodies(RE::TESObjectREFR* a_door, Shared& a_shared)
		{
			PutBack(a_door, a_shared.bodiesOf.get(), a_shared.removedBodies);
			a_shared.removedBodies.clear();
			a_shared.bodiesOf.reset();
		}
		std::unordered_map<RE::FormID, Shared> openDoors;

		// What stands behind the panel only to hide the void there would now block the view through
		// the doorway; it went round with the panel when that was swung as a whole.
		void CullBehindPanel(RE::TESObjectREFR* a_door, Shared& a_shared)
		{
			for (auto& shape : BehindPanel(a_door)) {
				if (!shape->GetAppCulled()) {
					Pristine::Hide(shape.get());
					a_shared.behindShapes.push_back(shape);
				}
			}
		}

		void MakeWalkable(RE::TESObjectREFR* a_door, RE::NiAVObject* a_door3D, Shared& a_shared)
		{
			RE::BSVisit::TraverseScenegraphObjects(a_door3D, [&](RE::NiAVObject* a_object) {
				if (a_object->collisionObject) {
					const auto layer = a_object->GetCollisionLayer();
					if (layer != RE::COL_LAYER::kUnidentified && layer != RE::COL_LAYER::kNonCollidable) {
						a_shared.layers.emplace_back(RE::NiPointer<RE::NiAVObject>(a_object), layer);
						a_object->SetCollisionLayer(RE::COL_LAYER::kNonCollidable);
						Pristine::LayerChanged(a_object, layer);
					} else {
						logger::info("portal: door {:08X}: collision on '{}' left as it is (layer {})", a_door->GetFormID(), a_object->name.c_str(), static_cast<int>(layer));
					}
				}
				return RE::BSVisit::BSVisitControl::kContinue;
			});
		}

		// The leaves only: a frame in the door's mesh fills the wall around the panel (Riften's
		// RiftenRWDoorLoad01), and the other door's frame, standing in the same place, is drawn only
		// beyond the door plane and within the panel's rectangle. Hidden too, the doorway was a hole
		// in the wall wider than the opening. Culling a node alone left the panel on screen while
		// merged; the shapes are culled one by one, as for the player's body (CameraLimit).
		void HideShapes(RE::TESObjectREFR* a_door, Shared& a_shared)
		{
			std::scoped_lock lock(geometryLock);
			for (const auto& leaf : GeometryOf(a_door).leaves) {
				RE::BSVisit::TraverseScenegraphGeometries(leaf.node.get(), [&](RE::BSGeometry* a_shape) {
					if (!a_shape->GetAppCulled()) {
						Pristine::Hide(a_shape);
						a_shared.hiddenShapes.emplace_back(a_shape);
					}
					return RE::BSVisit::BSVisitControl::kContinue;
				});
			}
		}

		// The engine built the door's 3D anew while it was held open (disabled and enabled by a
		// script, its cell's 3D reloaded): the new panel stood in the doorway, drawn and solid, while
		// every opener took the door for open. What they asked for is done to the new 3D; the
		// recorded shapes and bodies were the old one's and went with it.
		void Rebuilt(RE::TESObjectREFR* a_door, RE::NiAVObject* a_door3D, Shared& a_shared)
		{
			// The old 3D may live on as what the next door of its model is copied from (Pristine).
			for (auto& shape : a_shared.behindShapes) {
				Pristine::Show(shape.get());
			}
			for (auto& shape : a_shared.hiddenShapes) {
				Pristine::Show(shape.get());
			}
			for (auto& [object, layer] : a_shared.layers) {
				object->SetCollisionLayer(layer);
				Pristine::LayerBack(object.get());
			}
			a_shared.behindShapes.clear();
			a_shared.layers.clear();
			a_shared.hiddenShapes.clear();
			a_shared.removedBodies.clear();
			a_shared.bodiesOf.reset();
			a_shared.root.reset(a_door3D);
			CullBehindPanel(a_door, a_shared);
			if (a_shared.walkables > 0) {
				MakeWalkable(a_door, a_door3D, a_shared);
			}
			if (a_shared.hides > 0) {
				HideShapes(a_door, a_shared);
			}
			if (a_shared.passables > 0) {
				HideBodies(a_door3D, a_shared);
			}
			logger::info("portal: door {:08X}'s 3D was rebuilt while open: opened again", a_door->GetFormID());
		}

	}

	bool IsOpen(RE::FormID a_door)
	{
		return openDoors.contains(a_door);
	}

	bool IsSwung(RE::FormID a_door)
	{
		std::scoped_lock lock(geometryLock);
		return swungDoors.contains(a_door);
	}

	std::uint32_t HiddenByNoOpener(RE::TESObjectREFR* a_door)
	{
		const auto    open = openDoors.find(a_door->GetFormID());
		std::uint32_t count = 0;
		RE::BSVisit::TraverseScenegraphGeometries(a_door->Get3D(), [&](RE::BSGeometry* a_shape) {
			const auto ours = [&](const std::vector<RE::NiPointer<RE::BSGeometry>>& a_list) { return std::ranges::contains(a_list, a_shape, &RE::NiPointer<RE::BSGeometry>::get); };
			// The engine hides a mesh's markers for the editor itself (cage doors, Dwarven doors), and what
			// has no shader is never drawn.
			const bool drawn = a_shape->GetGeometryRuntimeData().shaderProperty && !std::string_view(a_shape->name.c_str()).starts_with("EditorMarker");
			if (a_shape->GetAppCulled() && drawn && (open == openDoors.end() || (!ours(open->second.hiddenShapes) && !ours(open->second.behindShapes)))) {
				++count;
			}
			return RE::BSVisit::BSVisitControl::kContinue;
		});
		return count;
	}

	bool BodiesHidden(RE::FormID a_door)
	{
		const auto it = openDoors.find(a_door);
		return it != openDoors.end() && !it->second.removedBodies.empty();
	}

	// TESObjectDOOR::GetActivateText (vfunc 0x4C, ID 17923) builds the "Open <destination>" prompt
	// for a door reference (the second argument, not the activator CommonLib names it). A seamless
	// door doesn't take the player anywhere, so its prompt names the door, as a door that doesn't
	// load does ("Open Door", [Portals] bPromptNamesDoor); it says "Close" for one the player
	// opened (using it shuts it, Manager's door use), and is left empty for a door a portal holds
	// open.
	struct ActivateTextHook
	{
		static inline std::uint32_t calls = 0;
		static inline bool          nameDoor = true;
		static bool                 Thunk(RE::TESObjectDOOR* a_door, RE::TESObjectREFR* a_ref, RE::BSString& a_text)
		{
			++calls;
			const auto prompt = Manager::Prompt(a_ref->GetFormID());
			if (prompt == Manager::DoorPrompt::kNone) {
				a_text = "";
				return false;
			}
			const bool result = func(a_door, a_ref, a_text);
			if (!result || prompt == Manager::DoorPrompt::kEngine || (prompt == Manager::DoorPrompt::kOpen && !nameDoor)) {
				return result;
			}
			// The engine's text is "<verb>\n<destination>", with "\n<lock level>" after it for a
			// locked door (the format strings ID 17923 passes).
			const std::string text = a_text.c_str();
			const auto        verbEnd = text.find('\n');
			const auto        nameEnd = text.find('\n', verbEnd + 1);
			std::string       verb = text.substr(0, verbEnd);
			auto*             settings = RE::GameSettingCollection::GetSingleton();
			if (prompt == Manager::DoorPrompt::kClose && verb == settings->GetSetting("sOpen")->GetString()) {
				verb = settings->GetSetting("sClose")->GetString();
			}
			const std::string name = nameDoor ? a_ref->GetDisplayFullName() : text.substr(verbEnd + 1, nameEnd - verbEnd - 1);
			a_text = (verb + '\n' + name + (nameEnd == std::string::npos ? "" : text.substr(nameEnd))).c_str();
			return result;
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// The HUD asks for a target's text only when the crosshair's target changes: the engine's
	// crosshair update (ID 40620) sets shouldUpdateCrosshair then. A seamless door's prompt also
	// changes under the crosshair (used, shut by itself, standing open), so it is asked again then.
	// Clearing the prompt of a door standing open needs more: the text hook alone left it on the
	// HUD (measured: "Open Riverwood Trader" with the crosshair on a hidden, open door), so the HUD
	// is also told, the way the engine tells it when the crosshair leaves an object.
	std::uint32_t UpdatePrompt()
	{
		static RE::FormID         shownTarget = 0;
		static Manager::DoorPrompt shownPrompt = Manager::DoorPrompt::kEngine;
		auto*                     pick = RE::CrosshairPickData::GetSingleton();
		const auto                target = pick ? pick->GetActiveTarget().get() : nullptr;
		const RE::FormID          id = target ? target->GetFormID() : 0;
		const auto                prompt = target ? Manager::Prompt(id) : Manager::DoorPrompt::kEngine;
		if (target && id == shownTarget && prompt != shownPrompt) {
			RE::PlayerCharacter::GetSingleton()->GetPlayerRuntimeData().playerFlags.shouldUpdateCrosshair = true;
		}
		shownTarget = id;
		shownPrompt = prompt;
		if (prompt == Manager::DoorPrompt::kNone) {
			auto* ui = RE::UI::GetSingleton();
			auto  menu = ui ? ui->GetMenu(RE::HUDMenu::MENU_NAME) : nullptr;
			if (menu && menu->uiMovie) {
				RE::GFxValue text;
				if (menu->uiMovie->GetVariable(&text, "_root.HUDMovieBaseInstance.RolloverText.text") && text.IsString() && text.GetString()[0] != 0) {
					const RE::GFxValue args[2]{ false, "" };
					menu->uiMovie->Invoke("_root.HUDMovieBaseInstance.SetCrosshairTarget", nullptr, args, 2);
				}
			}
		}
		return ActivateTextHook::calls;
	}

	void InstallPromptHook(bool a_nameDoor)
	{
		ActivateTextHook::nameDoor = a_nameDoor;
		REL::Relocation<std::uintptr_t> vtable{ RE::VTABLE_TESObjectDOOR[0] };
		Hooks::RedirectVfunc(ActivateTextHook::func, vtable.address(), 0x4C, ActivateTextHook::Thunk);
	}

	void Open(RE::TESObjectREFR* a_door, OpenState& a_state, bool a_hide, bool a_passable, bool a_solid)
	{
		auto* door3D = a_door ? a_door->Get3D() : nullptr;
		if (!door3D) {
			return;
		}
		if (const auto open = openDoors.find(a_door->GetFormID()); open != openDoors.end() && open->second.root.get() != door3D) {
			Rebuilt(a_door, door3D, open->second);
		}
		if (a_state.door == a_door->GetFormID() && a_state.hidden == a_hide && a_state.passable == a_passable && a_state.solid == a_solid) {
			return;
		}
		Close(a_state);
		a_state.door = a_door->GetFormID();
		a_state.solid = a_solid;
		auto& shared = openDoors[a_state.door];
		if (shared.opens++ == 0) {
			shared.root.reset(door3D);
			CullBehindPanel(a_door, shared);
		}
		if (!a_solid && shared.walkables++ == 0) {
			// The doorway can be walked through. Using the door is the manager's (DoorActivateHook):
			// shut it, or nothing, never the ordinary transition with its loading screen.
			MakeWalkable(a_door, door3D, shared);
		}
		if (a_hide) {
			if (shared.hides++ == 0) {
				HideShapes(a_door, shared);
			}
			a_state.hidden = true;
		}
		if (a_passable) {
			if (shared.passables++ == 0) {
				HideBodies(door3D, shared);
			}
			a_state.passable = true;
		}
		logger::info("portal: door {:08X} open ({} collision objects, {} shape(s) behind the panel off, {} opener(s){}{})", a_state.door, shared.layers.size(), shared.behindShapes.size(), shared.opens, a_hide ? ", hidden" : "",
			a_passable ? std::format(", passable: {} bodies out", shared.removedBodies.size()) : "");
	}

	void HoldBodiesForLoad()
	{
		for (auto& [door, shared] : openDoors) {
			if (!shared.removedBodies.empty()) {
				heldForLoad.push_back({ door, shared.bodiesOf, std::exchange(shared.removedBodies, {}) });
			}
		}
	}

	void PutBodiesBackAfterLoad()
	{
		for (auto& held : heldForLoad) {
			auto* door = RE::TESForm::LookupByID<RE::TESObjectREFR>(held.door);
			PutBack(door, held.root.get(), held.bodies);
		}
		heldForLoad.clear();
	}

	void Close(OpenState& a_state)
	{
		const auto it = a_state.door ? openDoors.find(a_state.door) : openDoors.end();
		if (it != openDoors.end()) {
			auto& shared = it->second;
			auto* door = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_state.door);
			if (a_state.hidden && --shared.hides == 0) {
				for (auto& shape : shared.hiddenShapes) {
					Pristine::Show(shape.get());
				}
				shared.hiddenShapes.clear();
			}
			if (a_state.passable && --shared.passables == 0) {
				ShowBodies(door, shared);
			}
			if (!a_state.solid && --shared.walkables == 0) {
				for (auto& [object, layer] : shared.layers) {
					object->SetCollisionLayer(layer);
					Pristine::LayerBack(object.get());
				}
				shared.layers.clear();
			}
			if (--shared.opens == 0) {
				for (auto& shape : shared.behindShapes) {
					Pristine::Show(shape.get());
				}
				openDoors.erase(it);
			}
		}
		a_state = {};
	}
}