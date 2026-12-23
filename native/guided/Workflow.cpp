#include "Workflow.hpp"

#include <algorithm>
#include <stdexcept>
#include <vector>

namespace mozkey::guided::detail {
namespace {
std::string Step(Answer answer) {
	std::string scene;
	switch (answer.scene) {
	case Scene::Baseline: scene = "baseline-"; break;
	case Scene::Stuck: scene = "stuck-"; break;
	case Scene::Notepad: scene = "notepad-"; break;
	case Scene::Unlock: scene = "unlock-"; break;
	}
	switch (answer.check) {
	case Question::Alt: return scene + "alt";
	case Question::Left: return scene + "left";
	case Question::Right: return scene + "right";
	case Question::After: return scene + "after";
	case Question::Symptom: return scene + "symptom";
	case Question::NoSymptom: return scene + "no-symptom";
	case Question::Select: break;
	}
	throw std::invalid_argument("No answer");
}
} // namespace

std::expected<Plan, Exit> Parse(std::span<const std::wstring_view> args) {
	using namespace std::literals;
	const auto invalid = std::unexpected(Exit::InvalidArguments);
	if (args.size() < 2 || args[0] != L"-Action" || (args[1] != L"Guided" && args[1] != L"Record")) {
		return invalid;
	}
	const bool focus = args[1] == L"Record";
	const auto flags = args.subspan(2);
	if (std::ranges::count(flags, L"-FocusSafe") != (focus ? 1 : 0)) {
		return invalid;
	}
	if (std::ranges::contains(flags, L"-TipSnapshot") || std::ranges::contains(flags, L"-KeepFiles")) {
		return std::unexpected(Exit::Unsupported);
	}
	const bool etw = std::ranges::contains(flags, L"-RequireEtw");
	const bool snapshots = std::ranges::contains(flags, L"-SnapshotsOnly");
	if (etw && (!focus || snapshots)) {
		return invalid;
	}
	if (!etw && !snapshots) {
		return std::unexpected(Exit::Unsupported);
	}

	std::optional<std::chrono::seconds> delay;
	std::vector<std::wstring_view> recording {L"-Action", L"Record"};
	for (std::size_t i = 0; i < flags.size(); ++i) {
		if (flags[i] == L"-FocusSafe") {
			continue;
		}
		if (flags[i] == L"-Minutes") {
			if (++i == flags.size()) {
				return invalid;
			}
			recording.push_back(L"-Minutes");
			recording.push_back(flags[i]);
		} else if (flags[i] == L"-DelaySeconds") {
			if (focus || delay || ++i == flags.size()) {
				return invalid;
			}
			const auto snapshot = manual::detail::Parse(std::array {L"-Action"sv, L"Snapshot"sv, L"-DelaySeconds"sv, flags[i]});
			if (!snapshot) {
				return invalid;
			}
			delay = snapshot->delay;
		} else {
			recording.push_back(flags[i]);
		}
	}
	auto request = manual::detail::Parse(recording);
	if (!request) {
		return invalid;
	}
	if (focus) {
		request->action = manual::detail::Action::FocusSafe;
	}
	if (delay) {
		request->delay = *delay;
	}
	return Plan {*request, focus};
}

archive::Entry Evidence(const Answer &answer, Clock::time_point marked, Clock::time_point read,
	const std::optional<observation::Snapshot> &snapshot, std::uint32_t suffix) {
	manual::detail::Request request;
	request.action = manual::detail::Action::Mark;
	request.step = Step(answer);
	request.result = answer.result;
	if (answer.check == Question::Symptom) {
		request.result = OperatorResult::SymptomConfirmed;
	} else if (answer.check == Question::NoSymptom) {
		request.result = OperatorResult::SymptomNotObserved;
	}
	const bool resultOnly = !answer.SnapshotRequested();
	return manual::detail::Mark(request, marked, read, resultOnly ? std::nullopt : snapshot, suffix, resultOnly);
}

} // namespace mozkey::guided::detail
