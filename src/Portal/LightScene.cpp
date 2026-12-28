#include "Portal/LightScene.h"

namespace
{
	// Main thread. The scene in slot 3, and the empty one registered there while no space is shown
	// (it never has a space under it, so it is safe to use again and again).
	RE::ShadowSceneNode*                            registered = nullptr;
	RE::NiPointer<RE::ShadowSceneNode>              idle;
	std::vector<RE::NiPointer<RE::ShadowSceneNode>> retired;  // for the next Create
	std::vector<RE::NiPointer<RE::ShadowSceneNode>> holding;  // let go with something still under them
	// Every scene of ours carries this name (its interned data), so it can be recognised on any
	// thread without a list to lock.
	std::atomic<const char*> ourName = nullptr;

	bool IsUnder(const RE::NiAVObject* a_object, const RE::NiAVObject* a_ancestor)
	{
		for (auto* node = a_object; node; node = node->parent) {
			if (node == a_ancestor) {
				return true;
			}
		}
		return false;
	}

	template <class F>
	void ForEachLight(RE::ShadowSceneNode* a_scene, F&& a_func)
	{
		auto& data = a_scene->GetRuntimeData();
		for (auto& light : data.activeLights) {
			if (light) {
				a_func(light.get());
			}
		}
		for (auto& light : data.activeShadowLights) {
			if (light) {
				a_func(light.get());
			}
		}
	}

	// The scene's light update, as Main::RenderPlayerView runs it for every registered scene
	// (ID 36559 + 0x194, through ID 106337), with the same second argument.
	void UpdateLights(RE::ShadowSceneNode* a_scene)
	{
		REL::Relocation<void (*)(RE::ShadowSceneNode*, void*)> updateLights{ REL::RelocationID(99701, 106335) };
		REL::Relocation<void***>                               viewer{ REL::RelocationID(528077, 415022) };
		updateLights(a_scene, *viewer ? **viewer : nullptr);
	}
}

namespace Portal::LightScene
{
	RE::NiPointer<RE::ShadowSceneNode> Create()
	{
		// A retired one first (Retire): never freed, each new one was ~3.4 MB more for the session
		// (most of it its sun's shadow light), every space attached.
		if (!retired.empty()) {
			auto scene = std::move(retired.back());
			retired.pop_back();
			return scene;
		}
		// Same construction as the engine's own light scenes (Main init ID 36554, menu-3D
		// ID 52726): engine heap, ctor ID 106320 with the world scene's capacities.
		using ctor_t = RE::ShadowSceneNode* (*)(void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t);
		REL::Relocation<ctor_t>            ctor{ REL::RelocationID(99686, 106320) };
		RE::NiPointer<RE::ShadowSceneNode> scene(ctor(RE::malloc(0x308), 0x100, 4, 4, 0x4000, 0x80, 0x10));
		// Shaders look the active light scene up by this index (fog via ID 105637); only drawn once
		// registered there (Show).
		scene->GetRuntimeData().sceneGraphIndex = kSlot;
		scene->name = "SeamlessPortalScene";
		ourName = scene->name.data();
		return scene;
	}

	void Show(RE::ShadowSceneNode* a_scene)
	{
		if (!a_scene) {
			if (!idle) {
				idle = Create();
			}
			a_scene = idle.get();
		}
		if (a_scene == registered) {
			return;
		}
		// Slot 3 (0 world, 1 menu-3D, 2/3 free): an unregistered index crashed the first frame. On
		// game load/reset the engine clears the lights of every registered scene (ID 13280).
		REL::Relocation<void (*)(std::uint32_t, RE::ShadowSceneNode*)> registerScene{ REL::RelocationID(98982, 105635) };
		registerScene(kSlot, a_scene);
		registered = a_scene;
	}

	RE::ShadowSceneNode* Get()
	{
		if (!registered) {
			Show(nullptr);
		}
		return registered;
	}

	bool Shown(const RE::ShadowSceneNode* a_scene)
	{
		return a_scene && a_scene == registered && a_scene != idle.get();
	}

