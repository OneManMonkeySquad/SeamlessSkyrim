#pragma once

#include <d3d11.h>

namespace Render
{
	// What the passes of ours bind on the game's context, put back when they are done: the engine
	// keeps its own record of what is bound, and doesn't bind again what it believes is there. A pass
	// that binds more than this adds it here.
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
			context->HSGetShader(&hullShader, nullptr, nullptr);
			context->DSGetShader(&domainShader, nullptr, nullptr);
			context->IAGetInputLayout(&layout);
			context->IAGetPrimitiveTopology(&topology);
			context->IAGetVertexBuffers(0, 1, &vertices, &stride, &offset);
			context->VSGetConstantBuffers(0, 1, &vertexConstants);
			context->PSGetConstantBuffers(0, 1, &pixelConstants);
			context->PSGetShaderResources(0, kViews, views);
			context->PSGetSamplers(0, 1, &sampler);
		}
		~SavedContext()
		{
			// Ours first: a texture read here may be the one bound as a target next. The game's last: one
			// of them may be the target drawn into here, and isn't bound to be read as long as it is that.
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
			context->HSSetShader(hullShader, nullptr, 0);
			context->DSSetShader(domainShader, nullptr, 0);
			context->IASetInputLayout(layout);
			context->IASetPrimitiveTopology(topology);
			context->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
			context->VSSetConstantBuffers(0, 1, &vertexConstants);
			context->PSSetConstantBuffers(0, 1, &pixelConstants);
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
			for (IUnknown* object : std::initializer_list<IUnknown*>{ depthView, depthState, blend, raster, vertexShader, pixelShader, geometryShader, hullShader, domainShader, layout,
					 vertices, vertexConstants, pixelConstants, sampler }) {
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
		ID3D11HullShader*         hullShader = nullptr;
		ID3D11DomainShader*       domainShader = nullptr;
		ID3D11InputLayout*        layout = nullptr;
		D3D11_PRIMITIVE_TOPOLOGY  topology{};
		ID3D11Buffer*             vertices = nullptr;
		UINT                      stride = 0, offset = 0;
		ID3D11Buffer*             vertexConstants = nullptr;
		ID3D11Buffer*             pixelConstants = nullptr;
		ID3D11ShaderResourceView* views[kViews]{};
		ID3D11SamplerState*       sampler = nullptr;
	};

	// The same for a compute shader of ours.
	class SavedCompute
	{
	public:
		explicit SavedCompute(ID3D11DeviceContext* a_context) :
			context(a_context)
		{
			context->CSGetShader(&shader, nullptr, nullptr);
			context->CSGetShaderResources(0, 1, &read);
			context->CSGetUnorderedAccessViews(0, 1, &write);
			context->CSGetConstantBuffers(0, 1, &constants);
		}
		~SavedCompute()
		{
			context->CSSetShader(shader, nullptr, 0);
			context->CSSetShaderResources(0, 1, &read);
			context->CSSetUnorderedAccessViews(0, 1, &write, nullptr);
			context->CSSetConstantBuffers(0, 1, &constants);
			for (IUnknown* object : std::initializer_list<IUnknown*>{ shader, read, write, constants }) {
				if (object) {
					object->Release();
				}
			}
		}
		SavedCompute(const SavedCompute&) = delete;
		SavedCompute& operator=(const SavedCompute&) = delete;

	private:
		ID3D11DeviceContext*       context;
		ID3D11ComputeShader*       shader = nullptr;
		ID3D11ShaderResourceView*  read = nullptr;
		ID3D11UnorderedAccessView* write = nullptr;
		ID3D11Buffer*              constants = nullptr;
	};
}
