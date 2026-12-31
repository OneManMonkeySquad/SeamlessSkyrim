#include "Render/Backend.h"

#include "Paths.h"
#include "Render/Enb.h"
#include "Render/Native.h"
#include "Render/ShaderData.h"

#include <fstream>

namespace
{
	using Render::Backend::Kind;

	Kind        kind = Kind::kNone;
	std::string why = "not installed";  // how the choice came about, for the log and dump_world
	bool        communityShadersLoaded = false;  // and drawing: not switched off at an incompatible DLL

	// The SeamlessSkyrim patch of Community Shaders that is installed, as Render::kShaderDataVersion:
	// its DLL's and its Seamless.hlsli's, 0 for a patch from before they were versioned.
	int patchVersion = 0;
	int includeVersion = 0;
	// Set when the patch is another release's: what the player is told, in English (the menu's
	// translations load only with the menu).
	std::string patchMismatch;

	// The fork's exports (docs/COMMUNITY-SHADERS-PATCH.md); absent ones stay null.
	struct ForkApi
	{
		int (*version)() = nullptr;
		bool (*running)() = nullptr;
		void (*setShaderData)(int, const float*, int) = nullptr;
		bool (*streetIBL)() = nullptr;
		void (*colorToWorking)(float*) = nullptr;
		void (*setInteriorSun)(bool) = nullptr;
		void (*settleSkylighting)() = nullptr;
		void (*cameraCut)() = nullptr;
		void (*spaceChanged)() = nullptr;
		void (*gateCrossed)() = nullptr;
		bool (*firstFrameRight)() = nullptr;
		void (*setPortalShadows)(RE::BSShadowDirectionalLight*, void*, void*) = nullptr;
		void (*setMergedSun)(RE::BSShadowDirectionalLight*, void*, void*) = nullptr;
		bool (*sunFromMask)() = nullptr;
		bool (*streetAir)() = nullptr;
		void (*setPortalWorldspace)(RE::TESWorldSpace*) = nullptr;
		void (*setPortalCamera)(float, float) = nullptr;
		void (*beginPass)(RE::NiDirectionalLight*, bool) = nullptr;
		void (*endPass)() = nullptr;
		bool (*outdoorSunDirection)(float, const float*, float*) = nullptr;
		bool (*streetSunlight)(float, float*) = nullptr;
		bool (*streetSunlightScaled)(float, float, float*) = nullptr;
		void (*gameLightColor)(const RE::NiLight*, float*) = nullptr;
		void (*setStreetSky)(RE::TESWorldSpace*, const float*) = nullptr;
		void (*setStreetCells)(RE::TESObjectCELL* const*, int) = nullptr;
	} fork;

	template <class T>
	void Find(HMODULE a_module, const char* a_name, T& a_out)
	{
		a_out = reinterpret_cast<T>(::GetProcAddress(a_module, a_name));
	}

	void FindFork(HMODULE a_module)
	{
		Find(a_module, "SeamlessPortal_Version", fork.version);
		Find(a_module, "SeamlessPortal_Running", fork.running);
		Find(a_module, "SeamlessPortal_SetShaderData", fork.setShaderData);
		Find(a_module, "SeamlessPortal_StreetIBL", fork.streetIBL);
		Find(a_module, "SeamlessPortal_ColorToWorking", fork.colorToWorking);
		Find(a_module, "SeamlessPortal_SetInteriorSun", fork.setInteriorSun);
		Find(a_module, "SeamlessPortal_SettleSkylighting", fork.settleSkylighting);
		Find(a_module, "SeamlessPortal_CameraCut", fork.cameraCut);
		Find(a_module, "SeamlessPortal_SpaceChanged", fork.spaceChanged);
		Find(a_module, "SeamlessPortal_GateCrossed", fork.gateCrossed);
		Find(a_module, "SeamlessPortal_FirstFrameRight", fork.firstFrameRight);
		Find(a_module, "SeamlessPortal_SetPortalShadows", fork.setPortalShadows);
		Find(a_module, "SeamlessPortal_SetMergedSun", fork.setMergedSun);
		Find(a_module, "SeamlessPortal_SunFromMask", fork.sunFromMask);
		Find(a_module, "SeamlessPortal_StreetAir", fork.streetAir);
		Find(a_module, "SeamlessPortal_SetPortalWorldspace", fork.setPortalWorldspace);
		Find(a_module, "SeamlessPortal_SetPortalCamera", fork.setPortalCamera);
		Find(a_module, "SeamlessPortal_BeginPass", fork.beginPass);
		Find(a_module, "SeamlessPortal_EndPass", fork.endPass);
		Find(a_module, "SeamlessPortal_OutdoorSunDirection", fork.outdoorSunDirection);
		Find(a_module, "SeamlessPortal_StreetSunlight", fork.streetSunlight);
		Find(a_module, "SeamlessPortal_StreetSunlightScaled", fork.streetSunlightScaled);
		Find(a_module, "SeamlessPortal_GameLightColor", fork.gameLightColor);
		Find(a_module, "SeamlessPortal_SetStreetSky", fork.setStreetSky);
		Find(a_module, "SeamlessPortal_SetStreetCells", fork.setStreetCells);
	}

