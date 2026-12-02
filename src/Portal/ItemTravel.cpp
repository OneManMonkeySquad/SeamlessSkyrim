#include "Portal/ItemTravel.h"

#include "Portal/Havok.h"
#include "Portal/Pristine.h"
#include "Portal/RemoteCell.h"
#include "Probe.h"

namespace
{
	using namespace Portal;
	using Flag = RE::bhkNiCollisionObject::Flag;

	// Slower than this through the doorway, a thing is left to its own world: it would hang in the
	// passage, where nothing but its own speed moves it.
	constexpr float kMinSpeed = 15.0f;
	// How far beyond the door plane the player's world still counts as the doorway (a thing held
	// out through it at arm's length).
	constexpr float kReach = 300.0f;
	constexpr float kMaxRadius = 60.0f;
	// A thing is taken where it will be two frames on: a fast one covers more than the passage's
	// length in a frame, and hit what closes the doorway before it was looked at.
	constexpr float kLookAhead = 1.0f / 30.0f;
	// A thing that changed sides is listed with its new space's shapes at the next listing
	// (Manager::RefreshMergedShapes), a frame later: masked as its old space's meanwhile, it was
	// cut away whole for that frame.
	constexpr int   kUnmaskedFrames = 4;
	// Things a moving one comes this close to in the merged space are shown moving as well.
	constexpr float kNeighbourhood = 120.0f;

	struct Thing
	{
		RE::ObjectRefHandle             ref;
		RE::NiPointer<RE::NiAVObject>   root;
		RE::NiPointer<RE::NiAVObject>   node;  // carries the body's collision object
		RE::NiPointer<RE::bhkRigidBody> body;
		float                           radius = 0.0f;

		[[nodiscard]] RE::bhkNiCollisionObject* Collision() const { return netimmerse_cast<RE::bhkNiCollisionObject*>(node->collisionObject.get()); }
	};

	bool Loose(const RE::hkpRigidBody* a_rigid)
	{
		switch (a_rigid->motion.type.get()) {
		case RE::hkpMotion::MotionType::kDynamic:
		case RE::hkpMotion::MotionType::kSphereInertia:
		case RE::hkpMotion::MotionType::kBoxInertia:
		case RE::hkpMotion::MotionType::kThinBoxInertia:
			return true;
		default:
			return false;
		}
	}

	// Only what is one rigid piece: the passage moves a thing as a whole. Not people (NpcTravel),
	// nor arrows in flight (their own kind of reference).
	std::optional<Thing> ThingOf(RE::TESObjectREFR* a_ref)
	{
		auto* base = a_ref->GetBaseObject();
		auto* root = a_ref->Get3D();
		if (!root || !base || a_ref->GetFormType() != RE::FormType::Reference || a_ref->IsDisabled() || a_ref->IsDeleted() ||
			!(base->IsInventoryObject() || base->Is(RE::FormType::MovableStatic))) {
			return std::nullopt;
		}
		Thing thing;
		int   bodies = 0;
		RE::BSVisit::TraverseScenegraphObjects(root, [&](RE::NiAVObject* a_object) {
			auto* collision = a_object->collisionObject ? netimmerse_cast<RE::bhkNiCollisionObject*>(a_object->collisionObject.get()) : nullptr;
			auto* body = collision && collision->body ? collision->body->AsBhkRigidBody() : nullptr;
			if (body && body->GetRigidBody()) {
				++bodies;
				thing.node.reset(a_object);
				thing.body.reset(body);
			}
			return RE::BSVisit::BSVisitControl::kContinue;
		});
		if (bodies != 1 || !Loose(thing.body->GetRigidBody())) {
			return std::nullopt;
		}
		thing.ref = a_ref->GetHandle();
		thing.root.reset(root);
		thing.radius = std::clamp(root->worldBound.radius, 2.0f, kMaxRadius);
		return thing;
	}

	// A doorway this frame. Everything about a passage is worked out in the player's space's
	// coordinates, where both sides are drawn.
	struct Opening
	{
		ItemTravel::Doorway doorway;
		Doors::Mapping      mapping;
		RE::NiTransform     toSource;  // the space's own coordinates to where it is drawn
	};
	std::vector<Opening> openings;

	struct At
	{
		float depth;  // > 0: beyond the door plane, the merged side
		float side;
		float up;  // above the doorway's bottom
	};

