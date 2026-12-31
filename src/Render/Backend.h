#pragma once

// Who draws the parts of seamless doors that need changes inside the shaders: the doorway mask
// (two spaces drawn in one pass, each only where the other isn't), the far door's clip in the
// portal pass, and the light of a room merged into the world.
//
// - Community Shaders, the SeamlessSkyrim fork (docs/COMMUNITY-SHADERS-PATCH.md): it replaces the
//   game's shaders and does all of it inside them. What they read of SeamlessSkyrim goes over whole
//   (Render/ShaderData.h, laid out by shaders/Common/Seamless.hlsli); the rest through its
//   SeamlessPortal_* exports.
// - Native: the game's own shaders, unchanged (also what ENB runs on). The mask is cut by the
//   rasterizer from clip distances a geometry shader of ours adds behind the engine's vertex
//   shader (Render/NativeMask.cpp); the light by changing what the engine hands its lighting
//   shader per draw (Render/NativeLighting.cpp).
// - None: a stock Community Shaders without the fork's exports, or the fork's patch of another
//   release (Render::kShaderDataVersion). It replaces the game's shaders and ignores what the
//   native backend sets up, so seamless rendering is off; crossing doors without a loading screen
//   still works.
//
// Chosen once at kDataLoaded, when every SKSE plugin is loaded. [Render] sBackend in
// SeamlessSkyrim.ini overrides the choice (auto, cs, native, none).
namespace Render::Native
{
	struct MergedSun;
}

namespace Render::Doorway
{
	struct Door;
}

namespace Render::Backend
{
	enum class Kind
	{
		kNone,
		kCommunityShaders,
		kNative,
	};

	void Install();

	[[nodiscard]] Kind        Current();
	[[nodiscard]] const char* Name();
	// A SeamlessSkyrim patch of Community Shaders of another release than this plugin is installed
	// and not used (Render::kShaderDataVersion differs).
	[[nodiscard]] bool PatchMismatch();
	// Tells the player so in a message box, the first time a game is loaded or started.
	void ReportPatchMismatch();
	// The game's own shaders draw (no Community Shaders loaded, the fork or not).
	[[nodiscard]] bool GameShaders();

	// A room can be drawn into the world (render-merge): something masks the two spaces.
	[[nodiscard]] bool CanMerge();
	// How many rooms can be merged at once, each masked at its own doorway and lit by its own
	// light: 4 with the fork, else 1. The native backend cuts the world into convex pieces per
	// doorway, and a shape near two doorways would multiply them: one room.
	inline constexpr int kMaxMergedRooms = 4;
	[[nodiscard]] int MergedRooms();
	// The fork's shaders mask at a doorway now: its shapes need their tags (SeamlessPortal_ShapeTag).
	[[nodiscard]] bool AnyMerged();