	// What was last set for the fork's shaders, built into Render::ShaderData at every change.
	struct Room
	{
		bool  enabled = false;
		float door[12]{};  // as SetMergedDoor takes it
		bool  hasLighting = false;
		float lighting[19]{};  // as SetMergedLighting takes it
		float sunScale = 1.0f;
		float daylight[3]{};
		float hostDaylight[3]{};
		bool  hasFog = false;
		float fog[10]{};  // as SetMergedFog takes it
	};
	// Every backend's merged doorways and gate passage as set, for Render::Backend::MergedDoor.
	struct
	{
		std::optional<std::array<float, 12>> doors[Render::Backend::kMaxMergedRooms];
		float                                gatePassage = 0.0f;
	} masked;

	struct
	{
		Room  rooms[Render::Backend::kMaxMergedRooms];
		bool  hasFrontFog = false;
		float frontFog[10]{};
		float gatePassage = 0.0f;
		bool  interiorSun = false;
		float portalClip[4]{};
		Render::Float4 doorLeaves[4]{};
		Render::Float4 streetGround[2]{};
	} state;

	bool AnyRoom()
	{
		return std::ranges::any_of(state.rooms, [](const Room& a_room) { return a_room.enabled; });
	}

	// SeamlessSkyrim's colours are the game's. Community Shaders 2.0's Linear Lighting converts the
	// engine's own before the shaders see them, and these the same way.
	Render::Float4 Working(const float* a_rgb, float a_w)
	{
		float color[3]{ a_rgb[0], a_rgb[1], a_rgb[2] };
		if (fork.colorToWorking) {
			fork.colorToWorking(color);
		}
		return { color[0], color[1], color[2], a_w };
	}

	void Fog(const float* a_fog, Render::Float4& a_param, Render::Float4& a_near, Render::Float4& a_far)
	{
		const float range = std::max(a_fog[1] - a_fog[0], 1.0f);
		a_param = { a_fog[0] / range, 1.0f / range, a_fog[2], a_fog[3] };
		a_near = Working(a_fog + 4, 1.0f);
		a_far = Working(a_fog + 7, 0.0f);
	}