	At Locate(const Doors::Mapping& a_mapping, const RE::NiPoint3& a_point)
	{
		const auto offset = a_point - a_mapping.sourceCenter;
		return { offset.x * a_mapping.inward.x + offset.y * a_mapping.inward.y, offset.x * a_mapping.inward.y - offset.y * a_mapping.inward.x, offset.z + a_mapping.halfHeight };
	}

	bool InOpening(const Doors::Mapping& a_mapping, const At& a_at)
	{
		return std::abs(a_at.side) < a_mapping.halfWidth && a_at.up > -8.0f && a_at.up < 2.0f * a_mapping.halfHeight;
	}

	// How far either side of the door plane a thing of a_radius is out of both worlds: clear of the
	// door's thickness and of whatever stands right behind it.
	float PassageReach(const Doors::Mapping& a_mapping, float a_radius)
	{
		return a_radius + a_mapping.halfDepth + 6.0f;
	}

	struct Passage : Thing
	{
		RE::FormID         door = 0;  // the doorway's, in the player's space
		RE::TESObjectCELL* spaceCell = nullptr;
		Doors::Mapping     mapping;
		bool               fromRemote = false;
		bool               toRemote = false;
		RE::NiPoint3       center;  // of mass, as drawn
		RE::NiMatrix3      rotate;  // the node's, as drawn
		RE::NiPoint3       centerInNode;
		RE::NiPoint3       velocity;
		RE::NiPoint3       spin;
		float              clearance = 0.0f;  // of its centre above the threshold, at least
		float              reach = 0.0f;
		std::uint32_t      flags = 0;  // its collision object's before the passage (not fromRemote: the space has them)
	};
	std::vector<Passage> passages;

	// In the merged space, its 3D placed from its body by hand.
	struct Live : Thing
	{
		RE::TESObjectCELL* spaceCell = nullptr;
		RE::FormID         door = 0;
		bool               settled = false;
		RE::NiPoint3       center;  // in the space's coordinates
	};
	std::vector<Live> live;

	std::vector<std::pair<RE::NiPointer<RE::NiAVObject>, int>> unmaskedRoots;  // with the frames left
	std::unordered_set<const RE::BSGeometry*>                 unmaskedShapes;

	void ListUnmasked()
	{
		unmaskedShapes.clear();
		for (auto& [root, frames] : unmaskedRoots) {
			RE::BSVisit::TraverseScenegraphGeometries(root.get(), [&](RE::BSGeometry* a_shape) {
				unmaskedShapes.insert(a_shape);
				return RE::BSVisit::BSVisitControl::kContinue;
			});
		}
	}

	void ShowUnmasked(RE::NiAVObject* a_root, int a_frames)
	{
		const auto found = std::ranges::find(unmaskedRoots, a_root, [](const auto& a_entry) { return a_entry.first.get(); });
		if (found != unmaskedRoots.end()) {
			found->second = std::max(found->second, a_frames);
			return;
		}
		unmaskedRoots.emplace_back(RE::NiPointer<RE::NiAVObject>(a_root), a_frames);
		ListUnmasked();
	}

	void AgeUnmasked()
	{
		if (std::erase_if(unmaskedRoots, [](auto& a_entry) { return --a_entry.second < 0; })) {
			ListUnmasked();
		}
	}

	std::uint32_t passed = 0, carried = 0;
	std::string   lastPassed = "none";

	RE::NiPoint3 CenterOf(const RE::hkpRigidBody* a_rigid)
	{
		return Havok::ToGame(a_rigid->motion.motionState.sweptTransform.centerOfMass1);
	}

	bool Awake(const RE::hkpRigidBody* a_rigid)
	{
		return a_rigid->simulationIsland && a_rigid->simulationIsland->activeMark;
	}

	void Wake(RE::bhkRigidBody* a_body, RE::bhkWorld* a_world)
	{
		static REL::Relocation<void (*)(RE::hkpEntity*)> activate{ REL::RelocationID(60096, 60849) };
		RE::BSWriteLockGuard                             lock(a_world->worldLock);
		activate(a_body->GetRigidBody());
	}

	// a_node where a_rotate and a_translate have it drawn, whatever it hangs under (a merged cell's
	// 3D is moved as a whole).
	void PlaceNode(RE::NiAVObject* a_node, const RE::NiMatrix3& a_rotate, const RE::NiPoint3& a_translate)
	{
		const auto& parent = a_node->parent->world;
		const auto  back = parent.rotate.Transpose();
		a_node->local.rotate = back * a_rotate;
		a_node->local.translate = (back * (a_translate - parent.translate)) / parent.scale;
		RE::NiUpdateData update;
		a_node->Update(update);
	}

