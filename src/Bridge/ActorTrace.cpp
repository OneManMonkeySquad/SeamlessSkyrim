#include "Bridge/ActorTrace.h"

#include "Portal/NpcTravel.h"

namespace
{
	// What a row is compared by: a change in any of it makes a row.
	struct State
	{
		RE::FormID  cell = 0;
		bool        inCombat = false;
		bool        dead = false;
		bool        culled = false;
		bool        walked = false;
		bool        has3D = false;
		RE::FormID  target = 0;
		std::string movement;  // the node of its fight's behaviour tree its movement is in
		std::uint32_t fade = 0;
		std::string   package;  // what its AI is about when not fighting
		std::uint32_t attack = 0;  // the engine's attack state (ATTACK_STATE_ENUM): 8 to 13 a bow, from drawing to let go

		bool operator==(const State&) const = default;
	};

	struct Trace
	{
		ActorTrace::Request                   request;
		std::chrono::steady_clock::time_point began;
		std::chrono::steady_clock::time_point lastRow;
		State                                 last;
		RE::NiPoint3                          lastPosition;
		std::uint32_t                         frames = 0;
		bool                                  done = false;
		json                                  rows = json::array();
	};
	std::optional<Trace> trace;

	constexpr std::size_t kMostRows = 400;

	std::string MovementNode(RE::Actor* a_actor)
	{
		std::string node;
		auto*       controller = a_actor->GetActorRuntimeData().combatController;
		if (!controller) {
			return node;
		}
		for (auto* thread : controller->behaviorController->activeThreads) {
			const bool movement = std::ranges::any_of(thread->stackFrame, [](const auto& a_frame) { return std::string_view(a_frame.first->name.c_str()).find("Movement") != std::string_view::npos; });
			if (movement && thread->currentNode) {
				node = thread->currentNode->name.c_str();
			}
		}
		return node;
	}

	State Read(RE::Actor* a_actor)
	{
		State state;
		auto* cell = a_actor->GetParentCell();
		auto* process = a_actor->GetActorRuntimeData().currentProcess;
		auto* root = a_actor->Get3D();
		auto  target = a_actor->GetActorRuntimeData().currentCombatTarget.get();
		state.cell = cell ? cell->GetFormID() : 0;
		state.inCombat = a_actor->IsInCombat();
		state.dead = a_actor->IsDead();
		state.has3D = root != nullptr;
		state.culled = root && root->GetAppCulled();
		state.walked = Portal::NpcTravel::Walking(a_actor);
		state.target = target ? target->GetFormID() : 0;
		state.movement = MovementNode(a_actor);
		state.fade = process && process->high ? process->high->fadeState.underlying() : 0;
		state.attack = static_cast<std::uint32_t>(a_actor->AsActorState()->GetAttackState());
		state.package = ActorTrace::RunningPackage(a_actor);
		return state;
	}
}

namespace ActorTrace
{
	std::string RunningPackage(const RE::Actor* a_actor)
	{
		const auto* process = a_actor->GetActorRuntimeData().currentProcess;
		const auto* package = process ? process->GetRunningPackage() : nullptr;
		return package ? std::format("{:08X} '{}' {}", package->GetFormID(), package->GetFormEditorID(), package->GetObjectTypeName()) : "";
	}

	void Start(const Request& a_request)
	{
		trace.emplace();
		trace->request = a_request;
		trace->began = std::chrono::steady_clock::now();
	}

	void Frame()
	{
		if (!trace || trace->done) {
			return;
		}
		const auto  now = std::chrono::steady_clock::now();
		const float elapsed = std::chrono::duration<float>(now - trace->began).count();
		auto        actor = trace->request.actor.get();
		// Gone: disabled, deleted, or its cell unloaded.
		if (!actor || elapsed > trace->request.seconds || trace->rows.size() >= kMostRows) {
			trace->done = true;
			return;
		}
		const auto state = Read(actor.get());
		const auto position = actor->GetPosition();
		const bool first = trace->frames++ == 0;
		const bool jumped = !first && state.cell == trace->last.cell && position.GetDistance(trace->lastPosition) > trace->request.jump;
		if (first || jumped || state != trace->last || std::chrono::duration<float>(now - trace->lastRow).count() >= trace->request.everySeconds) {
			json row{ { "ms", static_cast<int>(elapsed * 1000.0f) }, { "cell", std::format("{:08X}", state.cell) },
				{ "pos", { std::round(position.x), std::round(position.y), std::round(position.z) } } };
			// Only what isn't the usual: a row is read by the dozen.
			if (state.inCombat) {
				row["target"] = std::format("{:08X}", state.target);
				row["movement"] = state.movement;
			}
			if (actor->IsPlayerRef()) {
				if (auto* camera = RE::Main::WorldRootCamera()) {
					const auto& eye = camera->world.translate;
					row["eye"] = { std::round(eye.x * 10.0f) / 10.0f, std::round(eye.y * 10.0f) / 10.0f, std::round(eye.z * 10.0f) / 10.0f };
				}
			}
			if (jumped) {
				row["jumped"] = std::round(position.GetDistance(trace->lastPosition));
			}
			for (const auto& [name, set] : { std::pair{ "dead", state.dead }, std::pair{ "culled", state.culled }, std::pair{ "walked", state.walked }, std::pair{ "no3D", !state.has3D } }) {
				if (set) {
					row[name] = true;
				}
			}
			if (state.fade) {
				row["fade"] = state.fade;
			}
			if (state.attack) {
				row["attack"] = state.attack;
			}
			if (first || state.package != trace->last.package) {
				row["package"] = state.package;
			}
			trace->rows.push_back(std::move(row));
			trace->lastRow = now;
		}
		trace->last = state;
		trace->lastPosition = position;
	}

	json Result()
	{
		if (!trace) {
			return { { "done", true }, { "frames", 0 }, { "rows", json::array() } };
		}
		return { { "done", trace->done }, { "frames", trace->frames }, { "rows", trace->rows } };
	}
}