	// For the world's passes. Doorway centres stay in world coordinates: the shader makes them
	// camera-relative with the camera of the pass being drawn.
	Render::ShaderData WorldData()
	{
		Render::ShaderData data;
		if (!AnyRoom()) {
			return data;
		}
		const auto& first = state.rooms[0];
		const bool cameraInside = first.enabled && first.door[11] > 0.5f;
		const float streetLight = !state.interiorSun ? 0.0f : fork.streetIBL && fork.streetIBL() ? 2.0f : 1.0f;
		data.params = { 1.0f, first.enabled ? state.gatePassage : 0.0f, cameraInside ? 1.0f : 0.0f, streetLight };
		for (int slot = 0; slot < Render::Backend::kMaxMergedRooms; ++slot) {
			const auto&  room = state.rooms[slot];
			const float* door = room.door;
			data.doorPlane[slot] = { door[3], door[4], door[5], room.enabled ? 1.0f : 0.0f };
			data.doorCenter[slot] = { door[0], door[1], door[2], door[9] };
			data.doorRight[slot] = { door[6], door[7], door[8], door[10] };
			if (room.enabled && room.hasLighting) {
				const float* light = room.lighting;
				// The sunlight scale on the converted colour, as Linear Lighting gives the engine's sun
				// its own. On the game's colour before the conversion, a scale of 1.6 came out as 2.8:
				// the street's sun through a doorway brighter than outside.
				auto& color = data.remoteDirColor[slot] = Working(light, 1.0f);
				color.x *= room.sunScale;
				color.y *= room.sunScale;
				color.z *= room.sunScale;
				data.remoteDirDirection[slot] = { light[3], light[4], light[5], light[18] };
				for (int row = 0; row < 3; ++row) {
					data.remoteAmbient[slot * 3 + row] = { light[6 + row * 4], light[7 + row * 4], light[8 + row * 4], light[9 + row * 4] };
				}
			}
			// Not converted as the game's colours are: the light through a doorway is measured off the
			// drawn scene (Snapshot::SpaceLight), already in the shaders' working space. Converted
			// again by Linear Lighting, a value over 1 grew faster than linearly, and what of the lit
			// room the street's measurement took in ran away (Bottled Shaders, Whiterun at night:
			// 100000 within seconds, the screen white).
			if (room.enabled) {
				data.roomDaylight[slot] = { room.daylight[0], room.daylight[1], room.daylight[2], 0.0f };
				data.hostDaylight[slot] = { room.hostDaylight[0], room.hostDaylight[1], room.hostDaylight[2], 0.0f };
			}
			if (room.enabled && room.hasFog) {
				auto& fog = data.remoteFog[slot];
				Fog(room.fog, fog.param, fog.nearColor, fog.farColor);
			}
		}
		if (state.hasFrontFog) {
			Fog(state.frontFog, data.frontFogParam, data.frontFogNear, data.frontFogFar);
		}
		if (first.enabled) {
			std::ranges::copy(state.doorLeaves, data.doorLeaves);
			std::ranges::copy(state.streetGround, data.streetGround);
		}
		return data;
	}

	// For a portal pass, which draws one space: only room 0's doorway (the others' shapes aren't in
	// it), and the room as from inside it. A city gate's doorway is in the world, not in the space
	// the pass draws.
	Render::ShaderData PortalData()
	{
		Render::ShaderData data = WorldData();
		data.portalClip = { state.portalClip[0], state.portalClip[1], state.portalClip[2], state.portalClip[3] };
		for (int slot = 1; slot < Render::Backend::kMaxMergedRooms; ++slot) {
			data.doorPlane[slot].w = 0.0f;
		}
		std::ranges::fill(data.roomDaylight, Render::Float4{});
		std::ranges::fill(data.hostDaylight, Render::Float4{});
		// In the player's space, which the pass doesn't draw: an interior's coordinates are another's.
		std::ranges::fill(data.doorLeaves, Render::Float4{});
		std::ranges::fill(data.streetGround, Render::Float4{});
		data.frontFogNear.w = 0.0f;
		if (state.rooms[0].enabled && state.gatePassage <= 0.0f) {
			data.params = { 1.0f, 0.0f, data.params.z, 0.0f };
		} else {
			data.doorPlane[0].w = 0.0f;
			data.params = {};
		}
		return data;
	}

	void Send(int a_view, const Render::ShaderData& a_data)
	{
		fork.setShaderData(a_view, &a_data.doorPlane[0].x, Render::kShaderDataFloat4s);
	}

	void SendWorld()
	{
		Send(0, WorldData());
	}

	std::string ReadChoice()
	{
		const auto ini = Paths::PluginDirectory() / "SeamlessSkyrim.ini";
		wchar_t    buffer[32]{};
		::GetPrivateProfileStringW(L"Render", L"sBackend", L"auto", buffer, static_cast<DWORD>(std::size(buffer)), ini.c_str());
		std::string choice;
		for (const wchar_t* c = buffer; *c; ++c) {
			choice += static_cast<char>(std::tolower(static_cast<unsigned char>(*c & 0x7F)));
		}
		return choice;
	}

	// Read where Community Shaders reads the shaders it compiles: relative to the working directory.
	int IncludeVersion()
	{
		std::ifstream file("Data/Shaders/Common/Seamless.hlsli");
		constexpr std::string_view kDefine = "#define SEAMLESS_VERSION ";
		for (std::string line; std::getline(file, line);) {
			if (line.starts_with(kDefine)) {
				return std::stoi(line.substr(kDefine.size()));
			}
		}
		return 0;
	}

