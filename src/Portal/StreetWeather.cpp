#include "Portal/StreetWeather.h"

#include <fstream>

namespace Portal::StreetWeather
{
	namespace
	{
		struct Pair
		{
			RE::TESWeather* indoor;
			RE::TESWeather* outdoor;
		};
		std::vector<Pair> pairs;

		// Heliosphan pairs an outdoor weather with the copy whose editor ID is a profile's
		// weatherPrefix and the outdoor one's (Data/Luma/Heliosphan/*.json, "weatherSync").
		std::vector<std::string> HeliosphanPrefixes()
		{
			std::vector<std::string> prefixes;
			const std::filesystem::path folder = "Data/Luma/Heliosphan";
			if (!::GetModuleHandleW(L"Heliosphan.dll") || !std::filesystem::is_directory(folder)) {
				return prefixes;
			}
			for (const auto& entry : std::filesystem::directory_iterator(folder)) {
				if (entry.path().extension() != ".json") {
					continue;
				}
				std::ifstream in(entry.path());
				const auto    profile = json::parse(in, nullptr, false, true);
				if (profile.is_discarded() || !profile.is_object()) {
					logger::warn("street weather: {} isn't a json object", entry.path().filename().string());
					continue;
				}
				const auto sync = profile.value("weatherSync", json::object());
				const auto prefix = sync.value("weatherPrefix", std::string());
				if (sync.value("enabled", false) && !prefix.empty() && std::ranges::find(prefixes, prefix) == prefixes.end()) {
					prefixes.push_back(prefix);
				}
			}
			return prefixes;
		}

		struct Named
		{
			RE::FormID  id;
			std::string editorID;
		};

		// The game doesn't keep weathers' editor IDs: they are read from each plugin's WTHR group,
		// whose place is found from the top groups' sizes alone. A later plugin's record of a weather
		// replaces an earlier one's.
		void ReadWeatherNames(const RE::TESFile* a_file, std::vector<Named>& a_names)
		{
			struct Header
			{
				char          type[4];
				std::uint32_t size;  // a group's includes its header, a record's doesn't
				std::uint32_t flags;  // a group's label
				std::uint32_t formID;
				std::uint32_t stamp[2];
			};
			static_assert(sizeof(Header) == 24);
			constexpr std::uint32_t kCompressed = 0x40000;

			std::ifstream in(std::filesystem::path("Data") / a_file->fileName, std::ios::binary);
			Header        header{};
			in.read(reinterpret_cast<char*>(&header), sizeof(header));
			in.seekg(header.size, std::ios::cur);  // the TES4 record
			while (in.read(reinterpret_cast<char*>(&header), sizeof(header))) {
				if (std::memcmp(&header.flags, "WTHR", 4) != 0) {
					in.seekg(header.size - sizeof(Header), std::ios::cur);
					continue;
				}
				const std::streamoff end = static_cast<std::streamoff>(in.tellg()) + header.size - static_cast<std::streamoff>(sizeof(Header));
				std::vector<char>    data;
				while (static_cast<std::streamoff>(in.tellg()) < end &&in.read(reinterpret_cast<char*>(&header), sizeof(header))) {
					data.resize(header.size);
					in.read(data.data(), header.size);
					// None of 530 weathers in a large load order was compressed.
					if (header.flags & kCompressed || header.size < 6 || std::memcmp(data.data(), "EDID", 4) != 0) {
						continue;
					}
					const std::uint16_t length = *reinterpret_cast<const std::uint16_t*>(data.data() + 4);
					std::string         editorID(data.data() + 6, strnlen(data.data() + 6, length));
					const RE::FormID    id = a_file->GetRuntimeFormID(header.formID);
					const auto          it = std::ranges::find(a_names, id, &Named::id);
					if (it != a_names.end()) {
						it->editorID = std::move(editorID);
					} else {
						a_names.push_back({ id, std::move(editorID) });
					}
				}
				return;
			}
		}
	}

	void Load()
	{
		const auto prefixes = HeliosphanPrefixes();
		if (prefixes.empty()) {
			return;
		}
		const auto        start = std::chrono::steady_clock::now();
		std::vector<Named> names;
		auto&             collection = RE::TESDataHandler::GetSingleton()->compiledFileCollection;
		for (const auto* file : collection.files) {
			ReadWeatherNames(file, names);
		}
		for (const auto* file : collection.smallFiles) {
			ReadWeatherNames(file, names);
		}
		for (const auto& prefix : prefixes) {
			for (const auto& indoor : names) {
				if (indoor.editorID.size() <= prefix.size() || _strnicmp(indoor.editorID.c_str(), prefix.c_str(), prefix.size()) != 0) {
					continue;
				}
				const char* outdoorID = indoor.editorID.c_str() + prefix.size();
				const auto  outdoor = std::ranges::find_if(names, [&](const Named& a_named) { return _stricmp(a_named.editorID.c_str(), outdoorID) == 0; });
				if (outdoor == names.end()) {
					continue;
				}
				auto* indoorWeather = RE::TESForm::LookupByID<RE::TESWeather>(indoor.id);
				auto* outdoorWeather = RE::TESForm::LookupByID<RE::TESWeather>(outdoor->id);
				if (indoorWeather && outdoorWeather) {
					pairs.push_back({ indoorWeather, outdoorWeather });
				}
			}
		}
		const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		std::string joined;
		for (const auto& prefix : prefixes) {
			joined += (joined.empty() ? "" : ", ") + prefix;
		}
		logger::info("street weather: Heliosphan's weather sync (prefixes {}): {} indoor weathers paired with outdoor ones, of {} weathers read in {:.0f} ms",
			joined, pairs.size(), names.size(), ms);
	}

	RE::TESWeather* Outdoor(RE::TESWeather* a_weather)
	{
		const auto it = std::ranges::find(pairs, a_weather, &Pair::indoor);
		return it != pairs.end() ? it->outdoor : a_weather;
	}
}
