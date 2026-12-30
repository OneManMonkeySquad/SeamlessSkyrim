#include "Render/Native.h"

#include "Bridge/Perf.h"
#include "Hooks.h"
#include "Render/Backend.h"
#include "Render/DoorwayPlanes.h"
#include "Render/SavedContext.h"

#include <DirectXMath.h>
#include <d3d11.h>
#include <d3dcompiler.h>

// The sun's shadows with a city gate's other side merged into the player's outdoors.
//
// The other side has shadow maps of its own (PortalRender's RenderMergedSun says why), and the engine
// reads the world's in two places. On surfaces: the lighting shader takes the sun's shadow from one
// screen-space mask that the engine draws before the lighting pass, light by light (ID 107141). In the
// air: a compute shader fills the space before the camera, cell by cell, with the light the volumetric
// lighting then adds up along each line of sight (ID 107023).
//
// Both are run a second time here, by the engine's own shader, with the other side's light and maps
// and into a texture of ours: the two sides' shadows then have the same soft edges, the same grain.
// Of that second result what lies on the other side goes into the engine's.
//
// The mask is also done for a Community Shaders fork whose shaders read it (SeamlessPortal_SunFromMask).
//
// And a room's lamps with the street merged into it. The mask has four channels: the sun has the first,
// and the engine (ID 107137) leaves out the lamps it has none for. A room has no sun of its own, so one
// made with four such lamps lost one while its door stood open, another in every launch. The room's
// things don't read the sun's channel and the street's don't read the room's lamps': one lamp shares
// it, with its shadows put in where the room is.
namespace
{
	using Render::Doorway::Door;
	using Render::Doorway::Plane;
	using Render::Native::MergedSun;

	std::optional<MergedSun> mergedSun;  // main thread, as is rendering

	struct Stats
	{
		std::uint64_t masks = 0;
		std::uint64_t airs = 0;
		std::uint64_t lamps = 0;
	} stats;

	constexpr std::uint32_t kMaskChannels = 4;

	struct RoomLamps
	{
		bool                              hooked = false;
		RE::BSGraphics::RenderTargetData* mask = nullptr;  // SetRoomLampMask
		std::array<float, 2>              pictureScale{};
		RE::BSShadowLight*                sharing = nullptr;  // the lamp in the sun's channel in this view
	} roomLamps;

	// Read and written by the code put into ID 107137 (InstallRoomLampHooks).
	struct FirstChannel
	{
		std::uint32_t value = 1;  // the first channel for a lamp while the sun has one
		std::uint32_t used = 0;   // 1: the engine got there. Open Shaders counts its lamps itself
	} firstChannel;

	struct Constants
	{
		float viewProjInverse[16];  // camera-relative clip to camera-relative world (the engine's)
		float planes[5][4];         // the space seen through the doorway, camera-relative
		float picture[2];           // the picture's part of the target (pixels)
		float through;              // 1: some line of sight passes the doorway
		float cameraMerged;
	};

	// What ID 107027 fills in for the compute shader; the shadow maps' projections, camera-relative,
	// are all that is the light's own.
	struct AirConstants
	{
		float camera[32];
		float shadowMapProj[3][3][4];
		float rest[28];
	};
	static_assert(sizeof(AirConstants) == 0x180);

	struct Pipeline
	{
		ID3D11VertexShader*      vertexShader = nullptr;
		ID3D11PixelShader*       choose = nullptr;
		ID3D11ComputeShader*     chooseAir = nullptr;
		ID3D11Buffer*            constants = nullptr;
		ID3D11Buffer*            airConstants = nullptr;
		ID3D11DepthStencilState* noDepth = nullptr;
		ID3D11RasterizerState*   raster = nullptr;
		ID3D11BlendState*        sunOnly = nullptr;
	} pipeline;

	// The other side's light in the air: a texture like the engine's.
	struct Air
	{
		D3D11_TEXTURE3D_DESC       desc{};
		ID3D11Texture3D*           texture = nullptr;
		ID3D11UnorderedAccessView* write = nullptr;
		ID3D11ShaderResourceView*  read = nullptr;
	} air;

