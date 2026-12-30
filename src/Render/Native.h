#pragma once

#include "Render/DoorwayPlanes.h"

struct ID3D11ShaderResourceView;

// The native backend (see Render/Backend.h): seamless rendering with the game's own shaders.
namespace Render::Native
{
	// Hooks the shaders' per-draw setup and the device context's draw calls. False if something
	// it needs isn't there (then the backend is off).
	bool Install();
	[[nodiscard]] bool Ready();

	// NativeMask.cpp: the doorway mask and the portal pass's far-door clip.
	void SetDoor(const float* a_door);
	void SetGatePassage(float a_depth);
	void SetPortalClip(const float* a_plane);
	void SetPortalPass(bool a_active);
	[[nodiscard]] json DescribeMask();

	// NativePortalShadows.cpp: the sun's shadows of the portal pass, as a shadow mask of its own built
	// from its depth (after its depth prepass) and the shadow maps drawn for its camera.
	struct PortalShadowInputs
	{
		ID3D11ShaderResourceView*         depth;
		ID3D11ShaderResourceView*         shadowMaps;
		RE::BSShadowDirectionalLight*     light;
		const RE::BSGraphics::ViewData*   view;       // the renderer's camera data the pass drew with
		RE::NiPoint3                      posAdjust;  // ... and its camera-relative origin
		float                             pictureWidth;
		float                             pictureHeight;
		std::uint32_t                     targetWidth;
		std::uint32_t                     targetHeight;
		float                             bias;
	};
	void BuildPortalShadowMask(const PortalShadowInputs& a_in);
	void EndPortalShadowMask();
	// The mask the portal pass's lighting draws read (PS t14) while it is drawn; nullptr: none.
	[[nodiscard]] ID3D11ShaderResourceView* PortalShadowMask();

	// NativeMergedSun.cpp: a merged city gate's other side in the shadows of its own things.
	struct MergedSun
	{
		RE::BSShadowDirectionalLight*     light;  // aimed as the world's sun, its shadow maps drawn:
		RE::BSGraphics::DepthStencilData* shadowMaps;
		RE::BSGraphics::DepthStencilData* volumetricMaps;
		RE::BSGraphics::RenderTargetData* mask;  // a target like the engine's shadow mask
		std::array<float, 2>              pictureScale;  // the part of it the main view is drawn into
	};
	// Main thread, before the player's view: for this view, or none.
	void SetMergedSun(const std::optional<MergedSun>& a_sun);
	void InstallMergedSunHooks();
	// Of those only the sun's shadow on surfaces, for a Community Shaders fork that reads the engine's mask.
	void InstallMergedSunMask();
	// A room's fourth shadow-casting lamp keeps its light while the street is merged in. Not for Open
	// Shaders, which has shadow maps of its own for every lamp.
	void InstallRoomLampHooks();
	[[nodiscard]] bool RoomLampsHooked();
	// Main thread, before the player's view: a target like the engine's shadow mask and the part of it the
	// view is drawn into; nullptr: no street is merged into a room.
	void SetRoomLampMask(RE::BSGraphics::RenderTargetData* a_mask, const std::array<float, 2>& a_pictureScale);
	[[nodiscard]] json DescribeMergedSun();

	// NativeLighting.cpp: the light of the merged space and of the portal pass.
	void SetMergedLighting(const float* a_lighting);
	void SetStreetSunColors(const RE::NiColor* a_sunlight, const RE::NiColor* a_ambient);
	void SetMergedFog(const float* a_fog);
	// The street merged into the interior: the engine draws the sun's shadows as outdoors.
	void SetStreetSun(bool a_on);
	[[nodiscard]] bool StreetSunOn();
	void InstallLightingHooks();
	[[nodiscard]] bool MergedDoorSet();  // NativeMask.cpp: a space is merged in this frame
	[[nodiscard]] std::optional<Doorway::Door> MergedDoor();
	[[nodiscard]] json DescribeLighting();

	// The world's sun light is the street's while this lives, with the street merged into an interior:
	// around the engine's setup of the grass and distant tree shaders (NativeMask.cpp), which take
	// their light from it and not from the pass. No shape is asked for: an interior has neither.
	class StreetSunSwap
	{
	public:
		StreetSunSwap();
		~StreetSunSwap();
		StreetSunSwap(const StreetSunSwap&) = delete;
		StreetSunSwap& operator=(const StreetSunSwap&) = delete;

	private:
		RE::NiDirectionalLight* sun = nullptr;  // nullptr: nothing changed
		RE::NiColor             ambient;
		RE::NiColor             diffuse;
		RE::NiPoint3            direction;
	};

	// Called by NativeMask.cpp's hook on BSLightingShader::SetupGeometry around the engine's own:
	// changes what the engine reads for this pass, and Restore puts everything back.
	struct LightingSwap
	{
		LightingSwap(RE::BSShader* a_shader, RE::BSRenderPass* a_pass);
		~LightingSwap();
		LightingSwap(const LightingSwap&) = delete;
		LightingSwap& operator=(const LightingSwap&) = delete;

		struct Saved;

	private:
		Saved* saved = nullptr;
	};
}
