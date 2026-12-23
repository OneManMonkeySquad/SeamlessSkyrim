#include "UI/Translation.h"

#include "Paths.h"

#include <fstream>

namespace
{
	struct Entry
	{
		std::string key;
		std::string text;
		std::string label;
	};

	// About seventy keys.
	std::vector<Entry> entries;

	Entry& Find(std::string_view a_key)
	{
		const auto it = std::ranges::find(entries, a_key, &Entry::key);
		SEAMLESS_ASSERT(it != entries.end());
		return *it;
	}

	std::filesystem::path FileOf(std::string_view a_language)
	{
		std::string name(a_language);
		std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return Paths::PluginDirectory() / "SeamlessSkyrim_Translations" / (name + ".json");
	}

	// How many {} the text has; none when std::vformat would throw on it while the menu is drawn: a
	// lone { or }, or a {0} or {:x} the code's arguments may not fit. Only {} and the escapes {{ and
	// }} pass.
	std::optional<std::size_t> Placeholders(std::string_view a_text)
	{
		std::size_t count = 0;
		for (std::size_t i = 0; i < a_text.size(); ++i) {
			const char next = i + 1 < a_text.size() ? a_text[i + 1] : '\0';
			if (a_text[i] == '{' && (next == '{' || next == '}')) {
				count += next == '}';
				++i;
			} else if (a_text[i] == '}' && next == '}') {
				++i;
			} else if (a_text[i] == '{' || a_text[i] == '}') {
				return std::nullopt;
			}
		}
		return count;
	}
}

namespace UI::Translation
{
	bool Load()
	{
		// Ships with the DLL; without it the menu has no text at all. A file lost or broken in an
		// install costs the player the menu, not the game.
		std::ifstream english(FileOf("english"));
		const json    texts = english ? json::parse(english, nullptr, false) : json(json::value_t::discarded);
		if (texts.is_discarded() || !texts.is_object()) {
			logger::error("translation: {} is missing or isn't a JSON object; no in-game settings", Paths::Utf8(FileOf("english")));
			return false;
		}
		for (const auto& [key, value] : texts.items()) {
			entries.push_back({ key, value.get<std::string>(), {} });
			SEAMLESS_ASSERT(Placeholders(entries.back().text));
		}

		const std::string language = RE::GetINISetting("sLanguage:General")->GetString();
		const auto        path = FileOf(language);
		// A translation is someone else's file, possibly older than this version: what is wrong in
		// it is logged and left in English, rather than costing the player their game.
		if (path != FileOf("english") && std::filesystem::exists(path)) {
			std::ifstream file(path);
			const json    translated = json::parse(file, nullptr, false);
			if (translated.is_discarded() || !translated.is_object()) {
				logger::error("translation: {} isn't a JSON object; the menu stays in English", Paths::Utf8(path));
			} else {
				int used = 0;
				for (const auto& [key, value] : translated.items()) {
					const auto it = std::ranges::find(entries, key, &Entry::key);
					if (it == entries.end()) {
						logger::warn("translation: {} has \"{}\", which english.json doesn't", Paths::Utf8(path.filename()), key);
					} else if (!value.is_string() || Placeholders(value.get<std::string>()) != Placeholders(it->text)) {						logger::warn("translation: \"{}\" in {} needs the {{}} of english.json; kept in English", key, Paths::Utf8(path.filename()));
					} else {
						it->text = value.get<std::string>();
						++used;
					}
				}
				logger::info("translation: {} of {} texts from {}", used, entries.size(), Paths::Utf8(path.filename()));
			}
		}

		for (auto& entry : entries) {
			entry.label = entry.text + "##" + entry.key;
		}
		return true;
	}

	const char* Text(std::string_view a_key)
	{
		return Find(a_key).text.c_str();
	}

	const char* Label(std::string_view a_key)
	{
		return Find(a_key).label.c_str();
	}
}
