#include "Bridge/GpuTrack.h"

#include "Paths.h"

#include <d3d11.h>
#include <d3dcommon.h>
#include <psapi.h>
#include <unordered_set>
#include <wrl/client.h>

namespace
{
	constexpr int kStackFrames = 40;

	struct Resource
	{
		std::uint64_t                     seq = 0;
		std::uint64_t                     bytes = 0;
		std::string                       kind;
		std::array<void*, kStackFrames>   stack{};
		std::uint16_t                     depth = 0;
		RE::NiSourceTexture*              source = nullptr;  // the engine texture it was made for
		void*                             rendererTexture = nullptr;  // its BSGraphics::Texture
		std::string                       name;  // of the engine texture
	};
	// Who took and gave back references to each renderer texture (BSGraphics::Texture, counted at
	// +0x20; the renderer's vfuncs 0xD8 and 0xE0): the code calling, three frames deep.
	struct RefLog
	{
		std::unordered_map<std::string, int> added;
		std::unordered_map<std::string, int> released;
	};
	std::unordered_map<const void*, RefLog> refLogs;  // under lock
	thread_local std::vector<const void*>   madeNow;  // the resources made during MakeSourceHook

	std::recursive_mutex                        lock;  // recursive: a ComPtr taken under it calls AddRefHook
	std::unordered_map<const void*, Resource>   live;  // under lock
	std::atomic<std::uint64_t>                  nextSeq = 1;
	bool                                        started = false;
	// The engine textures alive (made through the renderer while tracking, not yet destroyed).
	std::unordered_set<const void*> sources;  // under lock
	thread_local RE::NiSourceTexture* making = nullptr;  // the renderer is making its texture now

	std::uint64_t BitsPerPixel(DXGI_FORMAT a_format)
	{
		switch (a_format) {
		case DXGI_FORMAT_R32G32B32A32_TYPELESS:
		case DXGI_FORMAT_R32G32B32A32_FLOAT:
		case DXGI_FORMAT_R32G32B32A32_UINT:
		case DXGI_FORMAT_R32G32B32A32_SINT:
			return 128;
		case DXGI_FORMAT_R16G16B16A16_TYPELESS:
		case DXGI_FORMAT_R16G16B16A16_FLOAT:
		case DXGI_FORMAT_R16G16B16A16_UNORM:
		case DXGI_FORMAT_R16G16B16A16_UINT:
		case DXGI_FORMAT_R16G16B16A16_SNORM:
		case DXGI_FORMAT_R16G16B16A16_SINT:
		case DXGI_FORMAT_R32G32_TYPELESS:
		case DXGI_FORMAT_R32G32_FLOAT:
		case DXGI_FORMAT_R32G32_UINT:
		case DXGI_FORMAT_R32G32_SINT:
			return 64;
		case DXGI_FORMAT_R16_TYPELESS:
		case DXGI_FORMAT_R16_FLOAT:
		case DXGI_FORMAT_R16_UNORM:
		case DXGI_FORMAT_R16_UINT:
		case DXGI_FORMAT_R16_SNORM:
		case DXGI_FORMAT_R16_SINT:
		case DXGI_FORMAT_D16_UNORM:
		case DXGI_FORMAT_R8G8_TYPELESS:
		case DXGI_FORMAT_R8G8_UNORM:
		case DXGI_FORMAT_R8G8_UINT:
		case DXGI_FORMAT_R8G8_SNORM:
		case DXGI_FORMAT_R8G8_SINT:
			return 16;
		case DXGI_FORMAT_R8_TYPELESS:
		case DXGI_FORMAT_R8_UNORM:
		case DXGI_FORMAT_R8_UINT:
		case DXGI_FORMAT_R8_SNORM:
		case DXGI_FORMAT_R8_SINT:
		case DXGI_FORMAT_A8_UNORM:
			return 8;
		default:
			return 32;
		}
	}

	// Bytes of a block of 4x4 texels, or 0 for a format that isn't block-compressed.
	std::uint64_t BlockBytes(DXGI_FORMAT a_format)
	{
		switch (a_format) {
		case DXGI_FORMAT_BC1_TYPELESS:
		case DXGI_FORMAT_BC1_UNORM:
		case DXGI_FORMAT_BC1_UNORM_SRGB:
		case DXGI_FORMAT_BC4_TYPELESS:
		case DXGI_FORMAT_BC4_UNORM:
		case DXGI_FORMAT_BC4_SNORM:
			return 8;
		case DXGI_FORMAT_BC2_TYPELESS:
		case DXGI_FORMAT_BC2_UNORM:
		case DXGI_FORMAT_BC2_UNORM_SRGB:
		case DXGI_FORMAT_BC3_TYPELESS:
		case DXGI_FORMAT_BC3_UNORM:
		case DXGI_FORMAT_BC3_UNORM_SRGB:
		case DXGI_FORMAT_BC5_TYPELESS:
		case DXGI_FORMAT_BC5_UNORM:
		case DXGI_FORMAT_BC5_SNORM:
		case DXGI_FORMAT_BC6H_TYPELESS:
		case DXGI_FORMAT_BC6H_UF16:
		case DXGI_FORMAT_BC6H_SF16:
		case DXGI_FORMAT_BC7_TYPELESS:
		case DXGI_FORMAT_BC7_UNORM:
		case DXGI_FORMAT_BC7_UNORM_SRGB:
			return 16;
		default:
			return 0;
		}
	}