	void Clear(RE::ShadowSceneNode* a_scene)
	{
		if (!a_scene) {
			return;
		}
		// Attaching a cell under this scene also registers its geometry, particles and actor roots
		// here (the scene is the parent). The engine's detach cleans up the scene it thinks owns
		// the cell (the world's), so these stayed behind and the next cell's portal pass crashed on
		// the released cell's stale passes.
		auto& data = a_scene->GetRuntimeData();
		{
			RE::BSSpinLockGuard locker(data.objectListLock);
			data.litGeometry.clear();
			data.particleNodes.clear();
			data.actorRootNodes.clear();
		}
		{
			// Lights queued and never taken in or out (a scene not shown has no light update): the
			// space is going, and its lights to be removed are queued again below.
			RE::BSSpinLockGuard locker(data.lightQueueLock);
			data.lightQueueAdd.clear();
			data.lightQueueRemove.clear();
			data.unk190.clear();
		}
		// RemoveAllLights only queues the lights, and not even that before the scene's first light
		// update (ID 106332 reads the byte the update sets at +0x300): they leave the scene and
		// their shapes at its next update, which a scene let go never had. Left queued, the lights
		// stayed active in a scene used again for the next space. So the update is run here, once to
		// make the scene take removals and once to carry them out, without its per-light upkeep
		// (walking the scene again for every light that moved).
		// The removal (ID 106333) leaves a light paired with the shapes it lights: its destructor
		// undoes that, when the last reference goes. The patched Community Shaders holds the portal
		// scene's lights until its next portal pass, and let go there, a light came out of the city's
		// land behind Whiterun's gate after the pass's cull had built the land's passes with it:
		// walking out, the view back crashed drawing them (BSEffectShader::SetupGeometry). Undone
		// here, the shapes build their passes without it from the next cull on.
		ForEachLight(a_scene, [](RE::BSLight* a_light) { a_light->ClearGeometryList(); });
		const bool disabled = std::exchange(data.disableLightUpdate, true);
		UpdateLights(a_scene);
		a_scene->RemoveAllLights();
		UpdateLights(a_scene);
		data.disableLightUpdate = disabled;
		SEAMLESS_ASSERT(data.activeLights.empty() && data.activeShadowLights.empty());
	}

	void Retire(RE::NiPointer<RE::ShadowSceneNode> a_scene)
	{
		if (!a_scene) {
			return;
		}
		Clear(a_scene.get());
		if (a_scene.get() == registered) {
			Show(nullptr);
		}
		// A cell the release left under it (one the player is in, the engine's now): reused, the
		// next space would be drawn with it. Kept out of use instead, as every scene once was.
		const auto children = std::ranges::count_if(a_scene->GetChildren(), [](const RE::NiPointer<RE::NiAVObject>& a_child) { return a_child != nullptr; });
		if (children > 0) {
			logger::info("portal: a light scene let go with {} node(s) still under it; not used again", children);
			holding.push_back(std::move(a_scene));
			return;
		}
		retired.push_back(std::move(a_scene));
	}

	bool IsOurs(const RE::NiAVObject* a_top)
	{
		const char* name = ourName.load(std::memory_order_relaxed);
		return a_top && name && a_top->name.data() == name;
	}

	namespace
	{
		// A light is noted, not held, in each room it shines into (BSMultiBoundRoom::lights). The
		// scene's removal takes it out of them (ID 106333), but only while the light goes by the
		// scene's own graph: taken into ours before that, which has none, it stayed in the rooms the
		// player was in, and once it was gone the player's update read it there (ID 106350). The game
		// crashed as a Firebolt cast through an open doorway ended behind it (Fort Greymoor's prison).
		void LeaveRooms(const RE::ShadowSceneNode* a_scene, RE::BSLight* a_light)
		{
			const auto* graph = a_scene->GetRuntimeData().portalGraph;
			if (graph && a_light->portalGraph == graph && !a_light->objectNode) {
				static const REL::Relocation<void (*)(RE::BSLight*)> leaveRooms{ REL::RelocationID(101308, 108301) };
				leaveRooms(a_light);
			}
		}

		// The lights under a_cell3D out of an engine scene: those lit, and those waiting in its add
		// queue for its next light update.
		// The cell the player just left gets its lights made anew on the attach (ID 19059), and
		// those wait in the queue. Missed, they went live in the world scene for the frame of
		// arrival: the room walked into was lit by the one left behind as well (Jorrvaskr's hearth
		// through its living quarters), the whole screen flashed bright, and eye adaptation took a
		// few frames to dim it again.
		void TakeUnder(RE::ShadowSceneNode* a_scene, const RE::NiAVObject* a_cell3D, std::vector<RE::NiPointer<RE::BSLight>>& a_lit, std::vector<RE::NiPointer<RE::BSLight>>& a_queued)
		{
			// Collected first: RemoveLight edits the arrays being iterated.
			ForEachLight(a_scene, [&](RE::BSLight* a_light) {
				if (a_light->light && IsUnder(a_light->light.get(), a_cell3D)) {
					a_lit.emplace_back(a_light);
				}
			});
			for (auto& light : a_lit) {
				LeaveRooms(a_scene, light.get());
				a_scene->RemoveLight(light);
			}
			auto&               data = a_scene->GetRuntimeData();
			RE::BSSpinLockGuard locker(data.lightQueueLock);
			auto&               queue = data.lightQueueAdd;
			for (auto it = queue.begin(); it != queue.end();) {
				if (*it && (*it)->light && IsUnder((*it)->light.get(), a_cell3D)) {
					a_queued.push_back(*it);
					it = queue.erase(it);
				} else {
					++it;
				}
			}
		}
	}