	// Open Shaders reads the shadow maps themselves, the others the engine's screen-space mask of them.
	bool SunFromMask()
	{
		return fork.sunFromMask && fork.sunFromMask();
	}

	void UseNative(std::string a_why)
	{
		if (Render::Native::Install()) {
			kind = Kind::kNative;
			why = std::move(a_why);
		} else {
			kind = Kind::kNone;
			why = "the native backend could not hook the renderer";
		}
	}
}

namespace Render::Backend
{
	void Install()
	{
		Render::Enb::Detect();
		auto* communityShaders = ::GetModuleHandleW(L"CommunityShaders.dll");
		if (communityShaders) {
			FindFork(communityShaders);
			// Community Shaders switches itself off when it finds a DLL it can't run with (its message
			// box names it); the game's own shaders draw then, so the doorway is drawn as without it.
			// Only the fork says so; a patch of 0.12.1 or older doesn't, and is taken to be running.
			if (fork.running && !fork.running()) {
				logger::info("render: Community Shaders switched itself off at an incompatible DLL: drawn as without it");
				fork = {};
				communityShaders = nullptr;
			}
		}
		communityShadersLoaded = communityShaders != nullptr;
		// A patch of any release: before 0.8 it took each value through an export of its own.
		const bool patched = fork.setShaderData || fork.beginPass;
		if (patched) {
			patchVersion = fork.version ? fork.version() : 0;
			includeVersion = IncludeVersion();
		}
		// Not driven at all otherwise: its shaders would read the block by another layout, and its
		// exports may mean something else or be missing.
		const bool isFork = patched && patchVersion == kShaderDataVersion && includeVersion == kShaderDataVersion;
		if (isFork) {
			// Every base's patch of this version has them; called without a check.
			SEAMLESS_ASSERT(fork.setShaderData && fork.beginPass && fork.endPass && fork.setInteriorSun);
		} else if (patched) {
			const bool older = patchVersion < kShaderDataVersion || includeVersion < kShaderDataVersion;
			patchMismatch = std::format(
				"Seamless Skyrim: its patch of Community Shaders is from {} release than the mod, so rooms behind open doors "
				"aren't drawn into the world. Reinstall Seamless Skyrim and choose the patch for your shader mod "
				"(Community Shaders, Bottled Shaders or Open Shaders) in the installer.",
				older ? "an older" : "a newer");
			logger::error("render: Community Shaders' SeamlessSkyrim patch is {} release's (its DLL's version {}, Data/Shaders/Common/Seamless.hlsli's {}, this plugin's {}): not used",
				older ? "an older" : "a newer", patchVersion, includeVersion, kShaderDataVersion);
		}
		const auto choice = ReadChoice();
		if (choice == "cs" || choice == "communityshaders") {
			if (isFork) {
				kind = Kind::kCommunityShaders;
				why = "[Render] sBackend=cs";
			} else {
				why = patched          ? "[Render] sBackend=cs, but Community Shaders' SeamlessSkyrim patch is another release's" :
				      communityShaders ? "[Render] sBackend=cs, but Community Shaders is not the SeamlessSkyrim fork" :
				                         "[Render] sBackend=cs, but Community Shaders isn't loaded";
			}
		} else if (choice == "native") {
			// Allowed with Community Shaders loaded, for testing: the mask doesn't depend on the
			// shaders, but Community Shaders lights the world its own way and ignores the lights
			// handed to a pass.
			UseNative(communityShaders ? "[Render] sBackend=native (Community Shaders is loaded: the room's light won't match)" : "[Render] sBackend=native");
		} else if (choice == "none" || choice == "off") {
			why = "[Render] sBackend=none";
		} else if (isFork) {
			kind = Kind::kCommunityShaders;
			why = std::format("the SeamlessSkyrim fork of Community Shaders is loaded (patch version {})", patchVersion);
		} else if (communityShaders) {
			// It replaces the game's shaders; the native backend's lighting doesn't reach them, and
			// its mask has not been tried on them. sBackend=native tries anyway.
			why = patched ? "Community Shaders' SeamlessSkyrim patch is another release's: install this release's" : "Community Shaders is loaded but is not the SeamlessSkyrim fork";
		} else {
			UseNative(Render::Enb::Present() ? "no Community Shaders; ENB runs on the game's own shaders" : "no Community Shaders: the game's own shaders");
		}
		if (kind == Kind::kCommunityShaders && SunFromMask()) {
			Render::Native::InstallMergedSunMask();
		}
		if (kind == Kind::kCommunityShaders && (SunFromMask() || !fork.setMergedSun)) {
			Render::Native::InstallRoomLampHooks();
		}
		logger::info("render: backend {} ({})", Name(), why);
	}

