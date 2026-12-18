#include "Bridge/ActorTrace.h"
#include "Bridge/FrameHooks.h"

#include "Paths.h"

#include "Bridge/AgentMode.h"
#include "Bridge/Perf.h"

#include "Portal/CameraLimit.h"
#include "Portal/WeatherSounds.h"
#include "Portal/PortalManager.h"
#include "Portal/PortalRender.h"
#include "Portal/Travel.h"

#include <condition_variable>
#include <deque>
#include <thread>

#include <d3d11.h>
#include <dxgi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <directxtk/ScreenGrab.h>

namespace
{
	// ---- walk_to ---------------------------------------------------------------------------

	struct WalkState
	{
		FrameHooks::WalkRequest request;
		bool                    active = false;
		std::string             status = "idle";
		float                   elapsed = 0.0f;
		float                   stuckTime = 0.0f;
		RE::NiPoint3            lastPos;
	} walk;

	// Below this many units per second for a while we're walking into a wall or a closed door.
	constexpr float kStuckSpeed = 20.0f;
	constexpr float kStuckSeconds = 1.5f;

	void SteerPlayer(RE::PlayerCharacter* a_player, float a_delta)
	{
		auto* controls = RE::PlayerControls::GetSingleton();
		if (!walk.active || !controls) {
			return;
		}

		RE::NiPoint3 goal = walk.request.point;
		if (walk.request.target) {
			auto ref = walk.request.target.get();
			if (!ref) {
				FrameHooks::StopWalk("target reference no longer loaded");
				return;
			}
			goal = ref->GetPosition();
		}

		const auto  pos = a_player->GetPosition();
		const float dx = goal.x - pos.x;
		const float dy = goal.y - pos.y;
		const float distance = std::sqrt(dx * dx + dy * dy);
		walk.elapsed += a_delta;

		if (distance <= walk.request.stopDistance) {
			FrameHooks::StopWalk("arrived");
			return;
		}
		if (walk.elapsed >= walk.request.timeoutSeconds) {
			FrameHooks::StopWalk("timeout");
			return;
		}
		const float moved = std::hypot(pos.x - walk.lastPos.x, pos.y - walk.lastPos.y);
		walk.lastPos = pos;
		walk.stuckTime = (a_delta > 0.0f && moved / a_delta < kStuckSpeed) ? walk.stuckTime + a_delta : 0.0f;
		if (walk.stuckTime >= kStuckSeconds) {
			FrameHooks::StopWalk("stuck");
			return;
		}

		// Skyrim's yaw: 0 faces +Y (north), increasing clockwise.
		a_player->SetHeading(walk.request.backwards ? std::atan2(-dx, -dy) : std::atan2(dx, dy));
		// Autorun is the engine's own "move forward" input, so movement goes through the normal
		// character controller, collision and animation instead of being faked.
		if (walk.request.backwards) {
			controls->data.moveInputVec = { 0.0f, -1.0f };
		} else {
			controls->data.autoMove = true;
		}
		controls->data.running = walk.request.run;
	}

	// Diagnostics: wall-clock time between player updates (= frame time), last 120 frames.
	std::mutex                                         frameLock;
	std::array<float, 120>                             frameMs{};
	std::size_t                                        frameIndex = 0;
	std::optional<std::chrono::steady_clock::time_point> lastFrame;

	struct PlayerUpdateHook
	{
		static void Thunk(RE::PlayerCharacter* a_this, float a_delta)
		{
			{
				const auto now = std::chrono::steady_clock::now();
				std::scoped_lock lock(frameLock);
				if (lastFrame) {
					frameMs[frameIndex++ % frameMs.size()] = std::chrono::duration<float, std::milli>(now - *lastFrame).count();
				}
				lastFrame = now;
			}
			func(a_this, a_delta);
			SteerPlayer(a_this, a_delta);
			ActorTrace::Frame();
			{
				const Perf::Scope scope("manager update");
				Portal::Manager::Update(a_delta);
				Portal::Travel::Update();
				Portal::WeatherSounds::Update();
			}
			const auto approach = Portal::Manager::CameraLimit();
			const auto leave = Portal::Travel::CameraLimit();
			Portal::CameraLimit::Set(approach && leave ? std::optional(std::min(*approach, *leave)) : approach ? approach : leave);
		}
		static inline REL::Relocation<decltype(Thunk)> func;
	};

	// ---- screenshot -------------------------------------------------------------------------

	struct CaptureRequest
	{
		std::wstring                       path;
		std::shared_ptr<std::promise<json>> done;
	};

