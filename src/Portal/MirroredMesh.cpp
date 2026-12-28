#include "Portal/MirroredMesh.h"

#include "Portal/Pristine.h"

#include <d3d11.h>

namespace Portal
{
	namespace
	{
		RE::NiPoint3 Reflect(const RE::NiPoint3& a_direction, const RE::NiPoint3& a_across)
		{
			return a_direction - a_across * (2.0f * a_direction.Dot(a_across));
		}

		float FromByte(std::uint8_t a_byte) { return static_cast<float>(a_byte) / 127.5f - 1.0f; }

		std::uint8_t ToByte(float a_value) { return static_cast<std::uint8_t>(std::lround(std::clamp((a_value + 1.0f) * 127.5f, 0.0f, 255.0f))); }

		// Like the engine's own buffer for the same mesh.
		REX::W32::ID3D11Buffer* BufferLike(REX::W32::ID3D11Buffer* a_model, const void* a_data, std::size_t a_size)
		{
			D3D11_BUFFER_DESC desc;
			reinterpret_cast<ID3D11Buffer*>(a_model)->GetDesc(&desc);
			desc.ByteWidth = static_cast<UINT>(a_size);
			const D3D11_SUBRESOURCE_DATA data{ a_data, 0, 0 };
			ID3D11Device*                device = nullptr;
			reinterpret_cast<ID3D11Buffer*>(a_model)->GetDevice(&device);
			ID3D11Buffer* buffer = nullptr;
			const auto    made = device->CreateBuffer(&desc, &data, &buffer);
			device->Release();
			SEAMLESS_ASSERT(SUCCEEDED(made));
			return reinterpret_cast<REX::W32::ID3D11Buffer*>(buffer);
		}
	}

	MirroredMesh::MirroredMesh(RE::BSTriShape* a_shape, const RE::NiPoint3& a_point, const RE::NiPoint3& a_across) :
		shape(a_shape),
		original(a_shape->GetGeometryRuntimeData().rendererData),
		originalCenter(a_shape->GetModelData().modelBound.center)
	{
		using Vertex = RE::BSGraphics::Vertex;
		auto&       data = a_shape->GetGeometryRuntimeData();
		const auto& counts = a_shape->GetTrishapeRuntimeData();
		const auto  desc = data.vertexDesc;
		const auto  bits = *reinterpret_cast<const std::uint64_t*>(&desc);
		const auto  stride = static_cast<std::size_t>(bits & 0xF) * 4;
		const auto  mirrored = [&](const RE::NiPoint3& a_at) { return a_point + Reflect(a_at - a_point, a_across); };

		vertices.assign(original->rawVertexData, original->rawVertexData + counts.vertexCount * stride);
		const bool normals = desc.HasFlag(Vertex::VF_NORMAL);
		const bool tangents = normals && desc.HasFlag(Vertex::VF_TANGENT);
		for (std::size_t i = 0; i < counts.vertexCount; ++i) {
			auto* vertex = vertices.data() + i * stride;
			auto* position = reinterpret_cast<float*>(vertex);
			const auto at = mirrored({ position[0], position[1], position[2] });
			position[0] = at.x;
			position[1] = at.y;
			position[2] = at.z;
			auto*      normal = vertex + desc.GetAttributeOffset(Vertex::VA_NORMAL);
			auto*      tangent = vertex + desc.GetAttributeOffset(Vertex::VA_BINORMAL);
			const auto turn = [&](std::uint8_t* a_bytes) {
				const auto turned = Reflect({ FromByte(a_bytes[0]), FromByte(a_bytes[1]), FromByte(a_bytes[2]) }, a_across);
				a_bytes[0] = ToByte(turned.x);
				a_bytes[1] = ToByte(turned.y);
				a_bytes[2] = ToByte(turned.z);
			};
			if (normals) {
				turn(normal);
			}
			if (tangents) {
				turn(tangent);
				// The third axis is spread over what the other three attributes leave free.
				const auto turned = Reflect({ position[3], FromByte(normal[3]), FromByte(tangent[3]) }, a_across);
				position[3] = turned.x;
				normal[3] = ToByte(turned.y);
				tangent[3] = ToByte(turned.z);
			}
		}
		indices.assign(original->rawIndexData, original->rawIndexData + counts.triangleCount * std::size_t{ 3 });
		for (std::size_t i = 0; i < indices.size(); i += 3) {
			std::swap(indices[i + 1], indices[i + 2]);  // mirrored, a triangle faces the other way
		}

		mesh.vertexBuffer = BufferLike(original->vertexBuffer, vertices.data(), vertices.size());
		mesh.indexBuffer = BufferLike(original->indexBuffer, indices.data(), indices.size() * sizeof(std::uint16_t));
		mesh.vertexDesc = original->vertexDesc;
		mesh.refCount = 1;  // the shape's; the original keeps the one it had
		mesh.rawVertexData = vertices.data();
		mesh.rawIndexData = indices.data();
		center = mirrored(originalCenter);

		Pristine::MeshChanged(a_shape);  // before it is: a copy made in between has the original already
		Show(true);
	}

	void MirroredMesh::Show(bool a_mirrored)
	{
		shape->GetGeometryRuntimeData().rendererData = a_mirrored ? &mesh : original;
		shape->GetModelData().modelBound.center = a_mirrored ? center : originalCenter;
	}

	MirroredMesh::~MirroredMesh()
	{
		Show(false);
		Pristine::MeshBack(shape.get());
		reinterpret_cast<ID3D11Buffer*>(mesh.vertexBuffer)->Release();
		reinterpret_cast<ID3D11Buffer*>(mesh.indexBuffer)->Release();
	}
}