	bool PatchMismatch()
	{
		return !patchMismatch.empty();
	}

	void ReportPatchMismatch()
	{
		// Once a session: the backend is chosen once, a message at every load would only nag.
		static bool reported = false;
		if (PatchMismatch() && !reported) {
			reported = true;
			RE::DebugMessageBox(patchMismatch.c_str());
		}
	}

	bool GameShaders()
	{
		return !communityShadersLoaded;
	}

	Kind Current()
	{
		return kind;
	}

	const char* Name()
	{
		switch (kind) {
		case Kind::kCommunityShaders:
			return "Community Shaders (SeamlessSkyrim fork)";
		case Kind::kNative:
			return Render::Enb::Present() ? "native (ENB)" : "native";
		default:
			return "none";
		}
	}

	bool CanMerge()
	{
		return kind == Kind::kCommunityShaders || (kind == Kind::kNative && Render::Native::Ready());
	}

	int MergedRooms()
	{
		return kind == Kind::kCommunityShaders ? kMaxMergedRooms : 1;
	}

	bool AnyMerged()
	{
		return kind == Kind::kCommunityShaders && AnyRoom();
	}

	void SetMergedDoor(int a_room, const float* a_door)
	{
		if (a_room < 0 || a_room >= MergedRooms()) {
			return;
		}
		masked.doors[a_room].reset();
		if (a_door && CanMerge()) {
			masked.doors[a_room].emplace();
			std::copy_n(a_door, 12, masked.doors[a_room]->begin());
			(*masked.doors[a_room])[11] = a_room == 0 ? a_door[11] : 0.0f;  // only room 0 can hold the camera
		}
		if (kind == Kind::kCommunityShaders) {
			auto& room = state.rooms[a_room];
			room.enabled = a_door != nullptr;
			if (a_door) {
				std::copy_n(a_door, std::size(room.door), room.door);
				// Only room 0 can hold the camera.
				room.door[11] = a_room == 0 ? a_door[11] : 0.0f;
			}
			SendWorld();
		} else if (kind == Kind::kNative) {
			Render::Native::SetDoor(a_door);
		}
	}

	bool ShapesDoorways()
	{
		return kind == Kind::kNative;
	}

	void SetMergedDoorShape(int a_room, const Render::Doorway::Door* a_door)
	{
		if (a_room < 0 || a_room >= MergedRooms()) {
			return;
		}
		if (kind == Kind::kNative) {
			if (a_room == 0) {
				Render::Native::SetDoorShape(a_door);
			}
			return;
		}
		if (!a_door) {
			SetMergedDoor(a_room, nullptr);
			return;
		}
		float arr[12]{};
		a_door->ToArray(arr);
		SetMergedDoor(a_room, arr);
	}

	void SetMergedLighting(int a_room, const float* a_lighting, float a_sunScale)
	{
		if (a_room < 0 || a_room >= MergedRooms()) {
			return;
		}
		if (kind == Kind::kCommunityShaders) {
			auto& room = state.rooms[a_room];
			room.hasLighting = a_lighting != nullptr;
			if (a_lighting) {
				std::copy_n(a_lighting, std::size(room.lighting), room.lighting);
				room.sunScale = a_sunScale;
			}
			SendWorld();
		} else if (kind == Kind::kNative) {
			if (a_lighting) {
				std::array<float, 19> scaled;
				std::copy_n(a_lighting, scaled.size(), scaled.begin());
				for (int i = 0; i < 3; ++i) {
					scaled[i] *= a_sunScale;
				}
				Render::Native::SetMergedLighting(scaled.data());
			} else {
				Render::Native::SetMergedLighting(nullptr);
			}
		}
	}