	std::uint64_t SurfaceBytes(DXGI_FORMAT a_format, std::uint64_t a_width, std::uint64_t a_height)
	{
		if (const auto block = BlockBytes(a_format)) {
			return ((a_width + 3) / 4) * ((a_height + 3) / 4) * block;
		}
		return a_width * a_height * BitsPerPixel(a_format) / 8;
	}

	struct View
	{
		const void*                     resource = nullptr;
		std::array<void*, kStackFrames> stack{};
		std::uint16_t                   depth = 0;
	};
	std::unordered_map<const void*, View> views;  // under lock
	// The AddRef and Release calls on each tracked texture and view, with the count each returned
	// and its caller: the first ones and the latest. A count that goes below zero is a Release by
	// code that held no reference, and Direct3D never destroys an object after that.
	struct RefEvent
	{
		int                    change = 0;
		ULONG                  count = 0;
		std::array<void*, 24>  stack{};
		std::uint16_t          depth = 0;
		DWORD                  thread = 0;
	};
	struct RefHistory
	{
		std::vector<RefEvent> first;
		std::deque<RefEvent>  latest;
	};
	std::unordered_map<const void*, RefHistory> refHistory;  // under lock
	DWORD                                       mainThread = 0;  // Start's
	void WatchRefs(IUnknown* a_object);

	void __stdcall Destroyed(void* a_resource)
	{
		std::scoped_lock guard(lock);
		live.erase(a_resource);
		refHistory.erase(a_resource);
	}

	void __stdcall ViewDestroyed(void* a_view)
	{
		std::scoped_lock guard(lock);
		views.erase(a_view);
		refHistory.erase(a_view);
	}

	void Track(ID3D11DeviceChild* a_resource, std::uint64_t a_bytes, std::string a_kind)
	{
		Resource resource;
		resource.seq = nextSeq++;
		resource.bytes = a_bytes;
		resource.kind = std::move(a_kind);
		// Frame 0 is the hook itself.
		resource.depth = ::RtlCaptureStackBackTrace(2, kStackFrames, resource.stack.data(), nullptr);
		resource.source = making;
		if (making) {
			madeNow.push_back(a_resource);
		}
		ID3DDestructionNotifier* notifier = nullptr;
		if (FAILED(a_resource->QueryInterface(__uuidof(ID3DDestructionNotifier), reinterpret_cast<void**>(&notifier)))) {
			return;  // never dropped: not listed at all
		}
		{
			std::scoped_lock guard(lock);
			live[a_resource] = std::move(resource);
		}
		UINT id = 0;
		notifier->RegisterDestructionCallback(Destroyed, a_resource, &id);
		notifier->Release();
	}

	// The renderer's "make the texture of this NiSourceTexture" (the call at ID 70716 + 0x198, the
	// renderer singleton's vfunc 0xD0): textures the device makes meanwhile are that texture's.
	using MakeSource_t = void (*)(void*, RE::NiSourceTexture*);
	MakeSource_t makeSource = nullptr;
	void MakeSourceHook(void* a_renderer, RE::NiSourceTexture* a_texture)
	{
		{
			std::scoped_lock guard(lock);
			sources.insert(a_texture);
		}
		making = a_texture;
		madeNow.clear();
		makeSource(a_renderer, a_texture);
		making = nullptr;
		auto* rendererTexture = *reinterpret_cast<void**>(reinterpret_cast<std::uintptr_t>(a_texture) + 0x48);
		std::scoped_lock guard(lock);
		for (const auto* resource : madeNow) {
			if (const auto it = live.find(resource); it != live.end()) {
				it->second.rendererTexture = rendererTexture;
				it->second.name = a_texture->name.c_str();
			}
		}
		madeNow.clear();
	}

