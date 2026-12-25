#pragma once

namespace Portal::ParticleTravel
{
	// At kDataLoaded, with the portal hooks.
	void Install();

	// Main thread, at a seamless crossing, between two frames' jobs: everything in sight is in the
	// other space's coordinates from now on, a_toLinked away.
	void Crossed(const RE::NiTransform& a_toLinked);
}
