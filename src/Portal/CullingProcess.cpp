#include "Portal/CullingProcess.h"

#include "Bridge/Perf.h"
#include "Hooks.h"

// BSCullingProcess's constructor (AE ID 76551, SE ID 74802) builds a free list of 4096 entries
// in the new object, pushing each onto a lock-free ring of 8192 slots one by one, with two locked
// compare-exchanges per entry. Nothing else can see the object yet. The engine makes one for every
// light it takes in and every piece of water it attaches, and each new light scene has one: on
// walking out of a building, dozens. The same ring is written here directly: slots 0-4095 hold the
// entries, and the ring's reserve and commit indices stand at 4096, as after the engine's pushes.
namespace Portal::CullingProcess
{
	namespace
	{
		// Offsets from the free list's start (BSCullingProcess + 0x140), the same on SE and AE.
		constexpr std::size_t kEntries = 4096;
		constexpr std::size_t kEntrySize = 0x10;
		constexpr std::size_t kSlots = 0x20010;         // 8192 pointers
		constexpr std::size_t kSlotCount = 0x2000;
		constexpr std::size_t kTail = 0x10004;          // from kSlots
		constexpr std::size_t kCommit = 0x10008;
		constexpr std::size_t kReserve = 0x1000C;

		std::atomic_bool fast = true;

		void Fill(std::byte* a_slots, std::byte* a_entries)
		{
			const Perf::Scope scope("culling process list");
			auto* slots = reinterpret_cast<std::byte**>(a_slots);
			auto& reserve = *reinterpret_cast<volatile long*>(a_slots + kReserve);
			auto& commit = *reinterpret_cast<volatile long*>(a_slots + kCommit);
			if (fast) {
				for (std::size_t i = 0; i < kEntries; ++i) {
					slots[i] = a_entries + i * kEntrySize;
				}
				reserve = kEntries;
				commit = kEntries;
				return;
			}
			// The engine's way (ID 74828 on SE, inlined on AE), for timing against.
			const auto& tail = *reinterpret_cast<volatile long*>(a_slots + kTail);
			for (std::size_t i = 0; i < kEntries; ++i) {
				long at = 0;
				do {
					at = reserve;
					SEAMLESS_ASSERT(((tail ^ (at + 1)) & (kSlotCount - 1)) != 0);
				} while (_InterlockedCompareExchange(&reserve, at + 1, at) != at);
				slots[at & (kSlotCount - 1)] = a_entries + i * kEntrySize;
				for (long done = commit; slots[done & (kSlotCount - 1)] && done != reserve; done = commit) {
					if (_InterlockedCompareExchange(&commit, done + 1, done) != done) {
						break;
					}
				}
			}
		}

		// SE builds the list in a function of its own (ID 74824), called from the constructor: all of
		// it, as that function does.
		std::byte* InitFreeList(std::byte* a_list)
		{
			std::memset(a_list + 0x10000, 0, 0x10000);
			std::memset(a_list + 0x20000, 0, 0x10);
			std::memset(a_list + kSlots, 0, kSlotCount * sizeof(void*));
			std::memset(a_list + kSlots + 0x10000, 0, 0x10);
			Fill(a_list + kSlots, a_list);
			return a_list;
		}

		// AE: the loop, entered with rbx at the slots and rsi at the entries, is jumped over to a
		// call of Fill and back to the instruction after it.
		void* MakeStub(std::uintptr_t a_back)
		{
			// mov rcx, rbx; mov rdx, rsi; mov rax, Fill; call rax; mov rax, a_back; jmp rax.
			// The constructor's frame keeps rsp 16-byte aligned here, and its 0x20 bytes at the bottom
			// are the call's home space.
			std::array<std::uint8_t, 32> code{ 0x48, 0x89, 0xD9, 0x48, 0x89, 0xF2, 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xD0, 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0 };
			const auto fill = reinterpret_cast<std::uintptr_t>(&Fill);
			std::memcpy(code.data() + 8, &fill, 8);
			std::memcpy(code.data() + 20, &a_back, 8);
			auto* stub = SKSE::GetTrampoline().allocate(code.size());
			std::memcpy(stub, code.data(), code.size());
			return stub;
		}

		void RequireBytes(std::uintptr_t a_at, std::initializer_list<std::uint8_t> a_bytes, std::string_view a_what)
		{
			Hooks::RequireBytes(a_at, std::span(std::data(a_bytes), a_bytes.size()), a_what);
		}
	}

	void Install()
	{
		const REL::Relocation<std::uintptr_t> constructor{ REL::RelocationID(74802, 76551) };
		if (!REL::Module::IsAE()) {
			const auto site = constructor.address() + 0x56;
			RequireBytes(site - 7, { 0x48, 0x8D, 0x8F, 0x40, 0x01, 0x00, 0x00 }, "culling process: lea rcx, [rdi + 0x140]");
			Hooks::RequireCall(site, REL::RelocationID(74824, 74824), "culling process: free list");
			SKSE::GetTrampoline().write_call<5>(site, &InitFreeList);
			return;
		}
		// The same code on 1.6.353, 1.6.1170 and 1.7.104.
		const auto loop = constructor.address() + 0xBF;
		const auto after = constructor.address() + 0x164;
		RequireBytes(constructor.address() + 0x8C, { 0x48, 0x8D, 0x9E, 0x10, 0x00, 0x02, 0x00 }, "culling process: free list slots");
		RequireBytes(loop, { 0xBD, 0x00, 0x10, 0x00, 0x00 }, "culling process: free list loop");
		RequireBytes(after - 6, { 0x0F, 0x85, 0x6C, 0xFF, 0xFF, 0xFF }, "culling process: free list loop's end");
		RequireBytes(after, { 0x4C, 0x89, 0xB7, 0x6C, 0x01, 0x03, 0x00 }, "culling process: after the free list loop");
		SKSE::GetTrampoline().write_branch<5>(loop, MakeStub(after));
	}

	void SetFast(bool a_fast)
	{
		fast = a_fast;
	}

	bool Fast()
	{
		return fast;
	}
}
