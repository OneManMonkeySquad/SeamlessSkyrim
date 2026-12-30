#include "UI/Menu.h"

#include "Bridge/AgentMode.h"
#include "Portal/DoorPair.h"
#include "Portal/DoorUse.h"
#include "Portal/DoorwaySnapshot.h"
#include "Portal/PortalManager.h"
#include "Portal/PortalRender.h"
#include "Render/Backend.h"
#include "UI/Translation.h"

#include "Paths.h"
#include "SKSEMenuFramework.h"

namespace
{
	namespace T = UI::Translation;

	// Not TextWrapped(text): a translation with a % in it would be read as a format.
	void Wrapped(std::string_view a_key)
	{
		ImGui::TextWrapped("%s", T::Text(a_key));
	}

	// The explanation of a control, a little darker so that the controls stand out. Not the theme's
	// ImGuiCol_TextDisabled: unreadable in the framework's default one, over the game's picture.
	void Help(std::string_view a_key)
	{
		auto color = *ImGui::GetStyleColorVec4(ImGuiCol_Text);
		color.x *= 0.72f;
		color.y *= 0.72f;
		color.z *= 0.72f;
		ImGui::PushStyleColor(ImGuiCol_Text, color);
		Wrapped(a_key);
		ImGui::PopStyleColor();
	}

	void Section(std::string_view a_key)
	{
		ImGui::NewLine();
		ImGui::SeparatorText(T::Text(a_key));
	}

	// Labels stand to the right of their control: at ImGui's own width, two thirds of the window,
	// the longer translations were cut off.
	float ControlWidth()
	{
		return ImGui::GetFontSize() * 18.0f;
	}

	// What is set here is written to SeamlessSkyrim.ini, as the ini's comments say of these keys
	// ("Also in the in-game menu"): kept for the session only, every setting was back at the next
	// start of the game.
	void Save(const wchar_t* a_key, int a_value)
	{
		const auto ini = Paths::PluginDirectory() / "SeamlessSkyrim.ini";
		::WritePrivateProfileStringW(L"Portals", a_key, std::to_wstring(a_value).c_str(), ini.c_str());
	}

	// A slider is written once, when it is let go: dragged, it changes every frame.
	void SaveWhenReleased(const wchar_t* a_key, int a_value)
	{
		if (ImGui::IsItemDeactivatedAfterEdit()) {
			Save(a_key, a_value);
		}
	}

	// The door pair of the doorway the player is at, for the correction controls.
	struct Pair
	{
		RE::TESObjectREFR* source = nullptr;
		RE::TESObjectREFR* linked = nullptr;
		RE::TESObjectREFR* key = nullptr;  // the door the correction is stored under
	};

	// The nearest door that could be a portal, within this. A door switched off here never opens a
	// portal again, so this is the only way back to its settings.
	constexpr float kNearDoorDistance = 600.0f;