	std::string Callers()
	{
		void*      frames[4]{};
		const auto depth = ::RtlCaptureStackBackTrace(2, 4, frames, nullptr);
		std::string key;
		for (USHORT i = 0; i < depth; ++i) {
			HMODULE module = nullptr;
			::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(frames[i]), &module);
			wchar_t name[MAX_PATH]{};
			if (module) {
				::GetModuleFileNameW(module, name, MAX_PATH);
			}
			const std::filesystem::path path(name);
			key += std::format("{}+{:X} ", Paths::Utf8(path.filename()), reinterpret_cast<std::uintptr_t>(frames[i]) - reinterpret_cast<std::uintptr_t>(module));
		}
		return key;
	}

	using TextureRef_t = void (*)(void*, void*);
	TextureRef_t addRefTexture = nullptr;
	TextureRef_t releaseTexture = nullptr;
	void AddRefTextureHook(void* a_renderer, void* a_texture)
	{
		if (a_texture) {
			auto key = Callers();
			std::scoped_lock guard(lock);
			++refLogs[a_texture].added[key];
		}
		addRefTexture(a_renderer, a_texture);
	}
	void ReleaseTextureHook(void* a_renderer, void* a_texture)
	{
		if (a_texture) {
			auto key = Callers();
			std::scoped_lock guard(lock);
			++refLogs[a_texture].released[key];
		}
		releaseTexture(a_renderer, a_texture);
	}

	using SourceDtor_t = void* (*)(RE::NiSourceTexture*, std::uint32_t);
	SourceDtor_t sourceDtor = nullptr;
	void* SourceDtorHook(RE::NiSourceTexture* a_texture, std::uint32_t a_flags)
	{
		{
			std::scoped_lock guard(lock);
			sources.erase(a_texture);
		}
		return sourceDtor(a_texture, a_flags);
	}

	using CreateBuffer_t = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_BUFFER_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Buffer**);
	using CreateTexture2D_t = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_TEXTURE2D_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Texture2D**);
	using CreateTexture3D_t = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_TEXTURE3D_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Texture3D**);
	CreateBuffer_t    createBuffer = nullptr;
	CreateTexture2D_t createTexture2D = nullptr;
	CreateTexture3D_t createTexture3D = nullptr;

	HRESULT STDMETHODCALLTYPE CreateBufferHook(ID3D11Device* a_device, const D3D11_BUFFER_DESC* a_desc, const D3D11_SUBRESOURCE_DATA* a_data, ID3D11Buffer** a_buffer)
	{
		const auto result = createBuffer(a_device, a_desc, a_data, a_buffer);
		if (SUCCEEDED(result) && a_buffer && *a_buffer) {
			Track(*a_buffer, a_desc->ByteWidth, std::format("buffer bind {:X} usage {}", a_desc->BindFlags, static_cast<int>(a_desc->Usage)));
		}
		return result;
	}

	HRESULT STDMETHODCALLTYPE CreateTexture2DHook(ID3D11Device* a_device, const D3D11_TEXTURE2D_DESC* a_desc, const D3D11_SUBRESOURCE_DATA* a_data, ID3D11Texture2D** a_texture)
	{
		const auto result = createTexture2D(a_device, a_desc, a_data, a_texture);
		if (SUCCEEDED(result) && a_texture && *a_texture) {
			std::uint64_t  bytes = 0;
			std::uint64_t  width = a_desc->Width, height = a_desc->Height;
			const UINT     mips = a_desc->MipLevels ? a_desc->MipLevels : 1;
			for (UINT mip = 0; mip < mips; ++mip) {
				bytes += SurfaceBytes(a_desc->Format, std::max<std::uint64_t>(1, width >> mip), std::max<std::uint64_t>(1, height >> mip));
			}
			bytes *= a_desc->ArraySize;
			Track(*a_texture, bytes, std::format("texture {}x{} format {} mips {} usage {}", a_desc->Width, a_desc->Height, static_cast<int>(a_desc->Format), a_desc->MipLevels, static_cast<int>(a_desc->Usage)));
			WatchRefs(*a_texture);
		}
		return result;
	}

	using CreateView_t = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, ID3D11Resource*, const D3D11_SHADER_RESOURCE_VIEW_DESC*, ID3D11ShaderResourceView**);
	CreateView_t createView = nullptr;
	HRESULT STDMETHODCALLTYPE CreateViewHook(ID3D11Device* a_device, ID3D11Resource* a_resource, const D3D11_SHADER_RESOURCE_VIEW_DESC* a_desc, ID3D11ShaderResourceView** a_view)
	{
		const auto result = createView(a_device, a_resource, a_desc, a_view);
		if (SUCCEEDED(result) && a_view && *a_view) {
			bool tracked = false;
			{
				std::scoped_lock guard(lock);
				if (live.contains(a_resource)) {
					auto& view = views[*a_view];
					view.resource = a_resource;
					view.depth = ::RtlCaptureStackBackTrace(1, kStackFrames, view.stack.data(), nullptr);
					tracked = true;
				}
			}
			if (tracked) {
				ID3DDestructionNotifier* notifier = nullptr;
				if (SUCCEEDED((*a_view)->QueryInterface(__uuidof(ID3DDestructionNotifier), reinterpret_cast<void**>(&notifier)))) {
					UINT id = 0;
					notifier->RegisterDestructionCallback(ViewDestroyed, *a_view, &id);
					notifier->Release();
				}
				WatchRefs(*a_view);
			}
		}
		return result;
	}

	HRESULT STDMETHODCALLTYPE CreateTexture3DHook(ID3D11Device* a_device, const D3D11_TEXTURE3D_DESC* a_desc, const D3D11_SUBRESOURCE_DATA* a_data, ID3D11Texture3D** a_texture)
	{
		const auto result = createTexture3D(a_device, a_desc, a_data, a_texture);
		if (SUCCEEDED(result) && a_texture && *a_texture) {
			Track(*a_texture, static_cast<std::uint64_t>(a_desc->Width) * a_desc->Height * a_desc->Depth * BitsPerPixel(a_desc->Format) / 8, std::format("texture3d {}x{}x{}", a_desc->Width, a_desc->Height, a_desc->Depth));
		}
		return result;
	}

	template <class T>
	T Patch(void** a_vtable, std::size_t a_index, T a_hook)
	{
		DWORD old = 0;
		::VirtualProtect(&a_vtable[a_index], sizeof(void*), PAGE_EXECUTE_READWRITE, &old);
		auto* original = reinterpret_cast<T>(a_vtable[a_index]);
		a_vtable[a_index] = reinterpret_cast<void*>(a_hook);
		::VirtualProtect(&a_vtable[a_index], sizeof(void*), old, &old);
		return original;
	}

	struct Module
	{
		std::uintptr_t begin = 0;
		std::uintptr_t end = 0;
		std::string    name;
	};

	std::vector<Module> Modules()
	{
		std::vector<Module> modules;
		HMODULE             handles[1024];
		DWORD               needed = 0;
		if (!::K32EnumProcessModules(::GetCurrentProcess(), handles, sizeof(handles), &needed)) {
			return modules;
		}
		for (DWORD i = 0; i < needed / sizeof(HMODULE); ++i) {
			MODULEINFO info{};
			wchar_t    path[MAX_PATH];
			if (::K32GetModuleInformation(::GetCurrentProcess(), handles[i], &info, sizeof(info)) && ::K32GetModuleBaseNameW(::GetCurrentProcess(), handles[i], path, MAX_PATH)) {
				const auto begin = reinterpret_cast<std::uintptr_t>(info.lpBaseOfDll);
				char       name[MAX_PATH];
				::WideCharToMultiByte(CP_UTF8, 0, path, -1, name, MAX_PATH, nullptr, nullptr);
				modules.push_back({ begin, begin + info.SizeOfImage, name });
			}
		}
		return modules;
	}

	// Direct3D, DXGI and the driver: every resource passes through them, so they say nothing.
	bool Plumbing(const std::string& a_module)
	{
		std::string lower = a_module;
		std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return lower.starts_with("d3d11") || lower.starts_with("dxgi") || lower.starts_with("nvwgf") || lower.starts_with("nvd3d") || lower.starts_with("amdxx") ||
		       lower.starts_with("igd") || lower == "kernelbase.dll" || lower == "ntdll.dll";
	}

	struct RefFunctions
	{
		void**                                 vtable = nullptr;
		ULONG(STDMETHODCALLTYPE* addRef)(IUnknown*) = nullptr;
		ULONG(STDMETHODCALLTYPE* release)(IUnknown*) = nullptr;
	};
	std::mutex                refFunctionsLock;
	std::vector<RefFunctions> refFunctions;  // under refFunctionsLock: one per vtable patched

	RefFunctions FunctionsOf(IUnknown* a_object)
	{
		auto**           vtable = *reinterpret_cast<void***>(a_object);
		std::scoped_lock guard(refFunctionsLock);
		return *std::ranges::find(refFunctions, vtable, &RefFunctions::vtable);
	}

	void NoteRef(IUnknown* a_object, int a_change, ULONG a_count)
	{
		RefEvent event{ a_change, a_count };
		event.thread = ::GetCurrentThreadId();
		event.depth = ::RtlCaptureStackBackTrace(2, static_cast<ULONG>(event.stack.size()), event.stack.data(), nullptr);
		std::scoped_lock guard(lock);
		// After a Release that destroyed it, it is gone from both.
		if (!live.contains(a_object) && !views.contains(a_object)) {
			return;
		}
		auto& history = refHistory[a_object];
		if (history.first.size() < 8) {
			history.first.push_back(event);
			return;
		}
		history.latest.push_back(event);
		if (history.latest.size() > 24) {
			history.latest.pop_front();
		}
	}

	ULONG STDMETHODCALLTYPE AddRefHook(IUnknown* a_object)
	{
		const auto count = FunctionsOf(a_object).addRef(a_object);
		NoteRef(a_object, 1, count);
		return count;
	}

	ULONG STDMETHODCALLTYPE ReleaseHook(IUnknown* a_object)
	{
		const auto count = FunctionsOf(a_object).release(a_object);
		NoteRef(a_object, -1, count);
		return count;
	}

	// Every object of its class goes through the hooks from now on; only tracked ones are noted.
	void WatchRefs(IUnknown* a_object)
	{
		auto**           vtable = *reinterpret_cast<void***>(a_object);
		std::scoped_lock guard(refFunctionsLock);
		if (std::ranges::find(refFunctions, vtable, &RefFunctions::vtable) != refFunctions.end()) {
			return;
		}
		RefFunctions functions{ vtable };
		functions.addRef = reinterpret_cast<decltype(functions.addRef)>(vtable[1]);
		functions.release = reinterpret_cast<decltype(functions.release)>(vtable[2]);
		refFunctions.push_back(functions);
		DWORD old = 0;
		::VirtualProtect(&vtable[1], 2 * sizeof(void*), PAGE_EXECUTE_READWRITE, &old);
		vtable[1] = reinterpret_cast<void*>(&AddRefHook);
		vtable[2] = reinterpret_cast<void*>(&ReleaseHook);
		::VirtualProtect(&vtable[1], 2 * sizeof(void*), old, &old);
	}

	// Every 8-byte aligned place in readable committed memory holding one of a_values; at most
	// a_max per value. SEH: a region can be freed while it is read.
	int ScanRegion(const std::uintptr_t* a_begin, std::size_t a_count, const std::uintptr_t* a_values, int a_valueCount, std::uintptr_t* a_hits, int* a_hitCounts, int a_max)
	{
		int found = 0;
		__try {
			for (std::size_t i = 0; i < a_count; ++i) {
				const auto q = a_begin[i];
				for (int v = 0; v < a_valueCount; ++v) {
					if (q == a_values[v] && a_hitCounts[v] < a_max) {
						a_hits[v * a_max + a_hitCounts[v]++] = reinterpret_cast<std::uintptr_t>(&a_begin[i]);
						++found;
					}
				}
			}
		} __except (EXCEPTION_EXECUTE_HANDLER) {
		}
		return found;
	}

	bool ReadQword(std::uintptr_t a_address, std::uintptr_t& a_value)
	{
		__try {
			a_value = *reinterpret_cast<const std::uintptr_t*>(a_address);
			return true;
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return false;
		}
	}

	// The class of the object a vtable pointer belongs to (MSVC RTTI), or empty.
	std::string ClassOf(std::uintptr_t a_vtable, const std::vector<Module>& a_modules)
	{
		const auto inImage = [&](std::uintptr_t a_address) -> const Module* {
			for (const auto& module : a_modules) {
				if (a_address >= module.begin && a_address < module.end) {
					return &module;
				}
			}
			return nullptr;
		};
		const auto* image = inImage(a_vtable);
		std::uintptr_t locator = 0;
		if (!image || !ReadQword(a_vtable - 8, locator) || !inImage(locator)) {
			return {};
		}
		std::uintptr_t head = 0;
		if (!ReadQword(locator, head) || static_cast<std::uint32_t>(head) != 1) {
			return {};
		}
		std::uintptr_t rvas = 0;
		if (!ReadQword(locator + 12, rvas)) {
			return {};
		}
		const auto* locatorImage = inImage(locator);
		const auto  descriptor = locatorImage->begin + static_cast<std::uint32_t>(rvas);
		if (!inImage(descriptor)) {
			return {};
		}
		const char* name = reinterpret_cast<const char*>(descriptor + 16);
		if (std::strncmp(name, ".?A", 3) != 0) {
			return {};
		}
		return std::format("{} ({})", std::string(name, strnlen(name, 120)), image->name);
	}

	std::vector<std::vector<std::uintptr_t>> ScanHits(const std::vector<std::uintptr_t>& a_values)
	{
		constexpr int              kMax = 24;
		std::vector<std::uintptr_t> hits(a_values.size() * kMax);
		std::vector<int>            hitCounts(a_values.size());
		MEMORY_BASIC_INFORMATION    info{};
		for (std::uintptr_t address = 0x10000; ::VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info)); address = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize) {
			const bool readable = info.State == MEM_COMMIT && !(info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
			                      (info.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY));
			// Modules' own variables too (their writable sections), not only the heaps.
			const bool writableImage = info.Type == MEM_IMAGE && (info.Protect & (PAGE_READWRITE | PAGE_WRITECOPY));
			if (readable && (info.Type == MEM_PRIVATE || writableImage)) {
				ScanRegion(reinterpret_cast<const std::uintptr_t*>(info.BaseAddress), info.RegionSize / 8, a_values.data(), static_cast<int>(a_values.size()), hits.data(), hitCounts.data(), kMax);
			}
			if (reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize >= 0x7FFFFFFF0000) {
				break;
			}
		}
		std::vector<std::vector<std::uintptr_t>> result(a_values.size());
		for (std::size_t v = 0; v < a_values.size(); ++v) {
			result[v].assign(hits.begin() + v * kMax, hits.begin() + v * kMax + hitCounts[v]);
		}
		return result;
	}

	// A place holding a pointer: a module's variable, or the object it lies in (the nearest vtable
	// pointer before it), or else the module pointers just before it, to tell whose memory it is.
	std::string DescribeHolder(std::uintptr_t a_at, const std::vector<Module>& a_modules)
	{
		for (const auto& module : a_modules) {
			if (a_at >= module.begin && a_at < module.end) {
				return std::format("{:X}: {}+{:X} (a variable of the module)", a_at, module.name, a_at - module.begin);
			}
		}
		for (std::uintptr_t back = 0; back <= 0x400; back += 8) {
			std::uintptr_t q = 0;
			if (!ReadQword(a_at - back, q)) {
				break;
			}
			if (const auto owner = ClassOf(q, a_modules); !owner.empty()) {
				return std::format("{:X}: {} +{:X} (object {:X})", a_at, owner, back, a_at - back);
			}
		}
		std::string around;
		for (std::uintptr_t back = 8; back <= 0x80; back += 8) {
			std::uintptr_t q = 0;
			if (!ReadQword(a_at - back, q)) {
				break;
			}
			for (const auto& module : a_modules) {
				if (q >= module.begin && q < module.end) {
					around += std::format(" -{:X}: {}+{:X}", back, module.name, q - module.begin);
				}
			}
		}
		return std::format("{:X}: no object found{}", a_at, around);
	}
}