	constexpr char kSource[] = R"(
		cbuffer Merged : register(b0)
		{
			row_major float4x4 ViewProjInverse;  // as the engine keeps it: v * M
			float4 Planes[5];
			float2 Picture;
			float  Through;
			float  CameraMerged;
		};

		// The points of the merged space, told apart as the shapes are cut (Render/DoorwayPlanes.h).
		bool OfMergedSpace(float4 relative)
		{
			bool beyond = Through > 0;
			[unroll] for (int i = 0; i < 5; ++i) {
				beyond = beyond && dot(Planes[i], relative) >= 0;
			}
			return beyond != (CameraMerged > 0);
		}

		float4 VS(uint id : SV_VertexID) : SV_Position
		{
			float2 uv = float2((id << 1) & 2, id & 2);
			return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
		}

		Texture2D<float>  Depth : register(t0);
		Texture2D<float4> OtherMask : register(t1);

		float4 Choose(float4 position : SV_Position) : SV_Target
		{
			float2 ndc = float2(position.x / Picture.x * 2 - 1, 1 - position.y / Picture.y * 2);
			float4 relative = mul(float4(ndc, Depth.Load(int3(position.xy, 0)), 1), ViewProjInverse);
			if (!OfMergedSpace(relative / relative.w)) {
				discard;
			}
			return OtherMask.Load(int3(position.xy, 0));
		}

		// The engine's own (ID 107027), and its table of how the cells lie in depth.
		cbuffer Air : register(b1)
		{
			row_major float4x4 AirViewProj;
			row_major float4x4 AirViewProjInverse;
			float4 AirUnused[12];
			float4 AirSize;
		};
		Texture1D<float>    AirDepths : register(t2);
		SamplerState        AirDepthsSampler : register(s2);
		Texture3D<float4>   OtherAir : register(t0);
		RWTexture3D<float4> EngineAir : register(u0);
		RWTexture3D<float4> EngineAirCopy : register(u1);  // they take turns as the light is added up