	std::mutex                    captureLock;
	std::optional<CaptureRequest> pendingCapture;

	// CaptureFrames: copies on the GPU while taking them (a frame each), written out after.
	struct FrameSequence
	{
		std::wstring                                        directory;
		int                                                 left = 0;
		std::chrono::steady_clock::time_point               start;
		std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> frames;
		std::vector<double>                                 ms;
	};
	FrameSequence frameSequence;  // under captureLock

	void TakeSequenceFrame(IDXGISwapChain* a_swapChain)
	{
		auto& sequence = frameSequence;
		Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuffer;
		if (FAILED(a_swapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.GetAddressOf())))) {
			sequence = {};
			return;
		}
		Microsoft::WRL::ComPtr<ID3D11Device>        device;
		Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
		backBuffer->GetDevice(device.GetAddressOf());
		device->GetImmediateContext(context.GetAddressOf());
		D3D11_TEXTURE2D_DESC desc{};
		backBuffer->GetDesc(&desc);
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = 0;
		desc.MiscFlags = 0;
		Microsoft::WRL::ComPtr<ID3D11Texture2D> copy;
		if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, copy.GetAddressOf()))) {
			context->CopyResource(copy.Get(), backBuffer.Get());
			sequence.frames.push_back(copy);
			sequence.ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - sequence.start).count());
		}
		if (--sequence.left > 0) {
			return;
		}
		const HRESULT coInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		for (std::size_t i = 0; i < sequence.frames.size(); ++i) {
			const auto path = std::format(L"{}\\frame_{:02}_{:05.0f}.jpg", sequence.directory, i, sequence.ms[i]);
			DirectX::SaveWICTextureToFile(context.Get(), sequence.frames[i].Get(), GUID_ContainerFormatJpeg, path.c_str(), &GUID_WICPixelFormat24bppBGR);
		}
		if (SUCCEEDED(coInit)) {
			CoUninitialize();
		}
		logger::info("frames: {} saved to {}", sequence.frames.size(), Paths::Utf8(sequence.directory));
		sequence = {};
	}

	// ---- record -----------------------------------------------------------------------------

	// Record: seconds of what the game shows, for a video of a feature. Unlike a burst it can't
	// hold the frames until the end, nor stall the game to write them: each is shrunk on the GPU
	// (a mip chain), read back a few captures later when its copy is long done, and written by a
	// thread of its own.
	struct RecordedFrame
	{
		std::wstring              path;
		WICPixelFormatGUID        format;
		UINT                      width = 0;
		UINT                      height = 0;
		std::vector<std::uint8_t> pixels;  // rows of width * 4 bytes
	};

	struct RecordWriter
	{
		std::mutex                lock;
		std::condition_variable   wake;
		std::deque<RecordedFrame> queue;
		bool                      closed = false;
		std::atomic<int>          written = 0;
		std::atomic<bool>         done = false;
	};

	void WriteJpeg(IWICImagingFactory* a_factory, RecordedFrame& a_frame)
	{
		Microsoft::WRL::ComPtr<IWICBitmap> bitmap;
		HRESULT result = a_factory->CreateBitmapFromMemory(a_frame.width, a_frame.height, a_frame.format, a_frame.width * 4,
			static_cast<UINT>(a_frame.pixels.size()), a_frame.pixels.data(), bitmap.GetAddressOf());
		SEAMLESS_ASSERT(SUCCEEDED(result));
		// JPEG holds 24-bit BGR only: the back buffer may be 10-bit.
		Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
		result = a_factory->CreateFormatConverter(converter.GetAddressOf());
		SEAMLESS_ASSERT(SUCCEEDED(result));
		result = converter->Initialize(bitmap.Get(), GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
		SEAMLESS_ASSERT(SUCCEEDED(result));
		Microsoft::WRL::ComPtr<IWICStream> stream;
		result = a_factory->CreateStream(stream.GetAddressOf());
		SEAMLESS_ASSERT(SUCCEEDED(result));
		result = stream->InitializeFromFilename(a_frame.path.c_str(), GENERIC_WRITE);
		SEAMLESS_ASSERT(SUCCEEDED(result));
		Microsoft::WRL::ComPtr<IWICBitmapEncoder> encoder;
		result = a_factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, encoder.GetAddressOf());
		SEAMLESS_ASSERT(SUCCEEDED(result));
		result = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
		SEAMLESS_ASSERT(SUCCEEDED(result));
		Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
		Microsoft::WRL::ComPtr<IPropertyBag2>         options;
		result = encoder->CreateNewFrame(frame.GetAddressOf(), options.GetAddressOf());
		SEAMLESS_ASSERT(SUCCEEDED(result));
		// The frames are cut and scaled again into a video or GIF: WIC's default quality loses
		// the dark of a doorway's edges to blocks.
		PROPBAG2 quality{};
		quality.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
		VARIANT value{};
		value.vt = VT_R4;
		value.fltVal = 0.95f;
		result = options->Write(1, &quality, &value);
		SEAMLESS_ASSERT(SUCCEEDED(result));
		result = frame->Initialize(options.Get());
		SEAMLESS_ASSERT(SUCCEEDED(result));
		result = frame->SetSize(a_frame.width, a_frame.height);
		SEAMLESS_ASSERT(SUCCEEDED(result));
		WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
		result = frame->SetPixelFormat(&format);
		SEAMLESS_ASSERT(SUCCEEDED(result));
		result = frame->WriteSource(converter.Get(), nullptr);
		SEAMLESS_ASSERT(SUCCEEDED(result));
		result = frame->Commit();
		SEAMLESS_ASSERT(SUCCEEDED(result));
		result = encoder->Commit();
		SEAMLESS_ASSERT(SUCCEEDED(result));
	}

	void WriteRecordedFrames(std::shared_ptr<RecordWriter> a_writer, std::wstring a_directory)
	{
		const HRESULT coInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
		const HRESULT made = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.GetAddressOf()));
		SEAMLESS_ASSERT(SUCCEEDED(made));
		for (;;) {
			RecordedFrame frame;
			{
				std::unique_lock lock(a_writer->lock);
				a_writer->wake.wait(lock, [&] { return a_writer->closed || !a_writer->queue.empty(); });
				if (a_writer->queue.empty()) {
					break;
				}
				frame = std::move(a_writer->queue.front());
				a_writer->queue.pop_front();
			}
			WriteJpeg(factory.Get(), frame);
			++a_writer->written;
		}
		factory.Reset();
		if (SUCCEEDED(coInit)) {
			CoUninitialize();
		}
		logger::info("record: {} frames saved to {}", a_writer->written.load(), Paths::Utf8(a_directory));
		a_writer->done = true;
	}

	struct Recording
	{
		struct Slot
		{
			Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
			std::wstring                            path;  // empty: holds no frame
		};

		std::wstring                                     directory;
		std::chrono::steady_clock::time_point            start;
		double                                           periodMs = 0.0;
		double                                           endMs = 0.0;
		double                                           nextMs = 0.0;
		UINT                                             mip = 1;
		WICPixelFormatGUID                               format{};
		Microsoft::WRL::ComPtr<ID3D11Texture2D>          chain;  // the back buffer's size, with its mips
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> chainView;
		// A slot is read back when its turn comes again: by then its copy is three captures old.
		std::array<Slot, 4>           slots;
		int                           taken = 0;
		std::shared_ptr<RecordWriter> writer;
	};
	std::optional<Recording>      recording;   // under captureLock
	std::shared_ptr<RecordWriter> lastWriter;  // under captureLock; outlives its recording until written

	void ReadRecordedFrame(ID3D11DeviceContext* a_context, Recording& a_recording, Recording::Slot& a_slot)
	{
		D3D11_TEXTURE2D_DESC desc{};
		a_slot.texture->GetDesc(&desc);
		D3D11_MAPPED_SUBRESOURCE map{};
		const HRESULT mapped = a_context->Map(a_slot.texture.Get(), 0, D3D11_MAP_READ, 0, &map);
		SEAMLESS_ASSERT(SUCCEEDED(mapped));
		RecordedFrame frame{ std::exchange(a_slot.path, {}), a_recording.format, desc.Width, desc.Height, std::vector<std::uint8_t>(std::size_t(desc.Width) * 4 * desc.Height) };
		for (UINT y = 0; y < desc.Height; ++y) {
			std::memcpy(frame.pixels.data() + std::size_t(y) * desc.Width * 4, static_cast<const std::uint8_t*>(map.pData) + std::size_t(y) * map.RowPitch, desc.Width * 4);
		}
		a_context->Unmap(a_slot.texture.Get(), 0);
		{
			std::scoped_lock lock(a_recording.writer->lock);
			a_recording.writer->queue.push_back(std::move(frame));
		}
		a_recording.writer->wake.notify_one();
	}

	void StartRecording(Recording& a_recording, ID3D11Device* a_device, const D3D11_TEXTURE2D_DESC& a_backBuffer)
	{
		switch (a_backBuffer.Format) {
		case DXGI_FORMAT_R8G8B8A8_UNORM:
			a_recording.format = GUID_WICPixelFormat32bppRGBA;
			break;
		case DXGI_FORMAT_B8G8R8A8_UNORM:
			a_recording.format = GUID_WICPixelFormat32bppBGRA;
			break;
		case DXGI_FORMAT_R10G10B10A2_UNORM:
			a_recording.format = GUID_WICPixelFormat32bppRGBA1010102;
			break;
		default:
			SEAMLESS_ASSERT(false && "record: back buffer format without a WIC pixel format");
		}
		D3D11_TEXTURE2D_DESC chain = a_backBuffer;
		chain.MipLevels = a_recording.mip + 1;
		chain.ArraySize = 1;
		chain.SampleDesc = { 1, 0 };
		chain.Usage = D3D11_USAGE_DEFAULT;
		chain.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
		chain.CPUAccessFlags = 0;
		chain.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
		HRESULT result = a_device->CreateTexture2D(&chain, nullptr, a_recording.chain.GetAddressOf());
		SEAMLESS_ASSERT(SUCCEEDED(result));
		result = a_device->CreateShaderResourceView(a_recording.chain.Get(), nullptr, a_recording.chainView.GetAddressOf());
		SEAMLESS_ASSERT(SUCCEEDED(result));
		D3D11_TEXTURE2D_DESC staging = chain;
		staging.Width = std::max(1u, a_backBuffer.Width >> a_recording.mip);
		staging.Height = std::max(1u, a_backBuffer.Height >> a_recording.mip);
		staging.MipLevels = 1;
		staging.Usage = D3D11_USAGE_STAGING;
		staging.BindFlags = 0;
		staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		staging.MiscFlags = 0;
		for (auto& slot : a_recording.slots) {
			result = a_device->CreateTexture2D(&staging, nullptr, slot.texture.GetAddressOf());
			SEAMLESS_ASSERT(SUCCEEDED(result));
		}
		logger::info("record: {}x{} of {}x{} (format {}) to {}", staging.Width, staging.Height, a_backBuffer.Width, a_backBuffer.Height,
			static_cast<int>(a_backBuffer.Format), Paths::Utf8(a_recording.directory));
	}

	void TakeRecordingFrame(IDXGISwapChain* a_swapChain)
	{
		auto&        rec = *recording;
		const double now = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - rec.start).count();
		Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuffer;
		const HRESULT got = a_swapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.GetAddressOf()));
		SEAMLESS_ASSERT(SUCCEEDED(got));
		Microsoft::WRL::ComPtr<ID3D11Device>        device;
		Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
		backBuffer->GetDevice(device.GetAddressOf());
		device->GetImmediateContext(context.GetAddressOf());
		if (!rec.chain) {
			D3D11_TEXTURE2D_DESC desc{};
			backBuffer->GetDesc(&desc);
			StartRecording(rec, device.Get(), desc);
		}
		const bool ending = now >= rec.endMs;
		if (!ending && now >= rec.nextMs) {
			auto& slot = rec.slots[rec.taken % rec.slots.size()];
			if (!slot.path.empty()) {
				ReadRecordedFrame(context.Get(), rec, slot);
			}
			context->CopySubresourceRegion(rec.chain.Get(), 0, 0, 0, 0, backBuffer.Get(), 0, nullptr);
			context->GenerateMips(rec.chainView.Get());
			context->CopySubresourceRegion(slot.texture.Get(), 0, 0, 0, 0, rec.chain.Get(), rec.mip, nullptr);
			slot.path = std::format(L"{}\\frame_{:05}_{:07.0f}.jpg", rec.directory, rec.taken, now);
			++rec.taken;
			// Paced by the clock rather than by the frame before, so the frames stand at even times
			// for a video; after a hitch the next frame is taken at once.
			rec.nextMs = std::max(rec.nextMs + rec.periodMs, now);
		}
		if (ending) {
			for (std::size_t i = 0; i < rec.slots.size(); ++i) {
				auto& slot = rec.slots[(rec.taken + i) % rec.slots.size()];
				if (!slot.path.empty()) {
					ReadRecordedFrame(context.Get(), rec, slot);
				}
			}
			{
				std::scoped_lock lock(rec.writer->lock);
				rec.writer->closed = true;
			}
			rec.writer->wake.notify_one();
			logger::info("record: {} frames taken in {:.1f} s", rec.taken, now / 1000.0);
			recording.reset();
		}
	}

	using Present_t = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
	Present_t originalPresent = nullptr;

	json Capture(IDXGISwapChain* a_swapChain, const std::wstring& a_path)
	{
		ID3D11Texture2D* backBuffer = nullptr;
		if (FAILED(a_swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&backBuffer)))) {
			throw std::runtime_error("GetBuffer failed");
		}
		ID3D11Device*        device = nullptr;
		ID3D11DeviceContext* context = nullptr;
		backBuffer->GetDevice(&device);
		device->GetImmediateContext(&context);

		D3D11_TEXTURE2D_DESC desc{};
		backBuffer->GetDesc(&desc);

		// WIC needs COM on this thread; an already-initialized apartment is fine either way.
		const HRESULT coInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		// Force 24-bit BGR: the back buffer may be 10-bit or HDR, which JPEG can't hold.
		const HRESULT saved = DirectX::SaveWICTextureToFile(context, backBuffer, GUID_ContainerFormatJpeg, a_path.c_str(), &GUID_WICPixelFormat24bppBGR);
		if (SUCCEEDED(coInit)) {
			CoUninitialize();
		}

		context->Release();
		device->Release();
		backBuffer->Release();
		if (FAILED(saved)) {
			throw std::runtime_error(std::format("SaveWICTextureToFile failed (0x{:08X}, format {})", static_cast<std::uint32_t>(saved), static_cast<int>(desc.Format)));
		}
		return { { "width", desc.Width }, { "height", desc.Height }, { "format", static_cast<int>(desc.Format) } };
	}

	// ---- brightness log -------------------------------------------------------------------------

	struct BrightnessSample
	{
		std::string time;  // as the log prints it
		float       ms;    // since the frame before
		float       value;
		bool        arrival;  // the first frame drawn in a new space (MarkArrivalFrame)
	};
	std::mutex                    brightnessLock;
	bool                          brightnessOn = false;
	std::vector<BrightnessSample> brightness;
	constexpr std::size_t         kMaxBrightnessSamples = 20000;

	// A few rows across the screen, copied to a staging texture and read two frames later, so the
	// GPU isn't waited for: three textures in turn.
	constexpr UINT kRows[] = { 4, 3, 2 };  // the row at height/kRows[i]
	struct Readback
	{
		Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
		std::string                     time;
		float                           ms = 0.0f;
		bool                            arrival = false;
		bool                            filled = false;
	};
	std::array<Readback, 3> readbacks;
	std::size_t             readbackIndex = 0;
	std::optional<std::chrono::steady_clock::time_point> lastPresent;

	float RowAverage(const D3D11_MAPPED_SUBRESOURCE& a_map, UINT a_width, DXGI_FORMAT a_format)
	{
		double sum = 0.0;
		for (UINT row = 0; row < std::size(kRows); ++row) {
			const auto* pixels = reinterpret_cast<const std::uint32_t*>(static_cast<const std::uint8_t*>(a_map.pData) + row * a_map.RowPitch);
			for (UINT x = 0; x < a_width; ++x) {
				const std::uint32_t p = pixels[x];
				if (a_format == DXGI_FORMAT_R10G10B10A2_UNORM) {
					sum += ((p & 0x3FF) + ((p >> 10) & 0x3FF) + ((p >> 20) & 0x3FF)) / (3.0 * 1023.0);
				} else {
					sum += ((p & 0xFF) + ((p >> 8) & 0xFF) + ((p >> 16) & 0xFF)) / (3.0 * 255.0);
				}
			}
		}
		return static_cast<float>(sum / (a_width * std::size(kRows)));
	}

	std::atomic<bool> arrivalPresent = false;

	void SampleBrightness(IDXGISwapChain* a_swapChain, bool a_arrival)
	{
		const auto now = std::chrono::steady_clock::now();
		const float ms = lastPresent ? std::chrono::duration<float, std::milli>(now - *lastPresent).count() : 0.0f;
		lastPresent = now;

		Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuffer;
		if (FAILED(a_swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(backBuffer.GetAddressOf())))) {
			return;
		}
		D3D11_TEXTURE2D_DESC desc{};
		backBuffer->GetDesc(&desc);
		const bool known = desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM || desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
		                   desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM;
		if (!known || desc.SampleDesc.Count != 1) {
			logger::warn("brightness log: back buffer format {} ({} samples) not read; stopped", static_cast<int>(desc.Format), desc.SampleDesc.Count);
			brightnessOn = false;
			return;
		}
		Microsoft::WRL::ComPtr<ID3D11Device>        device;
		Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
		backBuffer->GetDevice(device.GetAddressOf());
		device->GetImmediateContext(context.GetAddressOf());

		auto& slot = readbacks[readbackIndex++ % readbacks.size()];
		if (slot.filled) {
			D3D11_MAPPED_SUBRESOURCE map{};
			if (SUCCEEDED(context->Map(slot.texture.Get(), 0, D3D11_MAP_READ, 0, &map))) {
				const float value = RowAverage(map, desc.Width, desc.Format);
				context->Unmap(slot.texture.Get(), 0);
				std::scoped_lock lock(brightnessLock);
				if (brightness.size() < kMaxBrightnessSamples) {
					brightness.push_back({ slot.time, slot.ms, value, slot.arrival });
				}
			}
		}
		D3D11_TEXTURE2D_DESC have{};
		if (slot.texture) {
			slot.texture->GetDesc(&have);
		}
		if (!slot.texture || have.Width != desc.Width || have.Format != desc.Format) {
			D3D11_TEXTURE2D_DESC staging{};
			staging.Width = desc.Width;
			staging.Height = static_cast<UINT>(std::size(kRows));
			staging.MipLevels = 1;
			staging.ArraySize = 1;
			staging.Format = desc.Format;
			staging.SampleDesc.Count = 1;
			staging.Usage = D3D11_USAGE_STAGING;
			staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			slot.texture = nullptr;
			if (FAILED(device->CreateTexture2D(&staging, nullptr, slot.texture.GetAddressOf()))) {
				brightnessOn = false;
				return;
			}
		}
		for (UINT row = 0; row < std::size(kRows); ++row) {
			const UINT     y = desc.Height / kRows[row];
			const D3D11_BOX box{ 0, y, 0, desc.Width, y + 1, 1 };
			context->CopySubresourceRegion(slot.texture.Get(), 0, 0, row, 0, backBuffer.Get(), 0, &box);
		}
		const auto wall = std::chrono::system_clock::now();
		slot.time = std::format("{:%H:%M:%S}", std::chrono::current_zone()->to_local(std::chrono::floor<std::chrono::milliseconds>(wall)));
		slot.ms = ms;
		slot.arrival = a_arrival;
		slot.filled = true;
	}

	// The first frame drawn in a new space is lit wrongly: walking out of Belethor's the street had no
	// sun shadows and was flat and bright, walking in the room was darker and stood in the street's
	// haze; from the next frame on both are right. What in it is stale isn't found yet (the camera,
	// the sun and ambient, the sun shadow light's cascades, the lights and the shapes' tags with the
	// doorway are the new space's in it). In its place the last frame drawn before the crossing is
	// shown once more: the doorway seen from the space left, as the player was just looking at it.
	Microsoft::WRL::ComPtr<ID3D11Texture2D> lastBeforeCrossing;
	bool                                    lastBeforeCrossingHeld = false;

	void HoldOverArrival(IDXGISwapChain* a_swapChain, bool a_arrival)
	{
		const bool restore = a_arrival && std::exchange(lastBeforeCrossingHeld, false);
		// Held for a crossing that didn't come (Begin found the door pair unusable): let go.
		if (!restore && !Portal::Travel::CrossingPending()) {
			return;
		}
		Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuffer;
		SEAMLESS_ASSERT(SUCCEEDED(a_swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(backBuffer.GetAddressOf()))));
		auto* context = reinterpret_cast<ID3D11DeviceContext*>(RE::BSGraphics::Renderer::GetSingleton()->GetRuntimeData().context);
		if (restore) {
			context->CopyResource(backBuffer.Get(), lastBeforeCrossing.Get());
			return;
		}
		D3D11_TEXTURE2D_DESC desc{};
		backBuffer->GetDesc(&desc);
		D3D11_TEXTURE2D_DESC have{};
		if (lastBeforeCrossing) {
			lastBeforeCrossing->GetDesc(&have);
		}
		if (!lastBeforeCrossing || have.Width != desc.Width || have.Height != desc.Height || have.Format != desc.Format) {
			desc.BindFlags = 0;
			desc.MiscFlags = 0;
			desc.CPUAccessFlags = 0;
			desc.Usage = D3D11_USAGE_DEFAULT;
			ID3D11Device* device = nullptr;
			context->GetDevice(&device);
			lastBeforeCrossing.Reset();
			const bool made = SUCCEEDED(device->CreateTexture2D(&desc, nullptr, lastBeforeCrossing.GetAddressOf()));
			device->Release();
			SEAMLESS_ASSERT(made);
		}
		context->CopyResource(lastBeforeCrossing.Get(), backBuffer.Get());
		lastBeforeCrossingHeld = true;
	}

	HRESULT STDMETHODCALLTYPE PresentThunk(IDXGISwapChain* a_swapChain, UINT a_syncInterval, UINT a_flags)
	{
		const bool arrival = arrivalPresent.exchange(false);
		HoldOverArrival(a_swapChain, arrival);
		if (brightnessOn) {
			SampleBrightness(a_swapChain, arrival);
		}
		std::optional<CaptureRequest> request;
		{
			std::scoped_lock lock(captureLock);
			request.swap(pendingCapture);
			if (frameSequence.left > 0) {
				TakeSequenceFrame(a_swapChain);
			}
			if (recording) {
				TakeRecordingFrame(a_swapChain);
			}
		}
		if (request) {
			// Before Present: afterwards a flip-model back buffer's contents are undefined.
			try {
				request->done->set_value(Capture(a_swapChain, request->path));
			} catch (...) {
				request->done->set_exception(std::current_exception());
			}
		}
		Perf::FrameEnd();
		// Time spent waiting here is the GPU (or frame generation) holding the main thread back.
		const Perf::Scope scope("present");
		return originalPresent(a_swapChain, a_syncInterval, a_flags);
	}

	void InstallPresentHook()
	{
		auto* window = RE::BSGraphics::Renderer::GetCurrentRenderWindow();
		auto* swapChain = window ? reinterpret_cast<IDXGISwapChain*>(window->swapChain) : nullptr;
		if (!swapChain) {
			logger::error("frame hooks: no swap chain, screenshots disabled");
			return;
		}
		// Patching the shared vtable chains with any other Present hook (Community Shaders, ENB
		// helpers): we call whatever was installed before us.
		auto*           vtable = *reinterpret_cast<std::uintptr_t**>(swapChain);
		constexpr auto kPresentIndex = 8;
		originalPresent = reinterpret_cast<Present_t>(vtable[kPresentIndex]);
		REL::safe_write(reinterpret_cast<std::uintptr_t>(&vtable[kPresentIndex]), reinterpret_cast<std::uintptr_t>(&PresentThunk));
	}
}