	// The inverse of NiMatrix3(angles), which is how a reference's angles place its 3D (ENGINE.md, Doors).
	RE::NiPoint3 AnglesOf(const RE::NiMatrix3& a_rotate)
	{
		const auto& e = a_rotate.entry;
		return { std::atan2(e[1][2], e[2][2]), -std::asin(std::clamp(e[0][2], -1.0f, 1.0f)), std::atan2(e[0][1], e[0][0]) };
	}

	// Where the save and whoever unmerges the space find the thing: the engine writes a loose
	// thing's place from its body only while its collision object drives its 3D.
	void Record(const Thing& a_thing, RE::TESObjectREFR* a_ref, const RE::NiTransform& a_pose)
	{
		if (a_thing.node == a_thing.root) {
			a_ref->data.location = a_pose.translate;
			a_ref->data.angle = AnglesOf(a_pose.rotate);
			a_ref->AddChange(RE::TESObjectREFR::ChangeFlags::kMoved | RE::TESObjectREFR::ChangeFlags::kHavokMoved);
		}
	}

	RE::NiMatrix3 Turn(const RE::NiPoint3& a_spin, float a_seconds)
	{
		const float   speed = a_spin.Length();
		RE::NiMatrix3 turn;
		if (speed * a_seconds < 1e-6f) {
			return turn;
		}
		const auto  k = a_spin / speed;
		const float c = std::cos(speed * a_seconds), s = std::sin(speed * a_seconds), t = 1.0f - c;
		turn.entry[0][0] = c + t * k.x * k.x;
		turn.entry[0][1] = t * k.x * k.y - s * k.z;
		turn.entry[0][2] = t * k.x * k.z + s * k.y;
		turn.entry[1][0] = t * k.y * k.x + s * k.z;
		turn.entry[1][1] = c + t * k.y * k.y;
		turn.entry[1][2] = t * k.y * k.z - s * k.x;
		turn.entry[2][0] = t * k.z * k.x - s * k.y;
		turn.entry[2][1] = t * k.z * k.y + s * k.x;
		turn.entry[2][2] = c + t * k.z * k.z;
		return turn;
	}

	RE::TESObjectCELL* CellIn(const std::vector<RE::TESObjectCELL*>& a_cells, const RE::NiPoint3& a_position)
	{
		for (auto* cell : a_cells) {
			if (cell->IsInteriorCell()) {
				return cell;
			}
			const auto* coordinates = cell->GetCoordinates();
			if (coordinates->cellX == static_cast<int>(std::floor(a_position.x / 4096.0f)) && coordinates->cellY == static_cast<int>(std::floor(a_position.y / 4096.0f))) {
				return cell;
			}
		}
		return a_cells.front();
	}

	RE::TESObjectCELL* PlayerCellAt(const RE::NiPoint3& a_position)
	{
		auto* here = RE::PlayerCharacter::GetSingleton()->GetParentCell();
		if (here->IsInteriorCell()) {
			return here;
		}
		auto* cell = RE::TES::GetSingleton()->GetCell(a_position);
		return cell && cell->IsAttached() ? cell : here;
	}

	// A reference with its 3D from the cell it is in into a_cell (attached), at a_pose there. Its
	// body is out of its world meanwhile and goes into a_cell's afterwards.
	// The engine has no such move of its own: MoveTo disables the reference, which frees its 3D, and
	// loads it again (ID 56626), and the move of a thing fallen out of its cell (ID 19799) takes the
	// body out of every world for good. TESObjectCELL::AddReference (ID 19411) does the whole of it:
	// out of the old cell's lists, into the new one's, the body into the new cell's world (InitHavok)
	// and the 3D under the new cell's node.
	void MoveToCell(RE::TESObjectREFR* a_ref, RE::TESObjectCELL* a_cell, const RE::NiTransform& a_pose)
	{
		static REL::Relocation<void (*)(RE::TESObjectCELL*, RE::TESObjectREFR*, bool)> addReference{ REL::RelocationID(19000, 19411) };
		a_ref->SetPosition(a_pose.translate);
		a_ref->SetAngle(AnglesOf(a_pose.rotate));
		addReference(a_cell, a_ref, false);
		a_ref->AddChange(RE::TESObjectREFR::ChangeFlags::kCellChanged);
	}