		[numthreads(32, 32, 1)]
		void ChooseAir(uint3 cell : SV_DispatchThreadID)
		{
			float3 at = float3(cell.xy + 0.5, cell.z - 1.0) / AirSize.xyz;  // as the engine's shader places them
			float4 relative = mul(AirViewProjInverse, float4(2 * at.x - 1, 1 - 2 * at.y, AirDepths.SampleLevel(AirDepthsSampler, at.z, 0), 1));
			if (OfMergedSpace(relative / relative.w)) {
				EngineAir[cell] = EngineAirCopy[cell] = OtherAir[cell];
			}
		}
	)";

	ID3DBlob* Compile(const char* a_entry, const char* a_profile)
	{
		ID3DBlob*     code = nullptr;
		ID3DBlob*     errors = nullptr;
		const HRESULT result = ::D3DCompile(kSource, sizeof(kSource) - 1, "SeamlessMergedSun", nullptr, nullptr, a_entry, a_profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
		if (FAILED(result)) {
			logger::critical("render: merged sun {} failed: {}", a_entry, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
		}
		SEAMLESS_ASSERT(SUCCEEDED(result));
		if (errors) {
			errors->Release();
		}
		return code;
	}

	void EnsurePipeline(ID3D11DeviceContext* a_context)
	{
		if (pipeline.vertexShader) {
			return;
		}
		ID3D11Device* device = nullptr;
		a_context->GetDevice(&device);
		auto*                    vs = Compile("VS", "vs_5_0");
		auto*                    choose = Compile("Choose", "ps_5_0");
		auto*                    chooseAir = Compile("ChooseAir", "cs_5_0");
		const D3D11_BUFFER_DESC  buffer{ sizeof(Constants), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
		const D3D11_BUFFER_DESC  airBuffer{ sizeof(AirConstants), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
		D3D11_DEPTH_STENCIL_DESC noDepth{};
		D3D11_RASTERIZER_DESC    raster{};
		raster.FillMode = D3D11_FILL_SOLID;
		raster.CullMode = D3D11_CULL_NONE;
		D3D11_BLEND_DESC sunOnly{};
		sunOnly.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED;
		const bool made = SUCCEEDED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &pipeline.vertexShader)) &&
		                  SUCCEEDED(device->CreatePixelShader(choose->GetBufferPointer(), choose->GetBufferSize(), nullptr, &pipeline.choose)) &&
		                  SUCCEEDED(device->CreateComputeShader(chooseAir->GetBufferPointer(), chooseAir->GetBufferSize(), nullptr, &pipeline.chooseAir)) &&
		                  SUCCEEDED(device->CreateBuffer(&buffer, nullptr, &pipeline.constants)) && SUCCEEDED(device->CreateBuffer(&airBuffer, nullptr, &pipeline.airConstants)) &&
		                  SUCCEEDED(device->CreateDepthStencilState(&noDepth, &pipeline.noDepth)) && SUCCEEDED(device->CreateRasterizerState(&raster, &pipeline.raster)) &&
		                  SUCCEEDED(device->CreateBlendState(&sunOnly, &pipeline.sunOnly));
		SEAMLESS_ASSERT(made);
		for (auto* blob : { vs, choose, chooseAir }) {
			blob->Release();
		}
		device->Release();
	}

	template <class Data>
	void Upload(ID3D11DeviceContext* a_context, ID3D11Buffer* a_buffer, const Data& a_data)
	{
		D3D11_MAPPED_SUBRESOURCE mapped{};
		SEAMLESS_ASSERT(SUCCEEDED(a_context->Map(a_buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)));
		std::memcpy(mapped.pData, &a_data, sizeof(a_data));
		a_context->Unmap(a_buffer, 0);
	}

	// Like the engine's, whose size follows the volumetric lighting's quality.
	void EnsureAir(ID3D11DeviceContext* a_context, ID3D11UnorderedAccessView* a_engines)
	{
		ID3D11Resource* resource = nullptr;
		a_engines->GetResource(&resource);
		D3D11_TEXTURE3D_DESC desc{};
		static_cast<ID3D11Texture3D*>(resource)->GetDesc(&desc);
		resource->Release();
		if (std::memcmp(&desc, &air.desc, sizeof(desc)) == 0) {
			return;
		}
		if (air.texture) {
			air.read->Release();
			air.write->Release();
			air.texture->Release();
		}
		air.desc = desc;
		D3D11_UNORDERED_ACCESS_VIEW_DESC write{};
		a_engines->GetDesc(&write);
		const CD3D11_SHADER_RESOURCE_VIEW_DESC read(D3D11_SRV_DIMENSION_TEXTURE3D, write.Format);
		ID3D11Device*                          device = nullptr;
		a_context->GetDevice(&device);
		SEAMLESS_ASSERT(SUCCEEDED(device->CreateTexture3D(&desc, nullptr, &air.texture)) && SUCCEEDED(device->CreateUnorderedAccessView(air.texture, &write, &air.write)) &&
						SUCCEEDED(device->CreateShaderResourceView(air.texture, &read, &air.read)));
		device->Release();
	}

	D3D11_TEXTURE2D_DESC DescOf(REX::W32::ID3D11Texture2D* a_texture)
	{
		D3D11_TEXTURE2D_DESC desc{};
		reinterpret_cast<ID3D11Texture2D*>(a_texture)->GetDesc(&desc);
		return desc;
	}

	RE::NiPoint3 Eye()
	{
		return RE::BSGraphics::RendererShadowState::GetSingleton()->GetRuntimeData().posAdjust.getEye();
	}

	// How the points of the space behind room 0's doorway are told in this view.
	std::optional<Constants> SpaceBehindDoor()
	{
		float raw[12];
		if (!Render::Backend::MergedDoor(0, raw)) {
			return std::nullopt;
		}
		const auto door = Door::From(raw);
		const auto eyeAt = Eye();
		Plane      planes[5];
		const bool through = Render::Doorway::Planes(door, { eyeAt.x, eyeAt.y, eyeAt.z }, planes);
		Constants c{};
		for (int i = 0; i < 5 && through; ++i) {
			for (int k = 0; k < 3; ++k) {
				c.planes[i][k] = static_cast<float>(planes[i].n[k]);
			}
			c.planes[i][3] = static_cast<float>(planes[i].At({ eyeAt.x, eyeAt.y, eyeAt.z }));
		}
		c.through = through ? 1.0f : 0.0f;
		c.cameraMerged = door.cameraMerged ? 1.0f : 0.0f;
		return c;
	}

	// The same with a merged gate's sun set; none: nothing of its space is seen.
	std::optional<Constants> MergedSpace()
	{
		const auto space = mergedSun ? SpaceBehindDoor() : std::nullopt;
		return space && (space->through > 0.0f || space->cameraMerged > 0.0f) ? space : std::nullopt;
	}

	// The mask's draws go into the target the engine's table names; the table is read as the draw
	// applies its bindings.
	void BindMask(std::uint32_t a_mode)
	{
		using Set = void (*)(void*, std::uint32_t, std::uint32_t, std::uint32_t, bool);
		static REL::Relocation<Set>            set{ REL::RelocationID(75646, 77453) };
		static REL::Relocation<std::uintptr_t> manager{ REL::RelocationID(524970, 411451) };
		set(reinterpret_cast<void*>(manager.address()), 0, RE::RENDER_TARGETS::kSHADOW_MASK, a_mode, true);
	}

	// What a_mask holds in the space a_space tells goes into the sun's channel of the engine's mask.
	void PutIntoSunChannel(Constants a_space, const RE::BSGraphics::RenderTargetData& a_mask, const std::array<float, 2>& a_pictureScale)
	{
		auto*       renderer = RE::BSGraphics::Renderer::GetSingleton();
		const auto& engineMask = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kSHADOW_MASK];
		auto*       context = reinterpret_cast<ID3D11DeviceContext*>(renderer->GetRuntimeData().context);
		EnsurePipeline(context);
		{
			const auto          view = RE::BSGraphics::RendererShadowState::GetSingleton()->GetRuntimeData().cameraData.getEye();
			const auto          inverse = DirectX::XMMatrixInverse(nullptr, DirectX::XMLoadFloat4x4(reinterpret_cast<const DirectX::XMFLOAT4X4*>(&view.viewProjMat)));
			DirectX::XMFLOAT4X4 stored;
			DirectX::XMStoreFloat4x4(&stored, inverse);
			std::memcpy(a_space.viewProjInverse, &stored, sizeof(a_space.viewProjInverse));
		}
		const auto maskDesc = DescOf(engineMask.texture);
		a_space.picture[0] = static_cast<float>(maskDesc.Width) * a_pictureScale[0];
		a_space.picture[1] = static_cast<float>(maskDesc.Height) * a_pictureScale[1];
		Upload(context, pipeline.constants, a_space);

		const Render::SavedContext saved(context);
		const D3D11_VIEWPORT       picture{ 0, 0, a_space.picture[0], a_space.picture[1], 0, 1 };
		auto* const                target = reinterpret_cast<ID3D11RenderTargetView*>(engineMask.RTV);
		context->VSSetShader(pipeline.vertexShader, nullptr, 0);
		context->GSSetShader(nullptr, nullptr, 0);
		context->PSSetShader(pipeline.choose, nullptr, 0);
		context->IASetInputLayout(nullptr);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		context->RSSetState(pipeline.raster);
		context->RSSetViewports(1, &picture);
		context->PSSetConstantBuffers(0, 1, &pipeline.constants);
		context->OMSetRenderTargets(1, &target, nullptr);
		context->OMSetDepthStencilState(pipeline.noDepth, 0);
		context->OMSetBlendState(pipeline.sunOnly, nullptr, 0xFFFFFFFF);
		ID3D11ShaderResourceView* const read[2]{ reinterpret_cast<ID3D11ShaderResourceView*>(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].depthSRV),
			reinterpret_cast<ID3D11ShaderResourceView*>(a_mask.SRV) };
		context->PSSetShaderResources(0, 2, read);
		context->Draw(3, 0);
	}

	// ID 107141's draw of the sun's part of the mask.
	struct SunMaskHook
	{
		static void Thunk(RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_flags)
		{
			func(a_pass, a_technique, a_alphaTest, a_flags);
			const auto space = MergedSpace();
			if (!space) {
				return;
			}
			++stats.masks;
			Perf::GpuBegin("gpu merged sun mask");

			auto*      renderer = RE::BSGraphics::Renderer::GetSingleton();
			auto&      targets = renderer->GetRuntimeData().renderTargets;
			auto&      depths = renderer->GetDepthStencilData().depthStencils;
			auto&      maskTarget = targets[RE::RENDER_TARGETS::kSHADOW_MASK];
			auto&      mapsTarget = depths[RE::RENDER_TARGETS_DEPTHSTENCIL::kSHADOWMAPS_ESRAM];
			const auto worldMask = std::exchange(maskTarget, *mergedSun->mask);
			const auto worldMaps = std::exchange(mapsTarget, *mergedSun->shadowMaps);
			auto*      worldSun = std::exchange(a_pass->sceneLights[0], mergedSun->light);
			BindMask(RE::BSGraphics::SRTM_CLEAR);
			// The actor with a finer shadow map of their own has it from the world's sun only.
			constexpr std::uint32_t kFocusShadow = 0x100;
			func(a_pass, a_technique & ~kFocusShadow, a_alphaTest, a_flags);
			a_pass->sceneLights[0] = worldSun;
			mapsTarget = worldMaps;
			maskTarget = worldMask;
			BindMask(RE::BSGraphics::SRTM_NO_CLEAR);

			PutIntoSunChannel(*space, *mergedSun->mask, mergedSun->pictureScale);
			Perf::GpuEnd("gpu merged sun mask");
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// ID 107132's call that gives the sun and the lamps their channels (ID 107137).
	struct CountLampsHook
	{
		static void Thunk()
		{
			const auto& scene = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0]->GetRuntimeData();
			float       door[12];
			const bool  toShare = roomLamps.mask && scene.activeShadowLights.size() >= kMaskChannels && Render::Backend::MergedDoor(0, door);
			roomLamps.sharing = nullptr;
			firstChannel = { toShare ? 0u : 1u, 0 };
			func();
			if (!toShare || !firstChannel.used) {
				return;
			}
			std::vector<RE::BSShadowLight*> lamps;
			for (auto* light : scene.shadowLightsAccum) {
				if (light && light != scene.sunShadowDirLight && !std::ranges::contains(lamps, light)) {
					lamps.push_back(light);
				}
			}
			if (lamps.size() < kMaskChannels) {
				return;  // the engine's numbers, counted on from the sun's
			}
			// The one that lights least at the doorway: the open door's leaves are the room's, but stand
			// where the street is and find the sun's shadows in the channel.
			const auto center = Render::Doorway::Door::From(door).center;
			roomLamps.sharing = *std::ranges::max_element(lamps, {}, [&](const RE::BSShadowLight* a_lamp) {
				return a_lamp->light->world.translate.GetDistance(center) / a_lamp->light->GetLightRuntimeData().radius.x;
			});
			std::uint32_t channel = 1;
			for (auto* lamp : lamps) {
				lamp->GetRuntimeData().maskIndex = lamp == roomLamps.sharing ? 0 : channel++;
			}
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// ID 107141's draw of a lamp's part of the mask.
	struct LampMaskHook
	{
		static void Thunk(RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_flags)
		{
			if (!roomLamps.sharing || a_pass->sceneLights[0] != roomLamps.sharing) {
				func(a_pass, a_technique, a_alphaTest, a_flags);
				return;
			}
			++stats.lamps;
			Perf::GpuBegin("gpu room lamp mask");
			auto&      maskTarget = RE::BSGraphics::Renderer::GetSingleton()->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kSHADOW_MASK];
			const auto engineMask = std::exchange(maskTarget, *roomLamps.mask);
			BindMask(RE::BSGraphics::SRTM_CLEAR);
			func(a_pass, a_technique, a_alphaTest, a_flags);
			maskTarget = engineMask;
			BindMask(RE::BSGraphics::SRTM_NO_CLEAR);
			auto room = *SpaceBehindDoor();
			room.cameraMerged = 1.0f - room.cameraMerged;  // all that isn't behind the doorway
			PutIntoSunChannel(room, *roomLamps.mask, roomLamps.pictureScale);
			Perf::GpuEnd("gpu room lamp mask");
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// The engine's shader has filled the air, and all it reads and writes is still bound.
	void ShadeMergedAir(ID3D11DeviceContext* a_context, const Constants& a_space)
	{
		EnsurePipeline(a_context);
		ID3D11ComputeShader*       fill = nullptr;
		ID3D11Buffer*              constants[2]{};
		ID3D11ShaderResourceView*  maps[2]{};
		ID3D11UnorderedAccessView* engines[2]{};
		a_context->CSGetShader(&fill, nullptr, nullptr);
		a_context->CSGetConstantBuffers(0, 2, constants);
		a_context->CSGetShaderResources(0, 2, maps);
		a_context->CSGetUnorderedAccessViews(0, 2, engines);
		EnsureAir(a_context, engines[0]);
		const auto run = [&] { a_context->Dispatch(air.desc.Width / 32, air.desc.Height / 32, air.desc.Depth); };

		static REL::Relocation<const AirConstants*> worlds{ REL::RelocationID(527948, 414886) };
		auto                                        others = *worlds;
		const auto&                                 light = mergedSun->light->GetRuntimeData();
		const auto                                  eye = Eye();
		for (std::uint32_t map = 0; map < std::min<std::uint32_t>(light.shadowmapDescriptors.size(), 2); ++map) {
			const auto& m = light.shadowmapDescriptors[map].lightTransform.m;
			for (int i = 0; i < 3; ++i) {
				auto& row = others.shadowMapProj[map][i];
				row[0] = m[0][i];
				row[1] = m[1][i];
				row[2] = m[2][i];
				row[3] = m[3][i] + eye.x * m[0][i] + eye.y * m[1][i] + eye.z * m[2][i];
			}
		}
		Upload(a_context, pipeline.airConstants, others);
		ID3D11ShaderResourceView* const  otherMaps[2]{ reinterpret_cast<ID3D11ShaderResourceView*>(mergedSun->shadowMaps->depthSRV),
			 reinterpret_cast<ID3D11ShaderResourceView*>(mergedSun->volumetricMaps->depthSRV) };
		ID3D11UnorderedAccessView* const ours[2]{ air.write, nullptr };
		a_context->CSSetConstantBuffers(0, 1, &pipeline.airConstants);
		a_context->CSSetShaderResources(0, 2, otherMaps);
		a_context->CSSetUnorderedAccessViews(0, 2, ours, nullptr);
		run();

		Upload(a_context, pipeline.constants, a_space);
		ID3D11Buffer* const choosing[2]{ pipeline.constants, constants[0] };
		a_context->CSSetShader(pipeline.chooseAir, nullptr, 0);
		a_context->CSSetConstantBuffers(0, 2, choosing);
		a_context->CSSetUnorderedAccessViews(0, 2, engines, nullptr);
		a_context->CSSetShaderResources(0, 1, &air.read);
		run();

		a_context->CSSetShader(fill, nullptr, 0);
		a_context->CSSetConstantBuffers(0, 2, constants);
		a_context->CSSetShaderResources(0, 2, maps);
		for (IUnknown* object : std::initializer_list<IUnknown*>{ fill, constants[0], constants[1], maps[0], maps[1], engines[0], engines[1] }) {
			if (object) {
				object->Release();
			}
		}
	}

	// The first call after the engine's shader has run: it takes the shadow maps off again.
	struct AirHook
	{
		static void Thunk(void* a_renderer, std::uint32_t a_slot, void* a_texture)
		{
			if (const auto space = MergedSpace()) {
				++stats.airs;
				Perf::GpuBegin("gpu merged sun air");
				ShadeMergedAir(reinterpret_cast<ID3D11DeviceContext*>(RE::BSGraphics::Renderer::GetSingleton()->GetRuntimeData().context), *space);
				Perf::GpuEnd("gpu merged sun air");
			}
			func(a_renderer, a_slot, a_texture);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};
}

namespace Render::Native
{
	void SetMergedSun(const std::optional<MergedSun>& a_sun)
	{
		mergedSun = a_sun;
	}

	void InstallMergedSunMask()
	{
		REL::Relocation<std::uintptr_t> mask{ REL::RelocationID(100423, 107141), REL::Relocate(0x140, 0x1BF) };
		Hooks::RequireCall(mask.address(), REL::RelocationID(100854, 107644), "render: the sun's part of the shadow mask");
		Hooks::RedirectCall(SunMaskHook::func, mask.address(), SunMaskHook::Thunk);
	}

	void InstallMergedSunHooks()
	{
		InstallMergedSunMask();
		InstallRoomLampHooks();
		REL::Relocation<std::uintptr_t> filled{ REL::RelocationID(100308, 107023), REL::Relocate(0x13E, 0x328) };
		Hooks::RequireCall(filled.address(), REL::RelocationID(75538, 77338), "native backend: the sun's light in the air");
		Hooks::RedirectCall(AirHook::func, filled.address(), AirHook::Thunk);
	}

	void InstallRoomLampHooks()
	{
		const REL::RelocationID         count{ 100419, 107137 };
		REL::Relocation<std::uintptr_t> counted{ REL::RelocationID(100414, 107132), REL::Relocate(0x2D1, 0x3B1) };
		REL::Relocation<std::uintptr_t> lamp{ REL::RelocationID(100423, 107141), REL::Relocate(0x23E, 0x341) };
		Hooks::RequireCall(counted.address(), count, "render: the lamps' channels in the shadow mask");
		Hooks::RequireCall(lamp.address(), REL::RelocationID(100854, 107644), "render: a lamp's part of the shadow mask");

		// mov ebp, 1: the lamps' channels start behind the sun's.
		REL::Relocation<std::uintptr_t> first{ count, 0xAB };
		constexpr std::uint8_t          kFirst[] = { 0xBD, 0x01, 0x00, 0x00, 0x00 };
		Hooks::RequireBytes(first.address(), kFirst, "render: the first lamp's channel in the shadow mask");
		std::uint8_t code[] = {
			0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,        // mov rax, &firstChannel (rax holds nothing there)
			0x8B, 0x28,                                // mov ebp, [rax]
			0xC7, 0x40, 0x04, 0x01, 0x00, 0x00, 0x00,  // mov dword [rax + 4], 1
			0xC3                                       // ret
		};
		static_assert(offsetof(FirstChannel, used) == 4);
		const auto* data = &firstChannel;
		std::memcpy(code + 2, &data, sizeof(data));
		auto& trampoline = SKSE::GetTrampoline();
		auto* stub = trampoline.allocate(sizeof(code));
		std::memcpy(stub, code, sizeof(code));
		trampoline.write_call<5>(first.address(), reinterpret_cast<std::uintptr_t>(stub));

		Hooks::RedirectCall(LampMaskHook::func, lamp.address(), LampMaskHook::Thunk);
		Hooks::RedirectCall(CountLampsHook::func, counted.address(), CountLampsHook::Thunk);
		roomLamps.hooked = true;
	}

	bool RoomLampsHooked()
	{
		return roomLamps.hooked;
	}

	void SetRoomLampMask(RE::BSGraphics::RenderTargetData* a_mask, const std::array<float, 2>& a_pictureScale)
	{
		roomLamps.mask = a_mask;
		roomLamps.pictureScale = a_pictureScale;
	}

	json DescribeMergedSun()
	{
		return { { "set", mergedSun.has_value() }, { "masks", stats.masks }, { "airs", stats.airs }, { "roomLampsHooked", roomLamps.hooked }, { "roomLampShares", roomLamps.sharing != nullptr },
			{ "roomLampMasks", stats.lamps } };
	}
}