namespace FrameHooks
{
	void Install()
	{
		// The player update drives the portals and the agent's walking; with neither there is
		// nothing for it to do (Portal::Manager::Install runs first and decides about portals).
		if (!AgentMode::Enabled() && !Portal::Manager::HooksInstalled()) {
			logger::info("frame hooks: none needed");
			return;
		}
		REL::Relocation<std::uintptr_t> vtable{ RE::VTABLE_PlayerCharacter[0] };
		PlayerUpdateHook::func = vtable.write_vfunc(0xAD, PlayerUpdateHook::Thunk);
		// Only when something needs it (agent screenshots, portal compositing): installed during
		// normal play, the Present hook sat next to CS's frame-generation proxy and the image came
		// out blurred/doubled even with portals off.
		if (AgentMode::Enabled() || Portal::Manager::Enabled()) {
			EnsurePresentHook();
		}
		logger::info("frame hooks installed (Present hook: {})", originalPresent != nullptr);
	}

	void EnsurePresentHook()
	{
		if (!originalPresent) {
			InstallPresentHook();
		}
	}

	void StartWalk(const WalkRequest& a_request)
	{
		walk = {};
		walk.request = a_request;
		walk.active = true;
		walk.status = "walking";
		walk.lastPos = RE::PlayerCharacter::GetSingleton()->GetPosition();
	}

