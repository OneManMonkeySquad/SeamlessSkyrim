#pragma once

#include <Windows.h>

#include "Bridge/AgentMode.h"
#include "Paths.h"

namespace Hooks
{
	// An offset that moves between builds: inside an engine function, or into a struct the plugin
	// checks CommonLib against. SE 1.5.97; AE before 1.6.629 (read off 1.6.353), where references
	// are 8 bytes shorter (CommonLib's RUNTIME_SSE_1_6_629); AE before 1.7.99 (read off 1.6.1170);
	// AE from 1.7.99 (read off 1.7.104), where the player's runtime data moved by another 8 bytes
	// (RUNTIME_SSE_1_7_99). Functions moved with each.
	template <class T = std::ptrdiff_t>
	T Offset(std::type_identity_t<T> a_se, std::type_identity_t<T> a_ae353, std::type_identity_t<T> a_ae, std::type_identity_t<T> a_ae1799)
	{
		if (!REL::Module::IsAE()) {
			return a_se;
		}
		const auto version = REL::Module::get().version();
		if (version < SKSE::RUNTIME_SSE_1_6_629) {
			return a_ae353;
		}
		return version >= SKSE::RUNTIME_SSE_1_7_99 ? a_ae1799 : a_ae;
	}

	// A hook site that isn't the code we reversed (a game build not read off, another mod's patch
	// over it) stops the game at startup, with the site in the log. Left out, the hook's part was
	// done by another, less tested path (cells detached and attached again, waits kept, a space
	// purged), and what went wrong showed up hours later as a cell in a bad state.
	//
	// The stop alone was a crash to desktop at the main menu, the reason only in the log: the player
	// is told first. a_mod: the DLL found at the site, when it is known.
	inline void Require(bool a_found, std::string_view a_what, std::string_view a_mod = {})
	{
		if (!a_found) [[unlikely]] {
			logger::critical("hooks: {}: the code at the hook site isn't the code this was written for; stopping", a_what);
			spdlog::default_logger()->flush();
			// Not in an agent session: nobody would close the box, and the agent reads the log.
			if (!AgentMode::Enabled()) {
				const auto log = SKSE::log::log_directory();
				const auto text = std::format(
					"SeamlessSkyrim can't run on this game (Skyrim {}).\n\n"
					"The game's code where it hooks in ({}) isn't the code it was written for{}.\n\n"
					"Remove SeamlessSkyrim, or report this with SeamlessSkyrim.log{}.\n\n"
					"The game will now close.",
					REL::Module::get().version().string("."), a_what, a_mod.empty() ? std::string{} : std::format(": another mod ({}) has changed it", a_mod),
					log ? std::format(" (in {})", Paths::Utf8(*log)) : std::string{});
				std::wstring wide(::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0), L'\0');
				::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), static_cast<int>(wide.size()));
				::MessageBoxW(nullptr, wide.c_str(), L"SeamlessSkyrim", MB_OK | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
			}
			__debugbreak();
		}
	}

	// The DLL whose code a_address is, so a report of a problem in a chained hook says which mod is
	// in it. A hook made through SKSE's trampoline leads first to a jump stub in memory no module
	// owns (Community Shaders' RenderWorld): followed to where it jumps.
	inline std::string ModuleOf(std::uintptr_t a_address)
	{
		for (int hop = 0; hop < 4; ++hop) {
			HMODULE module = nullptr;
			if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(a_address), &module)) {
				wchar_t path[MAX_PATH]{};
				::GetModuleFileNameW(module, path, MAX_PATH);
				return Paths::Utf8(std::filesystem::path(path).filename());
			}
			const auto* code = reinterpret_cast<const std::uint8_t*>(a_address);
			if (code[0] == 0xFF && code[1] == 0x25) {  // jmp [rip+disp32]
				a_address = *reinterpret_cast<const std::uintptr_t*>(a_address + 6 + *reinterpret_cast<const std::int32_t*>(code + 2));
			} else if (code[0] == 0xE9) {  // jmp rel32
				a_address = a_address + 5 + *reinterpret_cast<const std::int32_t*>(code + 1);
			} else {
				break;
			}
		}
		return "no module";
	}

	// A call or vtable slot we are about to redirect must lead to the function we reversed.
	//
	// One that leads out of SkyrimSE.exe is another mod's hook on the same spot (Community Shaders
	// has some of these: RenderWorld, SetupAndDrawPass; a user's game stopped at BSCullingProcess's
	// Process, hooked by some other mod). It is accepted: ours then goes in front of it and calls it
	// in place of the engine's function.
	inline void RequireTarget(std::uintptr_t a_target, REL::RelocationID a_expected, std::string_view a_what)
	{
		if (a_target == a_expected.address()) {
			return;
		}
		static const auto [begin, end] = [] {
			const auto  base = REL::Module::get().base();
			const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
			const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
			return std::pair{ base, base + nt->OptionalHeader.SizeOfImage };
		}();
		if (a_target >= begin && a_target < end) {
			logger::critical("hooks: {}: leads to {:X} instead of ID {}", a_what, a_target - begin, a_expected.id());
		}
		Require(a_target < begin || a_target >= end, a_what);
		logger::info("hooks: {}: already redirected by another mod ({}); chained", a_what, ModuleOf(a_target));
	}

	// The call at a_site must be a relative call to a_callee. Checking only for the call opcode
	// accepted any call at that spot.
	inline void RequireCall(std::uintptr_t a_site, REL::RelocationID a_callee, std::string_view a_what)
	{
		const auto* code = reinterpret_cast<const std::uint8_t*>(a_site);
		if (code[0] != 0xE8) {
			// A user's log said only that RenderWorld's call wasn't there: the bytes tell a game build
			// whose offset we never read (an instruction from the middle of the function) from another
			// mod's patch (a jump, leading into its DLL).
			std::string bytes;
			for (int i = 0; i < 8; ++i) {
				bytes += std::format("{:02X} ", code[i]);
			}
			std::string into = "no jump";
			if (code[0] == 0xE9) {
				into = ModuleOf(a_site + 5 + *reinterpret_cast<const std::int32_t*>(code + 1));
			} else if (code[0] == 0xFF && (code[1] == 0x15 || code[1] == 0x25)) {  // call/jmp [rip+disp32]
				into = ModuleOf(*reinterpret_cast<const std::uintptr_t*>(a_site + 6 + *reinterpret_cast<const std::int32_t*>(code + 2)));
			}
			logger::critical("hooks: {}: {}at the call site ({})", a_what, bytes, into);
			const bool foreign = into != "no jump" && into != "no module" && into != Paths::Utf8(std::wstring_view(REL::Module::get().filename()));
			Require(false, a_what, foreign ? into : std::string_view{});
		}
		RequireTarget(a_site + 5 + *reinterpret_cast<const std::int32_t*>(code + 1), a_callee, a_what);
	}

	// Slot a_index of the vtable at a_vtable must hold a_function.
	inline void RequireVfunc(std::uintptr_t a_vtable, std::size_t a_index, REL::RelocationID a_function, std::string_view a_what)
	{
		RequireTarget(reinterpret_cast<const std::uintptr_t*>(a_vtable)[a_index], a_function, a_what);
	}

	// Redirects a call or a vtable slot to a_thunk, with what it led to stored in a_original first.
	// CommonLib's write_call and write_vfunc return that instead, for the caller to store once the
	// thunk is live: the hooks go in while the main menu is loading and the game's other threads run,
	// and one that came through in between called a null original (a crash at startup).
	template <class Original>
	void StoreOriginal(Original& a_original, std::uintptr_t a_target)
	{
		if constexpr (std::is_pointer_v<Original>) {
			a_original = reinterpret_cast<Original>(a_target);
		} else {
			a_original = a_target;
		}
	}

	// The call at a_site checked before (RequireCall).
	template <class Original, class F>
	void RedirectCall(Original& a_original, std::uintptr_t a_site, F a_thunk)
	{
		StoreOriginal(a_original, a_site + 5 + *reinterpret_cast<const std::int32_t*>(a_site + 1));
		SKSE::GetTrampoline().write_call<5>(a_site, a_thunk);
	}

	template <class Original, class F>
	void RedirectVfunc(Original& a_original, std::uintptr_t a_vtable, std::size_t a_index, F a_thunk)
	{
		StoreOriginal(a_original, reinterpret_cast<const std::uintptr_t*>(a_vtable)[a_index]);
		REL::Relocation<std::uintptr_t>(a_vtable).write_vfunc(a_index, a_thunk);
	}

	// A function taken over at its entry: a_entry, its first instructions (whole ones, at least five
	// bytes, none relative to where it stands), run from a stub that continues behind them. The stub
	// is what the hook calls for the function itself, stored in a_original before the hook is live
	// (as in RedirectCall).
	template <class F>
	void AtEntry(F*& a_original, REL::RelocationID a_function, std::span<const std::uint8_t> a_entry, std::type_identity_t<F>* a_thunk, std::string_view a_what)
	{
		const REL::Relocation<std::uintptr_t> target{ a_function };
		// Another mod has taken it over the same way (Open Shaders 2.29.0 the shape for a kind of
		// grass): as with a call (RequireTarget), ours goes in front of it.
		if (const auto* code = reinterpret_cast<const std::uint8_t*>(target.address()); code[0] == 0xE9) {
			const auto other = target.address() + 5 + *reinterpret_cast<const std::int32_t*>(code + 1);
			RequireTarget(other, a_function, a_what);
			StoreOriginal(a_original, other);
			SKSE::GetTrampoline().write_branch<5>(target.address(), a_thunk);
			return;
		}
		Hooks::Require(std::memcmp(reinterpret_cast<const void*>(target.address()), a_entry.data(), a_entry.size()) == 0, a_what);
		auto& trampoline = SKSE::GetTrampoline();
		auto* stub = static_cast<std::uint8_t*>(trampoline.allocate(a_entry.size() + 14));
		std::memcpy(stub, a_entry.data(), a_entry.size());
		const std::uint8_t jump[6] = { 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 };  // jmp [rip+0]
		std::memcpy(stub + a_entry.size(), jump, sizeof(jump));
		const std::uintptr_t resume = target.address() + a_entry.size();
		std::memcpy(stub + a_entry.size() + sizeof(jump), &resume, sizeof(resume));
		a_original = reinterpret_cast<F*>(stub);
		trampoline.write_branch<5>(target.address(), a_thunk);
	}
}