	// Render-merge, every frame while merged; nullptr when nothing is merged. a_door: doorway
	// centre (3), unit normal into the merged space (3), unit horizontal axis (3), half width, half
	// height, 1 with the camera in the merged space.
	// a_room: 0 the room the player can walk into (the only one with the camera inside), 1..3
	// rooms only seen from the street (below MergedRooms()).
	void SetMergedDoor(int a_room, const float* a_door);
	// The doorway's whole shape: the native backend cuts to it, the fork gets SetMergedDoor's array.
	// The doorway can be cut to any convex shape, tilted, and the other space further back than the
	// doorway (Doorway::Door's polygon, up and farClipExtra). The fork's shaders know an upright
	// rectangle only.
	[[nodiscard]] bool ShapesDoorways();
	void SetMergedDoorShape(int a_room, const Render::Doorway::Door* a_door);
	// The merged space's own light: directional colour (3), direction towards the light (3),
	// directional ambient as three rows of a 3x4 matrix (12), scale for its lights and ambient.
	// nullptr: lit like the world. a_sunScale: the image space's sunlight scale the engine would
	// multiply the directional colour by (the street's; 1 for a room).
	void SetMergedLighting(int a_room, const float* a_lighting, float a_sunScale);
	// The street merged into an interior (room 0): the sun light's sunlight and ambient colour as the
	// sky sets them outdoors, without the sunlight scale; nullptr: none. For the game's own grass and
	// distant tree shaders (native backend); the forks' take SetMergedLighting's.
	void SetStreetSunColors(const RE::NiColor* a_sunlight, const RE::NiColor* a_ambient);
	// What the fork's shaders multiply all lights on a_room's shapes by: that scale, 1 for a room lit
	// like the world.
	[[nodiscard]] float LightScale(int a_room);
	// A merged space's own fog (near, far, power, most it covers, near colour, far colour): the
	// street merged into an interior the weather's, a room its cell's. nullptr: fogged like the
	// world. The native backend: room 0 only.
	void SetMergedFog(int a_room, const float* a_fog);
	// Rooms merged into the street, seen from it: the street's fog (as SetMergedFog) for the air in
	// front of their doorways; nullptr: none. Community Shaders only.
	void SetFrontFog(const float* a_fog);
	// A room merged into the street, seen from it: the street's light coming in through its
	// doorway, as the radiance of the opening (rgb); nullptr: none. Community Shaders only.
	void SetMergedDaylight(int a_room, const float* a_daylight);
	// A room merged into the interior the player is in, or the street (room 0): its light coming out
	// through its doorway into the player's space, as the radiance of the opening (rgb); nullptr:
	// none. Community Shaders only.
	void SetHostDaylight(int a_room, const float* a_daylight);
	// Room 0's door swung across its doorway: up to two leaves, 8 floats each (centre xyz, unit
	// horizontal axis across xy, half width, half thickness, half height; world coordinates). The
	// composites take the pixels in them for the player's space's, as the leaves are drawn
	// (unmasked): told apart by position, they gave a leaf beyond the door plane the street's
	// ambient and the rest the room's, in rectangles. Community Shaders only.
	void SetDoorLeaves(const float* a_leaves, int a_count);
	// A city gate seen through as a merged door in room 0 (the portal pass draws the other side):
	// the world's own shapes are masked through it only up to a_depth beyond its plane, where its far
	// gate stands in the world; 0 when room 0 isn't a gate. Only when CanMaskGate().
	[[nodiscard]] bool CanMaskGate();
	// A city gate's other side can be drawn into the player's outdoors, both under one sky: what the
	// two share (Portal::Manager::IsSharedOutdoors) is left whole. Of the forks only those that shade
	// each side by its own sun shadows (SeamlessPortal_SetMergedSun).
	[[nodiscard]] bool CanMergeGates();
	// Those of the other side, drawn before the player's view, for this view; nullptr: none.
	void SetMergedSun(const Native::MergedSun* a_sun);
	void               SetGatePassage(float a_depth);
	// What was last set by SetMergedDoor (false: no room in a_room) and SetGatePassage, for what is
	// drawn outside the backend's shaders (the doorway pictures) to be masked the same way.
	[[nodiscard]] bool  MergedDoor(int a_room, float (&a_door)[12]);
	[[nodiscard]] float GatePassage();
	// The street merged into an interior gets the sun's shadows.
	void SetInteriorSun(bool a_on);
	[[nodiscard]] bool InteriorSun();
	// The backend draws the light in the air (volumetric lighting) of the street merged into an
	// interior, and keeps it out of the room's (SeamlessPortal_StreetAir: the Community Shaders 2 fork's shader).
	// Without it the street has none seen from inside, as before: the engine's own shader would
	// light the room's air too.
	[[nodiscard]] bool KeepsStreetAir();
	// The street merged into the interior: its worldspace (nullptr: none) and its placement there,
	// for Community Shaders 2.0's Physical Sky to draw its sky and distance as outdoors.
	void SetStreetSky(RE::TESWorldSpace* a_worldspace, const RE::NiTransform& a_toInterior);
	// Its cells, for Community Shaders 2 to know whose ground is drawn: the engine's grid is empty indoors.
	void SetStreetCells(const std::vector<RE::TESObjectCELL*>& a_cells);
	// The player walked out of a doorway: lighting that builds up over time is settled at once.
	void SettleSkylighting();
	// The camera was carried through a doorway into the other space for this frame.
	void CameraCut();
	// The player was carried into another space without a loading screen: what the shaders build
	// up over frames for the space they are in starts afresh (the fork's dynamic cubemaps), and IBL
	// keeps the street's light from inside until it has the outdoors (the fork).
	void SpaceChanged();
	// As above, through a city gate whose other side was merged and stays.
	void GateCrossed();
	// Whether the first frame drawn in a new space is lit as the ones after it. Without, the frame
	// before the crossing is shown again in its place (FrameHooks).
	bool FirstFrameRight();