	void StopWalk(std::string_view a_reason)
	{
		if (walk.active) {
			if (auto* controls = RE::PlayerControls::GetSingleton()) {
				controls->data.autoMove = false;
				if (walk.request.backwards) {
					controls->data.moveInputVec = {};
				}
			}
		}
		walk.active = false;
		walk.status = a_reason;
	}

	json FrameStats()
	{
		std::scoped_lock lock(frameLock);
		const auto       count = std::min(frameIndex, frameMs.size());
		if (!count) {
			return nullptr;
		}
		std::vector<float> sorted(frameMs.begin(), frameMs.begin() + count);
		std::ranges::sort(sorted);
		const float sum = std::accumulate(sorted.begin(), sorted.end(), 0.0f);
		return { { "frames", count }, { "avgMs", sum / count }, { "medianMs", sorted[count / 2] }, { "p95Ms", sorted[count * 95 / 100] }, { "maxMs", sorted.back() } };
	}

	json WalkStatus()
	{
		return { { "active", walk.active }, { "status", walk.status }, { "elapsed", walk.elapsed } };
	}

	bool CaptureFrames(const std::wstring& a_directory, int a_frames)
	{
		std::scoped_lock lock(captureLock);
		if (!originalPresent) {
			return false;
		}
		// Takes over from a run still being taken, whose frames are dropped.
		frameSequence = { a_directory, a_frames, std::chrono::steady_clock::now() };
		return true;
	}

