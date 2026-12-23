#include "OtherMods.h"

#include "Paths.h"

namespace OtherMods
{
	void Warn()
	{
		const HMODULE physics = ::GetModuleHandleW(L"MultithreadedPhysicsNG.dll");
		if (!physics) {
			return;
		}
		// From its SKSE declaration: the file itself carries no version.
		const auto version = reinterpret_cast<const SKSE::PluginDeclaration*>(::GetProcAddress(physics, "SKSEPlugin_Version"))->GetVersion();
		const auto theirIni = Paths::PluginDirectory() / "MultithreadedPhysicsNG.ini";
		const bool on = ::GetPrivateProfileIntW(L"General", L"Enabled", 1, theirIni.c_str()) != 0;
		const int  buffer = static_cast<int>(::GetPrivateProfileIntW(L"General", L"SolverBufferMB", 4, theirIni.c_str()));
		// Its solver overruns a buffer of 4 MB, the default, at some doors (KNOWN-ISSUES.md); 32 held in
		// every test. A version after the last one tested may have fixed it: no claims about those.
		if (!on || buffer >= 32 || version > REL::Version{ 1, 1, 3, 0 }) {
			return;
		}
		logger::warn("Multithreaded Physics NG {} runs with SolverBufferMB={}: it can freeze or crash the game at some doors; 32 prevents it", version.string("."), buffer);

		// Remembered for good: a player who decides to leave it so isn't told at every start.
		const auto ini = Paths::PluginDirectory() / "SeamlessSkyrim.ini";
		if (::GetPrivateProfileIntW(L"Shown", L"bPhysicsNGWarning", 0, ini.c_str()) != 0) {
			return;
		}
		::WritePrivateProfileStringW(L"Shown", L"bPhysicsNGWarning", L"1", ini.c_str());
		RE::DebugMessageBox(
			"Multithreaded Physics NG can freeze or crash the game when you go through some doors, with or without Seamless Skyrim. "
			"To prevent this, set SolverBufferMB=32 in Data\\SKSE\\Plugins\\MultithreadedPhysicsNG.ini and restart the game.");
	}
}