	void SetStreetSunColors(const RE::NiColor* a_sunlight, const RE::NiColor* a_ambient)
	{
		if (kind == Kind::kNative) {
			Render::Native::SetStreetSunColors(a_sunlight, a_ambient);
		}
	}

	float LightScale(int a_room)
	{
		const auto& room = state.rooms[a_room];
		return room.hasLighting ? room.lighting[18] : 1.0f;
	}

	void SetMergedFog(int a_room, const float* a_fog)
	{
		if (kind == Kind::kCommunityShaders && a_room >= 0 && a_room < MergedRooms()) {
			auto& room = state.rooms[a_room];
			room.hasFog = a_fog != nullptr;
			if (a_fog) {
				std::copy_n(a_fog, std::size(room.fog), room.fog);
			}
			SendWorld();
		} else if (kind == Kind::kNative && a_room == 0) {
			Render::Native::SetMergedFog(a_fog);
		}
	}

	// Not done by the native backend: both need the pixel shader.
	void SetFrontFog(const float* a_fog)
	{
		if (kind == Kind::kCommunityShaders) {
			state.hasFrontFog = a_fog != nullptr;
			if (a_fog) {
				std::copy_n(a_fog, std::size(state.frontFog), state.frontFog);
			}
			SendWorld();
		}
	}

	void SetMergedDaylight(int a_room, const float* a_daylight)
	{
		if (kind == Kind::kCommunityShaders && a_room >= 0 && a_room < MergedRooms()) {
			std::ranges::fill(state.rooms[a_room].daylight, 0.0f);
			if (a_daylight) {
				std::copy_n(a_daylight, 3, state.rooms[a_room].daylight);
			}
			SendWorld();
		}
	}

	void SetHostDaylight(int a_room, const float* a_daylight)
	{
		if (kind == Kind::kCommunityShaders && a_room >= 0 && a_room < MergedRooms()) {
			std::ranges::fill(state.rooms[a_room].hostDaylight, 0.0f);
			if (a_daylight) {
				std::copy_n(a_daylight, 3, state.rooms[a_room].hostDaylight);
			}
			SendWorld();
		}
	}

	void SetDoorLeaves(const float* a_leaves, int a_count)
	{
		if (kind != Kind::kCommunityShaders) {
			return;
		}
		std::ranges::fill(state.doorLeaves, Render::Float4{});
		// A hair beyond the leaves' faces: a pixel on one lies on its box's, and rebuilt from the
		// depth it fell on either side of it from one pixel to the next. Barely beyond their edges:
		// the floor at a leaf's foot is the space behind.
		constexpr float kFaces = 2.0f;
		constexpr float kEdges = 0.5f;
		for (int i = 0; i < a_count && i < 2; ++i) {
			const float* leaf = a_leaves + i * 8;
			state.doorLeaves[i * 2] = { leaf[0], leaf[1], leaf[2], leaf[7] + kEdges };
			state.doorLeaves[i * 2 + 1] = { leaf[3], leaf[4], leaf[5] + kEdges, leaf[6] + kFaces };
		}
		SendWorld();
	}

	bool CanMaskGate()
	{
		return kind == Kind::kCommunityShaders || (kind == Kind::kNative && Render::Native::Ready());
	}

	bool CanMergeGates()
	{
		return kind == Kind::kCommunityShaders ? fork.setMergedSun != nullptr : kind == Kind::kNative && Render::Native::Ready();
	}

	void SetMergedSun(const Native::MergedSun* a_sun)
	{
		if (kind == Kind::kNative || SunFromMask()) {
			Render::Native::SetMergedSun(a_sun ? std::optional(*a_sun) : std::nullopt);
		}
		if (kind == Kind::kCommunityShaders && fork.setMergedSun) {
			fork.setMergedSun(a_sun ? a_sun->light : nullptr, a_sun ? a_sun->shadowMaps->depthSRV : nullptr, a_sun ? a_sun->volumetricMaps->depthSRV : nullptr);
		}
	}

	bool MergedDoor(int a_room, float (&a_door)[12])
	{
		const auto& door = masked.doors[a_room];
		if (door) {
			std::ranges::copy(*door, a_door);
		}
		return door.has_value();
	}

	float GatePassage()
	{
		return masked.gatePassage;
	}