	json Record(const json& a_args)
	{
		std::scoped_lock lock(captureLock);
		if (a_args.contains("directory")) {
			if (recording) {
				throw std::runtime_error("already recording");
			}
			if (!originalPresent) {
				throw std::runtime_error("screenshot hook not installed");
			}
			const std::filesystem::path directory(a_args.at("directory").get<std::string>());
			std::filesystem::create_directories(directory);
			auto& rec = recording.emplace();
			rec.directory = directory.wstring();
			rec.start = std::chrono::steady_clock::now();
			rec.periodMs = 1000.0 / a_args.value("fps", 30.0);
			rec.endMs = a_args.value("seconds", 10.0) * 1000.0;
			rec.mip = a_args.value("mip", 1u);
			rec.writer = std::make_shared<RecordWriter>();
			lastWriter = rec.writer;
			std::thread(WriteRecordedFrames, rec.writer, rec.directory).detach();
		}
		if (a_args.value("stop", false) && recording) {
			recording->endMs = 0.0;
		}
		return { { "recording", recording.has_value() }, { "taken", recording ? recording->taken : 0 },
			{ "written", lastWriter ? lastWriter->written.load() : 0 }, { "done", lastWriter && lastWriter->done } };
	}

	// Main thread only, like the crossings and merges that read them.
	std::optional<std::wstring> eventCaptureRoot;
	int                         eventCaptureCount = 0;