	int Drop(const RE::NiAVObject* a_cell3D)
	{
		std::vector<RE::NiPointer<RE::BSLight>> lit;
		std::vector<RE::NiPointer<RE::BSLight>> queued;
		for (auto* engineScene : RE::BSShaderManager::State::GetSingleton().shadowSceneNode) {
			if (engineScene) {
				TakeUnder(engineScene, a_cell3D, lit, queued);
			}
		}
		return static_cast<int>(lit.size() + queued.size());
	}

	int Adopt(RE::ShadowSceneNode* a_scene, const RE::NiAVObject* a_cell3D, const std::vector<RE::NiPointer<RE::BSLight>>& a_coming)
	{
		auto* portal = a_scene;
		if (!portal || !a_cell3D) {
			return 0;
		}
		int moved = 0;
		// A street merged into an interior hangs in the world scene, where the engine registers one
		// of its lights again every frame; added to ours each time, the portal scene held it 1400
		// times after two minutes and the game crashed in the world scene's light list.
		std::unordered_set<const RE::BSLight*> ours;
		// By NiLight too: within a crossing the engine queues a second BSLight for each light of a
		// space that changed scene as it was (Take, Give). Taken in as well, each walked the scene
		// again: 42 of Belethor's, ~3 ms of walking out.
		std::unordered_set<const RE::NiLight*> lit;
		ForEachLight(portal, [&](RE::BSLight* a_light) {
			ours.insert(a_light);
			lit.insert(a_light->light.get());
		});
		for (auto& light : portal->GetRuntimeData().lightQueueAdd) {
			if (light) {
				lit.insert(light->light.get());
			}
		}
		for (auto& light : a_coming) {
			lit.insert(light->light.get());
		}
		for (auto* engineScene : RE::BSShaderManager::State::GetSingleton().shadowSceneNode) {
			if (!engineScene || engineScene == portal) {
				continue;
			}
			std::vector<RE::NiPointer<RE::BSLight>> lights;
			std::vector<RE::NiPointer<RE::BSLight>> queued;
			TakeUnder(engineScene, a_cell3D, lights, queued);
			for (const auto* taken : { &lights, &queued }) {
				for (auto& light : *taken) {
					if (ours.insert(light.get()).second && lit.insert(light->light.get()).second) {
						portal->AddLight(light.get());
						++moved;
					}
				}
			}
			if (!queued.empty()) {
				logger::info("portal: {} light(s) taken from the engine scene's add queue", queued.size());
			}
		}
		return moved;
	}

	bool LightUnder(const RE::BSLight* a_light, const RE::NiAVObject* a_ancestor)
	{
		return a_light->light && a_ancestor && IsUnder(a_light->light.get(), a_ancestor);
	}

	std::vector<RE::NiPointer<RE::BSLight>> Take(RE::ShadowSceneNode* a_scene, const LightFilter& a_which)
	{
		std::vector<RE::NiPointer<RE::BSLight>> taken;
		auto&                                   data = a_scene->GetRuntimeData();
		RE::BSSpinLockGuard                     locker(data.lightQueueLock);
		RE::BSTArray<RE::NiPointer<RE::BSLight>> kept;
		for (auto& light : data.activeLights) {
			if (light && light.get() != data.sunLight && light.get() != data.cloudLight && a_which(light.get())) {
				taken.push_back(light);
			} else {
				kept.push_back(light);
			}
		}
		data.activeLights = std::move(kept);
		return taken;
	}

	int Give(RE::ShadowSceneNode* a_scene, std::vector<RE::NiPointer<RE::BSLight>>& a_lights, const LightFilter& a_which)
	{
		auto&               data = a_scene->GetRuntimeData();
		RE::BSSpinLockGuard locker(data.lightQueueLock);
		int                 given = 0;
		std::erase_if(a_lights, [&](const RE::NiPointer<RE::BSLight>& a_light) {
			if (!a_which(a_light.get())) {
				return false;
			}
			const auto same = [&](const RE::NiPointer<RE::BSLight>& a_other) { return a_other && a_other->light == a_light->light; };
			if (std::ranges::any_of(data.activeLights, same) || std::ranges::any_of(data.lightQueueAdd, same)) {
				return false;
			}
			data.activeLights.push_back(a_light);
			++given;
			return true;
		});
		return given;
	}