	// The player's hold on a_ref (the grab key's), a_distance in front of the camera: the engine's
	// own way of taking hold again after loading a save (ID 40542 -> ID 40555), which hangs the
	// spring into the world of the reference's cell.
	void Grab(RE::TESObjectREFR* a_ref, float a_distance)
	{
		using AddSpring_t = RE::bhkMouseSpringAction* (*)(RE::PlayerCharacter*, RE::TESObjectREFR*, std::uint32_t, float, bool);
		static REL::Relocation<AddSpring_t> addSpring{ REL::RelocationID(39478, 40555) };
		auto*                               player = RE::PlayerCharacter::GetSingleton();
		auto*                               pick = RE::CrosshairPickData::GetSingleton();
		// It takes hold of whatever body the crosshair last found, without asking whose it is.
		auto* collider = std::exchange(pick->targetCollider, nullptr);
		addSpring(player, a_ref, 1, a_distance, false);
		pick->targetCollider = collider;
		// It measured the distance anew, from where on the thing its ray landed.
		player->GetPlayerRuntimeData().grabData.grabDistance = a_distance;
	}

	// Out of its world and its 3D ours to place; returns its collision object's flags as they
	// were (in a merged space they are off already, and the space has them).
	std::uint32_t Unhook(const Thing& a_thing)
	{
		auto*      collision = a_thing.Collision();
		const auto flags = collision->flags.underlying();
		if (collision->flags.any(Flag::kActive)) {
			Pristine::FlagsChanged(collision, flags);
			collision->flags.reset(Flag::kActive, Flag::kSyncOnUpdate);
		}
		a_thing.body->RemoveFromCurrentWorld();
		return flags;
	}

	// a_thing (unhooked) into one side of a_opening: its cell, its world, drawn at a_drawn (the
	// node's place in the player's space's coordinates) and moving on as it was.
	void PutDown(const Thing& a_thing, const Opening& a_opening, bool a_fromRemote, bool a_toRemote, const RE::NiTransform& a_drawn, const RE::NiPoint3& a_velocity,
		const RE::NiPoint3& a_spin, std::uint32_t a_flags)
	{
		auto  ref = a_thing.ref.get();
		auto& space = *a_opening.doorway.space;
		// The door mapping carries no scale, and the pose has none.
		const auto& toSpace = a_opening.mapping.toLinked;
		const auto  pose = a_toRemote ? toSpace * a_drawn : a_drawn;
		const auto  velocity = a_toRemote ? toSpace.rotate * a_velocity : a_velocity;
		const auto  spin = a_toRemote ? toSpace.rotate * a_spin : a_spin;
		auto*       cell = a_toRemote ? CellIn(space.Cells(), pose.translate) : PlayerCellAt(pose.translate);
		// Placed while in no world: the new cell's takes it in where it belongs.
		Havok::SetPose(a_thing.body.get(), pose);
		if (ref->GetParentCell() != cell) {
			MoveToCell(ref.get(), cell, pose);
		}
		if (!a_thing.body->GetRigidBody()->world) {
			a_thing.body->MoveToWorld(cell->GetbhkWorld());
		}
		a_thing.body->SetLinearVelocity(Havok::ToHavok(velocity));
		a_thing.body->SetAngularVelocity(RE::hkVector4(spin.x, spin.y, spin.z, 0.0f));
		Wake(a_thing.body.get(), cell->GetbhkWorld());

		auto* collision = a_thing.Collision();
		std::erase_if(live, [&](const Live& a_live) { return a_live.body == a_thing.body; });
		// Under whatever it hangs in now, before its body drives it again.
		collision->flags.reset(Flag::kActive, Flag::kSyncOnUpdate);
		PlaceNode(a_thing.node.get(), a_drawn.rotate, a_drawn.translate);
		// A space stills its loose things while merged, and a street's always (RemoteCell::Merge,
		// StillLooseObjects), and gives them their flags back itself.
		if (a_toRemote && (space.merged || !cell->IsInteriorCell())) {
			if (!a_fromRemote) {
				space.Adopt(a_thing.node.get(), a_flags);
			}
			if (space.merged) {
				auto& placed = live.emplace_back(Live{ a_thing });
				placed.spaceCell = space.Cell();
				placed.door = a_opening.doorway.pair.sourceDoor;
				placed.center = CenterOf(a_thing.body->GetRigidBody());
			}
		} else {
			const auto flags = a_fromRemote ? space.Disown(a_thing.node.get()).value_or(a_flags) : a_flags;
			*reinterpret_cast<std::uint32_t*>(&collision->flags) = flags;
			Pristine::FlagsBack(collision);
		}
		Record(a_thing, ref.get(), pose);
		Manager::RefreshMergedShapes(a_opening.doorway.pair.sourceDoor);
		ShowUnmasked(a_thing.root.get(), kUnmaskedFrames);
	}

