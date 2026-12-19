#pragma once

// Tests: which code made the GPU resources still alive (bridge `gpu_live`). Each texture and
// buffer the device creates from the first call on is kept with its size and the stack it was
// made from, and dropped when the resource is destroyed (ID3DDestructionNotifier). A resource
// that outlives what it was made for is listed under the code that made it.
namespace Bridge::GpuTrack
{
	// Main thread: starts tracking (once). Resources made before aren't listed.
	void Start();
	// Any thread: the live resources made from a_since to a_until (marks, 0 = since the start),
	// grouped by the frames of their stack outside Direct3D and the driver, the largest first.
	// a_views: their live shader resource views instead, by the code that made the view.
	json Live(std::uint64_t a_since, std::uint64_t a_until, int a_groups, int a_frames, bool a_views);
	// The engine textures behind the largest live resources made since a_since: where in memory
	// a pointer to each is kept, and the class of the object holding it (MSVC RTTI).
	json Holders(std::uint64_t a_since, int a_samples);
	// For device resources made from a_since to a_until whose engine texture is already
	// destroyed: where the resource and its views are kept, their COM reference counts, and the
	// AddRef and Release calls made on them (each with the count it returned and its caller).
	json OrphanHolders(std::uint64_t a_since, std::uint64_t a_until, int a_samples);
	// Where in memory each of a_values is kept, and the class of the object keeping it.
	std::vector<json> Scan(const std::vector<std::uintptr_t>& a_values);
	// The mark the next resource made gets.
	std::uint64_t Mark();
}