	void SetEventCapture(const std::wstring& a_directory)
	{
		eventCaptureRoot = a_directory;
		eventCaptureCount = 0;
	}

	void CaptureEventFrames(std::wstring_view a_event, int a_frames)
	{
		if (!eventCaptureRoot) {
			wchar_t directory[MAX_PATH];
			eventCaptureRoot = AgentMode::Enabled() && ::GetEnvironmentVariableW(L"SEAMLESS_TRAVEL_CAPTURE", directory, MAX_PATH) > 0 ? std::wstring(directory) : std::wstring();
		}
		if (eventCaptureRoot->empty()) {
			return;
		}
		{
			// A merge comes a few hundred ms into its crossing's frames. Starting anew there threw
			// the crossing's frames away, every time; one run of frames shows both.
			std::scoped_lock lock(captureLock);
			if (frameSequence.left > 0) {
				constexpr int kMostFrames = 60;  // each is a copy of the back buffer until written
				frameSequence.left = std::max(frameSequence.left, std::min(a_frames, kMostFrames - static_cast<int>(frameSequence.frames.size())));
				return;
			}
		}
		const auto directory = std::format(L"{}\\{}_{:02}", *eventCaptureRoot, a_event, ++eventCaptureCount);
		std::error_code error;
		std::filesystem::create_directories(directory, error);
		CaptureFrames(directory, a_frames);
	}

