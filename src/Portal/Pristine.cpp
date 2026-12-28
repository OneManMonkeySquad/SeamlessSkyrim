#include "Portal/Pristine.h"

namespace
{
	enum class Kind
	{
		kHidden,
		kMoved,
		kTwoSided,
		kLayer,
		kFlags,
		kFilter,
		kMesh,
	};

	// How the object was before, in the member its kind is about.
	struct Change
	{
		RE::NiObject*             object;
		Kind                      kind;
		RE::NiTransform           before{};  // kMoved
		RE::COL_LAYER             layer{};   // kLayer
		std::uint32_t             flags{};   // kFlags, kFilter
		RE::BSGraphics::TriShape* mesh{};    // kMesh
		RE::NiPoint3              center{};  // kMesh: the bound's middle
	};

	using CreateClone = RE::NiObject* (*)(RE::NiObject*, RE::NiCloningProcess&);
	struct Hooked
	{
		std::uintptr_t vtable;
		CreateClone    original;
	};

	// Read by the copy hook on the engine's loading threads.
	std::mutex          lock;
	std::vector<Change> changes;
	std::vector<Hooked> hooked;  // a vtable per class of changed object: a handful

	std::uintptr_t VtableOf(const RE::NiObject* a_object)
	{
		return *reinterpret_cast<const std::uintptr_t*>(a_object);
	}

	RE::hkpRigidBody* HavokBodyOf(RE::NiObject* a_body)
	{
		return static_cast<RE::hkpRigidBody*>(static_cast<RE::bhkRigidBody*>(a_body)->referencedObject.get());
	}

	// A few of each kind: the first copies of a model come in dozens of shapes at once.
	std::array<std::atomic<int>, 7> repairsLogged{};

	// The copy shares the original's mesh, one more holder of it (BSTriShape's CreateClone, ID
	// 70648). Not taken off ours: it isn't the engine's to count down and let go of.
	void ShareOriginalMesh(RE::BSGeometry* a_copy, const Change& a_change)
	{
		auto& mesh = a_copy->GetGeometryRuntimeData().rendererData;
		if (mesh != a_change.mesh) {
			_InterlockedIncrement(reinterpret_cast<volatile long*>(&a_change.mesh->refCount));
			mesh = a_change.mesh;
		}
		a_copy->GetModelData().modelBound.center = a_change.center;
	}

	void Repair(RE::NiObject* a_copy, const Change& a_change)
	{
		switch (a_change.kind) {
		case Kind::kHidden:
			static_cast<RE::NiAVObject*>(a_copy)->SetAppCulled(false);
			break;
		case Kind::kMoved:
			static_cast<RE::NiAVObject*>(a_copy)->local = a_change.before;
			break;
		case Kind::kTwoSided:
			static_cast<RE::BSShaderProperty*>(a_copy)->flags.reset(RE::BSShaderProperty::EShaderPropertyFlag::kTwoSided);
			break;
		case Kind::kLayer:
			HavokBodyOf(a_copy)->collidable.broadPhaseHandle.collisionFilterInfo.SetCollisionLayer(a_change.layer);
			break;
		case Kind::kFlags:
			*reinterpret_cast<std::uint32_t*>(&static_cast<RE::bhkNiCollisionObject*>(a_copy)->flags) = a_change.flags;
			break;
		case Kind::kFilter:
			HavokBodyOf(a_copy)->collidable.broadPhaseHandle.collisionFilterInfo.filter = a_change.flags;
			break;
		case Kind::kMesh:
			ShareOriginalMesh(static_cast<RE::BSGeometry*>(a_copy), a_change);
			break;
		}
		if (repairsLogged[std::to_underlying(a_change.kind)]++ < 3) {
			constexpr std::array<const char*, 7> kKinds{ "shown", "turned back", "one-sided", "collision layer put back", "collision flags put back", "collision filter put back", "with the shared mesh" };
			logger::info("portal: a copy of '{}' made as before the portal changed it ({})", a_change.object->GetRTTI()->name, kKinds[std::to_underlying(a_change.kind)]);
		}
	}

