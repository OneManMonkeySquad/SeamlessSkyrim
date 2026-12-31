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

	std::vector<Entry>       entries;
	std::string              currentLanguage = "english";
	std::vector<std::string> languages;
	std::uint32_t            generation = 0;

	Entry& Find(std::string_view a_key)
	{
		const auto it = std::ranges::find(entries, a_key, &Entry::key);
		if (it != entries.end()) {
			return *it;
		}
		static Entry fallback{ "", "?", "?##missing" };
		logger::warn("translation: missing key \"{}\"", a_key);
		return fallback;
	}

	std::string ToLower(std::string_view a_text)
	{
		std::string name(a_text);
		std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return name;
	}

	std::filesystem::path FileOf(std::string_view a_language)
	{
		return Paths::PluginDirectory() / "SeamlessSkyrim_Translations" / (ToLower(a_language) + ".json");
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
	bool Use(std::string_view a_language)
	{
		// Ships with the DLL; without it the menu has no text at all. A file lost or broken in an
		// install costs the player the menu, not the game.
		std::ifstream english(FileOf("english"));
		const json    texts = english ? json::parse(english, nullptr, false) : json(json::value_t::discarded);
		if (texts.is_discarded() || !texts.is_object()) {
			logger::error("translation: {} is missing or isn't a JSON object; no in-game settings", Paths::Utf8(FileOf("english")));
			return false;
		}
		std::vector<Entry> loaded;
		loaded.reserve(texts.size());
		for (const auto& [key, value] : texts.items()) {
			if (!value.is_string()) {
				continue;
			}
			loaded.push_back({ key, value.get<std::string>(), {} });
			SEAMLESS_ASSERT(Placeholders(loaded.back().text));
		}

		std::string lang = ToLower(a_language.empty() ? "english" : a_language);
		const auto  path = FileOf(lang);
		if (!std::filesystem::exists(path)) {
			lang = "english";  // what the menu then shows, and so what its list of languages says
		}
		// A translation is someone else's file, possibly older than this version: what is wrong in
		// it is logged and left in English, rather than costing the player their game.
		if (lang != "english") {
			std::ifstream file(path);
			const json    translated = json::parse(file, nullptr, false);
			if (translated.is_discarded() || !translated.is_object()) {
				logger::error("translation: {} isn't a JSON object; the menu stays in English", Paths::Utf8(path));
				lang = "english";
			} else {
				int used = 0;
				for (const auto& [key, value] : translated.items()) {
					const auto it = std::ranges::find(loaded, key, &Entry::key);
					if (it == loaded.end()) {
						logger::warn("translation: {} has \"{}\", which english.json doesn't", Paths::Utf8(path.filename()), key);
					} else if (!value.is_string() || Placeholders(value.get<std::string>()) != Placeholders(it->text)) {
						logger::warn("translation: \"{}\" in {} needs the {{}} of english.json; kept in English", key, Paths::Utf8(path.filename()));
					} else {
						it->text = value.get<std::string>();
						++used;
					}
				}
				logger::info("translation: {} of {} texts from {}", used, loaded.size(), Paths::Utf8(path.filename()));
			}
		}

		for (auto& entry : loaded) {
			entry.label = entry.text + "##" + entry.key;
		}
		entries = std::move(loaded);
		currentLanguage = lang;
		++generation;
		return true;
	}

	bool Load()
	{
		const auto ini = Paths::PluginDirectory() / "SeamlessSkyrim.ini";
		wchar_t    buf[64]{};
		::GetPrivateProfileStringW(L"UI", L"sLanguage", L"", buf, static_cast<DWORD>(std::size(buf)), ini.c_str());
		std::string language;
		if (buf[0] != L'\0') {
			language = Paths::Narrow(buf);
		} else if (auto* setting = RE::GetINISetting("sLanguage:General")) {
			language = setting->GetString();
		}
		if (!Use(language)) {
			return false;
		}
		// The files there are, not a list of ours: a translation added by a player can be picked too.
		for (const auto& file : std::filesystem::directory_iterator(FileOf("english").parent_path())) {
			if (file.path().extension() == ".json") {
				languages.push_back(ToLower(Paths::Utf8(file.path().stem())));
			}
		}
		std::ranges::sort(languages);
		return true;
	}

	const std::vector<std::string>& Languages()
	{
		return languages;
	}

	void SetLanguage(std::string_view a_language)
	{
		if (!Use(a_language)) {
			return;
		}
		const auto ini = Paths::PluginDirectory() / "SeamlessSkyrim.ini";
		const auto wlang = Paths::Widen(currentLanguage);
		::WritePrivateProfileStringW(L"UI", L"sLanguage", wlang.c_str(), ini.c_str());
		logger::info("translation: switched language live to '{}'", currentLanguage);
	}

	std::string_view CurrentLanguage()
	{
		return currentLanguage;
	}

	std::uint32_t Generation()
	{
		return generation;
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
