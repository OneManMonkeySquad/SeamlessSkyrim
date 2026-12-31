#include "UI/Menu.h"

#include "Bridge/AgentMode.h"
#include "Portal/DoorPair.h"
#include "Portal/DoorUse.h"
#include "Portal/DoorwaySnapshot.h"
#include "Portal/PortalManager.h"
#include "Portal/PortalRender.h"
#include "Portal/Travel.h"
#include "Render/Backend.h"
#include "Render/DoorwayPlanes.h"
#include "UI/Translation.h"

#include "Paths.h"
#include "SKSEMenuFramework.h"

#include <chrono>

namespace
{
	namespace T = UI::Translation;

	constexpr ImU32 Col32(std::uint32_t r, std::uint32_t g, std::uint32_t b, std::uint32_t a)
	{
		return (a << 24) | (b << 16) | (g << 8) | r;
	}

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

	// For the controls with their label above them: beside them, the longer translations were cut off.
	float ControlWidth()
	{
		ImVec2 avail{};
		ImGui::GetContentRegionAvail(&avail);
		return std::max(120.0f, std::min(avail.x, ImGui::GetFontSize() * 22.0f));
	}

	bool SliderFloatLabeled(std::string_view a_key, float* a_value, float a_min, float a_max, const char* a_fmt)
	{
		ImGui::TextUnformatted(T::Text(a_key));
		ImGui::SetNextItemWidth(ControlWidth());
		const auto id = std::format("##{}", a_key);
		return ImGui::SliderFloat(id.c_str(), a_value, a_min, a_max, a_fmt);
	}

	bool SliderIntLabeled(std::string_view a_key, int* a_value, int a_min, int a_max)
	{
		ImGui::TextUnformatted(T::Text(a_key));
		ImGui::SetNextItemWidth(ControlWidth());
		const auto id = std::format("##{}", a_key);
		return ImGui::SliderInt(id.c_str(), a_value, a_min, a_max);
	}

	bool ComboLabeled(std::string_view a_key, int* a_current, const char* const* a_items, int a_count)
	{
		ImGui::TextUnformatted(T::Text(a_key));
		ImGui::SetNextItemWidth(ControlWidth());
		const auto id = std::format("##{}", a_key);
		return ImGui::Combo(id.c_str(), a_current, a_items, a_count);
	}