namespace Bridge::GpuTrack
{
	void Start()
	{
		if (started) {
			return;
		}
		mainThread = ::GetCurrentThreadId();
		auto* context = reinterpret_cast<ID3D11DeviceContext*>(RE::BSGraphics::Renderer::GetSingleton()->GetRuntimeData().context);
		ID3D11Device* device = nullptr;
		context->GetDevice(&device);
		auto** vtable = *reinterpret_cast<void***>(device);
		createBuffer = Patch(vtable, 3, &CreateBufferHook);
		createTexture2D = Patch(vtable, 5, &CreateTexture2DHook);
		createTexture3D = Patch(vtable, 6, &CreateTexture3DHook);
		createView = Patch(vtable, 7, &CreateViewHook);
		device->Release();
		REL::Relocation<std::uintptr_t> renderer{ REL::ID(410530) };  // AE only: the tests' game
		auto*                           rendererObject = *reinterpret_cast<void***>(renderer.address());
		makeSource = Patch(reinterpret_cast<void**>(*rendererObject), 0xD0 / 8, &MakeSourceHook);
		addRefTexture = Patch(reinterpret_cast<void**>(*rendererObject), 0xD8 / 8, &AddRefTextureHook);
		releaseTexture = Patch(reinterpret_cast<void**>(*rendererObject), 0xE0 / 8, &ReleaseTextureHook);
		REL::Relocation<std::uintptr_t> sourceVtable{ RE::VTABLE_NiSourceTexture[0] };
		sourceDtor = Patch(reinterpret_cast<void**>(sourceVtable.address()), 0, &SourceDtorHook);
		started = true;
		logger::info("bridge: GPU resources tracked from now on");
	}