	Pair MakePair(RE::FormID a_source, RE::FormID a_linked)
	{
		Pair pair;
		pair.source = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_source);
		pair.linked = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_linked);
		if (pair.source && pair.linked) {
			pair.key = Portal::Doors::CorrectionDoor(pair.source, pair.linked);
		}
		return pair;
	}

	Pair CurrentPair()
	{
		if (const auto at = Portal::Manager::DoorPairAt(kNearDoorDistance)) {
			return MakePair(at->sourceDoor, at->linkedDoor);
		}
		return {};
	}

	// Doors changed in the menu since they were last saved: a change shows at once, so nothing else
	// tells the player it is gone at the next start of the game.
	std::vector<RE::FormID> unsavedDoors;

	// The pages are being drawn by ShowPreview.
	bool drawingPreview = false;

	// Folded: needed only at a door that looks wrong.
	bool Folded(std::string_view a_key)
	{
		if (drawingPreview) {
			ImGui::SetNextItemOpen(true);
		}
		return ImGui::CollapsingHeader(T::Label(a_key));
	}

	void MarkUnsaved(RE::FormID a_key)
	{
		if (!std::ranges::contains(unsavedDoors, a_key)) {
			unsavedDoors.push_back(a_key);
		}
	}

	bool Outdoors(RE::TESObjectREFR* a_door)
	{
		auto* cell = a_door->GetParentCell();
		return cell ? !cell->IsInteriorCell() : a_door->GetWorldspace() != nullptr;
	}

	std::string Describe(RE::TESObjectREFR* a_door)
	{
		auto* cell = a_door->GetParentCell();
		auto* world = a_door->GetWorldspace();
		// Most outdoor cells have no name, a city's worldspace has.
		const char* name = cell ? cell->GetFullName() : nullptr;
		if ((!name || !*name) && world) {
			name = world->GetFullName();
		}
		if ((!name || !*name) && cell) {
			name = cell->GetFormEditorID();
		}
		return std::format("{} ({:08X})", name ? name : "", a_door->GetFormID());
	}

	void __stdcall RenderSettings()
	{
		ImGui::PushItemWidth(ControlWidth());

		bool       enabled = Portal::Manager::Enabled();
		const bool available = Portal::Manager::HooksInstalled();

		// On top: with one of these, nothing below makes the doorways look right.
		if (Render::Backend::PatchMismatch()) {
			Wrapped("settings.patch_mismatch");
			ImGui::NewLine();
		} else if (available && !Render::Backend::CanMerge()) {
			Wrapped("settings.no_merge_renderer");
			ImGui::NewLine();
		}

		ImGui::BeginDisabled(!available);
		if (ImGui::Checkbox(T::Label("settings.enabled"), &enabled)) {
			Portal::Manager::SetEnabled(enabled);
		}
		ImGui::EndDisabled();
		// Not written to the ini: off there, the game starts without the mod's hooks, and this box
		// can't switch it on again.
		Help(available ? "settings.enabled_session" : "settings.enabled_unavailable");

		Section("settings.doors_section");
		{
			int         force = static_cast<int>(Portal::DoorUse::GetForce());
			const char* labels[]{ T::Text("settings.doors_as_set"), T::Text("settings.doors_all_open"), T::Text("settings.doors_all_shut") };
			if (ImGui::Combo(T::Label("settings.doors"), &force, labels, static_cast<int>(std::size(labels)))) {
				Portal::DoorUse::SetForce(static_cast<Portal::DoorUse::Force>(force));
				Save(L"iForceDoors", force);
			}
			Help("settings.doors_help");
		}

		Section("settings.performance_section");
		int shown = Portal::Manager::ShownRooms();
		if (ImGui::SliderInt(T::Label("settings.shown_rooms"), &shown, 1, Portal::Manager::kMaxShownRooms)) {
			Portal::Manager::SetShownRooms(shown);
		}
		SaveWhenReleased(L"iShownRooms", shown);
		Help("settings.shown_rooms_help");
		if (Render::Backend::MergedRooms() < 2) {
			Help("settings.shown_rooms_one_at_a_time");
		}

		ImGui::NewLine();

		float doorDistance = Portal::Manager::DoorOpenDistance();
		if (ImGui::SliderFloat(T::Label("settings.door_reach"), &doorDistance, 150.0f, 1000.0f, "%.0f")) {
			Portal::Manager::SetDoorOpenDistance(doorDistance);
		}
		SaveWhenReleased(L"iDoorOpenDistance", static_cast<int>(std::lround(doorDistance)));
		Help("settings.door_reach_help");

		ImGui::NewLine();

		bool step = Portal::Manager::StepExterior();
		if (ImGui::Checkbox(T::Label("settings.step_exterior"), &step)) {
			Portal::Manager::SetStepExterior(step);
			Save(L"bStepExteriorFromInside", step);
		}
		Help("settings.step_exterior_help");

		Section("settings.pictures_section");
		Help("settings.pictures_help");
		{
			// Presets rather than a slider: each size is a texture and a file per door, so a few
			// steps that double are all that's worth offering.
			constexpr int         heights[]{ 64, 128, 192, 256, 384, 512 };
			// The sizes on disk are a door into a room's: its picture reaches past the doorway (3.5
			// times as wide, 1.75 times as high) at twice the density (Snapshot's kCameraExtent and
			// kCameraDensity).
			constexpr int         widths[]{ 48, 96, 144, 192, 288, 384 };
			constexpr const char* megabytes[]{ "0.6", "2.4", "5.4", "9.6", "22", "39" };
			constexpr std::size_t defaultIndex = 1;
			// The language is set once, before the menu is first drawn.
			static const auto texts = [&] {
				std::array<std::string, std::size(heights)> result;
				for (std::size_t i = 0; i < result.size(); ++i) {
					result[i] = T::Format(i == defaultIndex ? "settings.picture_size_option_default" : "settings.picture_size_option",
						widths[i], heights[i], megabytes[i]);
				}
				return result;
			}();
			const char* labels[std::size(heights)];
			std::ranges::transform(texts, labels, &std::string::c_str);
			const int current = Portal::Snapshot::PictureHeight();
			// An ini value between the presets shows as the nearest one.
			int index = 0;
			for (int i = 0; i < static_cast<int>(std::size(heights)); ++i) {
				if (std::abs(heights[i] - current) < std::abs(heights[index] - current)) {
					index = i;
				}
			}
			if (ImGui::Combo(T::Label("settings.picture_size"), &index, labels, static_cast<int>(std::size(labels)))) {
				Portal::Snapshot::SetPictureHeight(heights[index]);
				Save(L"iDoorwayPictureHeight", heights[index]);
			}
			Help("settings.picture_size_help");

			ImGui::NewLine();

			// Until another click: the result of this one, so the click visibly did something.
			static std::optional<int> deleted;
			if (ImGui::Button(T::Label("settings.delete_pictures"))) {
				deleted = Portal::Snapshot::DeleteAll();
			}
			if (deleted) {
				ImGui::SameLine();
				ImGui::TextUnformatted(T::Format("settings.pictures_deleted", *deleted).c_str());
			}
			Help("settings.delete_pictures_help");
		}

		ImGui::PopItemWidth();
	}

	void RenderDoorMovement(RE::FormID a_key)
	{
		bool inward = Portal::Doors::OpensInward(a_key);
		if (ImGui::Checkbox(T::Label("door.opens_inward"), &inward)) {
			Portal::Doors::SetOpensInward(a_key, inward);
			MarkUnsaved(a_key);
		}
		bool swapped = Portal::Doors::HingeSwapped(a_key);
		if (ImGui::Checkbox(T::Label("door.hinge_swapped"), &swapped)) {
			Portal::Doors::SetHingeSwapped(a_key, swapped);
			MarkUnsaved(a_key);
		}

		ImGui::NewLine();

		float swing = Portal::Doors::SwingDegrees(a_key);
		if (ImGui::SliderFloat(T::Label("door.swing"), &swing, 30.0f, 120.0f, "%.0f")) {
			Portal::Doors::SetSwingDegrees(a_key, swing);
			MarkUnsaved(a_key);
		}
		if (ImGui::Button(T::Label("door.swing_reset"))) {
			Portal::Doors::SetSwingDegrees(a_key, Portal::Doors::kSwingDegrees);
			MarkUnsaved(a_key);
		}

		ImGui::NewLine();

		Help("door.leaves_help");
		auto leaves = Portal::Doors::LeavesShifted(a_key);
		bool leavesMoved = ImGui::SliderFloat(T::Label("door.leaves_middle"), &leaves.middle, -20.0f, 40.0f, "%.1f");
		leavesMoved |= ImGui::SliderFloat(T::Label("door.leaves_further"), &leaves.further, -40.0f, 40.0f, "%.1f");
		if (leavesMoved) {
			Portal::Doors::SetLeavesShifted(a_key, leaves);
			MarkUnsaved(a_key);
		}
		if (ImGui::Button(T::Label("door.leaves_reset"))) {
			Portal::Doors::SetLeavesShifted(a_key, {});
			MarkUnsaved(a_key);
		}
	}

	void RenderDoorAlignment(RE::FormID a_key)
	{
		Help("door.turn_help");

		float      degrees = Portal::Doors::Correction(a_key);
		const auto turn = [&](float a_degrees) {
			Portal::Doors::SetCorrection(a_key, a_degrees);
			MarkUnsaved(a_key);
		};
		if (ImGui::SliderFloat(T::Label("door.turn"), &degrees, -15.0f, 15.0f, "%.1f")) {
			turn(degrees);
		}
		if (ImGui::Button("-0.1")) {
			turn(degrees - 0.1f);
		}
		ImGui::SameLine();
		if (ImGui::Button("+0.1")) {
			turn(degrees + 0.1f);
		}
		ImGui::SameLine();
		if (ImGui::Button(T::Label("door.turn_reset"))) {
			turn(0.0f);
		}

		ImGui::NewLine();

		Help("door.shift_help");
		auto shift = Portal::Doors::Shift(a_key);
		bool moved = ImGui::SliderFloat(T::Label("door.sideways"), &shift.x, -60.0f, 60.0f, "%.1f");
		moved |= ImGui::SliderFloat(T::Label("door.further_in"), &shift.y, -60.0f, 60.0f, "%.1f");
		moved |= ImGui::SliderFloat(T::Label("door.up"), &shift.z, -80.0f, 80.0f, "%.1f");
		if (moved) {
			Portal::Doors::SetShift(a_key, shift);
			MarkUnsaved(a_key);
		}
		if (ImGui::Button(T::Label("door.shift_reset"))) {
			Portal::Doors::SetShift(a_key, {});
			MarkUnsaved(a_key);
		}
	}

	void __stdcall RenderDoor()
	{
		const auto pair = CurrentPair();
		if (!pair.key) {
			Wrapped("door.none");
			return;
		}
		ImGui::TextUnformatted(T::Format("door.door", Describe(pair.source)).c_str());
		ImGui::TextUnformatted(T::Format("door.leads_to", Describe(pair.linked)).c_str());

		ImGui::NewLine();

		// Nothing below applies to it: none of it makes such a door a portal.
		if (Portal::Doors::IsClimbed(pair.source) || Portal::Doors::IsClimbed(pair.linked)) {
			Wrapped("door.flat");
			return;
		}

		ImGui::PushItemWidth(ControlWidth());

		const auto key = pair.key->GetFormID();
		if (ImGui::Button(T::Label("door.save"))) {
			Portal::Doors::SaveCorrection(key);
			std::erase(unsavedDoors, key);
		}
		if (std::ranges::contains(unsavedDoors, key)) {
			ImGui::SameLine();
			ImGui::TextUnformatted(T::Text("door.unsaved"));
		}
		Help("door.save_help");

		ImGui::NewLine();

		bool portal = !Portal::Doors::PortalOff(key);
		if (ImGui::Checkbox(T::Label("door.portal"), &portal)) {
			Portal::Doors::SetPortalOff(key, !portal);
			MarkUnsaved(key);
		}

		// The rest is about a seamless door only.
		ImGui::BeginDisabled(!portal);
		bool always = Portal::Doors::AlwaysOpen(key);
		if (ImGui::Checkbox(T::Label("door.always_open"), &always)) {
			Portal::Doors::SetAlwaysOpen(key, always);
			MarkUnsaved(key);
		}
 
 		if (Outdoors(pair.source) && Outdoors(pair.linked)) {
			bool picture = Portal::Doors::PictureFromAfar(key);
			if (ImGui::Checkbox(T::Label("door.picture_from_afar"), &picture)) {
				Portal::Doors::SetPictureFromAfar(key, picture);
				MarkUnsaved(key);
			}
			Help("door.picture_from_afar_help");
		}

		ImGui::NewLine();

		if (Folded("door.movement_section")) {
			RenderDoorMovement(key);
			ImGui::NewLine();
		}
		if (Folded("door.alignment_section")) {
			RenderDoorAlignment(key);
		}
		ImGui::EndDisabled();

		ImGui::PopItemWidth();
	}

	void __stdcall RenderDebug()
	{
		Wrapped("debug.intro");

		ImGui::NewLine();

		// For a screenshot in a bug report.
		const auto version = std::format("{}.{}.{}", PLUGIN_VERSION_MAJOR, PLUGIN_VERSION_MINOR, PLUGIN_VERSION_PATCH);
		ImGui::TextUnformatted(T::Format("debug.version", version).c_str());
		ImGui::TextUnformatted(T::Format("debug.rendering", Render::Backend::Name()).c_str());

		ImGui::NewLine();

		bool merge = Portal::Manager::MergeEnabled();
		if (ImGui::Checkbox(T::Label("debug.merge"), &merge)) {
			Portal::Manager::SetMergeEnabled(merge);
			Save(L"bMerge", merge);
		}
		Help("debug.merge_help");

		ImGui::NewLine();

		bool pause = Portal::Manager::PauseUnseenRooms();
		if (ImGui::Checkbox(T::Label("debug.pause_unseen"), &pause)) {
			Portal::Manager::SetPauseUnseenRooms(pause);
			Save(L"bPauseUnseenRooms", pause);
		}
		Help("debug.pause_unseen_help");
	}

	SKSEMenuFramework::Model::WindowInterface* preview = nullptr;

	void __stdcall RenderPreview()
	{
		constexpr std::pair<const char*, SKSEMenuFramework::Model::RenderFunction> pages[]{
			{ "settings.section", RenderSettings }, { "door.section", RenderDoor }, { "debug.section", RenderDebug }
		};
		const auto  screen = ImGui::GetMainViewport()->Size;
		const float width = screen.x / static_cast<float>(std::size(pages));
		drawingPreview = true;
		for (std::size_t i = 0; i < std::size(pages); ++i) {
			ImGui::SetNextWindowPos({ width * static_cast<float>(i), 0.0f }, ImGuiCond_Always, { 0.0f, 0.0f });
			ImGui::SetNextWindowSize({ width, screen.y }, ImGuiCond_Always);
			ImGui::Begin(T::Label(pages[i].first), nullptr, 0);
			pages[i].second();
			ImGui::End();
		}
		drawingPreview = false;
	}
}

namespace UI::Menu
{
	void Register()
	{
		// The framework's header looks the DLL up while ours loads, which can be before it (plugins
		// load in name order): looked up again now that every plugin is loaded.
		menuFramework = ::GetModuleHandleW(L"SKSEMenuFramework");
		if (!menuFramework) {
			logger::info("menu: SKSE Menu Framework not installed; no in-game settings");
			return;
		}
		if (!T::Load()) {
			return;
		}
		// The mod's name stays as it is in every language.
		SKSEMenuFramework::SetSection("Seamless Skyrim");
		SKSEMenuFramework::AddSectionItem(T::Text("settings.section"), RenderSettings);
		SKSEMenuFramework::AddSectionItem(T::Text("door.section"), RenderDoor);
		SKSEMenuFramework::AddSectionItem(T::Text("debug.section"), RenderDebug);
		if (AgentMode::Enabled()) {
			preview = SKSEMenuFramework::AddWindow(RenderPreview);
		}
		logger::info("menu: registered with SKSE Menu Framework");
	}

	bool ShowPreview(bool a_show)
	{
		if (preview) {
			preview->IsOpen = a_show;
		}
		return preview != nullptr;
	}
}