	// NiObject::CreateClone (vfunc 0x17), hooked in the vtable of each class an object was changed
	// in, when the first one is (Record): the copy is made there, its members copied from the
	// original.
	RE::NiObject* CreateCloneThunk(RE::NiObject* a_original, RE::NiCloningProcess& a_cloning)
	{
		CreateClone original = nullptr;
		{
			std::scoped_lock guard(lock);
			original = std::ranges::find(hooked, VtableOf(a_original), &Hooked::vtable)->original;
		}
		auto* copy = original(a_original, a_cloning);
		std::scoped_lock guard(lock);
		for (const auto& change : changes) {
			if (change.object == a_original) {
				Repair(copy, change);
			}
		}
		return copy;
	}

	void Record(const Change& a_change)
	{
		const auto vtable = VtableOf(a_change.object);
		std::scoped_lock guard(lock);
		SEAMLESS_ASSERT(std::ranges::none_of(changes, [&](const Change& a_known) { return a_known.object == a_change.object && a_known.kind == a_change.kind; }));
		changes.push_back(a_change);
		if (!std::ranges::contains(hooked, vtable, &Hooked::vtable)) {
			// Listed before the slot is written: the hook looks its original up there.
			hooked.push_back({ vtable, reinterpret_cast<CreateClone*>(vtable)[0x17] });
			REL::Relocation<std::uintptr_t>(vtable).write_vfunc(0x17, &CreateCloneThunk);
		}
	}

	void Forget(RE::NiObject* a_object, Kind a_kind)
	{
		std::scoped_lock guard(lock);
		const auto it = std::ranges::find_if(changes, [&](const Change& a_change) { return a_change.object == a_object && a_change.kind == a_kind; });
		SEAMLESS_ASSERT(it != changes.end());
		changes.erase(it);
	}

	RE::NiObject* BodyOf(RE::NiAVObject* a_object)
	{
		return a_object->collisionObject->AsBhkNiCollisionObject()->body.get();
	}
}

namespace Portal::Pristine
{
	void Hide(RE::BSGeometry* a_shape)
	{
		a_shape->SetAppCulled(true);
		Record({ .object = a_shape, .kind = Kind::kHidden });
	}

	void Show(RE::BSGeometry* a_shape)
	{
		a_shape->SetAppCulled(false);
		Forget(a_shape, Kind::kHidden);
	}

	void Moved(RE::NiAVObject* a_node, const RE::NiTransform& a_before)
	{
		Record({ .object = a_node, .kind = Kind::kMoved, .before = a_before });
	}

	void MovedBack(RE::NiAVObject* a_node)
	{
		Forget(a_node, Kind::kMoved);
	}

	void TwoSided(RE::BSShaderProperty* a_property)
	{
		a_property->flags.set(RE::BSShaderProperty::EShaderPropertyFlag::kTwoSided);
		Record({ .object = a_property, .kind = Kind::kTwoSided });
	}

	void OneSided(RE::BSShaderProperty* a_property)
	{
		a_property->flags.reset(RE::BSShaderProperty::EShaderPropertyFlag::kTwoSided);
		Forget(a_property, Kind::kTwoSided);
	}

	void MeshChanged(RE::BSGeometry* a_shape)
	{
		Record({ .object = a_shape, .kind = Kind::kMesh, .mesh = a_shape->GetGeometryRuntimeData().rendererData, .center = a_shape->GetModelData().modelBound.center });
	}

	void MeshBack(RE::BSGeometry* a_shape)
	{
		Forget(a_shape, Kind::kMesh);
	}

	void LayerChanged(RE::NiAVObject* a_object, RE::COL_LAYER a_before)
	{
		Record({ .object = BodyOf(a_object), .kind = Kind::kLayer, .layer = a_before });
	}

	void LayerBack(RE::NiAVObject* a_object)
	{
		Forget(BodyOf(a_object), Kind::kLayer);
	}

	void FlagsChanged(RE::bhkNiCollisionObject* a_collision, std::uint32_t a_before)
	{
		Record({ .object = a_collision, .kind = Kind::kFlags, .flags = a_before });
	}

	void FlagsBack(RE::bhkNiCollisionObject* a_collision)
	{
		Forget(a_collision, Kind::kFlags);
	}

	void FilterChanged(RE::NiAVObject* a_object, std::uint32_t a_before)
	{
		Record({ .object = BodyOf(a_object), .kind = Kind::kFilter, .flags = a_before });
	}

	void FilterBack(RE::NiAVObject* a_object)
	{
		Forget(BodyOf(a_object), Kind::kFilter);
	}
}