	// Around the portal pass. a_sun: the light scene's sun, already carrying the other space's
	// light. The clip plane (unit normal, offset; pixels with dot(P, n) < offset are cut) is set
	// before Begin and cleared (nullptr) after End.
	void SetPortalClip(const float* a_plane);
	// The sun's shadows of an outdoor space the portal pass draws, rendered with its own shadow light
	// into shadow map arrays made like the engine's (Community Shaders fork only); set before Begin,
	// cleared (nullptr) after End.
	bool CanShadowPortal();
	// The outdoor worldspace the portal pass draws, or nullptr: the fork keeps its terrain's shadows
	// (Terrain Shadows) for it while the player's worldspace (a city's) has none of its own.
	void SetPortalWorldspace(RE::TESWorldSpace* a_worldspace);
	void SetPortalShadows(RE::BSShadowDirectionalLight* a_light, void* a_shadowMaps, void* a_volumetricShadowMaps);
	// a_camera: the camera the pass draws with; the fork turns the pass's depth back into distance
	// with its near and far (a city gate's portal camera has its near plane at the far gate).
	void BeginPortalPass(RE::NiDirectionalLight* a_sun, bool a_interior, const RE::NiCamera* a_camera);
	void EndPortalPass();

	// Community Shaders' Sky Sync: the sun's direction for an hour and its place on the sky.
	bool OutdoorSunDirection(float a_hour, const float* a_position, float* a_towardSun);
	// And the sunlight it gives the street outdoors (dimmed under the horizon, the moon's at night),
	// from a_sunlight, the weather's as vanilla blends it; left as it is without Sky Sync.
	// a_altitude: the street's height above its worldspace's water level. a_sunlightScale: what the
	// caller multiplies the result by, the street's image space's: a colour Sky Sync holds without
	// that scale (Physical Sky's) comes back divided by it.
	void StreetSunlight(float a_altitude, float a_sunlightScale, RE::NiColor& a_sunlight);

	// A light's colour as the game's: Community Shaders 2.0 gives the world's sun one already in
	// Linear Lighting's working space, which a copy onto another light must not carry.
	RE::NiColor GameLightColor(const RE::NiLight* a_light);
	// A colour of the game's in the shaders' working space (Community Shaders 2.0's Linear Lighting
	// converts the engine's own so); unchanged without it. For a value sent to the shaders alongside
	// ones measured off the drawn scene (SetMergedDaylight, SetHostDaylight), which are in it already.
	[[nodiscard]] RE::NiColor ToWorking(const RE::NiColor& a_color);

	// Whether shapes drawn with these shaders are cut at the far door in the portal pass. Community
	// Shaders cuts in its Lighting, Utility and Effect shaders; the native mask in every shader it hooks.
	[[nodiscard]] bool CutsPortalShader(RE::BSShader::Type a_type);
	// Whether the weather's rain and snow are masked at a merged doorway (the fork's particle
	// shader, the native cut on the game's): without it, rain let into an interior with the street
	// merged fell in the room too.
	[[nodiscard]] bool MasksPrecipitation();

	[[nodiscard]] json Describe();
}
