#pragma once

#include <Windows.h>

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
	inline void Require(bool a_found, std::string_view a_what)
	{
		if (!a_found) [[unlikely]] {
			logger::critical("hooks: {}: the code at the hook site isn't the code this was written for; stopping", a_what);
			spdlog::default_logger()->flush();
			__debugbreak();
		}
	}

	// The call at a_site, which we are about to redirect, must be the one we reversed: a relative
	// call to a_callee. Checking only for the call opcode accepted any call at that spot.
	//
	// A call that leads out of SkyrimSE.exe is another mod's hook on the same call (Community
	// Shaders has some of these sites: RenderWorld, SetupAndDrawPass). It is accepted: ours then
	// goes in front of it and calls it in place of the engine's function.
	inline void RequireCall(std::uintptr_t a_site, REL::RelocationID a_callee, std::string_view a_what)
	{
		const auto* code = reinterpret_cast<const std::uint8_t*>(a_site);
		Require(code[0] == 0xE8, a_what);
		const auto target = a_site + 5 + *reinterpret_cast<const std::int32_t*>(code + 1);
		if (target == a_callee.address()) {
			return;
		}
		static const auto [begin, end] = [] {
			const auto  base = REL::Module::get().base();
			const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
			const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
			return std::pair{ base, base + nt->OptionalHeader.SizeOfImage };
		}();
		if (target >= begin && target < end) {
			logger::critical("hooks: {}: the call goes to {:X} instead of ID {}", a_what, target - begin, a_callee.id());
		}
		Require(target < begin || target >= end, a_what);
		logger::info("hooks: {}: the call is already redirected by another mod; chained", a_what);
	}
}