	// The device's resources made from a_since to a_until for an engine texture already destroyed:
	// what still keeps them or their views.
	json OrphanHolders(std::uint64_t a_since, std::uint64_t a_until, int a_samples)
	{
		struct Candidate
		{
			std::uint64_t                                bytes = 0;
			Microsoft::WRL::ComPtr<ID3D11DeviceChild>   resource;
			std::string                                  name;
			void*                                        rendererTexture = nullptr;
			std::vector<Microsoft::WRL::ComPtr<IUnknown>> views;
		};
		std::vector<Candidate> candidates;
		{
			std::scoped_lock guard(lock);
			for (const auto& [resource, entry] : live) {
				if (entry.seq >= a_since && entry.seq < a_until && entry.source && !sources.contains(entry.source)) {
					candidates.push_back({ entry.bytes, static_cast<ID3D11DeviceChild*>(const_cast<void*>(resource)), entry.name, entry.rendererTexture });
				}
			}
			std::ranges::sort(candidates, [](const auto& a, const auto& b) { return a.bytes > b.bytes; });
			if (static_cast<int>(candidates.size()) > a_samples) {
				candidates.resize(a_samples);
			}
			for (auto& candidate : candidates) {
				for (const auto& [view, entry] : views) {
					if (entry.resource == candidate.resource.Get()) {
						candidate.views.emplace_back(static_cast<IUnknown*>(const_cast<void*>(view)));
					}
				}
			}
		}
		// The resource first, then its views.
		std::vector<std::uintptr_t> values;
		std::vector<std::size_t>    owners;  // the candidate of each value
		for (std::size_t c = 0; c < candidates.size(); ++c) {
			values.push_back(reinterpret_cast<std::uintptr_t>(candidates[c].resource.Get()));
			owners.push_back(c);
			for (const auto& view : candidates[c].views) {
				values.push_back(reinterpret_cast<std::uintptr_t>(view.Get()));
				owners.push_back(c);
			}
		}
		// The places this tracker and this call keep them aren't holders.
		std::vector<std::uintptr_t> ours;
		{
			std::scoped_lock guard(lock);
			for (const auto value : values) {
				const auto* key = reinterpret_cast<const void*>(value);
				if (const auto it = live.find(key); it != live.end()) {
					ours.push_back(reinterpret_cast<std::uintptr_t>(&it->first));
				}
				if (const auto it = views.find(key); it != views.end()) {
					ours.push_back(reinterpret_cast<std::uintptr_t>(&it->first));
				}
				for (const auto& [_, entry] : views) {
					if (entry.resource == key) {
						ours.push_back(reinterpret_cast<std::uintptr_t>(&entry.resource));
					}
				}
			}
		}
		for (auto& candidate : candidates) {
			ours.push_back(reinterpret_cast<std::uintptr_t>(candidate.resource.GetAddressOf()));
			for (auto& view : candidate.views) {
				ours.push_back(reinterpret_cast<std::uintptr_t>(view.GetAddressOf()));
			}
		}
		for (auto& value : values) {
			ours.push_back(reinterpret_cast<std::uintptr_t>(&value));
		}
		// Pointers inside the candidate's own Direct3D objects (a view to its resource, an object to
		// itself) aren't holders either.
		std::vector<std::pair<std::uintptr_t, std::size_t>> selves;
		for (std::size_t v = 0; v < values.size(); ++v) {
			selves.emplace_back(values[v], owners[v]);
		}
		for (auto& self : selves) {
			ours.push_back(reinterpret_cast<std::uintptr_t>(&self.first));
		}
		const auto hits = ScanHits(values);
		const auto modules = Modules();
		json       result = json::array();
		for (std::size_t c = 0; c < candidates.size(); ++c) {
			auto& candidate = candidates[c];
			json  entries = json::array();
			for (std::size_t v = 0; v < values.size(); ++v) {
				if (owners[v] != c) {
					continue;
				}
				auto* object = reinterpret_cast<IUnknown*>(values[v]);
				object->AddRef();
				// Ours in candidates: one. Below zero: released by code that held no reference.
				const int refs = static_cast<int>(object->Release()) - 1;
				json        holders = json::array();
				int         self = 0;
				for (const auto at : hits[v]) {
					if (std::ranges::contains(ours, at)) {
						continue;
					}
					if (std::ranges::any_of(selves, [&](const auto& a_self) { return a_self.second == c && at >= a_self.first - 0x100 && at < a_self.first + 0x400; })) {
						++self;
						continue;
					}
					holders.push_back(DescribeHolder(at, modules));
				}
				json history = json::array();
				{
					std::scoped_lock guard(lock);
					const auto&      events = refHistory[reinterpret_cast<const void*>(values[v])];
					const auto       add = [&](const RefEvent& a_event) {
                        std::string callers;
                        int         taken = 0;
                        for (std::uint16_t i = 0; i < a_event.depth && taken < (a_event.count == 0 || static_cast<int>(a_event.count) < 0 ? 22 : 6); ++i) {
                            const auto address = reinterpret_cast<std::uintptr_t>(a_event.stack[i]);
                            const auto module = std::ranges::find_if(modules, [&](const Module& a_module) { return address >= a_module.begin && address < a_module.end; });
                            if (module == modules.end()) {
                                continue;
                            }
                            callers += std::format("{}+{:X} ", module->name, address - module->begin);
                            ++taken;
                        }
                        history.push_back(std::format("{:+d} -> {} thread {}{} {}", a_event.change, static_cast<int>(a_event.count), a_event.thread, a_event.thread == mainThread ? " (main)" : "", callers));
					};
					for (const auto& event : events.first) {
						add(event);
					}
					if (!events.latest.empty()) {
						history.push_back("...");
					}
					for (const auto& event : events.latest) {
						add(event);
					}
				}
				entries.push_back({ { v == 0 || owners[v - 1] != c ? "resource" : "view", std::format("{:X}", values[v]) }, { "refs", refs }, { "insideItsOwnObjects", self }, { "holders", holders }, { "history", history } });
			}
			json rendererTexture;
			{
				std::scoped_lock guard(lock);
				if (candidate.rendererTexture) {
					const auto& log = refLogs[candidate.rendererTexture];
					rendererTexture = { { "added", log.added }, { "released", log.released } };
				}
			}
			result.push_back({ { "name", candidate.name }, { "mb", candidate.bytes / 1048576.0 }, { "objects", entries }, { "rendererTexture", rendererTexture } });
		}
		return result;
	}

