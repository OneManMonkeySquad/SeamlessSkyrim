#pragma once

// BSCullingProcess's constructor, without its slowest part (see CullingProcess.cpp).
namespace Portal::CullingProcess
{
	void Install();

	// Diagnostics: false builds the list as the engine does, for comparing times.
	void SetFast(bool a_fast);
	[[nodiscard]] bool Fast();
}