	void Dispose(std::vector<RE::NiPointer<RE::BSLight>>& a_lights)
	{
		// Through a scene's own removal (Clear), which also takes each light out of its shapes' lists:
		// let go of as they are, the shapes would keep pointing at them. A scene with nothing else
		// in it: removed from the world's, the removal took the world's own light for the same
		// NiLight with it (35 of Whiterun's 53 street lights left).
		if (a_lights.empty()) {
			return;
		}
		static RE::NiPointer<RE::ShadowSceneNode> bin = Create();
		{
			RE::BSSpinLockGuard locker(bin->GetRuntimeData().lightQueueLock);
			for (auto& light : a_lights) {
				bin->GetRuntimeData().activeLights.push_back(light);
			}
		}
		// Clear, not RemoveAllLights alone: that only queued them in a scene that has no update, and
		// every light let go stayed for good, with its ~200 KB culling process.
		Clear(bin.get());
		a_lights.clear();
	}

	void Refresh(RE::ShadowSceneNode* a_scene, std::vector<RE::NiPointer<RE::BSLight>>& a_lights, std::size_t a_count)
	{
		auto&               data = a_scene->GetRuntimeData();
		RE::BSSpinLockGuard locker(data.lightQueueLock);
		for (std::size_t i = 0; i < a_count && !a_lights.empty(); ++i) {
			auto light = std::move(a_lights.back());
			a_lights.pop_back();
			// Only while it is still this scene's (ID 106335 + 0x1A0 walks for every light queued here).
			if (std::ranges::find(data.activeLights, light) != data.activeLights.end()) {
				data.unk190.push_back(light);
			}
		}
	}

	std::vector<RE::NiPointer<RE::BSLight>> WorldLights()
	{
		std::vector<RE::NiPointer<RE::BSLight>> lights;
		if (auto* world = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0]) {
			ForEachLight(world, [&](RE::BSLight* a_light) { lights.emplace_back(a_light); });
		}
		return lights;
	}

	void PrepareForView()
	{
		ForEachLight(Get(), [](RE::BSLight* a_light) {
			a_light->frustrumCull = 0;  // 0 = visible, 255 = culled
			a_light->lodDimmer = 1.0f;
		});
	}

	void PrepareUnshownForView(RE::ShadowSceneNode* a_scene)
	{
		if (!a_scene || a_scene == registered) {
			return;
		}
		UpdateLights(a_scene);
		ForEachLight(a_scene, [](RE::BSLight* a_light) {
			a_light->frustrumCull = 0;
			a_light->lodDimmer = 1.0f;
		});
	}

	json Describe(RE::ShadowSceneNode* a_scene, const RE::NiAVObject* a_cell3D)
	{
		if (!a_scene) {
			return nullptr;
		}
		auto&       data = a_scene->GetRuntimeData();
		int         cellLights = 0;
		std::size_t pairs = 0;
		ForEachLight(a_scene, [&](RE::BSLight* a_light) {
			if (a_light->light && a_cell3D && IsUnder(a_light->light.get(), a_cell3D)) {
				++cellLights;
			}
			pairs += a_light->geomList.size();
		});
		return {
			{ "sceneGraphIndex", data.sceneGraphIndex },
			{ "activeLights", data.activeLights.size() },
			{ "activeShadowLights", data.activeShadowLights.size() },
			{ "queuedAdd", data.lightQueueAdd.size() },
			{ "remoteCellLights", cellLights },
			{ "lightGeometryPairs", pairs },
			{ "litGeometry", data.litGeometry.size() },
			{ "particleNodes", data.particleNodes.size() },
			{ "actorRootNodes", data.actorRootNodes.size() },
		};
	}

	json DescribeAll(const RE::NiAVObject* a_cell3D)
	{
		json engine = json::array();
		for (auto* engineScene : RE::BSShaderManager::State::GetSingleton().shadowSceneNode) {
			engine.push_back(Describe(engineScene, a_cell3D));
		}
		// Diagnostics: raw values of the world scene's lights, to compare with the same lights
		// while they sit in the portal scene.
		json worldLights = json::array();
		if (auto* world = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0]) {
			for (auto& bsLight : world->GetRuntimeData().activeLights) {
				auto* ni = bsLight ? bsLight->light.get() : nullptr;
				if (!ni || worldLights.size() >= 40) {
					continue;
				}
				auto& d = ni->GetLightRuntimeData();
				worldLights.push_back(std::format("pos=({:.0f},{:.0f},{:.0f}) radius=({:.0f},{:.0f},{:.0f}) fade={:.2f} bits={:X}", ni->world.translate.x, ni->world.translate.y,
					ni->world.translate.z, d.radius.x, d.radius.y, d.radius.z, d.fade, std::bit_cast<std::uint32_t>(d.ambient.red)));
			}
		}
		return { { "engine", engine }, { "portal", Describe(Get(), a_cell3D) }, { "retired", retired.size() }, { "holding", holding.size() }, { "worldLights", worldLights } };
	}
}