	void Arrive(const Passage& a_passage, const Opening& a_opening, bool a_toRemote)
	{
		RE::NiTransform drawn;
		drawn.rotate = a_passage.rotate;
		drawn.translate = a_passage.center - a_passage.rotate * a_passage.centerInNode;
		PutDown(a_passage, a_opening, a_passage.fromRemote, a_toRemote, drawn, a_passage.velocity, a_passage.spin, a_passage.flags);
		if (a_toRemote != a_passage.fromRemote) {
			++passed;
			auto ref = a_passage.ref.get();
			lastPassed = std::format("{:08X} '{}' {}", ref->GetFormID(), ref->GetBaseObject()->GetName(), a_toRemote ? "to the far side" : "to the player's side");
			logger::info("portal: {} passed through the door {:08X} at ({:.0f},{:.0f},{:.0f}), {:.0f} units a second", lastPassed, a_passage.door, a_passage.center.x,
				a_passage.center.y, a_passage.center.z, a_passage.velocity.Length());
		}
	}

	// Back onto the side it came from, clear of the door plane: its doorway is going.
	void SetBack(Passage& a_passage, RemoteCell& a_space)
	{
		const auto  at = Locate(a_passage.mapping, a_passage.center);
		const float wanted = a_passage.fromRemote ? std::max(at.depth, 2.0f) : std::min(at.depth, -2.0f);
		a_passage.center += RE::NiPoint3{ a_passage.mapping.inward.x, a_passage.mapping.inward.y, 0.0f } * (wanted - at.depth);
		const Opening opening{ { Manager::Active{ a_passage.door, 0, a_passage.spaceCell, 0 }, &a_space, false }, a_passage.mapping, a_passage.mapping.toLinked.Invert() };
		Arrive(a_passage, opening, a_passage.fromRemote);
	}

	// a_thing, in a_opening's doorway and heading through it (a_toRemote: into the merged space),
	// taken out of the world it is in.
	void Begin(const Thing& a_thing, const Opening& a_opening, bool a_fromRemote, bool a_toRemote)
	{
		auto*    rigid = a_thing.body->GetRigidBody();
		Passage  passage{ a_thing };
		auto     pose = Havok::PoseOf(a_thing.body.get());
		auto     center = CenterOf(rigid);
		auto     velocity = Havok::ToGame(rigid->motion.linearVelocity);
		RE::NiPoint3 spin{ rigid->motion.angularVelocity.quad.m128_f32[0], rigid->motion.angularVelocity.quad.m128_f32[1], rigid->motion.angularVelocity.quad.m128_f32[2] };
		if (a_fromRemote) {
			pose = a_opening.toSource * pose;
			center = a_opening.toSource * center;
			velocity = a_opening.toSource.rotate * velocity;
			spin = a_opening.toSource.rotate * spin;
		}
		passage.door = a_opening.doorway.pair.sourceDoor;
		passage.spaceCell = a_opening.doorway.space->Cell();
		passage.mapping = a_opening.mapping;
		passage.fromRemote = a_fromRemote;
		passage.toRemote = a_toRemote;
		passage.center = center;
		passage.rotate = pose.rotate;
		passage.centerInNode = pose.rotate.Transpose() * (center - pose.translate);
		passage.spin = spin;
		passage.reach = PassageReach(a_opening.mapping, a_thing.radius);
		passage.clearance = std::clamp(Locate(a_opening.mapping, center).up, 2.0f, a_thing.radius);
		// Nothing but its own speed carries it through: let go of at rest beyond the door plane, it
		// goes on at a slow roll.
		const RE::NiPoint3 inward{ a_opening.mapping.inward.x, a_opening.mapping.inward.y, 0.0f };
		const float        way = a_toRemote ? 1.0f : -1.0f;
		if (const float along = velocity.Dot(inward) * way; along < 2.0f * kMinSpeed) {
			velocity += inward * (way * (2.0f * kMinSpeed - along));
		}
		passage.velocity = velocity;
		passage.flags = Unhook(a_thing);
		ShowUnmasked(a_thing.root.get(), 1);
		const auto at = Locate(a_opening.mapping, center);
		if (a_toRemote ? at.depth >= passage.reach : at.depth <= -passage.reach) {
			Arrive(passage, a_opening, a_toRemote);  // already through: held out past the doorway and let go
			return;
		}
		passages.push_back(std::move(passage));
	}

	struct Moving
	{
		RE::hkpRigidBody* rigid;
		RE::NiPoint3      center;
		RE::NiPoint3      velocity;
	};

