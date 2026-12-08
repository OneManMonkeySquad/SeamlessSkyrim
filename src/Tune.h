#pragma once

// Numbers of the code that a test changes while the game runs (bridge `tune`): a distance tried
// at 60 and at 120 was a build and a game start each time.
namespace Tune
{
	// A global or static: `Tune::Number kAtDoor{ "sight.atDoor", 120.0f };`, read like a float, on
	// any thread.
	class Number
	{
	public:
		Number(const char* a_name, float a_value);
		Number(const Number&) = delete;

		operator float() const { return value.load(std::memory_order_relaxed); }

		const char*        name;
		const float        initial;
		std::atomic<float> value;
	};

	// Every number with its value now and the one it is built with.
	json List();
	// False: no number of that name.
	bool Set(std::string_view a_name, float a_value);
}