	bool SliderFloat2Labeled(const std::string& a_labelText, const char* a_id, float a_pair[2], float a_min, float a_max, const char* a_fmt)
	{
		ImGui::TextUnformatted(a_labelText.c_str());
		ImGui::SetNextItemWidth(ControlWidth());
		return ImGui::SliderFloat2(a_id, a_pair, a_min, a_max, a_fmt);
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

	// ---- Overlay & portal editor state ------------------------------------------------------
	SKSEMenuFramework::Model::WindowInterface* preview = nullptr;
	SKSEMenuFramework::Model::WindowInterface* mouseEditorWin = nullptr;
	std::int64_t                               hudOverlayId = 0;
	std::optional<RE::FormID>                  lockedPortalSource;
	std::chrono::steady_clock::time_point      lastOverlayDrawTime{};
	// Doors changed in the menu since they were last saved: a change shows at once, so nothing else
	// tells the player it is gone at the next start of the game.
	std::vector<RE::FormID> unsavedDoors;
	int                     hoveredPointIdx = -1;
	bool                    drawingPreview = false;  // the pages are being drawn by ShowPreview

	enum class MouseTool : int
	{
		kEdit = 0,
		kProtectRock = 1,
		kHidePlug = 2
	};

	enum class DragKind : int
	{
		kNone = 0,
		kFreeformPoint,
		kCenter,
		kEdgeL,
		kEdgeR,
		kEdgeT,
		kEdgeB,
		kCornerTL,
		kCornerTR,
		kCornerBL,
		kCornerBR,
		kRotateRmb,
		kInspectMmb
	};

	struct UndoEntry
	{
		enum class Kind : int
		{
			kWindow = 0,
			kProtectAdd,
			kProtectRemove,
			kProtectBatch,
			kHideAdd
		} kind = Kind::kWindow;
		RE::FormID                  key = 0;
		RE::FormID                  source = 0;
		Portal::Doors::WindowTune   window{};
		RE::FormID                  rockRef = 0;
		std::vector<RE::FormID>     rockBatch;
	};

	struct DragState
	{
		DragKind                  kind = DragKind::kNone;
		int                       pointIdx = -1;
		RE::FormID                key = 0;
		RE::FormID                source = 0;
		Portal::Doors::WindowTune startWindow{};
		Render::Doorway::Door     startDoor{};
		RE::NiPoint3              startHit{};
		ImVec2                    startMouse{};
		bool                      pushedUndo = false;
		float                     startYaw = 0.0f;
		float                     startPitch = 0.0f;
		float                     startCamYaw = 0.0f;
		bool                      startThirdPerson = false;
	};

	constexpr std::size_t                 kMaxUndoEntries = 30;
	MouseTool                             activeTool = MouseTool::kEdit;
	DragState                             mouseDrag{};
	std::vector<UndoEntry>                undoStack;
	RE::FormID                            undoPortalKey = 0;
	bool                                  depthSliderTracking = false;
	bool                                  sliceSliderTracking = false;
	bool                                  autoLockedByMouseEditor = false;
	bool                                  prevHotkeyDown = false;
	std::chrono::steady_clock::time_point lastHotkeyToggle{};
	std::chrono::steady_clock::time_point lastMenuDoorDrawTime{};
	std::string                           editorToast;
	std::chrono::steady_clock::time_point editorToastUntil{};

	bool IsPointOnConvexHull(const Render::Doorway::Door& a_shape, int a_ctrlIdx)
	{
		if (!a_shape.hasControlPoints || a_ctrlIdx < 0 || a_ctrlIdx >= 7 || a_shape.vertexCount < 3) {
			return true;
		}
		const float cu = a_shape.ctrlU[a_ctrlIdx];
		const float cv = a_shape.ctrlV[a_ctrlIdx];
		for (int j = 0; j < a_shape.vertexCount; ++j) {
			if (std::hypot(cu - a_shape.polyU[j], cv - a_shape.polyV[j]) < 1.5f) {
				return true;
			}
		}
		return false;
	}

	void SetToast(const std::string& a_msg, int a_ms = 2400)
	{
		editorToast = a_msg;
		editorToastUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(a_ms);
	}

	void PushUndo(const UndoEntry& a_entry)
	{
		if (undoStack.size() >= kMaxUndoEntries) {
			undoStack.erase(undoStack.begin());
		}
		undoStack.push_back(a_entry);
	}

	void PushWindowUndo(RE::FormID a_key, RE::FormID a_source, const Portal::Doors::WindowTune& a_tune)
	{
		UndoEntry e;
		e.kind = UndoEntry::Kind::kWindow;
		e.key = a_key;
		e.source = a_source;
		e.window = a_tune;
		PushUndo(e);
	}

	void MarkUnsaved(RE::FormID a_key);

	// The menu's texts take {} only (Translation's Placeholders), so numbers are written out here.
	std::string OneDecimal(double a_value) { return std::format("{:.1f}", a_value); }

	std::string Angles(const Portal::Doors::WindowTune& a_window)
	{
		return T::Format("mouse_ed.angles", OneDecimal(a_window.frameYaw), OneDecimal(a_window.framePitch));
	}

	void ApplyUndo()
	{
		if (undoStack.empty()) {
			return;
		}
		const auto e = undoStack.back();
		undoStack.pop_back();
		switch (e.kind) {
		case UndoEntry::Kind::kWindow:
			Portal::Doors::SetSideWindow(e.source, e.key, e.window);
			MarkUnsaved(e.key);
			break;
		case UndoEntry::Kind::kProtectAdd:
			Portal::Doors::RemoveProtectedObject(e.key, e.rockRef);
			Portal::Manager::SyncProtectedObjects(e.key);
			MarkUnsaved(e.key);
			break;
		case UndoEntry::Kind::kProtectRemove:
			Portal::Doors::AddProtectedObject(e.key, e.rockRef);
			Portal::Manager::RestoreHiddenObjectNow(e.rockRef);
			Portal::Manager::SyncProtectedObjects(e.key);
			MarkUnsaved(e.key);
			break;
		case UndoEntry::Kind::kProtectBatch:
			for (const auto refId : e.rockBatch) {
				Portal::Doors::RemoveProtectedObject(e.key, refId);
			}
			Portal::Manager::SyncProtectedObjects(e.key);
			MarkUnsaved(e.key);
			break;
		case UndoEntry::Kind::kHideAdd:
			Portal::Doors::RemoveHiddenObject(e.key, e.rockRef);
			Portal::Manager::RestoreHiddenObjectNow(e.rockRef);
			MarkUnsaved(e.key);
			break;
		}
		SetToast(T::Text("mouse_ed.toast_undone"));
	}

	bool ProjectWorldToScreen(RE::NiCamera& a_cam, const ImVec2& a_viewportSize, const RE::NiPoint3& a_wp, ImVec2& a_outSp)
	{
		float sx = 0.0f, sy = 0.0f, sz = 0.0f;
		if (!a_cam.WorldPtToScreenPt3(a_wp, sx, sy, sz, 1e-5f) || sz <= 0.0f || sz >= 1.0f) {
			return false;
		}
		a_outSp = { sx * a_viewportSize.x, (1.0f - sy) * a_viewportSize.y };
		return std::isfinite(a_outSp.x) && std::isfinite(a_outSp.y);
	}

	bool ScreenToWorldRay(RE::NiCamera& a_cam, const ImVec2& a_screenPos, const ImVec2& a_viewportSize, RE::NiPoint3& a_outEye, RE::NiPoint3& a_outDir)
	{
		const auto& frustum = a_cam.GetRuntimeData2().viewFrustum;
		if (frustum.bOrtho || a_viewportSize.x < 10.0f || a_viewportSize.y < 10.0f) {
			return false;
		}
		// Exact Skyrim camera convention (matches MergedCull.cpp): X = forward, Y = up, Z = right.
		const auto&        m = a_cam.world.rotate;
		const RE::NiPoint3 forward{ m.entry[0][0], m.entry[1][0], m.entry[2][0] };
		const RE::NiPoint3 upward{ m.entry[0][1], m.entry[1][1], m.entry[2][1] };
		const RE::NiPoint3 rightward{ m.entry[0][2], m.entry[1][2], m.entry[2][2] };

		const float sx = a_screenPos.x / a_viewportSize.x;
		const float sy = 1.0f - (a_screenPos.y / a_viewportSize.y);
		const float rx = frustum.fLeft + sx * (frustum.fRight - frustum.fLeft);
		const float uy = frustum.fBottom + sy * (frustum.fTop - frustum.fBottom);

		a_outEye = a_cam.world.translate;
		a_outDir = forward + rightward * rx + upward * uy;
		if (a_outDir.Length() < 1e-5f) {
			return false;
		}
		a_outDir.Unitize();
		return true;
	}

	bool IntersectRayPlane(const RE::NiPoint3& a_eye, const RE::NiPoint3& a_dir, const RE::NiPoint3& a_planeOrigin, const RE::NiPoint3& a_planeNormal, RE::NiPoint3& a_outHit)
	{
		const float denom = a_dir.Dot(a_planeNormal);
		if (std::abs(denom) < 1e-4f) {
			return false;
		}
		const float t = (a_planeOrigin - a_eye).Dot(a_planeNormal) / denom;
		if (t < 1.0f || t > 5000.0f) {
			return false;
		}
		a_outHit = a_eye + a_dir * t;
		return true;
	}

	void OpenMouseEditor()
	{
		if (!mouseEditorWin) {
			return;
		}
		if (const auto target = Portal::Manager::TargetedPortal(1400.0f, lockedPortalSource)) {
			if (!lockedPortalSource) {
				lockedPortalSource = target->sourceDoor;
				autoLockedByMouseEditor = true;
			}
			auto* src = RE::TESForm::LookupByID<RE::TESObjectREFR>(target->sourceDoor);
			auto* lnk = RE::TESForm::LookupByID<RE::TESObjectREFR>(target->linkedDoor);
			if (src && lnk) {
				if (auto* k = Portal::Doors::CorrectionDoor(src, lnk); k && k->GetFormID() != undoPortalKey) {
					undoStack.clear();
					undoPortalKey = k->GetFormID();
				}
			}
		}
		mouseDrag = {};
		depthSliderTracking = false;
		sliceSliderTracking = false;
		activeTool = MouseTool::kEdit;
		hoveredPointIdx = -1;
		mouseEditorWin->IsOpen = true;
	}

	void CloseMouseEditor()
	{
		if (mouseEditorWin) {
			mouseEditorWin->IsOpen = false;
		}
		mouseDrag = {};
		depthSliderTracking = false;
		sliceSliderTracking = false;
		hoveredPointIdx = -1;
		if (autoLockedByMouseEditor) {
			lockedPortalSource.reset();
			autoLockedByMouseEditor = false;
		}
	}

	void PollMouseEditorHotkey()
	{
		auto* ui = RE::UI::GetSingleton();
		if (mouseEditorWin && mouseEditorWin->IsOpen) {
			if (!ui || ui->IsMenuOpen(RE::MainMenu::MENU_NAME) || ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME)) {
				CloseMouseEditor();
				return;
			}
		}
		const int vk = Portal::Manager::MouseEditorKey();
		if (vk <= 0) {
			prevHotkeyDown = false;
			return;
		}
		HWND  fg = ::GetForegroundWindow();
		DWORD fgPid = 0;
		if (fg) {
			::GetWindowThreadProcessId(fg, &fgPid);
		}
		const bool focused = (fg != nullptr && fgPid == ::GetCurrentProcessId());
		const bool down = focused && ((::GetAsyncKeyState(vk) & 0x8000) != 0);
		const bool rising = down && !prevHotkeyDown;
		prevHotkeyDown = down;

		if (!rising) {
			return;
		}
		const auto now = std::chrono::steady_clock::now();
		if ((now - lastHotkeyToggle) < std::chrono::milliseconds(220)) {
			return;
		}
		lastHotkeyToggle = now;

		if (!mouseEditorWin) {
			return;
		}
		if (mouseEditorWin->IsOpen) {
			CloseMouseEditor();
		} else if (ui && !ui->GameIsPaused() &&
		           !ui->IsMenuOpen(RE::MainMenu::MENU_NAME) &&
		           !ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME) &&
		           !ui->IsMenuOpen(RE::Console::MENU_NAME)) {
			OpenMouseEditor();
		}
	}

	bool Folded(std::string_view a_key, bool a_defaultOpen = false)
	{
		if (drawingPreview || a_defaultOpen) {
			ImGui::SetNextItemOpen(true, drawingPreview ? ImGuiCond_Always : ImGuiCond_Once);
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
		if (!a_door) {
			return "?";
		}
		auto*       cell = a_door->GetParentCell();
		auto*       world = a_door->GetWorldspace();
		// Most outdoor cells have no name, a city's worldspace has.
		const char* name = cell ? cell->GetFullName() : nullptr;
		if ((!name || !*name) && world) {
			name = world->GetFullName();
		}
		if ((!name || !*name) && cell) {
			name = cell->GetFormEditorID();
		}
		return std::format("{} ({:08X})", (name && *name) ? name : "—", a_door->GetFormID());
	}

	std::string DescribeObject(RE::TESObjectREFR* a_ref)
	{
		if (!a_ref) {
			return "?";
		}
		auto*       base = a_ref->GetBaseObject();
		const char* name = base ? base->GetName() : nullptr;
		if (!name || !*name) {
			if (auto* model = base ? base->As<RE::TESModel>() : nullptr) {
				name = model->GetModel();
			}
		}
		return std::format("{} ({:08X})", (name && *name) ? name : "Object", a_ref->GetFormID());
	}

	std::string DescribeObjectById(RE::FormID a_id)
	{
		if (auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_id)) {
			return DescribeObject(ref);
		}
		return std::format("{:08X}", a_id);
	}

	bool InFont(const std::string& a_text)
	{
		std::wstring wide(a_text.size(), L'\0');
		wide.resize(::MultiByteToWideChar(CP_UTF8, 0, a_text.data(), static_cast<int>(a_text.size()), wide.data(), static_cast<int>(wide.size())));
		return std::ranges::all_of(wide, [](wchar_t a_char) { return ImGui::ImFontManger::FindGlyphNoFallback(ImGui::GetFont(), a_char) != nullptr; });
	}

	void RenderLanguageBar()
	{
		// The names in English, as the files have them: the framework's font shows other than Latin
		// letters only when told to, and out of a menu full of ? there must be a way back.
		const auto name = [](std::string_view a_language) {
			std::string text(a_language);
			text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
			return text;
		};
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted(T::Text("ui.language"));
		ImGui::SameLine();
		ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.0f);
		const std::string current(T::CurrentLanguage());
		if (ImGui::BeginCombo("##language", name(current).c_str())) {
			for (const auto& language : T::Languages()) {
				if (ImGui::Selectable(name(language).c_str(), language == current)) {
					T::SetLanguage(language);
				}
			}
			ImGui::EndCombo();
		}
		// The word "language" stands for all the texts: in every language of ours that needs letters
		// of its own, it has one.
		if (!InFont(T::Text("ui.language"))) {
			ImGui::TextWrapped("%s", "This language's letters are missing: choose them next to the font in the settings of SKSE Menu Framework.");
		}
	}

	void DrawPortalOverlay(bool a_fromHud)
	{
		const auto now = std::chrono::steady_clock::now();
		// Avoid drawing twice on the same frame when both RenderDoor and HUD callback run.
		if (a_fromHud && (now - lastOverlayDrawTime) < std::chrono::milliseconds(100)) {
			return;
		}
		if (a_fromHud && !Portal::Manager::PortalHighlightOverlay()) {
			return;
		}
		auto* ui = RE::UI::GetSingleton();
		if (!ui || ui->IsMenuOpen(RE::MainMenu::MENU_NAME) || ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME)) {
			return;
		}
		auto* cam = RE::Main::WorldRootCamera();
		if (!cam) {
			return;
		}
		const auto target = Portal::Manager::TargetedPortal(1400.0f, lockedPortalSource);
		if (!target || !target->hasShape) {
			return;
		}
		auto* draw = ImGui::GetBackgroundDrawList();
		if (!draw) {
			return;
		}
		const auto viewport = ImGui::GetMainViewport();
		if (!viewport || viewport->Size.x < 10.0f || viewport->Size.y < 10.0f) {
			return;
		}
		if (!a_fromHud) {
			lastOverlayDrawTime = now;
		}

		std::vector<RE::NiPoint3> worldVerts;
		Render::Doorway::WorldPolygon(target->shape, worldVerts);
		if (worldVerts.size() < 3) {
			return;
		}

		std::vector<ImVec2> screenVerts;
		screenVerts.reserve(worldVerts.size());
		bool allInFront = true;
		float minY = FLT_MAX;
		float sumX = 0.0f;
		for (const auto& wp : worldVerts) {
			float sx = 0.0f, sy = 0.0f, sz = 0.0f;
			if (!cam->WorldPtToScreenPt3(wp, sx, sy, sz, 1e-5f) || sz <= 0.0f || sz >= 1.0f) {
				allInFront = false;
				break;
			}
			const ImVec2 sp{ sx * viewport->Size.x, (1.0f - sy) * viewport->Size.y };
			screenVerts.push_back(sp);
			minY = std::min(minY, sp.y);
			sumX += sp.x;
		}
		if (!allInFront || screenVerts.size() < 3) {
			return;
		}

		const bool  highlighted = target->lookingAt || lockedPortalSource.has_value();
		const ImU32 fillCol = highlighted ? Col32(40, 235, 115, 42) : Col32(60, 200, 235, 28);
		const ImU32 lineCol = highlighted ? Col32(60, 255, 130, 235) : Col32(90, 220, 255, 185);
		const ImU32 dotCol = highlighted ? Col32(190, 255, 205, 255) : Col32(190, 240, 255, 220);

		ImGui::ImDrawListManager::AddConvexPolyFilled(draw, screenVerts.data(), static_cast<int>(screenVerts.size()), fillCol);
		ImGui::ImDrawListManager::AddPolyline(draw, screenVerts.data(), static_cast<int>(screenVerts.size()), lineCol, ImDrawFlags_Closed, highlighted ? 3.0f : 2.0f);
		for (const auto& sp : screenVerts) {
			ImGui::ImDrawListManager::AddCircleFilled(draw, sp, highlighted ? 4.5f : 3.5f, dotCol, 12);
		}

		// Freeform 7-point mode: draw numbered control points 1..7 (hovered/active point glows yellow).
		if (target->shape.hasControlPoints) {
			const RE::NiPoint3 up = target->shape.up;
			for (int i = 0; i < 7; ++i) {
				const auto wp = target->shape.center + target->shape.right * target->shape.ctrlU[i] + up * target->shape.ctrlV[i];
				float      sx = 0.0f, sy = 0.0f, sz = 0.0f;
				if (!cam->WorldPtToScreenPt3(wp, sx, sy, sz, 1e-5f) || sz <= 0.0f || sz >= 1.0f) {
					continue;
				}
				const ImVec2 sp{ sx * viewport->Size.x, (1.0f - sy) * viewport->Size.y };
				const bool   active = (i == hoveredPointIdx);
				const bool   onHull = IsPointOnConvexHull(target->shape, i);
				const ImU32  ptBg = active ? Col32(255, 220, 50, 255) : (onHull ? Col32(24, 165, 90, 240) : Col32(145, 105, 50, 215));
				const ImU32  ptRim = active ? Col32(255, 255, 210, 255) : (onHull ? Col32(180, 255, 210, 255) : Col32(220, 185, 120, 200));
				const ImU32  txtCol = active ? Col32(20, 20, 10, 255) : Col32(255, 255, 255, 255);
				ImGui::ImDrawListManager::AddCircleFilled(draw, sp, active ? 11.0f : 9.0f, ptBg, 16);
				ImGui::ImDrawListManager::AddCircle(draw, sp, active ? 11.0f : 9.0f, ptRim, 16, 1.8f);
				const auto label = std::to_string(i + 1);
				ImVec2     lsize{};
				ImGui::CalcTextSize(&lsize, label.c_str(), nullptr, false, 0.0f);
				ImGui::ImDrawListManager::AddText_Vec2(draw, ImVec2(sp.x - lsize.x * 0.5f, sp.y - lsize.y * 0.5f), txtCol, label.c_str(), nullptr);
			}
		}

		auto*       lnk = RE::TESForm::LookupByID<RE::TESObjectREFR>(target->linkedDoor);
		const auto  destName = Describe(lnk);
		std::string badge = lockedPortalSource.has_value()
		                      ? T::Format("overlay.locked", destName)
		                      : (target->lookingAt ? T::Format("overlay.looking", destName) : T::Format("overlay.nearby", destName));

		ImVec2 textSize{};
		ImGui::CalcTextSize(&textSize, badge.c_str(), nullptr, false, 0.0f);
		const float cx = sumX / static_cast<float>(screenVerts.size());
		const float bx = std::clamp(cx - textSize.x * 0.5f, 12.0f, viewport->Size.x - textSize.x - 16.0f);
		const float by = std::clamp(minY - textSize.y - 16.0f, 12.0f, viewport->Size.y - textSize.y - 16.0f);
		ImGui::ImDrawListManager::AddRectFilled(draw, ImVec2(bx - 8.0f, by - 4.0f), ImVec2(bx + textSize.x + 8.0f, by + textSize.y + 4.0f),
			Col32(12, 22, 16, 200), 6.0f, 0);
		ImGui::ImDrawListManager::AddRect(draw, ImVec2(bx - 8.0f, by - 4.0f), ImVec2(bx + textSize.x + 8.0f, by + textSize.y + 4.0f),
			lineCol, 6.0f, 0, 1.5f);
		ImGui::ImDrawListManager::AddText_Vec2(draw, ImVec2(bx, by), Col32(235, 255, 240, 255), badge.c_str(), nullptr);
	}

	void __stdcall RenderHudOverlay()
	{
		PollMouseEditorHotkey();
		if (mouseEditorWin && mouseEditorWin->IsOpen) {
			return;
		}
		DrawPortalOverlay(true);
	}

	void DrawFloatingBadge(ImDrawList* a_draw, const ImVec2& a_pos, const std::string& a_text, ImU32 a_borderCol, ImU32 a_textCol, const ImVec2& a_vpSize)
	{
		ImVec2 ts{};
		ImGui::CalcTextSize(&ts, a_text.c_str(), nullptr, false, 0.0f);
		const float bx = std::clamp(a_pos.x, 8.0f, std::max(8.0f, a_vpSize.x - ts.x - 20.0f));
		const float by = std::clamp(a_pos.y, 8.0f, std::max(8.0f, a_vpSize.y - ts.y - 14.0f));
		ImGui::ImDrawListManager::AddRectFilled(a_draw, ImVec2(bx - 7.0f, by - 4.0f), ImVec2(bx + ts.x + 7.0f, by + ts.y + 4.0f), Col32(12, 18, 22, 222), 5.0f, 0);
		ImGui::ImDrawListManager::AddRect(a_draw, ImVec2(bx - 7.0f, by - 4.0f), ImVec2(bx + ts.x + 7.0f, by + ts.y + 4.0f), a_borderCol, 5.0f, 0, 1.4f);
		ImGui::ImDrawListManager::AddText_Vec2(a_draw, ImVec2(bx, by), a_textCol, a_text.c_str(), nullptr);
	}

	void DrawRefBounds3D(ImDrawList* a_draw, RE::NiCamera& a_cam, const ImVec2& a_vpSize, RE::TESObjectREFR* a_ref, ImU32 a_col)
	{
		auto* root = a_ref ? a_ref->Get3D() : nullptr;
		if (!root) {
			return;
		}
		RE::NiPoint3 corners[8]{};
		auto*        boundObj = a_ref->GetBaseObject() ? a_ref->GetBaseObject()->As<RE::TESBoundObject>() : nullptr;
		if (boundObj && (boundObj->boundData.boundMax.x > boundObj->boundData.boundMin.x ||
		                 boundObj->boundData.boundMax.y > boundObj->boundData.boundMin.y ||
		                 boundObj->boundData.boundMax.z > boundObj->boundData.boundMin.z)) {
			const RE::NiPoint3 mn{ static_cast<float>(boundObj->boundData.boundMin.x),
				                   static_cast<float>(boundObj->boundData.boundMin.y),
				                   static_cast<float>(boundObj->boundData.boundMin.z) };
			const RE::NiPoint3 mx{ static_cast<float>(boundObj->boundData.boundMax.x),
				                   static_cast<float>(boundObj->boundData.boundMax.y),
				                   static_cast<float>(boundObj->boundData.boundMax.z) };
			for (int i = 0; i < 8; ++i) {
				const RE::NiPoint3 local{ (i & 1) ? mx.x : mn.x, (i & 2) ? mx.y : mn.y, (i & 4) ? mx.z : mn.z };
				corners[i] = root->world * local;
			}
		} else {
			const float r = std::clamp(root->worldBound.radius * 0.65f, 15.0f, 600.0f);
			const auto& c = root->worldBound.center;
			for (int i = 0; i < 8; ++i) {
				corners[i] = { c.x + ((i & 1) ? r : -r), c.y + ((i & 2) ? r : -r), c.z + ((i & 4) ? r : -r) };
			}
		}
		ImVec2 sc[8]{};
		bool   ok[8]{};
		for (int i = 0; i < 8; ++i) {
			ok[i] = ProjectWorldToScreen(a_cam, a_vpSize, corners[i], sc[i]);
		}
		constexpr int kEdges[12][2]{
			{ 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 },
			{ 0, 2 }, { 1, 3 }, { 4, 6 }, { 5, 7 },
			{ 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 }
		};
		for (const auto& [a, b] : kEdges) {
			if (ok[a] && ok[b]) {
				ImGui::ImDrawListManager::AddLine(a_draw, sc[a], sc[b], a_col, 2.0f);
			}
		}
	}

	void __stdcall RenderMouseEditor()
	{
		PollMouseEditorHotkey();
		if (!mouseEditorWin || !mouseEditorWin->IsOpen) {
			return;
		}

		const auto now = std::chrono::steady_clock::now();
		const bool skseMenuRecentlyOpen = (now - lastMenuDoorDrawTime) < std::chrono::milliseconds(300);
		if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
			if (mouseDrag.kind != DragKind::kNone) {
				if (mouseDrag.pushedUndo) {
					Portal::Doors::SetSideWindow(mouseDrag.source, mouseDrag.key, mouseDrag.startWindow);
					MarkUnsaved(mouseDrag.key);
				}
				mouseDrag = {};
			} else if (!skseMenuRecentlyOpen) {
				CloseMouseEditor();
				return;
			}
		}

		lastOverlayDrawTime = now;

		auto* cam = RE::Main::WorldRootCamera();
		auto* viewport = ImGui::GetMainViewport();
		auto* draw = ImGui::GetBackgroundDrawList();
		if (!cam || !viewport || !draw || viewport->Size.x < 10.0f || viewport->Size.y < 10.0f) {
			return;
		}

		const auto target = Portal::Manager::TargetedPortal(1400.0f, lockedPortalSource);
		auto*      source = target ? RE::TESForm::LookupByID<RE::TESObjectREFR>(target->sourceDoor) : nullptr;
		auto*      linked = target ? RE::TESForm::LookupByID<RE::TESObjectREFR>(target->linkedDoor) : nullptr;
		auto*      keyRef = (source && linked) ? Portal::Doors::CorrectionDoor(source, linked) : nullptr;

		const bool validPortal = target && target->hasShape && source && linked && keyRef;
		const RE::FormID key = validPortal ? keyRef->GetFormID() : 0;
		const RE::FormID sourceId = validPortal ? source->GetFormID() : 0;
		const RE::FormID otherId = !validPortal ? 0 : key == sourceId ? linked->GetFormID() : sourceId;

		if (validPortal && key != undoPortalKey) {
			undoStack.clear();
			undoPortalKey = key;
			depthSliderTracking = false;
			sliceSliderTracking = false;
		}

		if ((ImGui::IsKeyDown(ImGuiKey_LeftCtrl) || ImGui::IsKeyDown(ImGuiKey_RightCtrl)) &&
		    ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
			if (mouseDrag.kind == DragKind::kNone) {
				ApplyUndo();
			}
		}

		// Compact floating toolbar (top-left, draggable, translucent dark panel).
		ImVec2 tbPos{ 24.0f, 24.0f };
		ImVec2 tbSize{ 320.0f, 180.0f };
		ImGui::SetNextWindowPos(ImVec2(24.0f, 24.0f), ImGuiCond_FirstUseEver, ImVec2(0.0f, 0.0f));
		ImGui::SetNextWindowBgAlpha(0.86f);
		constexpr ImGuiWindowFlags kToolbarFlags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;
		if (ImGui::Begin(T::Label("mouse_ed.title"), nullptr, kToolbarFlags)) {
			if (!validPortal) {
				ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.78f, 0.30f, 1.0f));
				Wrapped("mouse_ed.no_portal");
				ImGui::PopStyleColor();
				if (ImGui::Button(T::Label("mouse_ed.close"))) {
					CloseMouseEditor();
				}
				ImGui::GetWindowPos(&tbPos);
				ImGui::GetWindowSize(&tbSize);
				ImGui::End();
				return;
			}

			ImGui::TextUnformatted(Describe(linked).c_str());
			const bool srcOutdoors = Outdoors(source);
			bool       separate = Portal::Doors::HasSeparateSideWindow(sourceId);
			if (ImGui::Checkbox(T::Label("door.separate_side"), &separate)) {
				Portal::Doors::SetSeparateSideWindow(sourceId, key, separate);
				MarkUnsaved(key);
			}
			ImGui::SameLine();
			ImGui::TextUnformatted(T::Text(srcOutdoors ? "door.editing_outside" : "door.editing_inside"));
			if (separate) {
				if (ImGui::Button(T::Label("door.copy_other_side"))) {
					PushWindowUndo(key, sourceId, Portal::Doors::SideWindow(sourceId, key));
					const auto copied = Portal::Doors::MirroredOtherSideWindow(linked->GetFormID(), key);
					Portal::Doors::SetSideWindow(sourceId, key, copied);
					MarkUnsaved(key);
					SetToast(T::Text("mouse_ed.toast_copied_other"));
				}
			}

			ImGui::Separator();

			// Tool mode buttons.
			auto toolBtn = [&](MouseTool a_tool, const char* a_labelKey, const ImVec4& a_col) {
				const bool active = (activeTool == a_tool);
				if (active) {
					ImGui::PushStyleColor(ImGuiCol_Button, a_col);
				}
				if (ImGui::Button(T::Label(a_labelKey))) {
					activeTool = a_tool;
					mouseDrag = {};
				}
				if (active) {
					ImGui::PopStyleColor();
				}
			};
			toolBtn(MouseTool::kEdit, "mouse_ed.tool_edit", ImVec4(0.16f, 0.56f, 0.30f, 1.0f));
			ImGui::SameLine();
			toolBtn(MouseTool::kProtectRock, "mouse_ed.tool_protect", ImVec4(0.14f, 0.48f, 0.68f, 1.0f));
			ImGui::SameLine();
			toolBtn(MouseTool::kHidePlug, "mouse_ed.tool_hide", ImVec4(0.68f, 0.34f, 0.14f, 1.0f));

			ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.42f, 0.58f, 1.0f));
			if (ImGui::Button(T::Label("mouse_ed.auto_protect"))) {
				auto added = Portal::Manager::AutoProtectEntranceRocks(key, sourceId, target->shape);
				if (!added.empty()) {
					UndoEntry e;
					e.kind = UndoEntry::Kind::kProtectBatch;
					e.key = key;
					e.source = sourceId;
					e.rockBatch = added;
					PushUndo(e);
					MarkUnsaved(key);
					SetToast(T::Format("mouse_ed.toast_auto_protected", added.size()));
				} else {
					SetToast(T::Text("mouse_ed.toast_auto_protect_none"));
				}
			}
			ImGui::PopStyleColor();

			// Quick shape buttons.
			auto w = Portal::Doors::SideWindow(sourceId, key);
			auto shapeBtn = [&](Portal::Doors::PortalShape a_shape, const char* a_labelKey) {
				const bool active = (w.shape == a_shape);
				if (active) {
					ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.50f, 0.32f, 1.0f));
				}
				if (ImGui::Button(T::Label(a_labelKey))) {
					PushWindowUndo(key, sourceId, w);
					w.shape = a_shape;
					if (a_shape == Portal::Doors::PortalShape::kArch && w.topLeftCut == 0.0f && w.topRightCut == 0.0f) {
						w.topLeftCut = 0.42f;
						w.topRightCut = 0.42f;
					}
					if (a_shape == Portal::Doors::PortalShape::kFreeform && !w.freeformInit) {
						Portal::Doors::SeedFreeformPoints(w, 0);
					}
					Portal::Doors::SetSideWindow(sourceId, key, w);
					MarkUnsaved(key);
				}
				if (active) {
					ImGui::PopStyleColor();
				}
			};
			ImGui::BeginDisabled(!Render::Backend::ShapesDoorways());
			shapeBtn(Portal::Doors::PortalShape::kRectangle, "mouse_ed.shape_rect");
			ImGui::SameLine();
			shapeBtn(Portal::Doors::PortalShape::kArch, "mouse_ed.shape_arch");
			ImGui::SameLine();
			shapeBtn(Portal::Doors::PortalShape::kOval, "mouse_ed.shape_oval");
			ImGui::SameLine();
			shapeBtn(Portal::Doors::PortalShape::kFreeform, "mouse_ed.shape_freeform");
			ImGui::EndDisabled();

			ImGui::Separator();

			// Compact Depth, Angles, and Rock Slice controls (with full Undo tracking on sliders).
			bool tbChanged = false;
			const auto beforeDepth = w;
			ImGui::SetNextItemWidth(190.0f);
			if (ImGui::SliderFloat(T::Label("mouse_ed.depth"), &w.frameY, -800.0f, 800.0f, "%.0f")) {
				if (!depthSliderTracking) {
					PushWindowUndo(key, sourceId, beforeDepth);
					depthSliderTracking = true;
				}
				tbChanged = true;
			}
			if (!ImGui::IsItemActive()) {
				depthSliderTracking = false;
			}
			ImGui::SameLine();
			if (ImGui::Button("-20##med_d_m")) {
				PushWindowUndo(key, sourceId, w);
				w.frameY = std::clamp(w.frameY - 20.0f, -800.0f, 800.0f);
				tbChanged = true;
			}
			ImGui::SameLine();
			if (ImGui::Button("+20##med_d_p")) {
				PushWindowUndo(key, sourceId, w);
				w.frameY = std::clamp(w.frameY + 20.0f, -800.0f, 800.0f);
				tbChanged = true;
			}

			ImGui::TextUnformatted(Angles(w).c_str());
			ImGui::SameLine();
			if (ImGui::Button(T::Label("mouse_ed.reset_angles"))) {
				PushWindowUndo(key, sourceId, w);
				w.frameYaw = 0.0f;
				w.framePitch = 0.0f;
				tbChanged = true;
			}

			const auto beforeSlice = w;
			ImGui::BeginDisabled(!Render::Backend::ShapesDoorways());
			ImGui::SetNextItemWidth(190.0f);
			if (ImGui::SliderFloat(T::Label("mouse_ed.slice_rocks"), &w.farClipExtra, 0.0f, 400.0f, "%.0f")) {
				if (!sliceSliderTracking) {
					PushWindowUndo(key, sourceId, beforeSlice);
					sliceSliderTracking = true;
				}
				tbChanged = true;
			}
			if (!ImGui::IsItemActive()) {
				sliceSliderTracking = false;
			}
			ImGui::EndDisabled();

			if (tbChanged) {
				Portal::Doors::SetSideWindow(sourceId, key, w);
				MarkUnsaved(key);
			}

			ImGui::Separator();

			// Actions row: Undo / Save / Reset / Close.
			ImGui::BeginDisabled(undoStack.empty());
			if (ImGui::Button(T::Label("mouse_ed.undo"))) {
				ApplyUndo();
			}
			ImGui::EndDisabled();
			ImGui::SameLine();
			ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.52f, 0.26f, 1.0f));
			if (ImGui::Button(T::Label("mouse_ed.save"))) {
				Portal::Doors::SaveCorrection(key, otherId);
				std::erase(unsavedDoors, key);
				SetToast(T::Text("mouse_ed.toast_saved"));
			}
			ImGui::PopStyleColor();
			ImGui::SameLine();
			if (ImGui::Button(T::Label("mouse_ed.reset"))) {
				PushWindowUndo(key, sourceId, Portal::Doors::SideWindow(sourceId, key));
				Portal::Doors::SetSideWindow(sourceId, key, {});
				MarkUnsaved(key);
				SetToast(T::Text("mouse_ed.toast_reset"));
			}
			ImGui::SameLine();
			ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.58f, 0.18f, 0.18f, 1.0f));
			if (ImGui::Button(T::Label("mouse_ed.close"))) {
				CloseMouseEditor();
				ImGui::PopStyleColor();
				ImGui::End();
				return;
			}
			ImGui::PopStyleColor();

			if ((now - lastMenuDoorDrawTime) < std::chrono::milliseconds(150)) {
				ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.85f, 0.35f, 1.0f));
				Wrapped("mouse_ed.close_menu_hint");
				ImGui::PopStyleColor();
			}

			if (!editorToast.empty() && now < editorToastUntil) {
				ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.38f, 1.0f, 0.58f, 1.0f));
				ImGui::TextUnformatted(editorToast.c_str());
				ImGui::PopStyleColor();
			}

			const char* hintKey = activeTool == MouseTool::kEdit ? "mouse_ed.hint_edit"
			                    : activeTool == MouseTool::kProtectRock ? "mouse_ed.hint_protect"
			                    : "mouse_ed.hint_hide";
			Help(hintKey);
		}
		ImGui::GetWindowPos(&tbPos);
		ImGui::GetWindowSize(&tbSize);
		ImGui::End();

		if (!validPortal) {
			return;
		}

		ImVec2 mousePos{};
		ImGui::GetMousePos(&mousePos);
		const bool insideTb = mousePos.x >= tbPos.x - 4.0f && mousePos.x <= tbPos.x + tbSize.x + 4.0f &&
		                      mousePos.y >= tbPos.y - 4.0f && mousePos.y <= tbPos.y + tbSize.y + 4.0f;
		const bool overToolbar = insideTb || ImGui::IsAnyItemHovered() || ImGui::IsAnyItemActive() ||
		                         ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow);

		// Middle Mouse Button camera look/orbit inspect (works in all tool modes without exiting F8).
		if (!overToolbar && mouseDrag.kind == DragKind::kNone && ImGui::IsMouseClicked(ImGuiMouseButton_Middle, false)) {
			if (auto* player = RE::PlayerCharacter::GetSingleton()) {
				auto* pcam = RE::PlayerCamera::GetSingleton();
				mouseDrag.kind = DragKind::kInspectMmb;
				mouseDrag.startMouse = mousePos;
				mouseDrag.startYaw = player->GetAngleZ();
				mouseDrag.startPitch = player->GetAngleX();
				mouseDrag.startThirdPerson = pcam && pcam->IsInThirdPerson() && pcam->currentState;
				if (mouseDrag.startThirdPerson) {
					mouseDrag.startCamYaw = static_cast<RE::ThirdPersonState*>(pcam->currentState.get())->targetYaw;
				}
			}
		}
		if (mouseDrag.kind == DragKind::kInspectMmb) {
			if (ImGui::IsMouseDown(ImGuiMouseButton_Middle)) {
				auto* player = RE::PlayerCharacter::GetSingleton();
				auto* pcam = RE::PlayerCamera::GetSingleton();
				if (player && pcam) {
					const float dx = mousePos.x - mouseDrag.startMouse.x;
					const float dy = mousePos.y - mouseDrag.startMouse.y;
					const float newPitch = std::clamp(mouseDrag.startPitch + dy * 0.004f, -1.2f, 1.2f);
					if (mouseDrag.startThirdPerson && pcam->IsInThirdPerson() && pcam->currentState) {
						auto* tp = static_cast<RE::ThirdPersonState*>(pcam->currentState.get());
						tp->targetYaw = tp->currentYaw = mouseDrag.startCamYaw + dx * 0.005f;
						player->SetAngle({ newPitch, 0.0f, player->GetAngleZ() });
					} else {
						player->SetAngle({ newPitch, 0.0f, mouseDrag.startYaw + dx * 0.005f });
					}
					pcam->Update();
				}
				DrawFloatingBadge(draw, ImVec2(mousePos.x + 18.0f, mousePos.y + 18.0f),
					T::Text("mouse_ed.inspecting_view"), Col32(180, 220, 255, 240), Col32(235, 248, 255, 255), viewport->Size);
				return;
			}
			mouseDrag = {};
		}

		// Draw live portal polygon on the 3D background canvas.
		const auto& shape = target->shape;
		std::vector<RE::NiPoint3> worldVerts;
		Render::Doorway::WorldPolygon(shape, worldVerts);
		if (worldVerts.size() >= 3) {
			std::vector<ImVec2> screenVerts;
			screenVerts.reserve(worldVerts.size());
			bool allOk = true;
			for (const auto& wp : worldVerts) {
				ImVec2 sp{};
				if (!ProjectWorldToScreen(*cam, viewport->Size, wp, sp)) {
					allOk = false;
					break;
				}
				screenVerts.push_back(sp);
			}
			if (allOk && screenVerts.size() >= 3) {
				ImU32 fillCol = Col32(40, 235, 115, 36);
				ImU32 lineCol = Col32(60, 255, 130, 240);
				if (activeTool == MouseTool::kProtectRock) {
					fillCol = Col32(40, 180, 245, 28);
					lineCol = Col32(75, 210, 255, 235);
				} else if (activeTool == MouseTool::kHidePlug) {
					fillCol = Col32(245, 135, 45, 28);
					lineCol = Col32(255, 160, 65, 235);
				}
				ImGui::ImDrawListManager::AddConvexPolyFilled(draw, screenVerts.data(), static_cast<int>(screenVerts.size()), fillCol);
				ImGui::ImDrawListManager::AddPolyline(draw, screenVerts.data(), static_cast<int>(screenVerts.size()), lineCol, ImDrawFlags_Closed, 2.8f);
			}
		}

		// ---- Tool 1: Direct Mouse Manipulation of Portal Geometry ----
		if (activeTool == MouseTool::kEdit) {
			struct Handle
			{
				DragKind    kind = DragKind::kNone;
				int         pointIdx = -1;
				ImVec2      sp{};
				std::string label;
				float       radius = 8.0f;
			};
			std::vector<Handle> handles;
			handles.reserve(10);

			// Center crosshair handle (always present).
			ImVec2 centerSp{};
			if (ProjectWorldToScreen(*cam, viewport->Size, shape.center, centerSp)) {
				handles.push_back({ DragKind::kCenter, -1, centerSp, "+", 10.0f });
			}

			if (shape.hasControlPoints) {
				for (int i = 0; i < 7; ++i) {
					const auto wp = shape.center + shape.right * shape.ctrlU[i] + shape.up * shape.ctrlV[i];
					ImVec2     sp{};
					if (ProjectWorldToScreen(*cam, viewport->Size, wp, sp)) {
						handles.push_back({ DragKind::kFreeformPoint, i, sp, std::to_string(i + 1), 10.5f });
					}
				}
			} else {
				const float hw = shape.halfWidth;
				const float hh = shape.halfHeight;
				const auto  ptWorld = [&](float u, float v) {
					return shape.center + shape.right * u + shape.up * v;
				};
				struct BoxDef
				{
					DragKind kind;
					float    u, v;
					float    r;
				};
				const BoxDef defs[]{
					{ DragKind::kCornerTL, -hw,  hh, 8.0f },
					{ DragKind::kCornerTR,  hw,  hh, 8.0f },
					{ DragKind::kCornerBR,  hw, -hh, 8.0f },
					{ DragKind::kCornerBL, -hw, -hh, 8.0f },
					{ DragKind::kEdgeT,    0.0f,  hh, 7.0f },
					{ DragKind::kEdgeB,    0.0f, -hh, 7.0f },
					{ DragKind::kEdgeL,    -hw, 0.0f, 7.0f },
					{ DragKind::kEdgeR,     hw, 0.0f, 7.0f },
				};
				// Subtle bounding box outline for non-rectangle shapes so box handles feel attached.
				if (shape.vertexCount != 0) {
					ImVec2 boxPts[4]{};
					bool   boxOk = true;
					for (int i = 0; i < 4; ++i) {
						boxOk &= ProjectWorldToScreen(*cam, viewport->Size, ptWorld(defs[i].u, defs[i].v), boxPts[i]);
					}
					if (boxOk) {
						ImGui::ImDrawListManager::AddPolyline(draw, boxPts, 4, Col32(180, 255, 210, 120), ImDrawFlags_Closed, 1.2f);
					}
				}
				for (const auto& d : defs) {
					ImVec2 sp{};
					if (ProjectWorldToScreen(*cam, viewport->Size, ptWorld(d.u, d.v), sp)) {
						handles.push_back({ d.kind, -1, sp, "", d.r });
					}
				}
			}

			// Hover hit-test.
			int hoveredHandle = -1;
			hoveredPointIdx = -1;
			if (mouseDrag.kind == DragKind::kNone && !overToolbar) {
				float bestDist = 20.0f;
				for (int i = 0; i < static_cast<int>(handles.size()); ++i) {
					const float dist = std::hypot(mousePos.x - handles[i].sp.x, mousePos.y - handles[i].sp.y);
					if (dist < bestDist) {
						bestDist = dist;
						hoveredHandle = i;
					}
				}
				if (hoveredHandle >= 0 && handles[hoveredHandle].kind == DragKind::kFreeformPoint) {
					hoveredPointIdx = handles[hoveredHandle].pointIdx;
				}
			}

			// Mouse wheel -> depth (frameY).
			if (!overToolbar && mouseDrag.kind == DragKind::kNone) {
				auto* io = ImGui::GetIO();
				const float wheel = (io && std::isfinite(io->MouseWheel) && std::abs(io->MouseWheel) <= 20.0f) ? io->MouseWheel : 0.0f;
				if (std::abs(wheel) > 0.01f) {
					const bool  shift = ImGui::IsKeyDown(ImGuiKey_LeftShift) || ImGui::IsKeyDown(ImGuiKey_RightShift);
					const bool  ctrl = ImGui::IsKeyDown(ImGuiKey_LeftCtrl) || ImGui::IsKeyDown(ImGuiKey_RightCtrl);
					const float step = shift ? 3.0f : (ctrl ? 40.0f : 12.0f);
					auto        w = Portal::Doors::SideWindow(sourceId, key);
					PushWindowUndo(key, sourceId, w);
					w.frameY = std::clamp(w.frameY + wheel * step, -800.0f, 800.0f);
					Portal::Doors::SetSideWindow(sourceId, key, w);
					MarkUnsaved(key);
				}
			}

			// Start left-mouse drag (handle or Alt+drag anywhere to move center).
			if (!overToolbar && mouseDrag.kind == DragKind::kNone && ImGui::IsMouseClicked(ImGuiMouseButton_Left, false)) {
				const bool alt = ImGui::IsKeyDown(ImGuiKey_LeftAlt) || ImGui::IsKeyDown(ImGuiKey_RightAlt);
				if (hoveredHandle >= 0 || alt) {
					mouseDrag.kind = hoveredHandle >= 0 ? handles[hoveredHandle].kind : DragKind::kCenter;
					mouseDrag.pointIdx = hoveredHandle >= 0 ? handles[hoveredHandle].pointIdx : -1;
					mouseDrag.key = key;
					mouseDrag.source = sourceId;
					mouseDrag.startWindow = Portal::Doors::SideWindow(sourceId, key);
					mouseDrag.startDoor = shape;
					mouseDrag.startMouse = mousePos;
					mouseDrag.startHit = shape.center;
					mouseDrag.pushedUndo = false;
					RE::NiPoint3 eye{}, dir{}, hit{};
					if (ScreenToWorldRay(*cam, mousePos, viewport->Size, eye, dir) &&
					    IntersectRayPlane(eye, dir, shape.center, shape.normal, hit)) {
						mouseDrag.startHit = hit;
					}
				}
			}

			// Start right-mouse drag (rotate Yaw / tilt Pitch).
			if (!overToolbar && mouseDrag.kind == DragKind::kNone && ImGui::IsMouseClicked(ImGuiMouseButton_Right, false)) {
				mouseDrag.kind = DragKind::kRotateRmb;
				mouseDrag.key = key;
				mouseDrag.source = sourceId;
				mouseDrag.startWindow = Portal::Doors::SideWindow(sourceId, key);
				mouseDrag.startDoor = shape;
				mouseDrag.startMouse = mousePos;
				mouseDrag.pushedUndo = false;
			}

			// Process active drag.
			std::string dragReadout;
			if (mouseDrag.kind == DragKind::kRotateRmb) {
				if (ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
					const float dx = mousePos.x - mouseDrag.startMouse.x;
					const float dy = mousePos.y - mouseDrag.startMouse.y;
					if (std::hypot(dx, dy) > 1.5f) {
						if (!mouseDrag.pushedUndo) {
							PushWindowUndo(mouseDrag.key, mouseDrag.source, mouseDrag.startWindow);
							mouseDrag.pushedUndo = true;
						}
						auto w = mouseDrag.startWindow;
						w.frameYaw = std::clamp(mouseDrag.startWindow.frameYaw + dx * 0.25f, -60.0f, 60.0f);
						if (Render::Backend::ShapesDoorways()) {
							w.framePitch = std::clamp(mouseDrag.startWindow.framePitch - dy * 0.25f, -60.0f, 60.0f);
						}
						Portal::Doors::SetSideWindow(mouseDrag.source, mouseDrag.key, w);
						MarkUnsaved(mouseDrag.key);
						dragReadout = Angles(w);
					}
				} else {
					mouseDrag = {};
				}
			} else if (mouseDrag.kind != DragKind::kNone) {
				if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
					RE::NiPoint3 eye{}, dir{}, hit{};
					if (ScreenToWorldRay(*cam, mousePos, viewport->Size, eye, dir) &&
					    IntersectRayPlane(eye, dir, mouseDrag.startDoor.center, mouseDrag.startDoor.normal, hit)) {
						if (!mouseDrag.pushedUndo) {
							PushWindowUndo(mouseDrag.key, mouseDrag.source, mouseDrag.startWindow);
							mouseDrag.pushedUndo = true;
						}
						auto        w = mouseDrag.startWindow;
						const auto  rel = hit - mouseDrag.startDoor.center;
						const float u = rel.Dot(mouseDrag.startDoor.right);
						const float v = rel.Dot(mouseDrag.startDoor.up);
						const float hw0 = std::max(10.0f, mouseDrag.startDoor.halfWidth);
						const float hh0 = std::max(10.0f, mouseDrag.startDoor.halfHeight);

						switch (mouseDrag.kind) {
						case DragKind::kFreeformPoint:
							if (mouseDrag.pointIdx >= 0 && mouseDrag.pointIdx < 7) {
								w.ptU[mouseDrag.pointIdx] = std::clamp(u / hw0, -1.8f, 1.8f);
								w.ptV[mouseDrag.pointIdx] = std::clamp(v / hh0, -1.8f, 1.8f);
								const bool inner = !IsPointOnConvexHull(shape, mouseDrag.pointIdx);
								dragReadout = std::format("#{}  {:.2f}, {:.2f}{}", mouseDrag.pointIdx + 1, w.ptU[mouseDrag.pointIdx], w.ptV[mouseDrag.pointIdx], inner ? T::Text("mouse_ed.inner_point_tag") : "");
							}
							break;
						case DragKind::kCenter: {
							const auto deltaWorld = hit - mouseDrag.startHit;
							// Recover un-pitched horizontal inward from right, then undo frameYaw to get base door frame.
							RE::NiPoint3 yawedInward{ -mouseDrag.startDoor.right.y, mouseDrag.startDoor.right.x, 0.0f };
							yawedInward.Unitize();
							const float  rad = RE::deg_to_rad(-mouseDrag.startWindow.frameYaw);
							const float  c = std::cos(rad), s = std::sin(rad);
							RE::NiPoint3 baseInward{ yawedInward.x * c + yawedInward.y * s, -yawedInward.x * s + yawedInward.y * c, 0.0f };
							baseInward.Unitize();
							const RE::NiPoint3 baseRight{ baseInward.y, -baseInward.x, 0.0f };
							w.frameX = std::clamp(mouseDrag.startWindow.frameX + deltaWorld.Dot(baseRight), -500.0f, 500.0f);
							w.frameY = std::clamp(mouseDrag.startWindow.frameY + deltaWorld.Dot(baseInward), -800.0f, 800.0f);
							w.frameZ = std::clamp(mouseDrag.startWindow.frameZ + deltaWorld.z, -400.0f, 400.0f);
							dragReadout = std::format("X {:.0f}  Y {:.0f}  Z {:.0f}", w.frameX, w.frameY, w.frameZ);
							break;
						}
						case DragKind::kEdgeL:
							w.leftDelta = std::clamp(mouseDrag.startWindow.leftDelta + (-hw0 - u), -250.0f, 400.0f);
							dragReadout = std::format("L {:.0f}", w.leftDelta);
							break;
						case DragKind::kEdgeR:
							w.rightDelta = std::clamp(mouseDrag.startWindow.rightDelta + (u - hw0), -250.0f, 400.0f);
							dragReadout = std::format("R {:.0f}", w.rightDelta);
							break;
						case DragKind::kEdgeT:
							w.topDelta = std::clamp(mouseDrag.startWindow.topDelta + (v - hh0), -250.0f, 400.0f);
							dragReadout = std::format("T {:.0f}", w.topDelta);
							break;
						case DragKind::kEdgeB:
							w.bottomDelta = std::clamp(mouseDrag.startWindow.bottomDelta + (-hh0 - v), -250.0f, 400.0f);
							dragReadout = std::format("B {:.0f}", w.bottomDelta);
							break;
						case DragKind::kCornerTL:
							w.leftDelta = std::clamp(mouseDrag.startWindow.leftDelta + (-hw0 - u), -250.0f, 400.0f);
							w.topDelta = std::clamp(mouseDrag.startWindow.topDelta + (v - hh0), -250.0f, 400.0f);
							dragReadout = std::format("L {:.0f}  T {:.0f}", w.leftDelta, w.topDelta);
							break;
						case DragKind::kCornerTR:
							w.rightDelta = std::clamp(mouseDrag.startWindow.rightDelta + (u - hw0), -250.0f, 400.0f);
							w.topDelta = std::clamp(mouseDrag.startWindow.topDelta + (v - hh0), -250.0f, 400.0f);
							dragReadout = std::format("R {:.0f}  T {:.0f}", w.rightDelta, w.topDelta);
							break;
						case DragKind::kCornerBL:
							w.leftDelta = std::clamp(mouseDrag.startWindow.leftDelta + (-hw0 - u), -250.0f, 400.0f);
							w.bottomDelta = std::clamp(mouseDrag.startWindow.bottomDelta + (-hh0 - v), -250.0f, 400.0f);
							dragReadout = std::format("L {:.0f}  B {:.0f}", w.leftDelta, w.bottomDelta);
							break;
						case DragKind::kCornerBR:
							w.rightDelta = std::clamp(mouseDrag.startWindow.rightDelta + (u - hw0), -250.0f, 400.0f);
							w.bottomDelta = std::clamp(mouseDrag.startWindow.bottomDelta + (-hh0 - v), -250.0f, 400.0f);
							dragReadout = std::format("R {:.0f}  B {:.0f}", w.rightDelta, w.bottomDelta);
							break;
						default:
							break;
						}
						Portal::Doors::SetSideWindow(mouseDrag.source, mouseDrag.key, w);
						MarkUnsaved(mouseDrag.key);
					}
				} else {
					mouseDrag = {};
				}
			}

			// Draw all handles (inner/non-hull freeform points glow muted amber-grey so it's clear which hold the edge).
			for (int i = 0; i < static_cast<int>(handles.size()); ++i) {
				const auto& h = handles[i];
				const bool  isActive = (mouseDrag.kind != DragKind::kNone &&
                                       ((h.kind == DragKind::kFreeformPoint && mouseDrag.kind == DragKind::kFreeformPoint && h.pointIdx == mouseDrag.pointIdx) ||
                                        (h.kind != DragKind::kFreeformPoint && mouseDrag.kind == h.kind)));
				const bool  isHovered = (i == hoveredHandle) || isActive;
				const bool  isInner = (h.kind == DragKind::kFreeformPoint) && !IsPointOnConvexHull(shape, h.pointIdx);
				const float r = isHovered ? h.radius + 2.5f : h.radius;
				const ImU32 bg = isHovered ? Col32(255, 220, 50, 255)
				               : (h.kind == DragKind::kCenter ? Col32(30, 140, 200, 225) : (isInner ? Col32(145, 105, 50, 215) : Col32(24, 175, 92, 235)));
				const ImU32 rim = isHovered ? Col32(255, 255, 220, 255) : (isInner ? Col32(220, 185, 120, 200) : Col32(195, 255, 220, 240));
				ImGui::ImDrawListManager::AddCircleFilled(draw, h.sp, r, bg, 16);
				ImGui::ImDrawListManager::AddCircle(draw, h.sp, r, rim, 16, 1.8f);
				if (!h.label.empty()) {
					ImVec2 ls{};
					ImGui::CalcTextSize(&ls, h.label.c_str(), nullptr, false, 0.0f);
					const ImU32 tc = isHovered ? Col32(18, 18, 8, 255) : Col32(255, 255, 255, 255);
					ImGui::ImDrawListManager::AddText_Vec2(draw, ImVec2(h.sp.x - ls.x * 0.5f, h.sp.y - ls.y * 0.5f), tc, h.label.c_str(), nullptr);
				}
			}

			if (dragReadout.empty() && hoveredHandle >= 0 && handles[hoveredHandle].kind == DragKind::kFreeformPoint &&
			    !IsPointOnConvexHull(shape, handles[hoveredHandle].pointIdx)) {
				dragReadout = std::format("#{}{}", handles[hoveredHandle].pointIdx + 1, T::Text("mouse_ed.inner_point_tag"));
			}

			if (!dragReadout.empty()) {
				DrawFloatingBadge(draw, ImVec2(mousePos.x + 18.0f, mousePos.y + 18.0f), dragReadout, Col32(255, 220, 50, 240), Col32(255, 248, 210, 255), viewport->Size);
			}
		} else if (!overToolbar) {
			// ---- Tools 2 & 3: Click Rocks / Blocking Plugs Directly in 3D ----
			RE::NiPoint3 eye{}, dir{};
			RE::TESObjectREFR* hitRef = nullptr;
			if (ScreenToWorldRay(*cam, mousePos, viewport->Size, eye, dir)) {
				hitRef = Portal::Manager::PickBlockingObjectAlongRay(eye, dir, 1800.0f);
			}
			const bool isProtect = (activeTool == MouseTool::kProtectRock);
			const ImU32 accentCol = isProtect ? Col32(75, 210, 255, 240) : Col32(255, 160, 65, 240);

			if (hitRef) {
				const auto refId = hitRef->GetFormID();
				const auto objName = DescribeObject(hitRef);
				const auto protectedList = Portal::Doors::ProtectedObjects(key);
				const bool alreadyProtected = std::ranges::contains(protectedList, refId);
				const ImU32 boxCol = isProtect ? (alreadyProtected ? Col32(70, 255, 130, 235) : Col32(75, 210, 255, 235)) : Col32(255, 160, 65, 235);
				DrawRefBounds3D(draw, *cam, viewport->Size, hitRef, boxCol);
				const std::string action = isProtect
				                             ? T::Text(alreadyProtected ? "mouse_ed.cursor_protect_remove" : "mouse_ed.cursor_protect_add")
				                             : T::Text("mouse_ed.cursor_hide");
				DrawFloatingBadge(draw, ImVec2(mousePos.x + 18.0f, mousePos.y + 18.0f),
					std::format("{}\n{}", objName, action), accentCol, Col32(240, 250, 255, 255), viewport->Size);

				if (ImGui::IsMouseClicked(ImGuiMouseButton_Left, false)) {
					if (isProtect) {
						UndoEntry e;
						e.key = key;
						e.source = sourceId;
						e.rockRef = refId;
						if (alreadyProtected) {
							Portal::Doors::RemoveProtectedObject(key, refId);
							Portal::Manager::SyncProtectedObjects(key);
							e.kind = UndoEntry::Kind::kProtectRemove;
							SetToast(T::Format("mouse_ed.toast_unprotected", objName));
						} else {
							Portal::Doors::AddProtectedObject(key, refId);
							Portal::Manager::RestoreHiddenObjectNow(refId);
							Portal::Manager::SyncProtectedObjects(key);
							e.kind = UndoEntry::Kind::kProtectAdd;
							SetToast(T::Format("mouse_ed.toast_protected", objName));
						}
						PushUndo(e);
						MarkUnsaved(key);
					} else {
						Portal::Doors::AddHiddenObject(key, refId);
						Portal::Manager::SyncProtectedObjects(key);
						Portal::Manager::SyncHiddenObjects(key);
						UndoEntry e;
						e.kind = UndoEntry::Kind::kHideAdd;
						e.key = key;
						e.source = sourceId;
						e.rockRef = refId;
						PushUndo(e);
						MarkUnsaved(key);
						SetToast(T::Format("mouse_ed.toast_hidden", objName));
					}
				}
			} else {
				DrawFloatingBadge(draw, ImVec2(mousePos.x + 18.0f, mousePos.y + 18.0f),
					T::Text("mouse_ed.cursor_none"), Col32(150, 155, 160, 200), Col32(205, 210, 215, 240), viewport->Size);
			}
		}
	}

	void __stdcall RenderSettings()
	{
		ImGui::PushItemWidth(ControlWidth());

		RenderLanguageBar();
		ImGui::NewLine();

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

		Section("settings.caves_section");
		bool seamlessCaves = Portal::Manager::SeamlessCaves();
		if (ImGui::Checkbox(T::Label("settings.seamless_caves"), &seamlessCaves)) {
			Portal::Manager::SetSeamlessCaves(seamlessCaves);
			Save(L"bSeamlessCaves", seamlessCaves ? 1 : 0);
		}
		Help("settings.seamless_caves_help");

		ImGui::BeginDisabled(!seamlessCaves);
		float caveInset = Portal::Doors::CaveInsetPercent();
		if (SliderFloatLabeled("settings.cave_inset", &caveInset, 15.0f, 95.0f, "%.0f%%")) {
			Portal::Doors::SetCaveInsetPercent(caveInset);
			Portal::Doors::InvalidateAutoCaves();
		}
		SaveWhenReleased(L"iCaveInsetPercent", static_cast<int>(std::lround(caveInset)));
		Help("settings.cave_inset_help");

		float caveWidth = Portal::Doors::CaveWidthScale() * 100.0f;
		if (SliderFloatLabeled("settings.cave_width", &caveWidth, 60.0f, 150.0f, "%.0f%%")) {
			Portal::Doors::SetCaveWidthScale(caveWidth / 100.0f);
			Portal::Doors::InvalidateAutoCaves();
		}
		SaveWhenReleased(L"iCaveWidthPercent", static_cast<int>(std::lround(caveWidth)));

		float caveHeight = Portal::Doors::CaveHeightScale() * 100.0f;
		if (SliderFloatLabeled("settings.cave_height", &caveHeight, 60.0f, 150.0f, "%.0f%%")) {
			Portal::Doors::SetCaveHeightScale(caveHeight / 100.0f);
			Portal::Doors::InvalidateAutoCaves();
		}
		SaveWhenReleased(L"iCaveHeightPercent", static_cast<int>(std::lround(caveHeight)));
		ImGui::EndDisabled();
		ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.35f, 0.95f, 0.58f, 1.0f));
		Wrapped("settings.cave_editor_tip");
		ImGui::PopStyleColor();

		Section("settings.world_section");
		{
			int         gridIdx = std::clamp(Portal::Manager::ExteriorGridRadius() - 1, 0, 2);
			const char* gridLabels[]{
				T::Text("settings.world_grid_3"),
				T::Text("settings.world_grid_5"),
				T::Text("settings.world_grid_7")
			};
			if (ComboLabeled("settings.world_grid", &gridIdx, gridLabels, static_cast<int>(std::size(gridLabels)))) {
				Portal::Manager::SetExteriorGridRadius(gridIdx + 1);
				Save(L"iExteriorGridRadius", gridIdx + 1);
			}
			Help("settings.world_grid_help");

			bool skipPics = Portal::Manager::SkipFallbackPictures();
			if (ImGui::Checkbox(T::Label("settings.skip_pictures"), &skipPics)) {
				Portal::Manager::SetSkipFallbackPictures(skipPics);
				Save(L"bSkipFallbackPictures", skipPics ? 1 : 0);
			}
			Help("settings.skip_pictures_help");

			bool walkIn = Portal::Manager::WalkIntoRooms();
			if (ImGui::Checkbox(T::Label("settings.walk_into_rooms"), &walkIn)) {
				Portal::Manager::SetWalkIntoRooms(walkIn);
				Save(L"bWalkIntoRooms", walkIn ? 1 : 0);
			}
			if (ImGui::IsItemHovered()) {
				ImGui::SetTooltip("%s", T::Text("settings.walk_into_rooms_tooltip"));
			}
			Help("settings.walk_into_rooms_help");

			bool splitLoad = Portal::Manager::SplitCrossingLoad();
			if (ImGui::Checkbox(T::Label("settings.split_crossing"), &splitLoad)) {
				Portal::Manager::SetSplitCrossingLoad(splitLoad);
				Save(L"bSplitCrossingLoad", splitLoad ? 1 : 0);
			}
			Help("settings.split_crossing_help");

			bool smoothLight = Portal::Manager::SmoothLightTransition();
			if (ImGui::Checkbox(T::Label("settings.smooth_light"), &smoothLight)) {
				Portal::Manager::SetSmoothLightTransition(smoothLight);
				Save(L"bSmoothLightTransition", smoothLight ? 1 : 0);
			}
			Help("settings.smooth_light_help");

			bool smoothAudio = Portal::Manager::SmoothCaveAudio();
			if (ImGui::Checkbox(T::Label("settings.smooth_cave_audio"), &smoothAudio)) {
				Portal::Manager::SetSmoothCaveAudio(smoothAudio);
				Save(L"bSmoothCaveAudio", smoothAudio ? 1 : 0);
			}
			Help("settings.smooth_cave_audio_help");
		}

		Section("settings.overlay_section");
		bool hudOverlay = Portal::Manager::PortalHighlightOverlay();
		if (ImGui::Checkbox(T::Label("settings.hud_overlay"), &hudOverlay)) {
			Portal::Manager::SetPortalHighlightOverlay(hudOverlay);
			Save(L"bPortalHighlightOverlay", hudOverlay ? 1 : 0);
		}
		Help("settings.hud_overlay_help");

		{
			constexpr int kKeyValues[]{ VK_F8, VK_F7, VK_F9, VK_F10, VK_F6, 0 };
			const char*   kKeyLabels[]{
				T::Text("settings.mouse_key_f8"),
				T::Text("settings.mouse_key_f7"),
				T::Text("settings.mouse_key_f9"),
				T::Text("settings.mouse_key_f10"),
				T::Text("settings.mouse_key_f6"),
				T::Text("settings.mouse_key_off")
			};
			int curIdx = 0;
			const int curVk = Portal::Manager::MouseEditorKey();
			for (int i = 0; i < static_cast<int>(std::size(kKeyValues)); ++i) {
				if (kKeyValues[i] == curVk) {
					curIdx = i;
					break;
				}
			}
			if (ComboLabeled("settings.mouse_editor_key", &curIdx, kKeyLabels, static_cast<int>(std::size(kKeyLabels)))) {
				Portal::Manager::SetMouseEditorKey(kKeyValues[curIdx]);
				Save(L"iMouseEditorKey", kKeyValues[curIdx]);
			}
			Help("settings.mouse_editor_key_help");
		}

		Section("settings.doors_section");
		{
			int         force = static_cast<int>(Portal::DoorUse::GetForce());
			const char* labels[]{ T::Text("settings.doors_as_set"), T::Text("settings.doors_all_open"), T::Text("settings.doors_all_shut") };
			if (ComboLabeled("settings.doors", &force, labels, static_cast<int>(std::size(labels)))) {
				Portal::DoorUse::SetForce(static_cast<Portal::DoorUse::Force>(force));
				Save(L"iForceDoors", force);
			}
			Help("settings.doors_help");
		}

		Section("settings.performance_section");
		int shown = Portal::Manager::ShownRooms();
		if (SliderIntLabeled("settings.shown_rooms", &shown, 1, Portal::Manager::kMaxShownRooms)) {
			Portal::Manager::SetShownRooms(shown);
		}
		SaveWhenReleased(L"iShownRooms", shown);
		Help("settings.shown_rooms_help");
		if (Render::Backend::MergedRooms() < 2) {
			Help("settings.shown_rooms_one_at_a_time");
		}

		ImGui::NewLine();

		float doorDistance = Portal::Manager::DoorOpenDistance();
		if (SliderFloatLabeled("settings.door_reach", &doorDistance, 150.0f, 1000.0f, "%.0f")) {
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
			static std::uint32_t  cachedGen = 0;
			static std::array<std::string, std::size(heights)> texts;
			if (cachedGen != T::Generation()) {
				cachedGen = T::Generation();
				for (std::size_t i = 0; i < texts.size(); ++i) {
					texts[i] = T::Format(i == defaultIndex ? "settings.picture_size_option_default" : "settings.picture_size_option",
						widths[i], heights[i], megabytes[i]);
				}
			}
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
			if (ComboLabeled("settings.picture_size", &index, labels, static_cast<int>(std::size(labels)))) {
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

	void RenderWindowEditor(RE::FormID a_key, RE::FormID a_source, RE::FormID a_linked, bool a_sourceOutdoors)
	{
		hoveredPointIdx = -1;
		bool separate = Portal::Doors::HasSeparateSideWindow(a_source);
		if (ImGui::Checkbox(T::Label("door.separate_side"), &separate)) {
			Portal::Doors::SetSeparateSideWindow(a_source, a_key, separate);
			MarkUnsaved(a_key);
		}
		if (separate) {
			ImGui::SameLine();
			if (ImGui::Button(T::Label("door.copy_other_side"))) {
				const auto copied = Portal::Doors::MirroredOtherSideWindow(a_linked, a_key);
				Portal::Doors::SetSideWindow(a_source, a_key, copied);
				MarkUnsaved(a_key);
			}
		}
		ImGui::TextUnformatted(T::Text(a_sourceOutdoors ? "door.editing_outside" : "door.editing_inside"));
		Help("door.separate_side_help");
		ImGui::NewLine();

		auto w = Portal::Doors::SideWindow(a_source, a_key);
		bool changed = false;

		float fx = w.frameX;
		float fy = w.frameY;
		float fz = w.frameZ;
		float fyaw = w.frameYaw;
		float fpitch = w.framePitch;
		float leftD = w.leftDelta;
		float rightD = w.rightDelta;
		float topD = w.topDelta;
		float botD = w.bottomDelta;
		float tlCut = w.topLeftCut * 100.0f;
		float trCut = w.topRightCut * 100.0f;
		float blCut = w.bottomLeftCut * 100.0f;
		float brCut = w.bottomRightCut * 100.0f;
		int   shapeIdx = static_cast<int>(w.shape);

		const char* shapeLabels[]{
			T::Text("door.shape_rect"),
			T::Text("door.shape_arch"),
			T::Text("door.shape_oval"),
			T::Text("door.shape_custom"),
			T::Text("door.shape_freeform")
		};
		const bool shapes = Render::Backend::ShapesDoorways();
		ImGui::BeginDisabled(!shapes);
		if (ComboLabeled("door.shape", &shapeIdx, shapeLabels, static_cast<int>(std::size(shapeLabels)))) {
			w.shape = static_cast<Portal::Doors::PortalShape>(shapeIdx);
			if (w.shape == Portal::Doors::PortalShape::kArch && tlCut == 0.0f && trCut == 0.0f) {
				tlCut = 42.0f;
				trCut = 42.0f;
			}
			if (w.shape == Portal::Doors::PortalShape::kFreeform && !w.freeformInit) {
				Portal::Doors::SeedFreeformPoints(w, 0);
			}
			changed = true;
		}
		// Quick 1-click shape buttons for fast cave tuning.
		if (ImGui::Button(T::Label("door.quick_circle"))) {
			w.shape = Portal::Doors::PortalShape::kOval;
			const float avg = 0.5f * ((leftD + rightD) * 0.5f + (topD + botD) * 0.5f);
			leftD = rightD = topD = botD = avg;
			changed = true;
		}
		ImGui::SameLine();
		if (ImGui::Button(T::Label("door.quick_oval"))) {
			w.shape = Portal::Doors::PortalShape::kOval;
			changed = true;
		}
		ImGui::SameLine();
		if (ImGui::Button(T::Label("door.quick_arch"))) {
			w.shape = Portal::Doors::PortalShape::kArch;
			if (tlCut == 0.0f && trCut == 0.0f) {
				tlCut = 42.0f;
				trCut = 42.0f;
			}
			changed = true;
		}
		ImGui::SameLine();
		if (ImGui::Button(T::Label("door.quick_freeform"))) {
			w.shape = Portal::Doors::PortalShape::kFreeform;
			if (!w.freeformInit) {
				Portal::Doors::SeedFreeformPoints(w, 0);
			}
			changed = true;
		}
		Help("door.shape_help");

		if (w.shape == Portal::Doors::PortalShape::kFreeform) {
			ImGui::NewLine();
			ImGui::TextUnformatted(T::Text("door.freeform_title"));
			Help("door.freeform_help");
			if (ImGui::Button(T::Label("door.seed_oval"))) {
				Portal::Doors::SeedFreeformPoints(w, 0);
				changed = true;
			}
			ImGui::SameLine();
			if (ImGui::Button(T::Label("door.seed_arch"))) {
				Portal::Doors::SeedFreeformPoints(w, 1);
				changed = true;
			}
			ImGui::SameLine();
			if (ImGui::Button(T::Label("door.seed_rect"))) {
				Portal::Doors::SeedFreeformPoints(w, 2);
				changed = true;
			}
			for (int i = 0; i < 7; ++i) {
				float      pair[2]{ w.ptU[i], w.ptV[i] };
				const auto ptText = T::Format("door.freeform_point", i + 1);
				const auto ptId = std::format("##pt_{}", i);
				if (SliderFloat2Labeled(ptText, ptId.c_str(), pair, -1.6f, 1.6f, "%.2f")) {
					w.ptU[i] = pair[0];
					w.ptV[i] = pair[1];
					changed = true;
				}
				if (ImGui::IsItemHovered() || ImGui::IsItemActive()) {
					hoveredPointIdx = i;
				}
			}
		}

		ImGui::EndDisabled();

		ImGui::NewLine();
		ImGui::TextUnformatted(T::Text("door.window_pos_title"));
		changed |= SliderFloatLabeled("door.frame_x", &fx, -500.0f, 500.0f, "%.1f");
		changed |= SliderFloatLabeled("door.frame_y", &fy, -800.0f, 800.0f, "%.1f");
		changed |= SliderFloatLabeled("door.frame_z", &fz, -400.0f, 400.0f, "%.1f");
		changed |= SliderFloatLabeled("door.frame_yaw", &fyaw, -60.0f, 60.0f, "%.1f");
		ImGui::BeginDisabled(!shapes);
		changed |= SliderFloatLabeled("door.frame_pitch", &fpitch, -60.0f, 60.0f, "%.1f");
		ImGui::EndDisabled();

		ImGui::NewLine();
		ImGui::TextUnformatted(T::Text("door.window_edges_title"));
		float widthAdj = 0.5f * (leftD + rightD);
		if (SliderFloatLabeled("door.width_all", &widthAdj, -250.0f, 400.0f, "%.1f")) {
			const float delta = widthAdj - 0.5f * (leftD + rightD);
			leftD += delta;
			rightD += delta;
			changed = true;
		}
		float heightAdj = 0.5f * (topD + botD);
		if (SliderFloatLabeled("door.height_all", &heightAdj, -250.0f, 400.0f, "%.1f")) {
			const float delta = heightAdj - 0.5f * (topD + botD);
			topD += delta;
			botD += delta;
			changed = true;
		}
		changed |= SliderFloatLabeled("door.edge_left", &leftD, -250.0f, 400.0f, "%.1f");
		changed |= SliderFloatLabeled("door.edge_right", &rightD, -250.0f, 400.0f, "%.1f");
		changed |= SliderFloatLabeled("door.edge_top", &topD, -250.0f, 400.0f, "%.1f");
		changed |= SliderFloatLabeled("door.edge_bottom", &botD, -250.0f, 400.0f, "%.1f");

		ImGui::BeginDisabled(!shapes);
		if (w.shape == Portal::Doors::PortalShape::kArch || w.shape == Portal::Doors::PortalShape::kCustom) {
			ImGui::NewLine();
			ImGui::TextUnformatted(T::Text("door.corners_title"));
			changed |= SliderFloatLabeled("door.cut_tl", &tlCut, 0.0f, 95.0f, "%.0f%%");
			changed |= SliderFloatLabeled("door.cut_tr", &trCut, 0.0f, 95.0f, "%.0f%%");
			if (w.shape == Portal::Doors::PortalShape::kCustom) {
				changed |= SliderFloatLabeled("door.cut_bl", &blCut, 0.0f, 92.0f, "%.0f%%");
				changed |= SliderFloatLabeled("door.cut_br", &brCut, 0.0f, 92.0f, "%.0f%%");
				Help("door.custom_limit_help");
			}
		}

		ImGui::NewLine();
		changed |= SliderFloatLabeled("door.far_clip", &w.farClipExtra, 0.0f, 400.0f, "%.0f");
		Help("door.far_clip_help");
		ImGui::EndDisabled();

		if (ImGui::Button(T::Label("door.window_reset"))) {
			Portal::Doors::SetSideWindow(a_source, a_key, {});
			MarkUnsaved(a_key);
			return;
		}

		if (changed) {
			w.frameX = fx;
			w.frameY = fy;
			w.frameZ = fz;
			w.frameYaw = fyaw;
			w.framePitch = fpitch;
			w.leftDelta = leftD;
			w.rightDelta = rightD;
			w.topDelta = topD;
			w.bottomDelta = botD;
			w.topLeftCut = tlCut / 100.0f;
			w.topRightCut = trCut / 100.0f;
			w.bottomLeftCut = blCut / 100.0f;
			w.bottomRightCut = brCut / 100.0f;
			Portal::Doors::SetSideWindow(a_source, a_key, w);
			MarkUnsaved(a_key);
		}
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
		if (SliderFloatLabeled("door.swing", &swing, 30.0f, 120.0f, "%.0f")) {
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
		bool leavesMoved = SliderFloatLabeled("door.leaves_middle", &leaves.middle, -20.0f, 40.0f, "%.1f");
		leavesMoved |= SliderFloatLabeled("door.leaves_further", &leaves.further, -40.0f, 40.0f, "%.1f");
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
			Portal::Doors::SetCorrection(a_key, std::clamp(a_degrees, -180.0f, 180.0f));
			MarkUnsaved(a_key);
		};
		if (SliderFloatLabeled("door.turn", &degrees, -180.0f, 180.0f, "%.1f")) {
			turn(degrees);
		}
		if (ImGui::Button("-1.0##turn_m1")) {
			turn(degrees - 1.0f);
		}
		ImGui::SameLine();
		if (ImGui::Button("-0.1##turn_m01")) {
			turn(degrees - 0.1f);
		}
		ImGui::SameLine();
		if (ImGui::Button("+0.1##turn_p01")) {
			turn(degrees + 0.1f);
		}
		ImGui::SameLine();
		if (ImGui::Button("+1.0##turn_p1")) {
			turn(degrees + 1.0f);
		}
		ImGui::SameLine();
		if (ImGui::Button(T::Label("door.turn_reset"))) {
			turn(0.0f);
		}

		ImGui::NewLine();

		Help("door.shift_help");
		auto shift = Portal::Doors::Shift(a_key);
		bool moved = SliderFloatLabeled("door.sideways", &shift.x, -300.0f, 300.0f, "%.1f");
		moved |= SliderFloatLabeled("door.further_in", &shift.y, -300.0f, 300.0f, "%.1f");
		moved |= SliderFloatLabeled("door.up", &shift.z, -300.0f, 300.0f, "%.1f");
		if (moved) {
			Portal::Doors::SetShift(a_key, shift);
			MarkUnsaved(a_key);
		}
		if (ImGui::Button(T::Label("door.shift_reset"))) {
			Portal::Doors::SetShift(a_key, {});
			MarkUnsaved(a_key);
		}
	}

	void RenderHiddenObjects(RE::FormID a_key, RE::FormID a_source, const Portal::Manager::PortalTarget& a_target)
	{
		Help("door.protect_help");
		if (a_target.hasShape) {
			ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.42f, 0.58f, 1.0f));
			if (ImGui::Button(T::Label("mouse_ed.auto_protect"))) {
				const auto added = Portal::Manager::AutoProtectEntranceRocks(a_key, a_source, a_target.shape);
				if (!added.empty()) {
					MarkUnsaved(a_key);
				}
			}
			ImGui::PopStyleColor();
		}
		ImGui::NewLine();
		auto* hitRef = Portal::Manager::PickBlockingObjectUnderCrosshair(1200.0f);
		if (hitRef) {
			ImGui::TextUnformatted(T::Format("door.hidden_aim", DescribeObject(hitRef)).c_str());
			if (ImGui::Button(T::Label("door.protect_add"))) {
				const auto refId = hitRef->GetFormID();
				Portal::Doors::AddProtectedObject(a_key, refId);
				Portal::Manager::RestoreHiddenObjectNow(refId);
				Portal::Manager::SyncProtectedObjects(a_key);
				MarkUnsaved(a_key);
			}
			ImGui::SameLine();
			if (ImGui::Button(T::Label("door.hidden_add"))) {
				const auto refId = hitRef->GetFormID();
				Portal::Doors::AddHiddenObject(a_key, refId);
				Portal::Manager::SyncProtectedObjects(a_key);
				Portal::Manager::SyncHiddenObjects(a_key);
				MarkUnsaved(a_key);
			}
		} else {
			Wrapped("door.hidden_aim_none");
		}

		const auto protectedList = Portal::Doors::ProtectedObjects(a_key);
		if (!protectedList.empty()) {
			ImGui::NewLine();
			ImGui::TextUnformatted(T::Text("door.protect_list_title"));
			for (const auto refId : protectedList) {
				ImGui::TextUnformatted(DescribeObjectById(refId).c_str());
				ImGui::SameLine();
				const auto btn = std::format("{}##unprotect_{:08X}", T::Text("door.protect_remove"), refId);
				if (ImGui::Button(btn.c_str())) {
					Portal::Doors::RemoveProtectedObject(a_key, refId);
					Portal::Manager::SyncProtectedObjects(a_key);
					MarkUnsaved(a_key);
				}
			}
			if (ImGui::Button(T::Label("door.protect_clear"))) {
				Portal::Doors::ClearProtectedObjects(a_key);
				Portal::Manager::ClearProtectedObjectsNow();
				MarkUnsaved(a_key);
			}
		}

		const auto hidden = Portal::Doors::HiddenObjects(a_key);
		if (!hidden.empty()) {
			ImGui::NewLine();
			ImGui::TextUnformatted(T::Text("door.hidden_list_title"));
			for (const auto refId : hidden) {
				ImGui::TextUnformatted(DescribeObjectById(refId).c_str());
				ImGui::SameLine();
				const auto btn = std::format("{}##restore_{:08X}", T::Text("door.hidden_restore"), refId);
				if (ImGui::Button(btn.c_str())) {
					Portal::Doors::RemoveHiddenObject(a_key, refId);
					Portal::Manager::RestoreHiddenObjectNow(refId);
					MarkUnsaved(a_key);
				}
			}
			if (ImGui::Button(T::Label("door.hidden_clear"))) {
				for (const auto refId : hidden) {
					Portal::Manager::RestoreHiddenObjectNow(refId);
				}
				Portal::Doors::ClearHiddenObjects(a_key);
				MarkUnsaved(a_key);
			}
		}
	}

	void __stdcall RenderDoor()
	{
		lastMenuDoorDrawTime = std::chrono::steady_clock::now();
		if (Portal::Manager::MenuOverlayActive()) {
			DrawPortalOverlay(false);
		}
		RenderLanguageBar();
		ImGui::NewLine();

		// Any door that could be a portal, not only one that is: a door switched off here never opens a
		// portal again, so this is the only way back to its settings.
		const auto target = Portal::Manager::TargetedPortal(1400.0f, lockedPortalSource);
		if (!target) {
			if (lockedPortalSource) {
				if (ImGui::Button(T::Label("door.unlock"))) {
					lockedPortalSource.reset();
				}
				ImGui::NewLine();
			}
			Wrapped("door.none");
			return;
		}
		auto* source = RE::TESForm::LookupByID<RE::TESObjectREFR>(target->sourceDoor);
		auto* linked = RE::TESForm::LookupByID<RE::TESObjectREFR>(target->linkedDoor);
		if (!source || !linked) {
			Wrapped("door.none");
			return;
		}
		auto* keyRef = Portal::Doors::CorrectionDoor(source, linked);
		if (!keyRef) {
			Wrapped("door.none");
			return;
		}
		const auto key = keyRef->GetFormID();
		const auto other = (keyRef == source ? linked : source)->GetFormID();
		const bool isCave = Portal::Doors::IsAutoCave(source) || Portal::Doors::IsAutoCave(linked);

		if (target->lookingAt || lockedPortalSource) {
			ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.32f, 1.0f, 0.55f, 1.0f));
			ImGui::TextUnformatted(T::Text(lockedPortalSource ? "door.status_locked" : "door.status_looking"));
			ImGui::PopStyleColor();
		} else {
			ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.85f, 0.35f, 1.0f));
			ImGui::TextUnformatted(T::Text("door.status_nearby"));
			ImGui::PopStyleColor();
		}

		ImGui::TextUnformatted(T::Format("door.door", Describe(source)).c_str());
		ImGui::TextUnformatted(T::Format("door.leads_to", Describe(linked)).c_str());

		ImGui::NewLine();

		// Nothing below applies to it: none of it makes such a door a portal.
		if (Portal::Doors::IsClimbed(source) || Portal::Doors::IsClimbed(linked)) {
			Wrapped("door.flat");
			return;
		}

		ImGui::PushItemWidth(ControlWidth());

		if (mouseEditorWin) {
			ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.56f, 0.30f, 1.0f));
			if (ImGui::Button(T::Label("door.open_mouse_editor"))) {
				OpenMouseEditor();
			}
			ImGui::PopStyleColor();
			Help("door.open_mouse_editor_help");
			ImGui::NewLine();
		}

		if (lockedPortalSource) {
			if (ImGui::Button(T::Label("door.unlock"))) {
				lockedPortalSource.reset();
			}
		} else {
			if (ImGui::Button(T::Label("door.lock"))) {
				lockedPortalSource = source->GetFormID();
			}
		}
		ImGui::SameLine();
		if (ImGui::Button(T::Label("door.save"))) {
			Portal::Doors::SaveCorrection(key, other);
			std::erase(unsavedDoors, key);
		}
		ImGui::SameLine();
		if (ImGui::Button(T::Label("door.reset_all"))) {
			for (const auto refId : Portal::Doors::HiddenObjects(key)) {
				Portal::Manager::RestoreHiddenObjectNow(refId);
			}
			Portal::Doors::ResetAllForDoor(key, other);
			Portal::Manager::ClearProtectedObjectsNow();
			MarkUnsaved(key);
		}
		if (std::ranges::contains(unsavedDoors, key)) {
			ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.78f, 0.25f, 1.0f));
			ImGui::TextUnformatted(T::Text("door.unsaved"));
			ImGui::PopStyleColor();
		}
		Help("door.save_help");

		ImGui::NewLine();

		bool menuFrame = Portal::Manager::MenuOverlayActive();
		if (ImGui::Checkbox(T::Label("door.menu_overlay"), &menuFrame)) {
			Portal::Manager::SetMenuOverlayActive(menuFrame);
		}
		bool hudOverlay = Portal::Manager::PortalHighlightOverlay();
		if (ImGui::Checkbox(T::Label("settings.hud_overlay"), &hudOverlay)) {
			Portal::Manager::SetPortalHighlightOverlay(hudOverlay);
			Save(L"bPortalHighlightOverlay", hudOverlay ? 1 : 0);
		}

		ImGui::NewLine();

		bool portal = !Portal::Doors::PortalOff(key);
		if (ImGui::Checkbox(T::Label("door.portal"), &portal)) {
			Portal::Doors::SetPortalOff(key, !portal);
			MarkUnsaved(key);
		}

		// The rest is about a seamless door only.
		ImGui::BeginDisabled(!portal);
		if (!isCave) {
			bool always = Portal::Doors::AlwaysOpen(key);
			if (ImGui::Checkbox(T::Label("door.always_open"), &always)) {
				Portal::Doors::SetAlwaysOpen(key, always);
				MarkUnsaved(key);
			}
		}

		if (Outdoors(source) && Outdoors(linked)) {
			bool picture = Portal::Doors::PictureFromAfar(key);
			if (ImGui::Checkbox(T::Label("door.picture_from_afar"), &picture)) {
				Portal::Doors::SetPictureFromAfar(key, picture);
				MarkUnsaved(key);
			}
			Help("door.picture_from_afar_help");
		}

		ImGui::NewLine();

		if (Folded("door.window_section", true)) {
			RenderWindowEditor(key, source->GetFormID(), linked->GetFormID(), Outdoors(source));
			ImGui::NewLine();
		}
		if (Folded("door.alignment_section", false)) {
			RenderDoorAlignment(key);
			ImGui::NewLine();
		}
		if (Folded("door.protect_section", true)) {
			RenderHiddenObjects(key, source->GetFormID(), *target);
			ImGui::NewLine();
		}
		if (!isCave && Folded("door.movement_section", false)) {
			RenderDoorMovement(key);
		}
		ImGui::EndDisabled();

		ImGui::PopItemWidth();
	}

	void __stdcall RenderDebug()
	{
		RenderLanguageBar();
		ImGui::NewLine();

		Wrapped("debug.intro");

		ImGui::NewLine();

		// For a screenshot in a bug report.
		const auto version = std::format("{}.{}.{}", PLUGIN_VERSION_MAJOR, PLUGIN_VERSION_MINOR, PLUGIN_VERSION_PATCH);
		ImGui::TextUnformatted(T::Format("debug.version", version).c_str());
		ImGui::TextUnformatted(T::Format("debug.rendering", Render::Backend::Name()).c_str());

		ImGui::NewLine();

		bool verbose = Portal::Manager::VerboseLog();
		if (ImGui::Checkbox(T::Label("debug.verbose_log"), &verbose)) {
			Portal::Manager::SetVerboseLog(verbose);
			Save(L"bVerboseLog", verbose ? 1 : 0);
		}
		Help("debug.verbose_log_help");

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

		Section("debug.telemetry_section");
		const int gridR = Portal::Manager::ExteriorGridRadius();
		const int gridSide = gridR * 2 + 1;
		ImGui::TextUnformatted(T::Format("debug.telemetry_grid", gridSide, gridSide, gridSide * gridSide).c_str());
		ImGui::TextUnformatted(T::Format("debug.telemetry_cells", Portal::Manager::RemoteCells().size(), Portal::Manager::MergedCells().size()).c_str());
		const auto m = Portal::Travel::LastMetrics();
		if (m.valid) {
			ImGui::TextUnformatted(T::Format("debug.telemetry_last_crossing", OneDecimal(m.arrivedMs), OneDecimal(m.worstFrameMs)).c_str());
		} else {
			ImGui::TextUnformatted(T::Text("debug.telemetry_none"));
		}
	}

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
		// Use non-blocking RegisterHudElement (never AddWindow!) so game input & cursor are never locked.
		using HudCallback = void(__stdcall*)();
		using RegisterHudFn = std::int64_t (*)(HudCallback);
		if (auto registerHud = reinterpret_cast<RegisterHudFn>(::GetProcAddress(menuFramework, "RegisterHudElement"))) {
			hudOverlayId = registerHud(RenderHudOverlay);
			logger::info("menu: HUD portal overlay registered (id={}, non-blocking)", hudOverlayId);
		} else {
			logger::warn("menu: RegisterHudElement not exported by this SKSEMenuFramework build; in-menu green frame still active");
		}
		mouseEditorWin = SKSEMenuFramework::AddWindow(RenderMouseEditor);
		if (mouseEditorWin) {
			mouseEditorWin->IsOpen = false;
			logger::info("menu: interactive mouse portal editor window registered (starts closed)");
		}
		if (AgentMode::Enabled()) {
			preview = SKSEMenuFramework::AddWindow(RenderPreview);
		}
		logger::info("menu: registered with SKSE Menu Framework (portal editor + non-blocking green overlay)");
	}

	bool ShowPreview(bool a_show, const std::string& a_language)
	{
		if (!a_language.empty()) {
			T::Use(a_language);
		}
		if (preview) {
			preview->IsOpen = a_show;
		}
		return preview != nullptr;
	}
}