	void SetGatePassage(float a_depth)
	{
		masked.gatePassage = a_depth;
		if (kind == Kind::kCommunityShaders) {
			state.gatePassage = a_depth;
			SendWorld();
		} else if (kind == Kind::kNative) {
			Render::Native::SetGatePassage(a_depth);
		}
	}

	void SetStreetSky(RE::TESWorldSpace* a_worldspace, const RE::NiTransform& a_toInterior)
	{
		const auto  toStreet = a_toInterior.Invert();
		const auto  turn = toStreet.rotate * toStreet.scale;
		state.streetGround[0] = { turn.entry[0][0], turn.entry[0][1], toStreet.translate.x, a_worldspace ? 1.0f : 0.0f };
		state.streetGround[1] = { turn.entry[1][0], turn.entry[1][1], toStreet.translate.y, toStreet.translate.z };
		if (kind == Kind::kCommunityShaders && fork.setStreetSky) {
			// Rows of the rotation, then interior z = street z * scale + offset.
			float placement[11]{};
			for (int row = 0; row < 3; ++row) {
				for (int column = 0; column < 3; ++column) {
					placement[row * 3 + column] = a_toInterior.rotate.entry[row][column];
				}
			}
			placement[9] = a_toInterior.scale;
			placement[10] = a_toInterior.translate.z;
			fork.setStreetSky(a_worldspace, a_worldspace ? placement : nullptr);
			SendWorld();
		}
	}

	void SetStreetCells(const std::vector<RE::TESObjectCELL*>& a_cells)
	{
		if (kind == Kind::kCommunityShaders && fork.setStreetCells) {
			fork.setStreetCells(a_cells.data(), static_cast<int>(a_cells.size()));
		}
	}

	void SetInteriorSun(bool a_on)
	{
		if (kind == Kind::kCommunityShaders) {
			fork.setInteriorSun(a_on);
			state.interiorSun = a_on;
			SendWorld();
		} else if (kind == Kind::kNative) {
			Render::Native::SetStreetSun(a_on);
		}
	}

	bool InteriorSun()
	{
		return kind == Kind::kCommunityShaders ? state.interiorSun : kind == Kind::kNative && Render::Native::StreetSunOn();
	}

	void SettleSkylighting()
	{
		// The game's own lighting has nothing that builds up over time like CS's skylighting.
		if (kind == Kind::kCommunityShaders && fork.settleSkylighting) {
			fork.settleSkylighting();
		}
	}

	void CameraCut()
	{
		// Frame generation is Community Shaders' (FSR's): without it every frame is a rendered one.
		if (kind == Kind::kCommunityShaders && fork.cameraCut) {
			fork.cameraCut();
		}
	}

	void GateCrossed()
	{
		if (kind == Kind::kCommunityShaders) {
			fork.gateCrossed();
		}
	}

	void SpaceChanged()
	{
		if (kind == Kind::kCommunityShaders && fork.spaceChanged) {
			fork.spaceChanged();
		}
	}

	bool FirstFrameRight()
	{
		return kind == Kind::kCommunityShaders && fork.firstFrameRight && fork.firstFrameRight();
	}

	void SetPortalClip(const float* a_plane)
	{
		if (kind == Kind::kCommunityShaders) {
			std::ranges::fill(state.portalClip, 0.0f);
			if (a_plane) {
				std::copy_n(a_plane, std::size(state.portalClip), state.portalClip);
			}
		} else if (kind == Kind::kNative) {
			Render::Native::SetPortalClip(a_plane);
		}
	}

	bool CanShadowPortal()
	{
		return kind == Kind::kCommunityShaders && fork.setPortalShadows;
	}

	bool KeepsStreetAir()
	{
		return kind == Kind::kCommunityShaders && fork.streetAir && fork.streetAir();
	}

	void SetPortalShadows(RE::BSShadowDirectionalLight* a_light, void* a_shadowMaps, void* a_volumetricShadowMaps)
	{
		if (CanShadowPortal()) {
			fork.setPortalShadows(a_light, a_shadowMaps, a_volumetricShadowMaps);
		}
	}

	void SetPortalWorldspace(RE::TESWorldSpace* a_worldspace)
	{
		if (kind == Kind::kCommunityShaders && fork.setPortalWorldspace) {
			fork.setPortalWorldspace(a_worldspace);
		}
	}

