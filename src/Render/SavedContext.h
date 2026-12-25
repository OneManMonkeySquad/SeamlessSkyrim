#pragma once

#include <d3d11.h>

namespace Render
{
	// What a full-screen pass of ours binds on the game's context, put back when it is done: the
	// engine keeps its own record of what is bound, and doesn't bind again what it believes is there.
	class SavedContext
	{
	public:
		explicit SavedContext(ID3D11DeviceContext* a_context) :
			context(a_context)
		{
			context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, targets, &depthView);
			context->OMGetDepthStencilState(&depthState, &stencilRef);
			context->OMGetBlendState(&blend, blendFactor, &sampleMask);
			context->RSGetState(&raster);
			context->RSGetViewports(&viewportCount, viewports);
			context->VSGetShader(&vertexShader, nullptr, nullptr);
			context->PSGetShader(&pixelShader, nullptr, nullptr);
			context->GSGetShader(&geometryShader, nullptr, nullptr);
			context->IAGetInputLayout(&layout);
			context->IAGetPrimitiveTopology(&topology);
			context->PSGetConstantBuffers(0, 1, &constants);
			context->PSGetShaderResources(0, kViews, views);
			context->PSGetSamplers(0, 1, &sampler);
		}
		~SavedContext()
		{
			// Ours first: a texture read here may be the one bound as a target next.
			ID3D11ShaderResourceView* none[kViews]{};
			context->PSSetShaderResources(0, kViews, none);
			context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, targets, depthView);
			context->OMSetDepthStencilState(depthState, stencilRef);
			context->OMSetBlendState(blend, blendFactor, sampleMask);
			context->RSSetState(raster);
			context->RSSetViewports(viewportCount, viewports);
			context->VSSetShader(vertexShader, nullptr, 0);
			context->PSSetShader(pixelShader, nullptr, 0);
			context->GSSetShader(geometryShader, nullptr, 0);
			context->IASetInputLayout(layout);
			context->IASetPrimitiveTopology(topology);
			context->PSSetConstantBuffers(0, 1, &constants);
			context->PSSetShaderResources(0, kViews, views);
			context->PSSetSamplers(0, 1, &sampler);
			for (auto* target : targets) {
				if (target) {
					target->Release();
				}
			}
			for (auto* view : views) {
				if (view) {
					view->Release();
				}
			}
			for (IUnknown* object : std::initializer_list<IUnknown*>{ depthView, depthState, blend, raster, vertexShader, pixelShader, geometryShader, layout, constants, sampler }) {
				if (object) {
					object->Release();
				}
			}
		}
		SavedContext(const SavedContext&) = delete;
		SavedContext& operator=(const SavedContext&) = delete;

	private:
		static constexpr UINT kViews = 2;

		ID3D11DeviceContext*      context;
		ID3D11RenderTargetView*   targets[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
		ID3D11DepthStencilView*   depthView = nullptr;
		ID3D11DepthStencilState*  depthState = nullptr;
		UINT                      stencilRef = 0;
		ID3D11BlendState*         blend = nullptr;
		FLOAT                     blendFactor[4]{};
		UINT                      sampleMask = 0;
		ID3D11RasterizerState*    raster = nullptr;
		D3D11_VIEWPORT            viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
		UINT                      viewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
		ID3D11VertexShader*       vertexShader = nullptr;
		ID3D11PixelShader*        pixelShader = nullptr;
		ID3D11GeometryShader*     geometryShader = nullptr;
		ID3D11InputLayout*        layout = nullptr;
		D3D11_PRIMITIVE_TOPOLOGY  topology{};
		ID3D11Buffer*             constants = nullptr;
		ID3D11ShaderResourceView* views[kViews]{};
		ID3D11SamplerState*       sampler = nullptr;
	};
}