	// The bodies awake in a_world that aren't driven or fixed: a handful, most frames none.
	std::vector<Moving> MovingIn(RE::bhkWorld* a_world)
	{
		std::vector<Moving> moving;
		RE::BSReadLockGuard lock(a_world->worldLock);
		for (auto* island : a_world->GetWorld1()->activeSimulationIslands) {
			for (auto* entity : island->entities) {
				auto* rigid = static_cast<RE::hkpRigidBody*>(entity);
				if (Loose(rigid)) {
					moving.push_back({ rigid, CenterOf(rigid), Havok::ToGame(rigid->motion.linearVelocity) });
				}
			}
		}
		return moving;
	}

	std::optional<Thing> ThingOf(const RE::hkpRigidBody* a_rigid)
	{
		auto* ref = RE::TESHavokUtilities::FindCollidableRef(a_rigid->collidable);
		auto  thing = ref ? ThingOf(ref) : std::nullopt;
		return thing && thing->body->GetRigidBody() == a_rigid ? thing : std::nullopt;
	}

	// The player's world: what heads into an open doorway, or lies beyond its plane awake (let go
	// of there), starts its passage.
	void LookHere(RE::bhkWorld* a_world, const RE::TESObjectREFR* a_held)
	{
		for (const auto& moving : MovingIn(a_world)) {
			for (const auto& opening : openings) {
				const auto         at = Locate(opening.mapping, moving.center);
				const RE::NiPoint3 inward{ opening.mapping.inward.x, opening.mapping.inward.y, 0.0f };
				const float        ahead = at.depth + moving.velocity.Dot(inward) * kLookAhead;
				if (!opening.doorway.open || !InOpening(opening.mapping, at) || at.depth >= kReach || ahead <= -PassageReach(opening.mapping, kMaxRadius) ||
					(at.depth <= 0.0f && moving.velocity.Dot(inward) < kMinSpeed)) {
					continue;
				}
				const auto thing = ThingOf(moving.rigid);
				if (thing && thing->ref.get().get() != a_held && ahead > -PassageReach(opening.mapping, thing->radius)) {
					Begin(*thing, opening, false, true);
				}
				break;
			}
		}
	}

	// A merged space's world: the same the other way round, and things set moving by one that came
	// through are shown moving too.
	void LookBehind(const Opening& a_opening)
	{
		auto* world = a_opening.doorway.space->Cell()->GetbhkWorld();
		for (const auto& moving : MovingIn(world)) {
			const auto         at = Locate(a_opening.mapping, a_opening.toSource * moving.center);
			const RE::NiPoint3 inward{ a_opening.mapping.inward.x, a_opening.mapping.inward.y, 0.0f };
			const float        outward = -(a_opening.toSource.rotate * moving.velocity).Dot(inward);
			const float        ahead = at.depth - outward * kLookAhead;
			if (a_opening.doorway.open && InOpening(a_opening.mapping, at) && at.depth > -kReach && ahead < PassageReach(a_opening.mapping, kMaxRadius) &&
				(at.depth < 0.0f || outward >= kMinSpeed)) {
				if (const auto thing = ThingOf(moving.rigid); thing && ahead < PassageReach(a_opening.mapping, thing->radius)) {
					Begin(*thing, a_opening, true, false);
				}
				continue;
			}
			const bool known = std::ranges::any_of(live, [&](const Live& a_live) { return a_live.body->GetRigidBody() == moving.rigid; });
			const bool touched = !known && std::ranges::any_of(live, [&](const Live& a_live) {
				return !a_live.settled && a_live.spaceCell == a_opening.doorway.space->Cell() && a_live.center.GetDistance(moving.center) < kNeighbourhood;
			});
			if (const auto thing = touched ? ThingOf(moving.rigid) : std::nullopt) {
				auto& shown = live.emplace_back(Live{ *thing });
				shown.spaceCell = a_opening.doorway.space->Cell();
				shown.door = a_opening.doorway.pair.sourceDoor;
				shown.center = moving.center;
			}
		}
	}

