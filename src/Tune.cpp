#include "Tune.h"

namespace
{
	// In a function: the numbers are globals of other files, made before or after one here.
	std::vector<Tune::Number*>& Numbers()
	{
		static std::vector<Tune::Number*> numbers;
		return numbers;
	}
}

namespace Tune
{
	Number::Number(const char* a_name, float a_value) :
		name(a_name), initial(a_value), value(a_value)
	{
		Numbers().push_back(this);
	}

	json List()
	{
		json list = json::object();
		for (const auto* number : Numbers()) {
			list[number->name] = { { "value", static_cast<float>(*number) }, { "built", number->initial } };
		}
		return list;
	}

	bool Set(std::string_view a_name, float a_value)
	{
		const auto found = std::ranges::find(Numbers(), a_name, [](const Number* a_number) { return std::string_view(a_number->name); });
		if (found == Numbers().end()) {
			return false;
		}
		(*found)->value = a_value;
		return true;
	}
}