	json Holders(std::uint64_t a_since, int a_samples)
	{
		// Engine textures made since the mark and still there, the largest first.
		std::vector<std::pair<std::uint64_t, RE::NiPointer<RE::NiSourceTexture>>> candidates;
		{
			std::scoped_lock guard(lock);
			for (const auto& [_, resource] : live) {
				if (resource.seq >= a_since && resource.source && sources.contains(resource.source)) {
					candidates.emplace_back(resource.bytes, RE::NiPointer<RE::NiSourceTexture>(resource.source));
				}
			}
		}
		std::ranges::sort(candidates, [](const auto& a, const auto& b) { return a.first > b.first; });
		if (static_cast<int>(candidates.size()) > a_samples) {
			candidates.resize(a_samples);
		}
		std::vector<std::uintptr_t> values;
		for (auto& [_, texture] : candidates) {
			values.push_back(reinterpret_cast<std::uintptr_t>(texture.get()));
		}
		const auto holders = Scan(values);
		json       result = json::array();
		for (std::size_t v = 0; v < values.size(); ++v) {
			result.push_back({ { "address", std::format("{:X}", values[v]) }, { "texture", candidates[v].second->name.c_str() }, { "refs", candidates[v].second->GetRefCount() - 1 }, { "mb", candidates[v].first / 1048576.0 }, { "holders", holders[v] } });
		}
		return result;
	}