	void UpdatePassages(float a_delta)
	{
		const float   seconds = std::min(a_delta, 0.05f);
		auto*         world = RE::PlayerCharacter::GetSingleton()->GetParentCell()->GetbhkWorld();
		const float   gravity = Havok::ToGame(world->GetWorld1()->gravity).z;
		// By index: an arrival lists nothing new here, but keeps the loop simple to reason about.
		for (std::size_t i = 0; i < passages.size();) {
			auto&      passage = passages[i];
			const auto opening = std::ranges::find(openings, passage.door, [](const Opening& a_opening) { return a_opening.doorway.pair.sourceDoor; });
			if (!passage.ref.get() || opening == openings.end()) {
				// Its doorway isn't shown this frame (its space paused, out of sight): it waits.
				++i;
				continue;
			}
			passage.mapping = opening->mapping;
			passage.velocity.z += gravity * seconds;
			passage.center += passage.velocity * seconds;
			// The threshold: the one piece of floor both worlds lack here.
			const float floor = passage.mapping.sourceCenter.z - passage.mapping.halfHeight + passage.clearance;
			if (passage.center.z < floor) {
				passage.center.z = floor;
				passage.velocity.z = std::max(passage.velocity.z, 0.0f);
			}
			passage.rotate = Turn(passage.spin, seconds) * passage.rotate;
			const auto at = Locate(passage.mapping, passage.center);
			if (std::abs(at.depth) >= passage.reach) {
				Arrive(passage, *opening, at.depth > 0.0f);
				passages.erase(passages.begin() + i);
				continue;
			}
			PlaceNode(passage.node.get(), passage.rotate, passage.center - passage.rotate * passage.centerInNode);
			ShowUnmasked(passage.root.get(), 1);
			++i;
		}
	}

	void UpdateLive()
	{
		std::erase_if(live, [](Live& a_live) {
			auto ref = a_live.ref.get();
			if (!ref || ref->Get3D() != a_live.root.get()) {
				return true;
			}
			const auto opening = std::ranges::find(openings, a_live.spaceCell, [](const Opening& a_opening) { return a_opening.doorway.space->Cell(); });
			if (opening == openings.end()) {
				return false;
			}
			auto*      rigid = a_live.body->GetRigidBody();
			const bool awake = Awake(rigid);
			if (!awake && a_live.settled) {
				return false;
			}
			RE::NiTransform pose;
			{
				RE::BSReadLockGuard lock(a_live.spaceCell->GetbhkWorld()->worldLock);
				pose = Havok::PoseOf(a_live.body.get());
				a_live.center = CenterOf(rigid);
			}
			const auto drawn = opening->toSource * pose;
			PlaceNode(a_live.node.get(), drawn.rotate, drawn.translate);
			Record(a_live, ref.get(), pose);
			a_live.settled = !awake;
			return false;
		});
	}

	// What the player holds is in their world wherever they hold it: reaching through an open
	// doorway, it is beyond the door plane among whatever closes this world off there (the house's
	// shell), with none of the merged space's things to rest on. It collides with nothing while
	// there, and is drawn on both sides of the doorway.
	struct Ghost
	{
		RE::NiPointer<RE::NiAVObject> node;
		RE::COL_LAYER                 layer;
	};
	std::optional<Ghost> ghost;

	void Unghost()
	{
		if (ghost) {
			ghost->node->SetCollisionLayer(ghost->layer);
			Pristine::LayerBack(ghost->node.get());
			ghost.reset();
		}
	}

	void UpdateHeld(RE::TESObjectREFR* a_held)
	{
		const auto thing = a_held ? ThingOf(a_held) : std::nullopt;
		bool       through = false;
		if (thing) {
			const auto center = CenterOf(thing->body->GetRigidBody());
			for (const auto& opening : openings) {
				const auto at = Locate(opening.mapping, center);
				through |= opening.doorway.open && InOpening(opening.mapping, at) && at.depth > -PassageReach(opening.mapping, thing->radius) && at.depth < kReach;
			}
		}
		if (ghost && (!through || ghost->node != thing->node)) {
			Unghost();
		}
		if (through) {
			if (!ghost) {
				ghost = Ghost{ thing->node, thing->node->GetCollisionLayer() };
				thing->node->SetCollisionLayer(RE::COL_LAYER::kNonCollidable);
				Pristine::LayerChanged(thing->node.get(), ghost->layer);
			}
			ShowUnmasked(thing->root.get(), 1);
		}
	}

	struct Carried
	{
		RE::ObjectRefHandle ref;
		float               distance;
	};
	std::optional<Carried> carriedThing;
}

namespace Portal::ItemTravel
{
	void Update(const std::vector<Doorway>& a_doorways, float a_delta)
	{
		openings.clear();
		for (const auto& doorway : a_doorways) {
			if (const auto mapping = Doors::TryCompute(doorway.pair)) {
				openings.push_back({ doorway, *mapping, mapping->toLinked.Invert() });
			}
		}
		AgeUnmasked();
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto  held = player->GetGrabbedRef();
		UpdateHeld(held.get());
		if (!openings.empty()) {
			LookHere(player->GetParentCell()->GetbhkWorld(), held.get());
			for (const auto& opening : openings) {
				LookBehind(opening);
			}
		}
		UpdatePassages(a_delta);
		UpdateLive();
	}