	void MarkArrivalFrame()
	{
		arrivalPresent = true;
	}

	void RecordBrightness(bool a_start)
	{
		std::scoped_lock lock(brightnessLock);
		if (a_start) {
			brightness.clear();
			for (auto& slot : readbacks) {
				slot.filled = false;
			}
			lastPresent.reset();
		}
		brightnessOn = a_start;
	}

	json BrightnessLog()
	{
		std::scoped_lock lock(brightnessLock);
		json rows = json::array();
		for (const auto& s : brightness) {
			rows.push_back({ s.time, std::round(s.ms * 10.0f) / 10.0f, std::round(s.value * 1000.0f) / 1000.0f, s.arrival });
		}
		return { { "recording", brightnessOn }, { "frames", rows } };
	}

	json CaptureScreenshot(const std::wstring& a_path, std::chrono::milliseconds a_timeout)
	{
		if (!originalPresent) {
			throw std::runtime_error("screenshot hook not installed");
		}
		auto done = std::make_shared<std::promise<json>>();
		auto future = done->get_future();
		{
			std::scoped_lock lock(captureLock);
			if (pendingCapture) {
				throw std::runtime_error("a screenshot is already pending");
			}
			pendingCapture = CaptureRequest{ a_path, done };
		}
		if (future.wait_for(a_timeout) != std::future_status::ready) {
			std::scoped_lock lock(captureLock);
			pendingCapture.reset();
			throw std::runtime_error("no frame presented in time (game minimized?)");
		}
		return future.get();
	}
}