	std::vector<json> Scan(const std::vector<std::uintptr_t>& a_values)
	{
		const auto        hits = ScanHits(a_values);
		const auto        modules = Modules();
		std::vector<json> result;
		for (const auto& found : hits) {
			json holders = json::array();
			for (const auto at : found) {
				holders.push_back(DescribeHolder(at, modules));
			}
			result.push_back(holders);
		}
		return result;
	}

	std::uint64_t Mark()
	{
		return nextSeq.load();
	}

	json Live(std::uint64_t a_since, std::uint64_t a_until, int a_groups, int a_frames, bool a_views)
	{
		const auto modules = Modules();
		const auto describe = [&](void* a_address) -> std::optional<std::pair<std::string, std::uintptr_t>> {
			const auto address = reinterpret_cast<std::uintptr_t>(a_address);
			for (const auto& module : modules) {
				if (address >= module.begin && address < module.end) {
					return std::pair{ module.name, address - module.begin };
				}
			}
			return std::nullopt;
		};
		const auto stackKey = [&](const auto& a_stack, std::uint16_t a_depth) {
			std::string key;
			int         taken = 0;
			for (std::uint16_t i = 0; i < a_depth && taken < a_frames; ++i) {
				const auto where = describe(a_stack[i]);
				if (!where) {
					key += "? <- ";
					++taken;
					continue;
				}
				if (taken == 0 && Plumbing(where->first)) {
					continue;
				}
				key += std::format("{}+{:X} <- ", where->first, where->second);
				++taken;
			}
			return key;
		};
		struct Group
		{
			std::uint64_t bytes = 0;
			std::uint64_t count = 0;
			std::uint64_t sourceAlive = 0;  // of its engine texture still there
			std::uint64_t sourceGone = 0;
			std::string   example;
			std::vector<std::string> names;
		};
		std::unordered_map<std::string, Group> groups;
		std::uint64_t                          total = 0, totalCount = 0;
		{
			std::scoped_lock guard(lock);
			for (const auto& [_, resource] : live) {
				if (resource.seq < a_since || resource.seq >= a_until || a_views) {
					continue;
				}
				auto& group = groups[stackKey(resource.stack, resource.depth)];
				group.bytes += resource.bytes;
				++group.count;
				group.example = resource.kind;
				if (resource.source) {
					if (sources.contains(resource.source)) {
						++group.sourceAlive;
						if (group.names.size() < 6) {
							group.names.push_back(std::format("{} (refs {}, at {:X})", resource.source->name.c_str(), resource.source->GetRefCount(), reinterpret_cast<std::uintptr_t>(resource.source)));
						}
					} else {
						++group.sourceGone;
					}
				}
				total += resource.bytes;
				++totalCount;
			}
			// The views still there on those resources, by the code that made them: what keeps a
			// texture whose engine texture is gone.
			for (const auto& [_, view] : views) {
				const auto it = live.find(view.resource);
				if (!a_views || it == live.end() || it->second.seq < a_since || it->second.seq >= a_until) {
					continue;
				}
				auto& group = groups[stackKey(view.stack, view.depth)];
				group.bytes += it->second.bytes;
				++group.count;
				group.example = it->second.kind;
				if (it->second.source && !sources.contains(it->second.source)) {
					++group.sourceGone;
				} else if (it->second.source) {
					++group.sourceAlive;
				}
				total += it->second.bytes;
				++totalCount;
			}
		}
		std::vector<std::pair<std::string, Group>> sorted(groups.begin(), groups.end());
		std::ranges::sort(sorted, [](const auto& a, const auto& b) { return a.second.bytes > b.second.bytes; });
		json list = json::array();
		for (const auto& [key, group] : sorted) {
			if (static_cast<int>(list.size()) >= a_groups) {
				break;
			}
			list.push_back({ { "mb", group.bytes / 1048576.0 }, { "count", group.count }, { "sourceAlive", group.sourceAlive }, { "sourceGone", group.sourceGone }, { "names", group.names }, { "example", group.example }, { "stack", key } });
		}
		return { { "mark", Mark() }, { "since", a_since }, { "until", a_until }, { "mb", total / 1048576.0 }, { "count", totalCount }, { "groups", list } };
	}
}