	void SpaceLetGo(RemoteCell& a_space)
	{
		for (std::size_t i = 0; i < passages.size();) {
			if (passages[i].spaceCell == a_space.Cell()) {
				auto passage = std::move(passages[i]);
				passages.erase(passages.begin() + i);
				if (passage.ref.get()) {
					SetBack(passage, a_space);
				}
			} else {
				++i;
			}
		}
		std::erase_if(live, [&](const Live& a_live) { return a_live.spaceCell == a_space.Cell(); });
		// Looked for again next frame, if a doorway is still there then.
		Unghost();
		std::erase_if(openings, [&](const Opening& a_opening) { return a_opening.doorway.space == &a_space; });
	}

	void BeforeCrossing(const Manager::Active& a_portal, const Doors::Mapping& a_mapping)
	{
		auto*      player = RE::PlayerCharacter::GetSingleton();
		auto       held = player->GetGrabbedRef();
		const auto thing = held ? ThingOf(held.get()) : std::nullopt;
		auto*      space = Manager::SpaceBehind(a_portal.sourceDoor);
		if (!thing || !space) {
			return;
		}
		carriedThing = Carried{ thing->ref, player->GetPlayerRuntimeData().grabData.grabDistance };
		Unghost();
		player->DestroyMouseSprings();
		const auto    drawn = Havok::PoseOf(thing->body.get());
		const Opening opening{ { a_portal, space, true }, a_mapping, a_mapping.toLinked.Invert() };
		PutDown(*thing, opening, false, true, drawn, {}, {}, Unhook(*thing));
		++carried;
		logger::info("portal: {:08X} '{}' goes through the door {:08X} with the player", held->GetFormID(), held->GetBaseObject()->GetName(), a_portal.sourceDoor);
	}

	void AfterCrossing()
	{
		if (const auto thing = std::exchange(carriedThing, std::nullopt)) {
			if (auto ref = thing->ref.get(); ref && ref->Get3D() && ref->GetParentCell() && ref->GetParentCell()->IsAttached()) {
				Grab(ref.get(), thing->distance);
				logger::info("portal: {:08X} {} after the door", ref->GetFormID(), RE::PlayerCharacter::GetSingleton()->GetGrabbedRef() == ref ? "held again" : "not held again");
			}
		}
	}

	bool IsUnmaskedShape(const RE::BSGeometry* a_shape)
	{
		return !unmaskedShapes.empty() && unmaskedShapes.contains(a_shape);
	}

	void Hold(RE::TESObjectREFR* a_ref)
	{
		auto*      player = RE::PlayerCharacter::GetSingleton();
		const auto eye = RE::Main::WorldRootCamera()->world.translate;
		Grab(a_ref, eye.GetDistance(a_ref->Get3D()->worldBound.center));
		SEAMLESS_ASSERT(player->GetGrabbedRef().get() == a_ref);
	}

	void LetGo()
	{
		RE::PlayerCharacter::GetSingleton()->DestroyMouseSprings();
	}

	void Push(RE::TESObjectREFR* a_ref, const RE::NiPoint3& a_velocity)
	{
		const auto thing = ThingOf(a_ref);
		SEAMLESS_ASSERT(thing);
		thing->body->SetLinearVelocity(Havok::ToHavok(a_velocity));
		Wake(thing->body.get(), a_ref->GetParentCell()->GetbhkWorld());
	}

	json Status()
	{
		json inPassage = json::array();
		for (const auto& passage : passages) {
			const auto at = Locate(passage.mapping, passage.center);
			inPassage.push_back({ { "ref", std::format("{:08X}", passage.ref.get() ? passage.ref.get()->GetFormID() : 0) }, { "depth", at.depth }, { "toRemote", passage.toRemote } });
		}
		json shown = json::array();
		for (const auto& thing : live) {
			shown.push_back({ { "ref", std::format("{:08X}", thing.ref.get() ? thing.ref.get()->GetFormID() : 0) }, { "settled", thing.settled } });
		}
		return { { "openings", openings.size() }, { "passed", passed }, { "carried", carried }, { "last", lastPassed }, { "inPassage", inPassage }, { "shownMoving", shown },
			{ "heldThrough", ghost.has_value() }, { "unmasked", unmaskedShapes.size() } };
	}
}