	void BeginPortalPass(RE::NiDirectionalLight* a_sun, bool a_interior, const RE::NiCamera* a_camera)
	{
		if (kind == Kind::kCommunityShaders) {
			if (fork.setPortalCamera) {
				const auto& frustum = a_camera->GetRuntimeData2().viewFrustum;
				fork.setPortalCamera(frustum.fNear, frustum.fFar);
			}
			// The fork uploads its per-frame lighting once per frame, for the world: around the
			// portal pass it must describe the other side. The game's shaders read the sun and the
			// ambient the portal code already set, per draw.
			Send(1, PortalData());
			fork.beginPass(a_sun, a_interior);
		} else if (kind == Kind::kNative) {
			Render::Native::SetPortalPass(true);
		}
	}

	void EndPortalPass()
	{
		if (kind == Kind::kCommunityShaders) {
			fork.endPass();
		} else if (kind == Kind::kNative) {
			Render::Native::SetPortalPass(false);
		}
	}

	bool OutdoorSunDirection(float a_hour, const float* a_position, float* a_towardSun)
	{
		return kind == Kind::kCommunityShaders && fork.outdoorSunDirection && fork.outdoorSunDirection(a_hour, a_position, a_towardSun);
	}

	void StreetSunlight(float a_altitude, float a_sunlightScale, RE::NiColor& a_sunlight)
	{
		if (kind != Kind::kCommunityShaders) {
			return;
		}
		if (fork.streetSunlightScaled) {
			fork.streetSunlightScaled(a_altitude, a_sunlightScale, &a_sunlight.red);
		} else if (fork.streetSunlight) {
			// A patch from before the scale was passed: it takes the frame's image space's, which
			// indoors is the interior's.
			fork.streetSunlight(a_altitude, &a_sunlight.red);
		}
	}

	RE::NiColor GameLightColor(const RE::NiLight* a_light)
	{
		if (kind == Kind::kCommunityShaders && fork.gameLightColor) {
			RE::NiColor color;
			fork.gameLightColor(a_light, &color.red);
			return color;
		}
		return a_light->GetLightRuntimeData().diffuse;
	}

	RE::NiColor ToWorking(const RE::NiColor& a_color)
	{
		const auto working = Working(&a_color.red, 0.0f);
		return { working.x, working.y, working.z };
	}

	bool CutsPortalShader(RE::BSShader::Type a_type)
	{
		switch (kind) {
		case Kind::kCommunityShaders:
		case Kind::kNative:
			return a_type == RE::BSShader::Type::Lighting || a_type == RE::BSShader::Type::Utility || a_type == RE::BSShader::Type::Effect;
		default:
			return false;
		}
	}

	bool MasksPrecipitation()
	{
		return kind == Kind::kCommunityShaders || kind == Kind::kNative;
	}

	json Describe()
	{
		json out = {
			{ "backend", Name() },
			{ "why", why },
			{ "canMerge", CanMerge() },
			{ "communityShadersLoaded", communityShadersLoaded },
			{ "communityShadersFork", fork.setShaderData != nullptr },
			{ "patchVersion", patchVersion },
			{ "patchIncludeVersion", includeVersion },
			{ "pluginShaderDataVersion", kShaderDataVersion },
			{ "mergedRooms", MergedRooms() },
			{ "masksGates", CanMaskGate() },
			{ "mergesGates", CanMergeGates() },
			{ "keepsStreetAir", KeepsStreetAir() },
			{ "mergedSun", Render::Native::DescribeMergedSun() },
			{ "enb", Render::Enb::Describe() },
		};
		if (kind == Kind::kNative) {
			out["mask"] = Render::Native::DescribeMask();
			out["lighting"] = Render::Native::DescribeLighting();
		}
		return out;
	}
}

// Asked by the fork's Light Limit Fix for a merged room's lights: its doorway as SetMergedDoor took
// it; false while nothing is merged behind it.
extern "C" __declspec(dllexport) bool SeamlessPortal_MergedRoomDoor(int a_room, float* a_door)
{
	const auto& room = state.rooms[a_room];
	std::copy_n(room.door, std::size(room.door), a_door);
	return room.enabled;
}
