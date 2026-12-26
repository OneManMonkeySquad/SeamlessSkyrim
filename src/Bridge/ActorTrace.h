#pragma once

// Diagnostics: what one actor does, frame by frame, kept as the frames where something changed.
// Asked from outside ten times a second (bridge `actors`), a crossing or a flicker of a few
// frames fell between two answers, and every answer was a row to read.
namespace ActorTrace
{
	struct Request
	{
		RE::ActorHandle actor;
		float           seconds = 10.0f;
		// A row also when the actor moved this far in one frame (drawn at two places in turn), and
		// at least this often.
		float jump = 60.0f;
		float everySeconds = 1.0f;
	};

	// Main thread. Replaces a trace still running.
	void Start(const Request& a_request);
	// Main thread, once a frame.
	void Frame();
	// The AI package someone runs: form ID and editor ID, empty without one.
	std::string RunningPackage(const RE::Actor* a_actor);
	// The rows so far, and whether the trace is over (time up, or the actor gone).
	json Result();
}
